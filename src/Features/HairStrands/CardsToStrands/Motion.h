#pragma once

#include "CardsToStrands.h"

/**
 * How converted hair moves: guide strands and hanging braids as inextensible elastic rods.
 *
 * StrandSimulator is the reference for the game's compute shaders (features/Hair Strands/Shaders/
 * HairStrands/StrandSim.cs.hlsl for the guides, StrandSkin.cs.hlsl for the hair following them):
 * the same method with the same constants, for tools and for the checks in
 * tools/hair_cards_to_strands. ChainSimulator is what the game itself runs for hanging braids.
 * See docs/development/hair-strands.md, Motion.
 */
namespace CardsToStrands
{
	/**
	 * An affine transform as the three rows of its 3x4 matrix: a point maps to
	 * (rows[0] . (p, 1), rows[1] . (p, 1), rows[2] . (p, 1)). A skinning palette's layout.
	 */
	struct Affine
	{
		std::array<std::array<float, 4>, 3> rows{ { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } } };

		Vec3 Apply(const Vec3& a_p) const { return ApplyLinear(a_p) + Vec3(rows[0][3], rows[1][3], rows[2][3]); }
		Vec3 ApplyLinear(const Vec3& a_v) const
		{
			return { rows[0][0] * a_v.x + rows[0][1] * a_v.y + rows[0][2] * a_v.z, rows[1][0] * a_v.x + rows[1][1] * a_v.y + rows[1][2] * a_v.z,
				rows[2][0] * a_v.x + rows[2][1] * a_v.y + rows[2][2] * a_v.z };
		}
	};

	/** @brief A capsule hair keeps out of (a sphere when a == b), in the simulation's space. */
	struct Capsule
	{
		Vec3 a;
		Vec3 b;
		float radius = 0.0f;
	};

	/**
	 * What hair is made of and how the world acts on it, in Skyrim units (70 a metre) and seconds.
	 * None of it depends on how many points a strand has or on the frame rate.
	 */
	struct StrandMotion
	{
		/** Earth's gravity, units/s^2. */
		static constexpr float kGravity = 686.0f;

		float gravity = 1.0f;       // share of Earth's
		float stiffness = 4.0f;     // units: how long a piece stands out against gravity before it bends over
		float hold = 0.8f;          // scales how firmly the hair keeps its place on the head (StrandPoint::hold)
		float damping = 2.5f;       // 1/s: how fast motion relative to the head dies out (hair rubbing on hair)
		float airDrag = 0.8f;       // 1/s: how fast it takes on the air's speed
		float cohesion = 0.3f;      // 0 to 1: how much hair styled side by side moves as one
		float friction = 0.5f;      // against the head, the body and kept hair
		float inertia = 0.75f;      // 0 to 1: share of the head's accelerations and turns it lags behind
		float windResponse = 1.0f;  // scales the wind's speed
	};

	/** @brief One frame of the simulation clock: which fixed steps end in it, and where. */
	struct SimFrame
	{
		uint32_t steps = 0;
		float firstStep = 0.0f;     // the first step's end, as a fraction of the way through the frame
		float stepFraction = 0.0f;  // a step's length, as a fraction of the frame
		float displayAlpha = 0.0f;  // how far the frame's end lies past the last step, in steps
		float deltaTime = 0.0f;     // the frame's length, seconds (clamped)
		float skipped = 0.0f;       // the share of the frame's real length that the clamp left out: hair is carried through it
		float time = 0.0f;          // seconds of simulated time at the last step, wrapped: the gusts' phase
		uint32_t index = 0;         // of the first step, counting from the clock's start (wrapped)
	};

	/** How a frame's turn of the head reaches the hair. Turns are unit quaternions (x, y, z, w). */
	struct HeadTurn
	{
		std::array<float, 4> carried{ 0.0f, 0.0f, 0.0f, 1.0f };  // the part of a step's turn that hair does not lag behind
		// What of the frame's turn is too fast for hair to lag behind at all, as the head makes it:
		// everything left from last frame goes from p to excessTo + excess(p - excessFrom) first.
		std::array<float, 4> excess{ 0.0f, 0.0f, 0.0f, 1.0f };
		Vec3 excessFrom;
		Vec3 excessTo;

		/** @brief Where the excess takes a point of last frame. */
		Vec3 ApplyExcess(const Vec3& a_p) const
		{
			const Vec3 axis(excess[0], excess[1], excess[2]), from = a_p - excessFrom, across = axis.Cross(from) * 2.0f;
			return excessTo + from + across * excess[3] + axis.Cross(across);
		}
	};
	/** @brief The pose a_f of the way from one to another, turning evenly; point a_pivot of its space moves in a line. */
	Affine Blend(const Affine& a_from, const Affine& a_to, const Vec3& a_pivot, float a_f);

	/** @brief The turn between a frame's two poses of the head bone; a_skull is the skull's centre in its space. */
	HeadTurn MeasureTurn(const Affine& a_previousHead, const Affine& a_head, const Vec3& a_skull, const SimFrame& a_frame, float a_inertia);

	/**
	 * The clock all hair shares: steps of kStepTime, at most kMaxSteps a frame, frames no longer
	 * than kMaxFrameTime, the remainder carried to the next frame. What a longer frame's head did in the time left out
	 * takes the hair along (SimFrame::skipped): made to feel all of it in kMaxFrameTime, it would be flung.
	 */
	class SimClock
	{
	public:
		static constexpr float kStepTime = 1.0f / 60.0f;
		static constexpr float kMaxFrameTime = 0.05f;
		static constexpr uint32_t kMaxSteps = 4;
		/** The gusts repeat after this many steps (WindAt's frequencies are whole turns in it). */
		static constexpr uint32_t kWindPeriod = 60 * 200;

		/** @brief The next frame, a_deltaTime seconds long. */
		SimFrame Advance(float a_deltaTime);
		void Reset() { *this = {}; }

	private:
		float accumulator = 0.0f;
		uint32_t step = 0;
	};

	/**
	 * @brief The air's velocity at a point of the hair: a_wind (the weather's mean) swelling and
	 * turning in gusts that travel through the hair with it. a_point is where the hair is styled
	 * (bind pose), so the gusts do not depend on where the actor or the camera goes. Mirrors
	 * HairStrandsSim::WindAt.
	 */
	Vec3 WindAt(const Vec3& a_wind, const Vec3& a_point, float a_time);

	/**
	 * How the guides are simulated: a strand is converted with as many points as its waves need, but what
	 * swings is its sweep. A guide keeps a point every kSpacing units along it, each the mean of the
	 * strand about it, and the hair it carries keeps the waves. Curls too tight for its points it goes down the
	 * middle of. The first two points lie on the scalp, so
	 * the second is near the root: kRoot of the way along.
	 */
	struct GuideSampling
	{
		static constexpr uint32_t kMinPoints = 6;
		static constexpr uint32_t kMaxPoints = 16;
		static constexpr float kSpacing = 2.4f;
		static constexpr float kRoot = 1.0f / 24.0f;

		/** @brief How many points guides of this length are simulated with. */
		static uint32_t Points(float a_length);
		/** @brief How far along the strand guide point a_point of a_points lies, 0 to 1. */
		static float Fraction(uint32_t a_point, uint32_t a_points);
		/** @brief The fractional guide point a_fraction of the way along: the inverse of Fraction. Mirrors HairStrandsSkin::GuideIndex. */
		static float Index(float a_fraction, uint32_t a_points);
		/**
		 * @brief A strand's guide points and their holds.
		 * @param a_strand its points, a_count of them, and a_hold how firmly each is held (StrandPoint::hold).
		 */
		static void Sample(const Vec3* a_strand, const float* a_hold, uint32_t a_count, uint32_t a_points, Vec3* o_points, float* o_hold);
	};

	/**
	 * How far along its strand each of up to kMaxPointsPerStrand points lies (arc fraction, unorm16), by
	 * which it finds its place along the guides it follows. Shared by the GPU upload and preview.
	 */
	void BindStrand(const Vec3* a_points, uint32_t a_count, uint32_t* o_binding);

	/**
	 * Simulates guide strands. A guide is a chain of points with the mass, bending stiffness and
	 * drag of a lock of hair. Each step of 1/60 s runs kSubsteps substeps:
	 *
	 *  - Bending, damping and the pull of the styled place (StrandPoint::hold) are solved
	 *    implicitly, all points of the guide at once (a pentadiagonal system), so any stiffness is
	 *    stable and acts the same whatever the number of points.
	 *  - Segments keep their length exactly: the tensions of the whole guide are solved together
	 *    (a tridiagonal system), whichever of its points are held. A guide held at both ends hangs
	 *    between them.
	 *  - Contacts put points back on the surface with friction. They stop hair but never throw it.
	 *  - Hair left lying where it was thrown, over the head or the wrong side of the neck, goes back
	 *    to its styled place once it and the head are still.
	 *
	 * The styled shape is at rest under gravity: each point has the support its style must give it
	 * (hair is modelled as it hangs), split between what the pose of its bones holds up and what the
	 * strand's own set does, which turns with the strand. A lock hanging straight down has none
	 * and swings freely.
	 *
	 * Guides styled side by side pull each other along through a grid over the styled shape.
	 * A strand follows up to three guides (Strand::guide, blend).
	 */
	class StrandSimulator
	{
	public:
		static constexpr uint32_t kSubsteps = 2;

		/** Where the hair and what it collides with are this frame, and were last frame. Point arrays are guide-major. */
		struct Pose
		{
			const Vec3* targets = nullptr;  // each guide point as skinned: the styled shape
			const Vec3* previousTargets = nullptr;
			const Vec3* ups = nullptr;  // the way that was up when each was styled, as its bones turn it (unit); null: as the head does
			Affine head;                // the head bone's skin-to-world transform
			Affine previousHead;
			const HeadShape* headShape = nullptr;       // in the head bone's space; null: no head
			const Capsule* capsules = nullptr;          // this frame's
			const Capsule* previousCapsules = nullptr;  // and last frame's; null: they do not move
			uint32_t capsuleCount = 0;
			float leastDepth = 0.0f;  // share of a capsule's radius points are kept off its axis, wherever styled (0.5 for hair made for a physics mod)
			Vec3 wind;                // units/s
		};

		/** A guide looks whether it lies stuck once in this many steps, 32 neighbours (a thread group) at a time. */
		static constexpr uint32_t kCheckEvery = 4;

		/**
		 * @brief Takes the guides' rest shapes and holds (bind pose, guide-major, a_pointsPerStrand
		 * each, 3 to Limits::kMaxPointsPerStrand) and puts them at rest on a_targets.
		 * a_stiffness: per guide, Strand::stiffness (empty: all 1).
		 */
		void Reset(std::vector<Vec3> a_rest, std::vector<float> a_hold, uint32_t a_pointsPerStrand, const Vec3* a_targets, std::vector<float> a_stiffness = {});
		/** @brief Simulates one frame. A guide whose root moved further than the teleport distance restarts at rest. */
		void Frame(const Pose& a_pose, const SimFrame& a_frame, const StrandMotion& a_motion);

		uint32_t GuideCount() const { return pointsPerStrand ? static_cast<uint32_t>(rest.size() / pointsPerStrand) : 0; }
		uint32_t PointsPerStrand() const { return pointsPerStrand; }

		/** @brief A guide as drawn: this frame's targets plus its offset interpolated between the last two steps. */
		void Drawn(uint32_t a_guide, Vec3* o_points) const;
		/** @brief A guide's points at the last step. */
		const Vec3* Positions(uint32_t a_guide) const { return position.data() + static_cast<size_t>(a_guide) * pointsPerStrand; }

		/** What a strand follows, and its own shape. */
		struct Follower
		{
			uint32_t points = 0;            // of its own
			const Vec3* rest = nullptr;     // bind pose
			const Vec3* targets = nullptr;  // as skinned this frame
			const float* hold = nullptr;
			std::array<uint32_t, 3> guides{};
			std::array<float, 3> weights{ 1.0f, 0.0f, 0.0f };
			std::array<float, 3> guideLengths{};  // of the strands the guides were sampled from
		};
		/**
		 * @brief A strand following its guides, as drawn (StrandSkin.cs.hlsl): each point is its own
		 * target moved by the guides' drawn offsets at the same distance from the root, less where it
		 * is held more firmly than they are, and kept out of the head no deeper than its target.
		 */
		void Follow(const Follower& a_strand, const Pose& a_pose, Vec3* o_points) const;

	private:
		void ResetGuide(uint32_t a_guide, const Vec3* a_targets);
		/**
		 * @brief A guide come to rest out of its styled place goes back to it and stays: the share of
		 * the way it goes this step, touching nothing, or 0 to simulate it. The head moving sets it
		 * free. A place the body has moved into is none to go to.
		 */
		template <class Rod>
		float Return(uint32_t a_guide, const Rod& a_rod, const Pose& a_pose, size_t a_base, const Vec3& a_wind, uint32_t a_step);

		uint32_t pointsPerStrand = 0;
		std::vector<Vec3> rest;
		std::vector<float> hold;
		std::vector<float> stiffness;      // per guide: Strand::stiffness
		std::vector<uint32_t> stillSteps;  // per guide: Return
		std::vector<Vec3> position;
		std::vector<Vec3> velocity;
		std::vector<Vec3> stepOffset;          // position - target, at the last step
		std::vector<Vec3> previousStepOffset;  // and at the step before
		std::vector<Vec3> offset;              // drawn: interpolated between those
		std::vector<Vec3> target;              // this frame's targets
	};

	/** @brief How a hanging braid moves (StrandMotion's units). */
	struct ChainSettings
	{
		float gravity = 1.0f;    // share of Earth's
		float stiffness = 9.0f;  // units: how long a piece stands out against gravity before it bends over
		float damping = 3.0f;    // 1/s
		float airDrag = 0.3f;    // 1/s
		float friction = 0.5f;
		float inertia = 0.5f;  // 0 to 1: share of the head's accelerations and turns it lags behind
	};

	/**
	 * Simulates one ChainCurve: points at its joints, the pinned ones carried by the parent bone,
	 * the others an elastic rod as StrandSimulator's guides are. Each joint becomes a bone the
	 * braid's cards are skinned to. Works in whatever space the parent transforms are given in (the
	 * game: camera-relative, shifted with Translate).
	 */
	class ChainSimulator
	{
	public:
		static constexpr uint32_t kSubsteps = 4;

		/** @brief Puts the chain at rest in its styled shape; a_parent is the parent bone's skin-to-world transform. */
		void Reset(const ChainCurve& a_chain, const Affine& a_parent);
		/**
		 * @brief One step of a_dt seconds; a_parent is the parent bone's transform at the step's end.
		 * Resets if never set.
		 * @param a_colliders at the step's end.
		 * @param a_previousColliders at its start; null: they do not move.
		 * @param a_skipped SimFrame::skipped.
		 */
		void Step(const ChainCurve& a_chain, const Affine& a_parent, float a_dt, const ChainSettings& a_settings, const Capsule* a_colliders, size_t a_colliderCount,
			const Capsule* a_previousColliders = nullptr, const Vec3& a_wind = {}, float a_windTime = 0.0f, float a_skipped = 0.0f);
		/** @brief Moves the whole state, for a change of the space it is kept in (a camera-relative origin moving). */
		void Translate(const Vec3& a_delta);
		/**
		 * @brief Each joint's bone: the skin-to-world transform taking the bind pose to the chain
		 * as drawn, a_alpha of the way from the step before the last to the last, carried by the
		 * parent bone as it is now (a_parent), so the chain follows the head between steps.
		 */
		void Bones(const ChainCurve& a_chain, const Affine& a_parent, float a_alpha, std::vector<Affine>& o_bones) const;
		bool Started() const { return !position.empty(); }
		/** @brief The joints at the last step. */
		const std::vector<Vec3>& Joints() const { return position; }

	private:
		std::vector<Vec3> position;
		std::vector<Vec3> velocity;
		std::vector<Vec3> target;  // where the parent bone alone carried each joint at the last step
		std::vector<Vec3> offset;  // position - target, at the last step
		std::vector<Vec3> previousOffset;
		Affine parent;  // at the last step
	};
}
