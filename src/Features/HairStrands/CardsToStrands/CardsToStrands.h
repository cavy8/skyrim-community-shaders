#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

/**
 * Hair cards to strands: converts a textured hair-card mesh into strand curves that grow from
 * the scalp.
 *
 * This module is engine-agnostic on purpose. It depends on the C++ standard library only (its
 * own small vector types, no Skyrim, DirectX or logging types), so the same conversion runs
 * in-game (StrandGenerator.cpp adapts the game's mesh and style to it) and in standalone
 * tools such as a hair designer or tools/hair_cards_to_strands. See
 * docs/development/hair-cards-to-strands.md for the algorithm.
 */
namespace CardsToStrands
{
	struct Vec2
	{
		float x = 0.0f;
		float y = 0.0f;

		constexpr Vec2() = default;
		constexpr Vec2(float a_x, float a_y) :
			x(a_x), y(a_y) {}

		Vec2 operator+(const Vec2& a_o) const { return { x + a_o.x, y + a_o.y }; }
		Vec2 operator-(const Vec2& a_o) const { return { x - a_o.x, y - a_o.y }; }
		Vec2 operator-() const { return { -x, -y }; }
		Vec2 operator*(float a_s) const { return { x * a_s, y * a_s }; }
		Vec2 operator/(float a_s) const { return { x / a_s, y / a_s }; }
		Vec2& operator+=(const Vec2& a_o)
		{
			x += a_o.x;
			y += a_o.y;
			return *this;
		}
		bool operator==(const Vec2&) const = default;
		float Dot(const Vec2& a_o) const { return x * a_o.x + y * a_o.y; }
		float Length() const { return std::sqrt(x * x + y * y); }
		void Normalize()
		{
			const float l = Length();
			if (l > 0.0f) {
				x /= l;
				y /= l;
			}
		}
	};

	struct Vec3
	{
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;

		constexpr Vec3() = default;
		constexpr explicit Vec3(float a_v) :
			x(a_v), y(a_v), z(a_v) {}
		constexpr Vec3(float a_x, float a_y, float a_z) :
			x(a_x), y(a_y), z(a_z) {}

		Vec3 operator+(const Vec3& a_o) const { return { x + a_o.x, y + a_o.y, z + a_o.z }; }
		Vec3 operator-(const Vec3& a_o) const { return { x - a_o.x, y - a_o.y, z - a_o.z }; }
		Vec3 operator-() const { return { -x, -y, -z }; }
		Vec3 operator*(float a_s) const { return { x * a_s, y * a_s, z * a_s }; }
		Vec3 operator/(float a_s) const { return { x / a_s, y / a_s, z / a_s }; }
		Vec3& operator+=(const Vec3& a_o)
		{
			x += a_o.x;
			y += a_o.y;
			z += a_o.z;
			return *this;
		}
		Vec3& operator-=(const Vec3& a_o)
		{
			x -= a_o.x;
			y -= a_o.y;
			z -= a_o.z;
			return *this;
		}
		Vec3& operator*=(float a_s)
		{
			x *= a_s;
			y *= a_s;
			z *= a_s;
			return *this;
		}
		bool operator==(const Vec3&) const = default;
		float operator[](int a_i) const { return a_i == 0 ? x : (a_i == 1 ? y : z); }

		float Dot(const Vec3& a_o) const { return x * a_o.x + y * a_o.y + z * a_o.z; }
		Vec3 Cross(const Vec3& a_o) const { return { y * a_o.z - z * a_o.y, z * a_o.x - x * a_o.z, x * a_o.y - y * a_o.x }; }
		float LengthSquared() const { return Dot(*this); }
		float Length() const { return std::sqrt(LengthSquared()); }
		void Normalize()
		{
			const float l = Length();
			if (l > 0.0f)
				*this = *this / l;
		}
		Vec3 Normalized() const
		{
			Vec3 v = *this;
			v.Normalize();
			return v;
		}
		static Vec3 Lerp(const Vec3& a_a, const Vec3& a_b, float a_t) { return a_a + (a_b - a_a) * a_t; }
		static Vec3 Min(const Vec3& a_a, const Vec3& a_b) { return { std::min(a_a.x, a_b.x), std::min(a_a.y, a_b.y), std::min(a_a.z, a_b.z) }; }
		static Vec3 Max(const Vec3& a_a, const Vec3& a_b) { return { std::max(a_a.x, a_b.x), std::max(a_a.y, a_b.y), std::max(a_a.z, a_b.z) }; }
	};

	/**
	 * The hair texture's alpha (where the cards show hair) and its luminance x alpha (the
	 * painted streaks, for the way strands run), usually at a reduced size. Empty: every part
	 * of the cards counts as hair.
	 */
	struct CoverageImage
	{
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<uint8_t> alpha;
		std::vector<uint8_t> shade;

		bool Empty() const { return alpha.empty(); }
		/** @brief Bilinear alpha in [0, 1], wrapping like the hair's sampler; 1 when empty. */
		float Sample(float a_u, float a_v) const;
	};

	/**
	 * A flow map: RG x 2 - 1 is the direction from tip to root in texture space (as Skyrim's
	 * Hair Specular reads it); black texels have none.
	 */
	struct FlowImage
	{
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<uint8_t> rg;  // two bytes per texel

		bool Empty() const { return rg.empty(); }
		/** @brief The tip-to-root direction (nearest texel, wrapping); zero where black. */
		Vec2 Sample(float a_u, float a_v) const;
	};

	/** @brief A hair-card mesh in its bind pose. Units are arbitrary but the defaults assume Skyrim units (about 1.4 cm). +Z is up. */
	struct CardMesh
	{
		std::vector<Vec3> positions;
		std::vector<Vec3> normals;  // empty if the mesh has none
		// The tangent frame the normal map is read in (Skyrim's per-vertex bitangent and tangent: the
		// first and second rows of its TBN); empty if the mesh has none. Only the cards kept as cards use them.
		std::vector<Vec3> tangents;
		std::vector<Vec3> bitangents;
		std::vector<Vec2> uvs;
		std::vector<std::array<uint16_t, 4>> boneIndices;  // may be empty: every point on bone 0
		std::vector<std::array<float, 4>> boneWeights;
		std::vector<uint32_t> indices;  // triangle list

		std::vector<std::string> boneNames;  // a bone named like "NPC Head" marks the skull
		std::vector<Vec3> boneBindPositions;

		CoverageImage coverage;
		FlowImage flow;

		uint32_t TriangleCount() const { return static_cast<uint32_t>(indices.size() / 3); }
	};

	/** @brief Which texture direction runs from root to tip. Auto: the flow map, else the painted streaks of each UV island, oriented away from the head. */
	enum class FlowAxis : uint32_t
	{
		Auto,
		V,
		NegV,
		U,
		NegU
	};

	/** @brief Where strands start. */
	enum class Seeding : uint32_t
	{
		Auto,   // Scalp, or Area when the cards trace out very short
		Scalp,  // every strand grows from the scalp; card hair that starts away from it continues the hair it lies on
		Area    // short strands scattered over the cards near the scalp (buzz cuts, fuzz)
	};

	struct UVRect
	{
		float minU = 0.0f;
		float minV = 0.0f;
		float maxU = 0.0f;
		float maxV = 0.0f;

		bool Contains(float a_u, float a_v) const { return a_u >= minU && a_u <= maxU && a_v >= minV && a_v <= maxV; }
	};

	/** @brief What a triangle of the cards becomes. */
	enum class Region : uint8_t
	{
		Strands,  // loose hair: its cards are replaced by strands
		Cards,    // stays a card, skinned as authored: hair gathered into a tie or a braid, braids lying on the head, ties, buns
		Chain     // stays a card, swinging on a simulated chain: a braid or twist hanging free
	};

	/** @brief A triangle's region as chosen by hand (a designer, a style), or Auto to let the conversion decide. */
	enum class RegionChoice : uint8_t
	{
		Auto,
		Strands,
		Cards,
		Chain
	};

	/** @brief Which way a triangle's hair runs, as chosen by hand. */
	enum class FlowChoice : uint8_t
	{
		Auto,
		Reverse  // root and tip the other way round from what the conversion found
	};

	/**
	 * A point hair is attached to by hand (on a tie, a braid, the scalp): card guides with an end
	 * within `radius` of it grow from it, by that end.
	 */
	struct AttachPoint
	{
		Vec3 position;
		float radius = 1.5f;
	};

	/**
	 * How hair grows from guides as one field over the scalp (Grower, MakeGuides; see
	 * docs/development/hair-cards-to-strands.md, Grow strands). Units are Skyrim units.
	 */
	struct GroomSettings
	{
		float density = 30.0f;          // strands per square unit of the surface
		float guideSpacing = 2.0f;      // MakeGuides: guides' roots this far apart
		uint32_t guidePoints = 16;      // MakeGuides: points a guide
		float maxGuideDistance = 2.0f;  // hair grows only this near a guide's root, thinning out over the last quarter
		float clumpSize = 1.0f;         // units between the centres of the clumps strands gather into
		float clumpStrength = 0.25f;    // 0 to 1: how far a strand gathers towards its clump at the tip
		float clumpProfile = 0.84f;     // the pull along the strand: strength x (distance along / length)^profile
		float subClumpSize = 0.35f;     // units between the centres of the sub-clumps within a clump
		float subClumpStrength = 0.0f;  // 0 to 1, as clumpStrength
		float twist = 0.0f;             // turns per unit round the clump (locs, twists)
		float lengthVariation = 0.15f;  // strands end up to this share short
		float frizz = 0.0f;             // units of waviness at the tip
		float flyaways = 0.0f;          // share of strands that stray
		// Legacy saved fields: retained for compatibility, ignored by single-guide growth.
		float fillVolume = 1.0f;   // ignored (legacy volume attraction)
		float followCards = 1.0f;  // ignored (legacy card attraction)
		float cardReach = 2.0f;    // ignored (legacy card attraction reach)
		bool keepOutside = true;   // strands kept out of the surface (or the collider given)
		float clearance = 0.15f;   // that far out
		uint32_t seed = 1;
	};

	struct Settings
	{
		Seeding seeding = Seeding::Auto;
		FlowAxis flowAxis = FlowAxis::Auto;
		float density = 20.0f;           // strands per unit of card width
		float segmentLength = 1.0f;      // control-point spacing
		float lengthScale = 1.0f;        // fraction of each strand's length kept
		float volume = 0.15f;            // lift off the card towards the tip
		float layerJitter = 0.12f;       // random lift at the root, for depth
		float clumpStrength = 0.25f;     // pull of each clump's strands towards its card guide, towards the tip
		float clumpSize = 1.5f;          // card width each card guide (one clump) stands for
		float clumpTwist = 0.0f;         // turns per unit round the card guide (locs, twists)
		float fill = 0.0f;               // 0 to 1: clumps reach past their card's edge (up to 3 units at 1) to meet hair running alike beside it
		float shortLength = 1.2f;        // strand length with Area seeding
		float coverageThreshold = 0.3f;  // texture alpha below this has no hair (0: ignore the texture)
		float tipVariation = 0.15f;      // strands end up to this fraction short of their card guide's tip
		uint32_t seed = 1;
		std::vector<UVRect> excludeUV;  // triangles whose UV centre lies in one stay cards (Region::Cards)
		std::vector<UVRect> chainUV;    // triangles whose UV centre lies in one hang on a chain (Region::Chain)
		// Find the parts that are not loose hair (braids, twists, ties, buns, the hair gathered into
		// them) and keep them as cards; off, every triangle not chosen by hand becomes strands.
		bool keepWoven = true;
		// Per mesh triangle, a region chosen by hand; empty, or Auto, lets the conversion decide.
		// Wins over excludeUV and chainUV.
		std::vector<RegionChoice> triangleRegions;
		// Per mesh triangle, which way its hair runs, chosen by hand; empty, or Auto, lets the conversion decide.
		std::vector<FlowChoice> triangleFlow;
		// Points card guides are attached to by hand (Scalp seeding).
		std::vector<AttachPoint> attachPoints;
		// Hair rooted on the scalp grows from guides made from the card guides (MakeGuides), as one
		// field (Grower). density, volume, layerJitter, clumpStrength, clumpTwist, tipVariation and
		// fill above are for hair growing from a tie or a braid's end (round its own card guides,
		// as clumps), and for area seeding; clumpSize also spaces the card guides traced.
		GroomSettings groom;
	};

	namespace Limits
	{
		inline constexpr uint32_t kMaxStrands = 40000;
		inline constexpr uint32_t kMaxCardGuides = 16384;
		inline constexpr uint32_t kMinPointsPerStrand = 4;
		inline constexpr uint32_t kMaxPointsPerStrand = 32;
		inline constexpr float kMaxStrandLength = 200.0f;
		inline constexpr float kMinStrandLength = 0.25f;
		inline constexpr uint32_t kStrandsPerGuide = 8;  // simulated guides: one per this many strands
		inline constexpr uint32_t kMinGuides = 64;
		inline constexpr uint32_t kMaxGuides = 4096;
		inline constexpr uint32_t kMaxChains = 16;
		inline constexpr uint32_t kMaxChainJoints = 16;  // per chain
	}

	/** @brief One strand control point in the bind pose. */
	struct StrandPoint
	{
		Vec3 position;
		Vec3 normal;  // the card's shading normal, facing away from the head
		Vec2 uv;      // where the strand samples the hair texture
		std::array<uint16_t, 4> bones{};
		std::array<float, 4> weights{};  // strongest first, summing to 1
		float t = 0.0f;                  // arclength fraction, 0 at the root
	};

	struct Strand
	{
		float length = 0.0f;
		float random = 0.0f;       // uniform [0, 1), stable per strand
		uint32_t guide = 0;        // the simulated strand this one follows (itself for a guide)
		float clumpRandom = 0.0f;  // uniform [0, 1), shared by a clump
		uint32_t cardGuide = 0;    // the card guide it was grown around, or (grown from guides) its guide was made from
		bool scalpRooted = false;  // its root lies on the fitted scalp
		// Grown from guides (Grower): the cell of the surface it grew from, stable whatever the
		// guides, and the guide it takes most after (Result::groomGuides). kNone otherwise.
		uint32_t cell = kNone;
		uint32_t groomGuide = kNone;
		// How much of Result::paintedCurl the cards show where it runs, at its root, a third and two thirds
		// along, and its tip: 0 painted straight, 1 as curly as the rest.
		std::array<float, 4> curl{ 1.0f, 1.0f, 1.0f, 1.0f };
		// Added to the distance from its root that its waves and curls are drawn from, in units: the
		// strands of a coiled lock, rooted higher and lower, turn together.
		float curlShift = 0.0f;

		static constexpr uint32_t kNone = 0xFFFFFFFFu;
	};

	/**
	 * The scalp the strands grow from: a radius per direction round a centre, fitted to the
	 * innermost layer of the hair over the top of the head, a sphere elsewhere.
	 */
	struct Scalp
	{
		static constexpr int kAzimuthBins = 24;
		static constexpr int kElevationBins = 12;

		Vec3 centre;
		float sphereRadius = 0.0f;
		std::array<float, kAzimuthBins * kElevationBins> radii{};
		bool fitted = false;

		/** @brief The scalp's distance from the centre in a unit direction. */
		float Radius(const Vec3& a_direction) const;
		/** @brief Height of a point above the scalp (negative inside). */
		float Height(const Vec3& a_point) const;
		/** @brief The point of the scalp in a point's direction from the centre. */
		Vec3 Project(const Vec3& a_point) const;
	};

	/** @brief What became of a card guide (a streamline traced along the cards) when binding it to the scalp. */
	enum class GuideKind : uint8_t
	{
		Free,       // not bound (Area seeding)
		Rooted,     // starts on the scalp
		Merged,     // started away from it; continues the hair rooted on the scalp that it lies on
		Bridged,    // started a little off the scalp; joined to it directly
		Continued,  // started where rooted hair ends, which carries on into it (a layer starting mid-length); grows no clump of its own
		Dropped,    // started far from the scalp and from any hair rooted on it
		Gathered,   // hair gathered into a tie or a braid (pulled tight to the head): stays cards, grows no strands
		Tied        // starts at a tie or at the end of a braid: its strands grow from there (a ponytail's tail, a braid's tuft)
	};

	/** @brief A card guide as bound: the centre line of one clump of strands. */
	struct GuideCurve
	{
		std::vector<Vec3> path;  // root to tip; for a bound guide, the root is on the scalp (or on its tie)
		GuideKind kind = GuideKind::Free;
		uint32_t strands = 0;  // strands grown round it
		int32_t tie = -1;      // Tied: the tie it grows from (Result::ties)
		// For a guide that grew strands, per path sample: how far its clump reaches across it, towards
		// -across then +across (two per sample, units: its share of the card), and the way its hair
		// lies (the card's normal facing away from the head, square to the path; across = tangent x
		// lift). A tool growing hair from the guide again reads them.
		std::vector<float> width;
		std::vector<Vec3> lift;
	};

	/**
	 * A braid or twist hanging free, simulated as a chain of rigid segments. Its cards are skinned
	 * to the chain's joints: joint j is bone firstBone + j, numbered after the mesh's own bones.
	 * Joints from the root up to pinnedJoints - 1 lie on the head and move with parentBone.
	 */
	struct ChainCurve
	{
		std::vector<Vec3> joints;  // bind pose, root first
		uint32_t pinnedJoints = 1;
		float radius = 0.0f;  // the braid's thickness round its joints, for collision
		int32_t parentBone = -1;
		uint32_t firstBone = 0;
		uint32_t triangles = 0;  // mesh triangles skinned to it
	};

	/** @brief Where hair is gathered: a ponytail's tie, or a braid's end. Tied card guides grow strands from it. */
	struct Tie
	{
		Vec3 centre;
		float radius = 0.0f;
		int32_t chain = -1;     // the chain whose end it is; -1: on the head
		uint32_t gathered = 0;  // card guides gathered into it
		uint32_t tails = 0;     // card guides growing from it
	};

	/** @brief A vertex of the cards kept as cards (Region::Cards and Chain), skinned for drawing. */
	struct CardVertex
	{
		Vec3 position;  // bind pose
		Vec3 normal;
		Vec3 tangent;    // CardMesh::tangents, else along U
		Vec3 bitangent;  // CardMesh::bitangents, else along V
		Vec2 uv;
		std::array<uint16_t, 4> bones{};  // mesh bones, or chain joints from Result::chainBoneBase
		std::array<float, 4> weights{};
		uint32_t source = 0;  // the mesh vertex it copies
	};

	/**
	 * A guide hair grows from (Grower): a curve from a root on the surface, sparse samples of one
	 * field of hair. Its points carry what the strands taking after it take at the same share of
	 * their length: normal, uv, bones and weights; t is the share of its length.
	 */
	struct Guide
	{
		std::vector<StrandPoint> points;  // root to tip
		int32_t cardGuide = -1;           // made by MakeGuides: the card guide (Result::guides) it took its shape from
		/** How wide the lock is at a point: across it, and how far it reaches against and along that way. */
		struct Width
		{
			Vec3 across;
			float left = 0.0f;
			float right = 0.0f;
		};
		std::vector<Width> widths;  // per point; empty: the lock stays as wide as its roots
	};

	/** Points in a grid of cells, for finding those near a point. */
	struct CellGrid
	{
		Vec3 origin;
		float cell = 1.0f;
		int32_t nx = 0, ny = 0, nz = 0;
		std::vector<uint32_t> start;  // per cell, into items; one more than the cells
		std::vector<uint32_t> items;  // indices into the points built from
		void Build(const std::vector<Vec3>& a_points, float a_cell);
		/** @brief Calls a_f(index) for the points in the cells within a_radius of a_p (defined where used). */
		template <class F>
		void Query(const Vec3& a_p, float a_radius, F&& a_f) const;
	};

	/**
	 * Source support for automatic scalp roots: points over the painted cards, and how far the outermost
	 * of them lies off the surface hair grows from, by direction. Made by MakeCardHair.
	 */
	struct CardHair
	{
		static constexpr uint32_t kLongitudes = 180;
		static constexpr uint32_t kLatitudes = 90;

		std::vector<Vec3> points;
		CellGrid grid;                  // of points
		std::vector<uint8_t> rings;     // per cell of grid: how many cells out (any way) the nearest holding a point lies, up to 255
		Vec3 centre;                    // the surface's
		std::vector<float> volume;      // kLongitudes x kLatitudes: the outermost card's height off the surface there; below 0: none
		std::vector<Vec3> scalpPoints;  // painted hair near the scalp, projected onto it: where card-made hair may root
		CellGrid scalpGrid;
		std::vector<Vec3> heldPoints;  // hair worn flat on the head, projected onto the scalp: no loose hair roots through it
		CellGrid heldGrid;

		bool Empty() const { return points.empty(); }
	};

	/** A parting: hair does not blend across it. A line over the surface, through its points. */
	struct PartingLine
	{
		std::vector<Vec3> points;
	};

	struct Stats
	{
		uint32_t totalTriangles = 0;
		uint32_t convertedTriangles = 0;
		float flowMapShare = 0.0f;     // of the converted card area, the part whose flow came from the flow map
		uint32_t cardGuides = 0;       // streamlines traced along the cards
		uint32_t redundantGuides = 0;  // dropped for running alongside a longer one
		uint32_t rootedGuides = 0;     // starting on the scalp
		uint32_t mergedGuides = 0;     // starting away from it, continuing the hair they lie on
		uint32_t continuedGuides = 0;  // starting where rooted hair ends, which carries on into them
		uint32_t bridgedGuides = 0;    // starting a little off the scalp, joined to it directly
		uint32_t droppedGuides = 0;    // starting far from the scalp and from any hair rooted on it
		uint32_t gatheredGuides = 0;   // gathered into a tie or a braid, kept as cards
		uint32_t tiedGuides = 0;       // growing from a tie or a braid's end
		uint32_t cardTriangles = 0;    // kept as cards on their own bones (Region::Cards)
		uint32_t chainTriangles = 0;   // kept as cards on a chain (Region::Chain)
		uint32_t wovenPieces = 0;      // braids, twists, ties and buns found
		uint32_t groomGuides = 0;      // guides made from the card guides rooted on the scalp
		uint32_t partings = 0;         // parting lines laid between them
		Seeding seedingUsed = Seeding::Scalp;
	};

	/**
	 * Waves or curls painted on the cards. The cards themselves run straight through them, and so do
	 * the strands' points: whoever draws the strands winds them round their paths this far.
	 */
	struct PaintedCurl
	{
		float amplitude = 0.0f;  // how far the painted hair swings to either side of its card's flow, in units; 0 if it runs straight
		float length = 0.0f;     // along the card, one wave or turn
		bool coiled = false;     // locks curling each on its own, not a crimp all of the hair shares

		explicit operator bool() const { return amplitude > 0.0f; }
	};

	struct Result
	{
		uint32_t pointsPerStrand = 0;
		std::vector<StrandPoint> points;  // strand-major, pointsPerStrand each
		std::vector<Strand> strands;      // shuffled, so any prefix is an even thinning

		uint32_t guideCount = 0;  // the first guideCount strands are the simulated guides
		int32_t headBone = -1;    // index of the skull bone, -1 if none
		Vec3 headCentre;
		float headRadius = 0.0f;  // a head collider sphere round headCentre, just inside the strands
		float averageLength = 0.0f;
		Scalp scalp;
		std::vector<GuideCurve> guides;  // the card guides left after dropping repeats; Strand::cardGuide indexes these
		// The guides hair rooted on the scalp grew from (MakeGuides), the parting lines between them, and
		// the settings it grew with (Settings::groom, with Settings::seed, limited clearance, and the density
		// lowered if it would have grown more than Limits::kMaxStrands): a tool regrows the same hair
		// from these with a Grower over the fitted scalp (Strand::groomGuide indexes the guides).
		std::vector<Guide> groomGuides;
		std::vector<PartingLine> partings;
		GroomSettings groom;
		// The source cards supporting automatic roots over the fitted scalp;
		// null if none grew. Its points rebuild it (MakeCardHair).
		std::shared_ptr<const CardHair> cardHair;

		// What each mesh triangle became. Strand points grown from a chain's end are skinned to its
		// joints, so with chains the bone palette runs past the mesh's bones: bones chainBoneBase to
		// chainBoneBase + chainBoneCount - 1 are chain joints.
		std::vector<Region> triangleRegions;
		// Per mesh triangle, the way its hair runs (unit, root to tip, along it); zero where it has none.
		std::vector<Vec3> triangleDirections;
		std::vector<ChainCurve> chains;
		std::vector<Tie> ties;
		uint32_t chainBoneBase = 0;
		uint32_t chainBoneCount = 0;
		// The triangles kept as cards (Cards and Chain), as a mesh to draw: Chain vertices skinned to
		// their chain's joints, the rest as authored.
		std::vector<CardVertex> cardVertices;
		std::vector<uint32_t> cardIndices;
		PaintedCurl paintedCurl;
		Stats stats;

		uint32_t StrandCount() const { return static_cast<uint32_t>(strands.size()); }
	};

	/**
	 * @brief Converts a hair-card mesh into strands. Pure CPU, no global state; safe on any thread.
	 * @return false with o_error set if the mesh has no usable flow, or nothing could be traced or kept.
	 */
	bool Convert(const CardMesh& a_mesh, const Settings& a_settings, Result& o_result, std::string& o_error);

	/**
	 * A star-shaped surface: per unit direction from a centre, the distance to it (0 or less: open,
	 * none there). The head the strands collide with, as the game's head field holds it (in the
	 * head bone's space), or the fitted Scalp hair grows from.
	 */
	struct HeadShape
	{
		Vec3 centre;
		std::function<float(const Vec3&)> surface;
	};

	/**
	 * @brief Card hair from points over the painted cards (CardHairPoints, or Result::cardHair's),
	 * over the surface hair grows from: the points' grid, and the outermost card's height off the
	 * surface by direction (within 3 units of it).
	 */
	std::shared_ptr<const CardHair> MakeCardHair(std::vector<Vec3> a_points, const HeadShape& a_surface, const std::vector<Vec3>& a_held = {});

	/** @brief What hair grows from: guides, how, where (the masks) and the partings it does not blend across. */
	struct Groom
	{
		std::vector<Guide> guides;
		std::vector<PartingLine> partings;
		GroomSettings settings;
		// Source cards bound automatic scalp roots (Guide::cardGuide set); they do not redirect
		// strands away from their assigned guide. Null for no source support.
		std::shared_ptr<const CardHair> cards;
		// Per point of the surface: the share of the density that grows there (0 to 1), and a scale
		// of the strands' length (0 to 2). Empty: 1.
		std::function<float(const Vec3&)> densityMask;
		std::function<float(const Vec3&)> lengthMask;
	};

	/**
	 * Grows hair from guides over a surface (docs/development/hair-cards-to-strands.md,
	 * Grow strands). Roots are scattered by cell and stay put when guides change. Each root
	 * belongs to the nearest valid guide within maxGuideDistance, on its side of the partings,
	 * except where automatic card guides share nearby cells to preserve distinct locks.
	 * Distance ties choose the lower index. Its strand is the field there (the owner and the neighbours
	 * running alike with it, carried onto the root and blended by distance; card-made hair rooted
	 * along the flow from its guide lies under or over the guide's hair, so a lock has depth), then
	 * drawn towards the owner's own shape, each strand by a share of its own.
	 * Unlike guides never blend. Optional clumps stay within that owner, followed by length
	 * variation, frizz and collision.
	 *
	 * The cells come in independent rows: a tool may grow rows on different threads, or regrow only
	 * the strands an edit changes (Influence says which guides and clumps a strand took after).
	 * Pure CPU, no global state; a const Grower is safe to use from several threads.
	 */
	class Grower
	{
	public:
		/** A cell of the surface that grows a strand if a guide is near enough. */
		struct Root
		{
			Vec3 position;
			Vec3 normal;  // the surface's, outwards
			uint32_t cell = 0;
			float keep = 0.0f;  // uniform [0, 1): the cell grows where the thinning near the cutoff keeps more than this
		};

		static constexpr uint32_t kMaxInfluences = 8;

		/** What a strand took after: changing any of these guides' shapes may change it. */
		struct Influence
		{
			std::array<uint32_t, kMaxInfluences> guides{};  // the guides its field looked at (Groom::guides), the assigned one first
			uint32_t count = 0;
			uint32_t main = Strand::kNone;      // the assigned guide
			float mainStart = 0.0f;             // arclength where this root starts along that guide
			uint32_t clump = Strand::kNone;     // the cell of its clump's centre, kNone for none
			uint32_t subClump = Strand::kNone;  // and of its sub-clump's
		};

		/**
		 * @param a_surface what the hair grows over.
		 * @param a_pointsPerStrand points each strand gets (2 to Limits::kMaxPointsPerStrand).
		 * @param a_collider what the strands are kept out of (GroomSettings::keepOutside); null: a_surface.
		 */
		Grower(Groom a_groom, HeadShape a_surface, uint32_t a_pointsPerStrand, const HeadShape* a_collider = nullptr);

		uint32_t PointsPerStrand() const { return points; }
		/** @brief The rows of cells, each independent of the others. */
		uint32_t Rows() const { return 6 * perSide; }
		/** @brief The row a cell lies in. */
		uint32_t RowOf(uint32_t a_cell) const { return a_cell >> 14; }
		/** @brief The roots of a row that might grow (a guide near enough to them), in cell order. */
		void Roots(uint32_t a_row, std::vector<Root>& o_roots) const;
		/** @brief One cell's root; false if the cell grows none. */
		bool RootOf(uint32_t a_cell, Root& o_root) const;
		/**
		 * @brief The strand a root grows: PointsPerStrand() points into o_points, and its Strand
		 * (length, random, clumpRandom, cardGuide, cell, groomGuide; scalpRooted). False if none
		 * grows there (no guide near enough).
		 */
		bool Grow(const Root& a_root, StrandPoint* o_points, Strand& o_strand, Influence* o_influence = nullptr) const;
		/** @brief The guides a root takes after, without growing it; false if none grows there. */
		bool Influences(const Root& a_root, Influence& o_influence) const;
		/** @brief Every strand of a row, appended in cell order. */
		void GrowRow(uint32_t a_row, std::vector<StrandPoint>& o_points, std::vector<Strand>& o_strands) const;
		/** @brief Every strand, row by row, on this thread. */
		void GrowAll(std::vector<StrandPoint>& o_points, std::vector<Strand>& o_strands) const;
		/** A clump's (or sub-clump's) centre, for tools working out what a guide's edit changes. */
		struct ClumpInfo
		{
			uint32_t cell = 0;  // Influence::clump or subClump
			Vec3 root;
			uint32_t parent = Strand::kNone;  // a sub-clump: the cell of the clump it gathers into
			Influence influence;              // what its shape took after
		};
		/**
		 * @brief The clump centres (a_subClump: the sub-clumps'), in cell order. A strand gathers
		 * towards the nearest with the same guide owner within twice the clump size of its root.
		 */
		void Clumps(bool a_subClump, std::vector<ClumpInfo>& o_clumps) const;

	private:
		/** A guide made ready: resampled evenly to the strands' point count. */
		struct Prepared
		{
			Vec3 root;
			Vec3 normal;  // the surface's at the root
			float length = 0.0f;
			std::vector<Vec3> offsets;          // points from the root, evenly spaced
			std::vector<StrandPoint> features;  // the attributes at those points
			std::vector<Guide::Width> widths;   // and the lock's width there; empty as Guide::widths
			bool valid = false;
		};
		/** A clump's (or sub-clump's) centre: a strand of the field that strands gather towards. */
		struct Centre
		{
			Vec3 root;
			uint32_t cell = 0;
			float length = 0.0f;
			std::vector<Vec3> points;  // evenly spaced, root first
			Influence influence;
			uint32_t parent = Strand::kNone;  // a sub-clump: the cell of the clump it lies in
		};

		using Grid = CellGrid;

		/**
		 * The shape at a root, evenly spaced: the field, drawn towards the assigned guide's own shape
		 * by a share set by a_pull (uniform [0, 1)); false if no guide is within the cutoff.
		 * o_nearest: the nearest guide's distance; o_fromCards: the share of the shape from guides
		 * made from cards.
		 */
		bool Shape(const Vec3& a_root, const Vec3& a_normal, float a_pull, Vec3* o_points, float& o_length, float& o_nearest, Influence& o_influence,
			float* o_fromCards = nullptr, uint32_t a_reserved = Strand::kNone) const;
		float CardSupport(const Vec3& a_root) const;
		bool SampleRoot(uint32_t a_cell, Root& o_root, bool* o_spare = nullptr) const;
		void ReserveRoots(float a_reach);
		/** The nearest centre with the same guide owner, within a_parent if given. */
		const Centre* NearestCentre(const std::vector<Centre>& a_centres, const Grid& a_grid, const Vec3& a_root, float a_radius, uint32_t a_owner, uint32_t a_parent) const;

		Groom groom;
		HeadShape surface;
		HeadShape collider;
		uint32_t points = 0;
		uint32_t perSide = 0;
		std::vector<Prepared> guides;
		std::vector<uint8_t> nearGuide;  // per coarse cell of the cube: a guide's root is near enough for roots there
		Grid guideGrid;
		std::unordered_map<uint32_t, uint32_t> reserved;  // scalp cell -> card-made guide
		std::vector<Centre> clumps;
		std::vector<Centre> subClumps;
		Grid clumpGrid;
		Grid subClumpGrid;
	};

	/**
	 * Makes good guides from card guides (Result::guides as Guides, rooted on the surface: their
	 * points from the cards, cardGuide their index): roots spaced GroomSettings::guideSpacing apart
	 * over where the cards' hair lies on the surface, the outermost kept inside its edge; each
	 * shaped as the card guide (or the hair rooted under it, along the stretch it lies on the
	 * surface) at its root, resampled to guidePoints points, smoothed lightly and kept out of
	 * a_collider (null: a_surface). Parting lines are laid where neighbouring guides run apart.
	 */
	void MakeGuides(const std::vector<Guide>& a_cardGuides, const HeadShape& a_surface, const GroomSettings& a_settings, std::vector<Guide>& o_guides,
		std::vector<PartingLine>& o_partings, const HeadShape* a_collider = nullptr);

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

	/** @brief How a chain (ChainCurve) moves. Units and seconds; per-step values are for steps of 1/60 s. */
	struct ChainSettings
	{
		float gravity = 50.0f;      // units/s^2, down (-Z)
		float damping = 0.12f;      // share of its velocity relative to the head a joint loses per step
		float stiffness = 0.4f;     // pull back towards the braid's styled shape per step: 0 limp, 1 rigid
		float inertia = 0.4f;       // share of the head's acceleration a joint does not follow: 0 rides the head, 1 free
		float maxInertia = 400.0f;  // units/s^2: the most a jolt of the head (a snap turn, a stagger) throws a joint
		float dftlDamping = 0.9f;   // share of the length constraints' pull on the next joint taken out of a joint's velocity
		uint32_t iterations = 4;    // constraint passes per step
	};

	/** @brief A capsule a chain keeps out of (a sphere when a == b), in the chain's space. */
	struct ChainCollider
	{
		Vec3 a;
		Vec3 b;
		float radius = 0.0f;
	};

	/**
	 * Simulates one ChainCurve: points at its joints, the pinned ones carried by the parent bone.
	 * The others move with the parent bone, plus a velocity of their own relative to it: gravity,
	 * the part of the head's acceleration they do not follow, damped, so walking or running
	 * carries the braid along instead of blowing it back. Each is pulled towards the styled shape
	 * as its parent segment carries it (TressFX's local shape constraint, on both ends of a
	 * segment), segments are kept at their length from the root down (follow the leader, with
	 * DFTL's velocity correction), and pushed out of colliders without gaining speed away from
	 * them. Each joint becomes a bone the braid's cards are skinned to. Works in whatever space
	 * the parent transforms are given in (the game: camera-relative, shifted with Translate).
	 */
	class ChainSimulator
	{
	public:
		/** @brief Puts the chain at rest in its styled shape; a_parent is the parent bone's skin-to-world transform. */
		void Reset(const ChainCurve& a_chain, const Affine& a_parent);
		/** @brief One step of a_dt seconds; a_parent is the parent bone's transform at the step's end. Resets if never set. */
		void Step(const ChainCurve& a_chain, const Affine& a_parent, float a_dt, const ChainSettings& a_settings, const ChainCollider* a_colliders, size_t a_colliderCount);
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
		std::vector<Vec3> velocity;    // each joint's own move over the last step, beyond its target's (relative to the head)
		std::vector<Vec3> target;      // where the parent bone alone carried each joint at the last step
		std::vector<Vec3> targetMove;  // and how far that moved over the last step
		std::vector<Vec3> offset;      // position - target, at the last step
		std::vector<Vec3> previousOffset;
		bool moved = false;  // targetMove is known (a step since the reset)
	};

	/**
	 * How guide strands move: TressFX 4.1's simulation settings as a Hair Strands style carries them
	 * (Strands::StrandStyle's motion fields, with its defaults). Per 1/60 s step; lengths in units.
	 */
	struct StrandMotion
	{
		float vspCoeff = 0.4f;             // share of the root segment's motion each step passes rigidly to the strand
		float vspAccelThreshold = 1.208f;  // root pseudo-acceleration (units per step^2) past which that share is 1
		float localStiffness = 0.5f;       // how firmly each segment keeps its rest angle to the one before it
		uint32_t localIterations = 3;
		float globalStiffness = 0.408f;  // pull towards the styled shape per step, within the global range
		float globalRange = 0.4f;        // fraction of the strand, from the root, the global pull holds
		uint32_t lengthIterations = 16;
		float damping = 0.107f;            // velocity lost per step
		float gravity = 250.0f;            // units/s^2 for long locks; short strands take a reduced load
		float tipSeparation = 0.0f;        // how far followers spread from their guide towards the tip
		float clampPositionDelta = 20.0f;  // largest move of a point in a step
		float windResponse = 1.0f;
	};

	/** @brief One frame of the simulation clock: which fixed steps end in it, and where. */
	struct SimFrame
	{
		uint32_t steps = 0;
		float firstStep = 0.0f;      // the first step's end, as a fraction of the way through the frame
		float stepFraction = 0.0f;   // a step's length, as a fraction of the frame
		float displayAlpha = 0.0f;   // how far the frame's end lies past the last step, in steps
		float deltaTime = 0.0f;      // the frame's length, seconds (clamped)
		std::array<Vec3, 4> wind{};  // TressFX's four wind vectors, units/s^2, before a style's windResponse
	};

	/**
	 * The clock StrandRenderer::BeginFrame keeps: steps of kStepTime, at most kMaxSteps a frame,
	 * frames no longer than kMaxFrameTime, the remainder carried to the next frame; and the
	 * weather's wind as TressFX's SetWind makes it.
	 */
	class SimClock
	{
	public:
		static constexpr float kStepTime = 1.0f / 60.0f;
		static constexpr float kMaxFrameTime = 0.05f;
		static constexpr uint32_t kMaxSteps = 4;

		/**
		 * @brief The next frame, a_deltaTime seconds long; a_windSpeed (0 to 1, the weather's) blows
		 * along (cos a_windAngle, sin a_windAngle).
		 */
		SimFrame Advance(float a_deltaTime, float a_windSpeed = 0.0f, float a_windAngle = 0.0f);
		void Reset() { *this = {}; }

	private:
		float accumulator = 0.0f;
		uint64_t step = 0;
	};

	/** Bind up to kMaxPointsPerStrand points by rest distance. Low 16 bits: own arc fraction
	 * (unorm16). High 16 bits: fractional guide index (5.11). Shared by the GPU upload and preview. */
	void BindStrand(const Vec3* a_points, const Vec3* a_guide, uint32_t a_count, uint32_t* o_binding);

	/**
	 * A CPU port of the game's guide strand simulation (features/Hair Strands/Shaders/HairStrands/
	 * StrandSim.cs.hlsl, TressFX 4.1), for tools that preview what the game will do with a
	 * hairstyle: stages 1 to 4 of the shader (integration with gravity, damping and the global pull;
	 * velocity shock propagation; local shape constraints; wind, length constraints and the position
	 * clamp), on fixed steps across each frame with the targets interpolated as the shader does, and
	 * its collision with the head field (no deeper than each point's target lies); followers as
	 * StrandSkin.cs.hlsl moves them. Left out: the body's distance field, the bone capsules and the
	 * cards' field. The targets are rigid on the head bone (the game's Guidance 0).
	 *
	 * Keep it in step with the shader and with tools/hair_strands_sim_check.py, the shader's NumPy
	 * port; tools/hair_cards_to_strands/sim_check.cpp checks it against the latter. Guides are
	 * independent: Frame may run disjoint ranges of them on different threads.
	 */
	class StrandSimulator
	{
	public:
		/**
		 * @brief Takes the guides' rest shapes, in the head bone's space, strand-major,
		 * a_pointsPerStrand each (3 to Limits::kMaxPointsPerStrand), and puts them at rest on a_head
		 * (the head bone's skin-to-world transform).
		 */
		void Reset(std::vector<Vec3> a_rest, uint32_t a_pointsPerStrand, const Affine& a_head);
		/**
		 * @brief Changes the guides' rest shapes (as Reset takes them, the same counts) without
		 * restarting them: a style edited while it hangs under the simulation. False if the counts differ.
		 */
		bool SetRest(std::vector<Vec3> a_rest);
		/**
		 * @brief Simulates one frame of guides [a_first, a_last): the head moved from a_headPrevious
		 * (last frame) to a_head. A guide whose root moved further than the teleport distance
		 * restarts at rest.
		 */
		void Frame(const Affine& a_head, const Affine& a_headPrevious, const SimFrame& a_frame, const StrandMotion& a_motion, const HeadShape* a_headShape,
			uint32_t a_first = 0, uint32_t a_last = UINT32_MAX);

		uint32_t GuideCount() const { return pointsPerStrand ? static_cast<uint32_t>(rest.size() / pointsPerStrand) : 0; }
		uint32_t PointsPerStrand() const { return pointsPerStrand; }
		bool Started() const { return !position.empty(); }

		/** @brief A guide as drawn: this frame's targets plus its offset interpolated between the last two steps. */
		void Drawn(uint32_t a_guide, Vec3* o_points) const;
		/** @brief A guide's points at the last step. */
		const Vec3* Positions(uint32_t a_guide) const { return position.data() + static_cast<size_t>(a_guide) * pointsPerStrand; }
		/**
		 * @brief A strand following a guide, as drawn (StrandSkin.cs.hlsl): each point is its own
		 * target, on a_head, moved by the guide's drawn offset at the same distance from the root,
		 * spread by the tip separation, and kept out of the head no deeper than its target.
		 * a_rest: the strand's PointsPerStrand() points in the head bone's space.
		 */
		void Follow(const Vec3* a_rest, uint32_t a_guide, const Affine& a_head, const StrandMotion& a_motion, const HeadShape* a_headShape, Vec3* o_points) const;

	private:
		void ResetGuide(uint32_t a_guide, const Vec3* a_targets);

		uint32_t pointsPerStrand = 0;
		std::vector<Vec3> rest;
		std::vector<float> lengths;  // per guide
		std::vector<Vec3> position;
		std::vector<Vec3> previous;
		std::vector<Vec3> previousPrevious1;   // per guide: the second point's position two steps back
		std::vector<Vec3> stepOffset;          // position - target, at the last step
		std::vector<Vec3> previousStepOffset;  // and at the step before
		std::vector<Vec3> offset;              // drawn: interpolated between those
		std::vector<Vec3> target;              // this frame's targets
	};
}
