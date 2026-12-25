#include "Motion.h"

#include <numbers>

namespace CardsToStrands
{
	namespace
	{
		// Shared with StrandSim.cs.hlsl and StrandSkin.cs.hlsl (HairStrandsSim, HairStrandsSkin).
		constexpr float kMaxStretch = 1.015f;        // a follower's segment, relative to rest
		constexpr float kMinChainDepth = 0.5f;       // a chain's joint is kept this share of a capsule's radius off its axis, wherever it is styled
		constexpr int kRimSteps = 5;                 // the rim of the head's opening is looked for in this many steps
		constexpr float kRimStep = 0.3f;             // up from a direction
		constexpr float kRimOpen = 0.25f;            // of the crown's distance: a surface nearer than this is the opening's,
		constexpr float kRimClosed = 0.75f;          // further than this the head's
		constexpr float kTeleportDistance = 40.0f;   // a root moving further in a frame restarts its strand,
		constexpr float kTeleportSpeed = 4000.0f;    // or, in a long frame, faster than this (units/s)
		constexpr float kPinnedHold = 0.99f;         // hair held at least this firmly does not leave its place
		constexpr float kSharpestTurn = 0.7071f;     // cosine: a guide turns no more than this (45 degrees) from one segment to the next...
		constexpr float kEasedLength = 0.25f;        // of the mean segment: the shortest easing leaves one
		constexpr int kEasingRounds = 60;            // ...as nearly as this many rounds of easing it make it
		constexpr float kHoldRate = 9.0f;            // 1/s: the pull's frequency at a hold of a half, a lock's own swing
		constexpr float kHoldDamping = 1.4f;         // of the pull: twice the damping ratio
		constexpr float kStretchCompliance = 1e-4f;  // of the tensions' system, relative: keeps a taut strand held at both ends solvable
		constexpr float kMaxSet = 0.35f;             // 1/unit: the most a strand's own set bends it against gravity
		constexpr float kMaxCrease = 0.5f;           // how stiff a sharp styled bend can be: what a substep can follow, relative to the points' inertia
		constexpr float kMinBend = 1.0f / 32.0f;     // and of a gentler one than this (squared, a point): more would drown in rounding
		constexpr float kFacing = 0.5f;              // a segment nearer than this to the opposite of its styled direction (1 + their cosine) loses its bend
		constexpr float kContactSlack = 0.05f;       // how much longer contacts may draw a segment
		constexpr uint32_t kStretchIterations = 2;   // Newton iterations a substep
		constexpr float kMaxAcceleration = 2000.0f;  // units/s^2: the most of the head's that hair feels, approached smoothly
		constexpr float kMaxTurn = 12.0f;            // radians/s: the fastest turn of the head it can lag behind
		constexpr float kMaxSpeed = 3000.0f;         // units/s, relative to the root
		constexpr float kStillSpeed = 6.0f;          // units/s, relative to its place: a strand slower than this
		constexpr uint32_t kStillSteps = 24;         // for this long,
		constexpr float kOutOfPlace = 1.5f;          // and this far from its place (units), and more for a tilted head, is stuck: it goes back
		constexpr float kReturnRate = 5.0f;          // 1/s
		constexpr uint32_t kReturnSteps = 15;        // from a standstill over this many, and stays till something moves it,
		constexpr float kLeaning = 8.0f;             // or the head tilts its tip this far (units) from where it would hang:
		constexpr uint32_t kSpent = 10000;           // then it hangs, and does not go back again until the head moves
		constexpr float kStillWind = 40.0f;          // units/s: in more wind than this, its own or from running, none is stuck
		constexpr float kStirred = 0.8f;             // units/s: the change of the root's speed in a step that sets hair going,
		constexpr float kSwung = 0.08f;              // and units: of a styled place about the root
		constexpr float kAlongDrag = 0.3f;           // the air's drag along a strand, relative to across it
		constexpr float kCohesionCell = 3.0f;        // units: hair styled within about this moves together
		constexpr float kCohesionPull = 400.0f;      // 1/s^2, at full cohesion: neighbours keeping their places by each other,
		constexpr float kCohesionDrag = 25.0f;       // and 1/s, their speeds
		constexpr float kCohesionScale = 4096.0f;    // the grid sums whole numbers: HairStrandsGrid::Scale
		constexpr std::array<int32_t, 3> kCohesionSize{ 16, 16, 24 };
		constexpr Vec3 kCohesionCentre(7.5f, 7.5f, 17.5f);  // the skull's centre in the grid, in cells
		constexpr size_t kLayerCells = static_cast<size_t>(kCohesionSize[0]) * kCohesionSize[1] * kCohesionSize[2];
		constexpr uint32_t kLockLayers = 4;                                 // the locks are shared out among so many layers of the grid; after them comes the one of all hair
		constexpr Vec3 kLockSize(3.5f, 3.5f, 12.0f);                        // units: how far apart the middles of locks lie
		constexpr float kLooseBond = 0.08f;                                 // how much of both pulls a guide towards all hair about it, whichever lock that is of, at its end (Parting)
		constexpr std::array<float, 4> kOwnWays{ 1.2f, 0.5f, 0.5f, 0.8f };  // how far a lock's air drag, inertia, stiffness and damping are its own, as powers of two either way
		constexpr float kFlutter = 0.6f;                                    // the eddies a lock meets, of the air's speed past it
		constexpr float kFlutterLag = 0.7f;                                 // radians a point: they run down it
		constexpr float kYieldFrom = 0.6f, kYieldTo = 1.1f;                 // bent this much sharper than styled (cosine) hair starts to give up what it lies on, and has
		constexpr float kRootBond = 5.0f, kEndBond = 1.2f;                  // units: a guide this far from the one a strand follows most is followed half as much, at the strand's root and its end

		constexpr uint32_t kMaxRod = Limits::kMaxPointsPerStrand + 1;  // a chain adds one point before its root

		Vec3 SafeNormalize(const Vec3& a_v, const Vec3& a_fallback)
		{
			const float lengthSquared = a_v.LengthSquared();
			return lengthSquared > 1e-12f ? a_v / std::sqrt(lengthSquared) : a_fallback;
		}

		bool Finite(const Vec3& a_v) { return std::isfinite(a_v.x) && std::isfinite(a_v.y) && std::isfinite(a_v.z); }

		Vec3 LimitLength(const Vec3& a_v, float a_max)
		{
			const float size = a_v.Length();
			return size > a_max ? a_v * (a_max / size) : a_v;
		}

		Affine Lerp(const Affine& a_a, const Affine& a_b, float a_t)
		{
			Affine out;
			for (int r = 0; r < 3; ++r)
				for (int c = 0; c < 4; ++c)
					out.rows[r][c] = a_a.rows[r][c] + (a_b.rows[r][c] - a_a.rows[r][c]) * a_t;
			return out;
		}

		/** A unit quaternion. */
		struct Quat
		{
			float x = 0.0f;
			float y = 0.0f;
			float z = 0.0f;
			float w = 1.0f;

			Vec3 Rotate(const Vec3& a_v) const
			{
				const Vec3 q(x, y, z);
				const Vec3 t = q.Cross(a_v) * 2.0f;
				return a_v + t * w + q.Cross(t);
			}
			/** @brief This rotation after a_o. */
			Quat operator*(const Quat& a_o) const
			{
				return { w * a_o.x + x * a_o.w + y * a_o.z - z * a_o.y, w * a_o.y - x * a_o.z + y * a_o.w + z * a_o.x,
					w * a_o.z + x * a_o.y - y * a_o.x + z * a_o.w, w * a_o.w - x * a_o.x - y * a_o.y - z * a_o.z };
			}
			/** @brief The shortest rotation taking unit vector a_from to unit vector a_to. */
			static Quat Arc(const Vec3& a_from, const Vec3& a_to)
			{
				const float d = a_from.Dot(a_to);
				if (d < -0.9999f) {
					const Vec3 axis = a_from.Cross(std::abs(a_from.x) < 0.9f ? Vec3(1.0f, 0.0f, 0.0f) : Vec3(0.0f, 1.0f, 0.0f)).Normalized();
					return { axis.x, axis.y, axis.z, 0.0f };
				}
				const Vec3 c = a_from.Cross(a_to);
				const float w = 1.0f + d;
				const float n = std::sqrt(c.LengthSquared() + w * w);
				return { c.x / n, c.y / n, c.z / n, w / n };
			}
		};

		/**
		 * @brief Carries a strand's frame on from one segment to the next: the least turn that takes
		 * where the frame points the segment at rest (unit) to where it points now (unit).
		 */
		Quat Transport(const Quat& a_frame, const Vec3& a_rest, const Vec3& a_now)
		{
			return Quat::Arc(a_frame.Rotate(a_rest), a_now) * a_frame;
		}

		/** A 3x3 matrix of rows. */
		struct Matrix3
		{
			std::array<Vec3, 3> rows;

			static Matrix3 Scale(float a_s) { return { { Vec3(a_s, 0.0f, 0.0f), Vec3(0.0f, a_s, 0.0f), Vec3(0.0f, 0.0f, a_s) } }; }
			/** @brief a_a times a_b's transpose. */
			static Matrix3 Outer(const Vec3& a_a, const Vec3& a_b) { return { { a_b * a_a.x, a_b * a_a.y, a_b * a_a.z } }; }
			Matrix3 operator+(const Matrix3& a_o) const { return { { rows[0] + a_o.rows[0], rows[1] + a_o.rows[1], rows[2] + a_o.rows[2] } }; }
			Matrix3 operator-(const Matrix3& a_o) const { return { { rows[0] - a_o.rows[0], rows[1] - a_o.rows[1], rows[2] - a_o.rows[2] } }; }
			Matrix3 operator*(float a_s) const { return { { rows[0] * a_s, rows[1] * a_s, rows[2] * a_s } }; }
			Vec3 operator*(const Vec3& a_v) const { return { rows[0].Dot(a_v), rows[1].Dot(a_v), rows[2].Dot(a_v) }; }
			Matrix3 operator*(const Matrix3& a_o) const
			{
				const auto row = [&](const Vec3& a_r) { return a_o.rows[0] * a_r.x + a_o.rows[1] * a_r.y + a_o.rows[2] * a_r.z; };
				return { { row(rows[0]), row(rows[1]), row(rows[2]) } };
			}
			Matrix3 Transposed() const { return { { Vec3(rows[0].x, rows[1].x, rows[2].x), Vec3(rows[0].y, rows[1].y, rows[2].y), Vec3(rows[0].z, rows[1].z, rows[2].z) } }; }
			/** @brief Of a symmetric positive definite matrix. */
			Matrix3 Inverse() const
			{
				const Vec3 a = rows[1].Cross(rows[2]), b = rows[2].Cross(rows[0]), c = rows[0].Cross(rows[1]);
				return Matrix3{ { a, b, c } } * (1.0f / rows[0].Dot(a));
			}
		};

		/** @brief The turn from one pose of a bone to the next, as a rotation vector no longer than half a turn. */
		Vec3 TurnBetween(const Affine& a_from, const Affine& a_to)
		{
			float m[3][3]{};
			for (int c = 0; c < 3; ++c) {
				const Vec3 a = Vec3(a_from.rows[0][c], a_from.rows[1][c], a_from.rows[2][c]).Normalized();
				const Vec3 b = Vec3(a_to.rows[0][c], a_to.rows[1][c], a_to.rows[2][c]).Normalized();
				for (int row = 0; row < 3; ++row)
					for (int column = 0; column < 3; ++column)
						m[row][column] += b[row] * a[column];
			}
			// As a quaternion, from the largest of its parts: exact for the smallest turns and for half turns.
			const float w = 1.0f + m[0][0] + m[1][1] + m[2][2], x = 1.0f + m[0][0] - m[1][1] - m[2][2], y = 1.0f - m[0][0] + m[1][1] - m[2][2], z = 1.0f - m[0][0] - m[1][1] + m[2][2];
			Vec3 v;
			float real = 0.0f;
			const float largest = std::max({ w, x, y, z });
			if (largest == w) {
				v = Vec3(m[2][1] - m[1][2], m[0][2] - m[2][0], m[1][0] - m[0][1]);
				real = w;
			} else if (largest == x) {
				v = Vec3(x, m[0][1] + m[1][0], m[0][2] + m[2][0]);
				real = m[2][1] - m[1][2];
			} else if (largest == y) {
				v = Vec3(m[0][1] + m[1][0], y, m[1][2] + m[2][1]);
				real = m[0][2] - m[2][0];
			} else {
				v = Vec3(m[0][2] + m[2][0], m[1][2] + m[2][1], z);
				real = m[1][0] - m[0][1];
			}
			if (real < 0.0f) {
				v = v * -1.0f;
				real = -real;
			}
			const float sine = v.Length();
			return sine > 1e-7f * real ? v * (2.0f * std::atan2(sine, real) / sine) : Vec3{};
		}

		Quat FromVector(const Vec3& a_turn)
		{
			const float angle = a_turn.Length();
			if (angle < 1e-7f)
				return {};
			const Vec3 v = a_turn * (std::sin(0.5f * angle) / angle);
			return { v.x, v.y, v.z, std::cos(0.5f * angle) };
		}

		/** A turn about a point which then moves: a_p goes to `to` + turn(a_p - `from`). */
		struct RigidMove
		{
			Quat turn;
			Vec3 from;
			Vec3 to;

			Vec3 Apply(const Vec3& a_p) const { return to + turn.Rotate(a_p - from); }
			Affine Apply(const Affine& a_pose) const
			{
				Affine out;
				for (int c = 0; c < 4; ++c) {
					const Vec3 column(a_pose.rows[0][c], a_pose.rows[1][c], a_pose.rows[2][c]);
					const Vec3 moved = c < 3 ? turn.Rotate(column) : Apply(column);
					for (int r = 0; r < 3; ++r)
						out.rows[r][c] = moved[r];
				}
				return out;
			}
			Capsule Apply(const Capsule& a_capsule) const { return { Apply(a_capsule.a), Apply(a_capsule.b), a_capsule.radius }; }
		};

		/**
		 * @brief What of a_turn (a rotation vector: the head's turn over a_seconds, which takes the point
		 * a_from to a_to) is faster than hair can lag behind, and a_skipped of all of its move (SimFrame::skipped), as
		 * the head makes it: along its arc, not across it. o_left is the rest of the turn.
		 */
		RigidMove ExcessTurn(const Vec3& a_turn, const Vec3& a_from, const Vec3& a_to, float a_seconds, float a_skipped, Vec3& o_left)
		{
			const float angle = a_turn.Length(), most = kMaxTurn * a_seconds;
			const float share = std::max(a_skipped, angle > 1e-4f ? 1.0f - most / angle : 0.0f);
			o_left = a_turn * (1.0f - share);
			if (share <= 0.0f)
				return { {}, a_from, a_from };
			if (angle < 1e-3f)
				return { {}, a_from, Vec3::Lerp(a_from, a_to, share) };
			const Quat turn = FromVector(a_turn * share);
			// The screw motion: the turn about the axis both points lie on an arc round, and a slide along it.
			const Vec3 axis = a_turn / angle, move = a_to - a_from;
			const Vec3 slide = axis * axis.Dot(move), across = move - slide;
			const float half = 0.5f * angle;
			const Vec3 centre = a_from + across * 0.5f + axis.Cross(across) * (0.5f * std::cos(half) / std::max(std::sin(half), 1e-6f));
			return { turn, a_from, centre + turn.Rotate(a_from - centre) + slide * share };
		}

		Vec3 ClosestOnSegment(const Vec3& a_p, const Vec3& a_a, const Vec3& a_b)
		{
			const Vec3 d = a_b - a_a;
			const float length = d.LengthSquared();
			return length > 1e-12f ? a_a + d * std::clamp((a_p - a_a).Dot(d) / length, 0.0f, 1.0f) : a_a;
		}

		/** HairStrandsSkin::HeadFrame: the head bone's frame, skin space to world and back. */
		struct HeadFrame
		{
			Affine fromSkin;
			std::array<Vec3, 3> toSkin;  // rows of the inverse of fromSkin's linear part
			Vec3 origin;

			explicit HeadFrame(const Affine& a_head) :
				fromSkin(a_head), origin(a_head.rows[0][3], a_head.rows[1][3], a_head.rows[2][3])
			{
				const Vec3 c0(a_head.rows[0][0], a_head.rows[1][0], a_head.rows[2][0]);
				const Vec3 c1(a_head.rows[0][1], a_head.rows[1][1], a_head.rows[2][1]);
				const Vec3 c2(a_head.rows[0][2], a_head.rows[1][2], a_head.rows[2][2]);
				const Vec3 r0 = c1.Cross(c2), r1 = c2.Cross(c0), r2 = c0.Cross(c1);
				const float determinant = c0.Dot(r0);
				const float inverse = std::abs(determinant) > 1e-20f ? 1.0f / determinant : 0.0f;
				toSkin = { r0 * inverse, r1 * inverse, r2 * inverse };
			}

			Vec3 ToSkin(const Vec3& a_p) const
			{
				const Vec3 d = a_p - origin;
				return { toSkin[0].Dot(d), toSkin[1].Dot(d), toSkin[2].Dot(d) };
			}
		};

		/** @brief HairStrandsSkin::StyledSurface: the head's surface, going on under its opening as it is at the rim. */
		float StyledSurface(const HeadShape& a_shape, const Vec3& a_direction)
		{
			const Vec3 up(0.0f, 0.0f, 1.0f);
			const float crown = a_shape.surface(up);
			float surface = 0.0f, open = 1.0f;
			for (int k = 0; k < kRimSteps && open > 0.0f; ++k) {
				const float here = a_shape.surface(SafeNormalize(a_direction + up * (kRimStep * static_cast<float>(k)), up));
				const float share = std::clamp((here / std::max(crown, 1e-4f) - kRimOpen) / (kRimClosed - kRimOpen), 0.0f, 1.0f);
				const float closed = share * share * (3.0f - 2.0f * share);
				surface += open * closed * here;
				open *= 1.0f - closed;
			}
			return surface + open * crown;
		}

		/**
		 * @brief HairStrandsSkin::CollideHead: out of the head along the direction from its centre, to no less depth
		 * than its styled place a_target has.
		 */
		Vec3 CollideHead(const HeadShape& a_shape, const HeadFrame& a_head, const Vec3& a_p, const Vec3& a_target)
		{
			const Vec3 q = a_head.ToSkin(a_p) - a_shape.centre;
			const float distance = q.Length();
			const Vec3 direction = SafeNormalize(q, Vec3(0.0f, 0.0f, 1.0f));
			const float surface = a_shape.surface(direction);
			if (distance >= surface)
				return a_p;
			const Vec3 styled = a_head.ToSkin(a_target) - a_shape.centre;
			const float allowed = surface - std::max(StyledSurface(a_shape, SafeNormalize(styled, Vec3(0.0f, 0.0f, 1.0f))) - styled.Length(), 0.0f);
			if (distance >= allowed)
				return a_p;
			return a_head.fromSkin.Apply(a_shape.centre + direction * allowed);
		}

		// See HairStrandsSkin::LimitEdge. A contact takes priority when the plane is out of reach.
		Vec3 LimitEdge(const Vec3& a_p, const Vec3& a_parent, float a_radius, const Vec3& a_correction = {})
		{
			const Vec3 d = a_p - a_parent;
			if (d.LengthSquared() <= a_radius * a_radius)
				return a_p;
			Vec3 limited = d * (a_radius / std::max(d.Length(), 1e-7f));
			if (a_correction.LengthSquared() > 1e-12f) {
				const Vec3 normal = a_correction / a_correction.Length();
				const float depth = normal.Dot(d);
				if (depth >= a_radius)
					return a_parent + normal * depth;
				if (normal.Dot(limited) < depth) {
					const Vec3 tangent = d - normal * depth;
					limited = normal * depth + tangent * (std::sqrt(std::max(a_radius * a_radius - depth * depth, 0.0f)) / std::max(tangent.Length(), 1e-7f));
				}
			}
			return a_parent + limited;
		}

		// See HairStrandsSkin::FollowEdge. Never amplify motion beyond both input offsets.
		Vec3 FollowEdge(const Vec3& a_p, const Vec3& a_parent, const Vec3& a_target, const Vec3& a_parentTarget, float a_reach)
		{
			const Vec3 limited = LimitEdge(a_p, a_parent, a_reach);
			if ((limited - a_target).LengthSquared() <= std::max((a_p - a_target).LengthSquared(), (a_parent - a_parentTarget).LengthSquared()))
				return limited;
			const Vec3 rest = a_target - a_parentTarget;
			const Vec3 change = a_p - a_parent - rest;
			const float a = change.LengthSquared();
			const float b = change.Dot(rest);
			const float c = rest.LengthSquared() - a_reach * a_reach;
			const float f = std::clamp((std::sqrt(std::max(b * b - a * c, 0.0f)) - b) / std::max(a, 1e-12f), 0.0f, 1.0f);
			return a_parent + rest + change * f;
		}

		/** @brief How loose hair is a_along its length: one with the hair about it near its roots, parting from it towards its end (HairStrandsSkin::Parting). */
		float Parting(float a_along)
		{
			const float t = std::clamp((a_along - 0.3f) / 0.5f, 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}

		/** @brief How much a strand still follows, a_along its length, a guide that has moved a_apart from the one it follows most (HairStrandsSkin::Together). */
		float Together(const Vec3& a_apart, float a_along)
		{
			const float bond = std::lerp(kRootBond, kEndBond, Parting(a_along));
			const float off = a_apart.LengthSquared() / (bond * bond);
			return 1.0f / (1.0f + off * off);
		}

		/** A lock of hair: which layer of the grid it is in, and what is its own about it, -1 to 1 each. */
		struct Lock
		{
			uint32_t layer = 0;
			std::array<float, 4> own{};
		};

		/** @brief The lock of a guide with a point at a_place, from the skull, styled (HairStrandsGrid::LockOf). */
		Lock LockAt(const Vec3& a_place)
		{
			const auto mix = [](uint32_t a_x) {
				a_x ^= a_x >> 16;
				a_x *= 0x85EBCA6Bu;
				a_x ^= a_x >> 13;
				a_x *= 0xC2B2AE35u;
				return a_x ^ (a_x >> 16);
			};
			const Vec3 p(a_place.x / kLockSize.x, a_place.y / kLockSize.y, a_place.z / kLockSize.z);
			const auto x = static_cast<int32_t>(std::floor(p.x)), y = static_cast<int32_t>(std::floor(p.y)), z = static_cast<int32_t>(std::floor(p.z));
			float nearest = 1e9f;
			uint32_t lock = 0;
			for (int32_t k = 0; k < 27; ++k) {
				const int32_t bx = x + k % 3 - 1, by = y + (k / 3) % 3 - 1, bz = z + k / 9 - 1;
				const uint32_t seed = mix(static_cast<uint32_t>(bx) * 73856093u ^ static_cast<uint32_t>(by) * 19349663u ^ static_cast<uint32_t>(bz) * 83492791u);
				const auto part = [&](uint32_t a_shift) { return static_cast<float>((seed >> a_shift) & 0xFF) / 255.0f; };
				const float off = (Vec3(static_cast<float>(bx) + part(0), static_cast<float>(by) + part(8), static_cast<float>(bz) + part(16)) - p).LengthSquared();
				if (off < nearest) {
					nearest = off;
					lock = seed;
				}
			}
			Lock result{ lock >> 30 };
			const uint32_t own = mix(lock + 1);
			for (uint32_t k = 0; k < 4; ++k)
				result.own[k] = static_cast<float>((own >> (8 * k)) & 0xFF) / 127.5f - 1.0f;
			return result;
		}

		/** What acts on a rod over a step. */
		struct RodForces
		{
			float gravity = 0.0f;    // units/s^2, down
			float stiffness = 0.0f;  // StrandMotion::stiffness
			float hold = 0.0f;
			float damping = 0.0f;
			float airDrag = 0.0f;
			float friction = 0.0f;
			float inertia = 1.0f;     // to the head's turns,
			float ownInertia = 1.0f;  // and to its acceleration
			Vec3 wind;
			float windTime = 0.0f;
			Vec3 turn;    // how far the head turned over the step, a rotation vector (ExcessTurn's rest),
			Vec3 centre;  // about this
			// Of a lock: how the air about it swirls, of its speed past it. Three phases, along the head's axes, so that
			// hair moves alike whichever way the head faces, and turns in the gusts' period.
			float flutter = 0.0f;
			Vec3 eddies;
			Affine eddyFrame;
			float eddyTurns = 0.0f;
			bool yields = false;  // a contact that folds it gives way (Rod::FindYield)
		};

		/** Where a point was put back on a surface: how far and which way, and the surface's own move over the substep. */
		struct Contact
		{
			float depth = 0.0f;
			Vec3 normal;
			Vec3 surfaceMove;
			float kept = 1.0f;  // how much of it holds
		};

		/**
		 * An inextensible elastic rod and one step of its motion (HairStrandsSim's Rod in
		 * StrandSim.cs.hlsl, kept in step with this). Mass is one per unit of length.
		 */
		struct Rod
		{
			template <class T>
			using Points = std::array<T, kMaxRod>;

			uint32_t n = 0;
			Points<Vec3> x, v;
			Points<Vec3> from, to;  // the targets at the start and the end of the step
			Points<Vec3> place;     // the styled place on the head, for the gusts
			Points<Vec3> up;        // the way that was up when the point was styled, as its bones turn it (unit)
			Points<Vec3> jump;      // how far the carried turn of the head put each point at the start of the step, and late
			Vec3 late;              // how far off the way its surfaces take over the frame the step began
			Points<float> hold;     // 0 free to 1 fixed

			Points<float> length;      // of segment i, from point i to i + 1
			Points<Vec3> tangent;      // of segment i at `to` (unit)
			Points<float> mass;        // of point i
			Points<float> inverse;     // what the tensions see of it; 0 if pinned
			Points<float> goal, drag;  // the pull to the target (1/s^2), and the damping relative to it (1/s)
			float stiffness = 1.0f;    // of this strand: Strand::stiffness
			Points<float> bend;        // stiffness of the bend at point i, 0 at the ends
			Points<Vec3> support;      // what the head and the hair round it hold the styled shape up with, an acceleration,
			Points<Vec3> set;          // and the moment at each bend that the strand's own set holds it up with
			Points<float> tension;     // of segment i as styled: a force
			Points<Vec3> pull;         // the neighbours', an acceleration
			Points<float> yield;       // how much of its contact with the body each point keeps

			bool Pinned(uint32_t a_i) const { return hold[a_i] >= kPinnedHold; }

			/** @brief The parts that stay the same over the step. The first point is always pinned. */
			void Prepare(const RodForces& a_forces, float a_h)
			{
				for (uint32_t i = 0; i + 1 < n; ++i) {
					const Vec3 edge = to[i + 1] - to[i];
					length[i] = std::max(edge.Length(), 1e-3f);
					tangent[i] = SafeNormalize(edge, i > 0 ? tangent[i - 1] : Vec3(0.0f, 0.0f, -1.0f));
				}
				float whole = 0.0f;
				for (uint32_t i = 0; i + 1 < n; ++i)
					whole += length[i];
				for (uint32_t i = 0; i < n; ++i)
					mass[i] = 0.5f * ((i > 0 ? length[i - 1] : 0.0f) + (i + 1 < n ? length[i] : 0.0f));

				// A bend between short segments, and a crease above all, is stiffer than a substep can
				// follow as the strand turns: it would shake, or drown in rounding. It is as stiff as one
				// can. What that leaves out matters to a short hair, which stands on the head as a
				// cantilever: it goes into the pull to its place, as firm as the cantilever is at its tip.
				const float standsOut = a_forces.stiffness * stiffness;
				const float bending = StrandMotion::kGravity * standsOut * standsOut * standsOut;
				Points<float> left{};  // the stiffness left out
				bend[0] = bend[n - 1] = 0.0f;
				for (uint32_t i = 1; i + 1 < n; ++i) {
					const float shortest = std::min(length[i - 1], length[i]) / a_h;
					const float most = kMaxCrease * mass[i] * shortest * shortest / std::max((tangent[i] - tangent[i - 1]).LengthSquared(), kMinBend);
					bend[i] = std::min(bending / mass[i], most);
					left[i] = std::max(bending - bend[i] * mass[i], 0.0f);
				}
				left[n - 1] = left[n - 2];
				for (uint32_t i = 0; i < n; ++i) {
					const float held = std::min(hold[i], kPinnedHold);
					goal[i] = kHoldRate * kHoldRate * a_forces.hold * held / (1.0f - held) + 8.0f * left[i] / (whole * whole * whole * whole);
					drag[i] = a_forces.damping + kHoldDamping * std::sqrt(goal[i]);
					inverse[i] = Pinned(i) ? 0.0f : 1.0f / (mass[i] * (1.0f + a_h * drag[i] + a_h * a_h * goal[i]));
				}

				// What holds the styled shape up. Its weight hangs from the fixed point before it, or
				// between two fixed points from the lowest point up to either, and each point takes, in
				// turn, the tension along the strand, the strand's own set (the moment that keeps a wave
				// from being pulled straight, as much of one as hair can have), and the head and the hair
				// round it.
				uint32_t last = n;  // the end of the run of free points i is in
				uint32_t lowest = 0;
				Vec3 below;  // the pull of what hangs from the point
				tension.fill(0.0f);
				set.fill({});
				const auto hang = [&](uint32_t a_i, uint32_t a_segment, const Vec3& a_away, float a_most) {
					Vec3 load = below + up[a_i] * (-a_forces.gravity * mass[a_i]);
					if (a_most > 0.0f) {
						load -= set[a_i] * BendRow(a_i, a_i) + (a_i + 1 < n ? set[a_i + 1] * BendRow(a_i + 1, a_i) : Vec3{});
						load += SetReaction(a_i) - SetReaction(a_i + 1);
					}
					tension[a_segment] = std::max(a_away.Dot(load), 0.0f);
					below = a_away * tension[a_segment];
					load -= below;
					if (a_most > 0.0f) {
						const float row = BendRow(a_i - 1, a_i);
						set[a_i - 1] = row > 0.0f ? LimitLength((load - a_away * load.Dot(a_away)) / row, a_most * bend[a_i - 1] * mass[a_i - 1]) : Vec3{};
						load -= set[a_i - 1] * row;
					}
					support[a_i] = load / -mass[a_i];
				};
				for (uint32_t i = n; i-- > 0;) {
					if (Pinned(i)) {
						support[i] = below = {};
						last = i;
						lowest = 0;
						continue;
					}
					if (i + 1 == last && last < n) {
						lowest = i;
						for (uint32_t k = i; k-- > 0 && !Pinned(k);)
							if ((to[k] - to[lowest]).Dot(up[k]) < 0.0f)
								lowest = k;
						below = {};
						for (uint32_t k = lowest + 1; k < last; ++k)
							hang(k, k, -tangent[k], 0.0f);
						below = {};
					}
					if (last == n || i <= lowest)
						hang(i, i - 1, tangent[i - 1], last == n ? kMaxSet : 0.0f);
				}
			}

			/** @brief How the bend at point a_j (the change of unit tangent there) depends on point a_i. */
			float BendRow(uint32_t a_j, uint32_t a_i) const
			{
				if (bend[a_j] == 0.0f)
					return 0.0f;
				const float before = 1.0f / length[a_j - 1], after = 1.0f / length[a_j];
				return a_i + 1 == a_j ? before : (a_i == a_j ? -(before + after) : after);
			}

			/**
			 * @brief What the set at point a_j, turning with the segment before it, presses that
			 * segment's end with in the styled shape (and its start with the opposite).
			 */
			Vec3 SetReaction(uint32_t a_j) const
			{
				if (a_j == 0 || a_j + 1 >= n)
					return {};
				return (tangent[a_j] - tangent[a_j - 1]).Cross(set[a_j]).Cross(tangent[a_j - 1]) / length[a_j - 1];
			}

			/**
			 * @brief Bending, damping and the pull of the styled place, implicitly and all points at
			 * once: moves x, where inertia and the other forces took the points, by what they do over
			 * a substep of a_h from a_old. io_force is what damping and the pull do there. Every slope is
			 * taken at a_old, which leaves a strand at rest exactly there.
			 *
			 * The bend wanted at a point is the styled one, turned as the segment before it is turned
			 * from its styled direction (the least turn that does it). Its energy is |error|^2 / 2k
			 * summed over the points, error being how far the moment there is off the one wanted, and
			 * the force is exactly its slope: turning the segment turns the wanted bend, so a bend out
			 * of line with the wanted one presses back on the segment. Left out, that press would be
			 * work from nowhere, and a strand knocked out of its shape could whirl for ever. So could
			 * one with a segment right opposite its styled direction, where the least turn may be about
			 * any axis and jumps from one to another: the bend wanted fades to none on the way there.
			 *
			 * Each bend ties three points, so the system (inertia, damping, the pull, and the bends'
			 * J^T J / k) is symmetric with 3x3 blocks two either side of the diagonal. It is built and
			 * eliminated in one pass from the root and solved in one back.
			 */
			void SolveBends(const Points<Vec3>& a_old, Points<Vec3>& io_force, float a_h)
			{
				// Of the rows not yet eliminated, from row i: their diagonal, and what ties i + 1 to i + 2.
				const auto own = [&](uint32_t a_i) { return Matrix3::Scale(a_i >= n || Pinned(a_i) ? 1.0f : mass[a_i] * (1.0f / (a_h * a_h) + drag[a_i] / a_h + goal[a_i])); };
				Matrix3 diagonal[3] = { own(0), own(1), own(2) }, next[2]{};
				// Row i's ties to the next two, times its inverse diagonal; and the last two rows' own ties.
				Points<Matrix3> one, two;
				Matrix3 lastOne{}, lastTwo{}, beforeTwo{};
				for (uint32_t i = 0; i < n; ++i) {
					Matrix3 skip{};  // what ties i to i + 2
					if (i + 2 < n && !(Pinned(i) && Pinned(i + 1) && Pinned(i + 2))) {
						const uint32_t j = i + 1;
						const float k = bend[j], before = 1.0f / length[i], after = 1.0f / length[j];
						const Vec3 first = x[j] - x[i], second = x[j + 1] - x[j], begun = a_old[j] - a_old[i];
						const float now = std::max(begun.Length(), 0.5f * length[i]);
						const Vec3 t = SafeNormalize(begun, tangent[i]);
						const float facing = 1.0f + tangent[i].Dot(t), part = std::min(facing / kFacing, 1.0f);
						const float share = part * part * (3.0f - 2.0f * part), shareSlope = 6.0f * part * (1.0f - part) / kFacing;
						const Vec3 turned = Quat::Arc(tangent[i], t).Rotate((tangent[j] - tangent[i]) * k - set[j]);
						const Vec3 wanted = turned * share;
						// How the wanted bend turns with the end of the segment before it.
						const float along = t.Dot(wanted);
						const Vec3 twist = tangent[i].Cross(t) / std::max(facing, 1e-4f);
						const Matrix3 turn = (Matrix3::Scale(along) - Matrix3::Outer(t, wanted) - Matrix3::Outer(t.Cross(wanted), twist) + Matrix3::Outer(turned, (tangent[i] - t * (facing - 1.0f)) * shareSlope)) * (1.0f / now);
						const Vec3 error = (second * after - first * before) * k - wanted - turn * (first - begun);
						const std::array<Matrix3, 3> slope{ Matrix3::Scale(k * before) + turn, Matrix3::Scale(-k * (before + after)) - turn, Matrix3::Scale(k * after) };
						for (uint32_t a = 0; a < 3; ++a) {
							if (Pinned(i + a))
								continue;
							const Matrix3 row = slope[a].Transposed() * (1.0f / k);
							io_force[i + a] -= row * error;
							diagonal[a] = diagonal[a] + row * slope[a];
							if (a < 2 && !Pinned(i + a + 1))
								next[a] = next[a] + row * slope[a + 1];
							if (a == 0 && !Pinned(i + 2))
								skip = row * slope[2];
						}
					}
					if (i >= 1) {
						const Matrix3 back = lastOne.Transposed();
						diagonal[0] = diagonal[0] - back * one[i - 1];
						next[0] = next[0] - back * two[i - 1];
						io_force[i] -= back * io_force[i - 1];
					}
					if (i >= 2) {
						const Matrix3 back = beforeTwo.Transposed();
						diagonal[0] = diagonal[0] - back * two[i - 2];
						io_force[i] -= back * io_force[i - 2];
					}
					const Matrix3 inverted = diagonal[0].Inverse();
					one[i] = inverted * next[0];
					two[i] = inverted * skip;
					io_force[i] = inverted * io_force[i];
					lastOne = next[0];
					beforeTwo = lastTwo;
					lastTwo = skip;
					diagonal[0] = diagonal[1];
					diagonal[1] = diagonal[2];
					diagonal[2] = own(i + 3);
					next[0] = next[1];
					next[1] = {};
				}
				for (uint32_t i = n; i-- > 0;) {
					if (i + 1 < n)
						io_force[i] -= one[i] * io_force[i + 1];
					if (i + 2 < n)
						io_force[i] -= two[i] * io_force[i + 2];
					if (!Pinned(i))
						x[i] += io_force[i];
				}
			}

			/**
			 * @brief Every segment to its length, or with a_slack only those longer by more than that
			 * share of it back to so much: the tensions of the whole rod at once.
			 */
			void Tighten(float a_slack)
			{
				Points<float> lambda, upper;
				Points<Vec3> direction;
				for (uint32_t iteration = 0; iteration < kStretchIterations; ++iteration) {
					for (uint32_t i = 0; i + 1 < n; ++i) {
						const Vec3 edge = x[i + 1] - x[i];
						const float now = edge.Length();
						direction[i] = now > 1e-6f ? edge / now : tangent[i];
						float diagonal = (inverse[i] + inverse[i + 1]) * (1.0f + kStretchCompliance) + 1e-9f;
						float right = a_slack > 0.0f ? std::max(now - length[i] * (1.0f + a_slack), 0.0f) : now - length[i];
						if (i > 0) {
							const float lower = -inverse[i] * direction[i - 1].Dot(direction[i]);
							diagonal -= lower * upper[i - 1];
							right -= lower * lambda[i - 1];
						}
						upper[i] = i + 2 < n ? -inverse[i + 1] * direction[i].Dot(SafeNormalize(x[i + 2] - x[i + 1], tangent[i + 1])) / diagonal : 0.0f;
						lambda[i] = right / diagonal;
					}
					for (uint32_t i = n - 1; i-- > 0;) {
						if (i + 2 < n)
							lambda[i] -= upper[i] * lambda[i + 1];
					}
					for (uint32_t i = 0; i < n; ++i)
						x[i] += ((i + 1 < n ? direction[i] * lambda[i] : Vec3{}) - (i > 0 ? direction[i - 1] * lambda[i - 1] : Vec3{})) * inverse[i];
				}
			}

			/**
			 * @brief Hair hooked over a shoulder or a collar would hang there folded double. Where a contact has bent it
			 * much sharper than it is styled it gives way (yield), and the hair goes through.
			 */
			void FindYield(bool a_yields)
			{
				Points<float> bent{};
				for (uint32_t i = 1; i + 1 < n && a_yields; ++i) {
					const float sharper = tangent[i - 1].Dot(tangent[i]) - SafeNormalize(x[i] - x[i - 1], tangent[i - 1]).Dot(SafeNormalize(x[i + 1] - x[i], tangent[i]));
					const float t = std::clamp((sharper - kYieldFrom) / (kYieldTo - kYieldFrom), 0.0f, 1.0f);
					bent[i] = t * t * (3.0f - 2.0f * t);
				}
				for (uint32_t i = 0; i < n; ++i)
					yield[i] = 1.0f - std::max({ bent[i], bent[i > 0 ? i - 1 : 0], bent[std::min(i + 1, n - 1)] });
			}

			/**
			 * @brief One step of a_dt seconds. a_collide(i, point, styled, s) puts point i back on
			 * whatever it is in at the end of substep s. The points end up relative to the root at the
			 * start of the step: read them against `to`.
			 */
			template <class F>
			void Step(const RodForces& a_forces, float a_dt, uint32_t a_substeps, F&& a_collide)
			{
				const float h = a_dt / static_cast<float>(a_substeps);
				Prepare(a_forces, h);

				// The head's motion hair does not lag behind: a share of its turn and of its acceleration,
				// and more of it the harder it is: a game's head starts, stops and bobs harder than a real one.
				const Quat turn = CarriedTurn(a_forces);
				const Vec3 before = v[0];
				for (uint32_t i = 0; i < n; ++i) {
					from[i] = a_forces.centre + turn.Rotate(from[i] - a_forces.centre);
					const Vec3 turned = a_forces.centre + turn.Rotate(x[i] - a_forces.centre);
					jump[i] = turned - x[i] + late;
					x[i] = turned;
				}
				const Vec3 rootVelocity = (to[0] - from[0]) / a_dt;
				const Vec3 change = rootVelocity - before;
				const Vec3 carried = change - change * (a_forces.ownInertia / (1.0f + change.Length() * a_forces.ownInertia / (kMaxAcceleration * a_dt)));
				// Everything from the root, or float rounding stops slow swings far from the origin.
				const Vec3 origin = from[0];
				for (uint32_t i = 0; i < n; ++i) {
					from[i] -= origin;
					to[i] -= origin;
					x[i] -= origin;
					if (!Pinned(i))
						v[i] = rootVelocity + LimitLength(turn.Rotate(v[i] - before) + before + carried - rootVelocity, kMaxSpeed);
				}

				Points<Vec3> old, rhs;
				for (uint32_t s = 0; s < a_substeps; ++s) {
					const float end = static_cast<float>(s + 1) / static_cast<float>(a_substeps);
					// Where inertia, gravity and the air take each point, and what is left to pull it back.
					Vec3 along = tangent[0];
					for (uint32_t i = 0; i < n; ++i) {
						const Vec3 target = Vec3::Lerp(from[i], to[i], end);
						old[i] = x[i];
						const Vec3 next = i + 1 < n ? SafeNormalize(x[i + 1] - x[i], tangent[i]) : along;
						if (Pinned(i)) {
							x[i] = target;
							rhs[i] = {};
						} else {
							Vec3 air = WindAt(a_forces.wind, place[i], a_forces.windTime) - v[i];
							if (a_forces.flutter > 0.0f) {
								const float swirl = 2.0f * std::numbers::pi_v<float> / (SimClock::kWindPeriod * SimClock::kStepTime) * a_forces.windTime * a_forces.eddyTurns - kFlutterLag * static_cast<float>(i);
								const Vec3 eddy(std::sin(swirl + a_forces.eddies.x), std::sin(swirl + a_forces.eddies.y), std::sin(swirl + a_forces.eddies.z));
								air += a_forces.eddyFrame.ApplyLinear(eddy) * (a_forces.flutter * air.Length());
							}
							air -= along * (air.Dot(along) * (1.0f - kAlongDrag));
							const Vec3 taut = next * tension[i] - along * tension[i - 1];
							const Vec3 acceleration = Vec3(0.0f, 0.0f, -a_forces.gravity) + support[i] + taut / mass[i] + air * a_forces.airDrag + pull[i];
							const Vec3 move = v[i] * h + acceleration * (h * h);
							x[i] = old[i] + move;
							rhs[i] = (((to[i] - from[i]) / static_cast<float>(a_substeps) - move) * (drag[i] / h) + (target - x[i]) * goal[i]) * mass[i];
						}
						along = next;
					}
					SolveBends(old, rhs, h);

					Tighten(0.0f);

					FindYield(a_forces.yields);
					bool touching = false;
					for (uint32_t i = 0; i < n; ++i) {
						// A contact takes the point's motion into the surface from it, and friction, as much
						// as that loads it, from its slide along. Being put back on the surface is no motion:
						// it gives the strand no speed. Friction takes hold of hair sliding off, not of hair on its way
						// back to where it is styled: a lock would lie by itself wherever a turn of the head left it.
						Vec3 moved = x[i] - old[i];
						Contact contact;
						Vec3 put = x[i] + origin;
						const Vec3 styled = Vec3::Lerp(from[i], to[i], end) + origin;
						if (!Pinned(i))
							contact = a_collide(i, put, styled, s);
						if (contact.depth > 0.0f) {
							touching = true;
							const Vec3 relative = moved - contact.surfaceMove;
							const float inward = std::max(-relative.Dot(contact.normal), 0.0f);
							const Vec3 slide = relative - contact.normal * relative.Dot(contact.normal);
							const Vec3 home = styled - put, back = SafeNormalize(home - contact.normal * home.Dot(contact.normal), Vec3());
							const Vec3 off = slide - back * std::max(slide.Dot(back), 0.0f);
							const Vec3 rubbed = off * std::min(a_forces.friction * inward / std::max(off.Length(), 1e-7f), 1.0f);
							moved += (contact.normal * inward - rubbed) * contact.kept;
							x[i] = put - origin - rubbed * contact.kept;
						}
						v[i] = moved / h;
					}
					// A strand hooked on something gives way to its length, before it is drawn out like
					// elastic and let go. What resting on it stretches is the next substep's to put right:
					// two corrections at odds here would keep the strand creeping.
					if (touching)
						Tighten(kContactSlack);
				}
			}

			/** @brief The part of the head's turn over the step that hair is carried through. */
			static Quat CarriedTurn(const RodForces& a_forces)
			{
				return FromVector(a_forces.turn * (1.0f - a_forces.inertia));
			}
		};

		/**
		 * @brief Puts a point back out of capsules: a_clearance off each, but no further out than its
		 * styled place lies, and never nearer its axis than a_least of that. a_from to a_to is the substep
		 * on the way from a_previous to a_capsules. a_jump is how far the carried turn
		 * of the head moved the point at the start of the step, a_left the share of the step still to go:
		 * the point sees the surface where it was, coming back to where it is. a_share: of the step, one substep's.
		 */
		Contact CollideCapsules(Vec3& io_p, const Vec3& a_target, const Capsule* a_capsules, const Capsule* a_previous, size_t a_count, float a_clearance, float a_least, float a_from, float a_to,
			const Vec3& a_jump, float a_left, float a_share)
		{
			Contact contact;
			for (size_t c = 0; c < a_count; ++c) {
				const Capsule& now = a_capsules[c];
				const Capsule& before = a_previous[c];
				const Vec3 a = Vec3::Lerp(before.a, now.a, a_to) + a_jump * a_left, b = Vec3::Lerp(before.b, now.b, a_to) + a_jump * a_left;
				const float full = now.radius + a_clearance;
				const float allowed = std::max(std::min(full, (a_target - ClosestOnSegment(a_target, a, b)).Length()), full * a_least);
				const Vec3 nearest = ClosestOnSegment(io_p, a, b);
				const Vec3 away = io_p - nearest;
				const float distance = away.Length();
				if (distance >= allowed)
					continue;
				const Vec3 normal = distance > 1e-6f ? away / distance : Vec3(0.0f, 0.0f, 1.0f);
				io_p += normal * (allowed - distance);
				const float along = (nearest - a).Length() / std::max((b - a).Length(), 1e-6f);
				contact = { allowed - distance, normal,
					Vec3::Lerp(now.a - before.a, now.b - before.b, along) * (a_to - a_from) - a_jump * a_share };
			}
			return contact;
		}
	}

	Affine Blend(const Affine& a_from, const Affine& a_to, const Vec3& a_pivot, float a_f)
	{
		const Quat turn = FromVector(TurnBetween(a_from, a_to) * a_f);
		Affine out;
		for (int c = 0; c < 3; ++c) {
			const Vec3 from(a_from.rows[0][c], a_from.rows[1][c], a_from.rows[2][c]), to(a_to.rows[0][c], a_to.rows[1][c], a_to.rows[2][c]);
			const Vec3 axis = turn.Rotate(from) * (std::lerp(from.Length(), to.Length(), a_f) / std::max(from.Length(), 1e-6f));
			for (int r = 0; r < 3; ++r)
				out.rows[r][c] = axis[r];
		}
		const Vec3 origin = Vec3::Lerp(a_from.Apply(a_pivot), a_to.Apply(a_pivot), a_f) - out.ApplyLinear(a_pivot);
		for (int r = 0; r < 3; ++r)
			out.rows[r][3] = origin[r];
		return out;
	}

	HeadTurn MeasureTurn(const Affine& a_previousHead, const Affine& a_head, const Vec3& a_skull, const SimFrame& a_frame, float a_inertia)
	{
		RodForces forces;
		const RigidMove excess = ExcessTurn(TurnBetween(a_previousHead, a_head), a_previousHead.Apply(a_skull), a_head.Apply(a_skull), a_frame.deltaTime, a_frame.skipped, forces.turn);
		forces.turn = forces.turn * a_frame.stepFraction;
		forces.inertia = a_inertia;
		const Quat carried = Rod::CarriedTurn(forces);
		return { { carried.x, carried.y, carried.z, carried.w }, { excess.turn.x, excess.turn.y, excess.turn.z, excess.turn.w }, excess.from, excess.to };
	}

	SimFrame SimClock::Advance(float a_deltaTime)
	{
		SimFrame frame;
		frame.deltaTime = std::clamp(a_deltaTime, 0.0f, kMaxFrameTime);
		frame.skipped = a_deltaTime > kMaxFrameTime ? 1.0f - kMaxFrameTime / a_deltaTime : 0.0f;
		const float elapsed = accumulator + frame.deltaTime;
		frame.steps = std::min(static_cast<uint32_t>(elapsed / kStepTime + 1e-4f), kMaxSteps);
		frame.firstStep = frame.deltaTime > 0.0f ? (kStepTime - accumulator) / frame.deltaTime : 0.0f;
		frame.stepFraction = frame.deltaTime > 0.0f ? kStepTime / frame.deltaTime : 0.0f;
		accumulator = std::clamp(elapsed - static_cast<float>(frame.steps) * kStepTime, 0.0f, kStepTime * 0.999f);
		frame.displayAlpha = accumulator / kStepTime;
		frame.index = step;
		step = (step + frame.steps) % kWindPeriod;
		frame.time = static_cast<float>(step) * kStepTime;
		return frame;
	}

	Vec3 WindAt(const Vec3& a_wind, const Vec3& a_point, float a_time)
	{
		const float speed = a_wind.Length();
		if (speed < 1e-3f)
			return {};
		const Vec3 along = a_wind / speed;
		const Vec3 across = SafeNormalize(Vec3(-along.y, along.x, 0.0f), Vec3(1.0f, 0.0f, 0.0f));
		// Waves of air some heads long, blown along with the wind. All are slower than hair swings of
		// itself (about once a second at a hand's length), so it leans with them and is not shaken.
		// Every frequency is a whole number of turns in the clock's period.
		constexpr float kTurn = 2.0f * std::numbers::pi_v<float> / (SimClock::kStepTime * static_cast<float>(SimClock::kWindPeriod));
		const float s = a_point.Dot(along), side = a_point.Dot(across), z = a_point.z;
		const float swell = std::sin(kTurn * 26.0f * a_time) * std::sin(kTurn * 10.0f * a_time + 1.0f);
		const float gust = std::sin(0.05f * s - kTurn * 46.0f * a_time + 0.03f * z) + 0.5f * std::sin(0.11f * s - kTurn * 98.0f * a_time + 0.07f * side);
		const float sway = std::sin(0.06f * side + 0.04f * s - kTurn * 38.0f * a_time) + 0.5f * std::sin(0.1f * z - kTurn * 82.0f * a_time);
		const float lift = std::sin(0.07f * s - kTurn * 62.0f * a_time + 2.0f);
		return along * (speed * (0.8f + 0.25f * swell + 0.12f * gust)) + across * (speed * 0.1f * sway) + Vec3(0.0f, 0.0f, speed * 0.05f * lift);
	}

	uint32_t GuideSampling::Points(float a_length)
	{
		return std::clamp(static_cast<uint32_t>(std::lround(std::max(a_length, 0.0f) / kSpacing)) + 2, kMinPoints, kMaxPoints);
	}

	float GuideSampling::Fraction(uint32_t a_point, uint32_t a_points)
	{
		return a_point == 0 ? 0.0f : kRoot + (1.0f - kRoot) * static_cast<float>(a_point - 1) / static_cast<float>(a_points - 2);
	}

	float GuideSampling::Index(float a_fraction, uint32_t a_points)
	{
		const float t = std::clamp(a_fraction, 0.0f, 1.0f);
		return t < kRoot ? t / kRoot : 1.0f + (t - kRoot) / (1.0f - kRoot) * static_cast<float>(a_points - 2);
	}

	void GuideSampling::Sample(const Vec3* a_strand, const float* a_hold, uint32_t a_count, uint32_t a_points, Vec3* o_points, float* o_hold)
	{
		std::array<float, Limits::kMaxPointsPerStrand> arc{};
		for (uint32_t i = 1; i < a_count; ++i)
			arc[i] = arc[i - 1] + (a_strand[i] - a_strand[i - 1]).Length();
		const float length = arc[a_count - 1];
		// The point of the strand a_t of the way along, and its hold.
		const auto at = [&](float a_t, float& o_held) {
			const float s = std::clamp(a_t, 0.0f, 1.0f) * length;
			uint32_t j = 0;
			while (j + 2 < a_count && arc[j + 1] <= s)
				++j;
			const float span = arc[j + 1] - arc[j];
			const float w = span > 0.0f ? std::clamp((s - arc[j]) / span, 0.0f, 1.0f) : 0.0f;
			o_held = std::lerp(a_hold[j], a_hold[j + 1], w);
			return Vec3::Lerp(a_strand[j], a_strand[j + 1], w);
		};
		// Each is the mean of the strand as far as the points either side of it, weighing less further off.
		constexpr int kTaps = 8;
		const float gap = (1.0f - kRoot) / static_cast<float>(a_points - 2);
		for (uint32_t k = 0; k < a_points; ++k) {
			const float t = Fraction(k, a_points), reach = k < 2 ? 0.0f : std::min(gap, 1.0f - t);
			o_points[k] = at(t, o_hold[k]);
			if (reach < 1e-5f)
				continue;
			Vec3 sum;
			float total = 0.0f;
			for (int tap = -kTaps; tap <= kTaps; ++tap) {
				const float off = static_cast<float>(tap) / static_cast<float>(kTaps + 1), weight = 1.0f - std::abs(off);
				float held;
				sum += at(t + reach * off, held) * weight;
				total += weight;
				// A tie between two points holds the nearer.
				if (held >= kPinnedHold && std::abs(off) <= 0.5f)
					o_hold[k] = std::max(o_hold[k], held);
			}
			o_points[k] = sum / total;
		}
		// Hair curled tighter than that is guided down the middle of its curls. Turning sharply from one long segment to
		// the next, a guide would be a row of hinges: it folds up there as it swings, whatever its stiffness. A curl
		// that closes on itself has no such middle but a point: it is eased only as far as its segments keep a length.
		float shortest = 0.0f;
		for (uint32_t k = 1; k < a_points; ++k)
			shortest += (o_points[k] - o_points[k - 1]).Length();
		shortest *= kEasedLength / static_cast<float>(a_points - 1);
		std::array<Vec3, kMaxPoints> eased;
		for (int round = 0; round < kEasingRounds; ++round) {
			bool sharp = false;
			std::copy_n(o_points, a_points, eased.begin());
			for (uint32_t k = 2; k + 1 < a_points; ++k) {
				const Vec3 before = (o_points[k] - o_points[k - 1]).Normalized(), after = (o_points[k + 1] - o_points[k]).Normalized();
				if (o_hold[k] >= kPinnedHold || before.Dot(after) >= kSharpestTurn)
					continue;
				const Vec3 to = Vec3::Lerp(o_points[k], (o_points[k - 1] + o_points[k + 1]) * 0.5f, 0.5f);
				if (std::min((to - eased[k - 1]).Length(), (to - o_points[k + 1]).Length()) < shortest)
					continue;
				eased[k] = to;
				sharp = true;
			}
			if (!sharp)
				break;
			std::copy_n(eased.begin(), a_points, o_points);
		}
	}

	void BindStrand(const Vec3* a_points, uint32_t a_count, uint32_t* o_binding)
	{
		if (a_count < 2 || a_count > Limits::kMaxPointsPerStrand)
			return;
		std::array<float, Limits::kMaxPointsPerStrand> arc{};
		for (uint32_t i = 1; i < a_count; ++i)
			arc[i] = arc[i - 1] + (a_points[i] - a_points[i - 1]).Length();
		for (uint32_t i = 0; i < a_count; ++i) {
			const float t = arc[a_count - 1] > 0 ? arc[i] / arc[a_count - 1] : 0.0f;
			o_binding[i] = static_cast<uint32_t>(t * 65535.0f + 0.5f);
		}
	}

	void StrandSimulator::Reset(std::vector<Vec3> a_rest, std::vector<float> a_hold, uint32_t a_pointsPerStrand, const Vec3* a_targets, std::vector<float> a_stiffness)
	{
		pointsPerStrand = a_pointsPerStrand >= 3 && a_pointsPerStrand <= Limits::kMaxPointsPerStrand ? a_pointsPerStrand : 0;
		rest = pointsPerStrand ? std::move(a_rest) : std::vector<Vec3>{};
		rest.resize(rest.size() - rest.size() % std::max(pointsPerStrand, 1u));
		hold = std::move(a_hold);
		hold.resize(rest.size(), 0.0f);
		const uint32_t guides = GuideCount();
		stiffness = std::move(a_stiffness);
		stiffness.resize(guides, 1.0f);
		stillSteps.assign(guides, 0);
		for (auto* state : { &position, &velocity, &stepOffset, &previousStepOffset, &offset, &target })
			state->assign(rest.size(), Vec3{});
		for (uint32_t g = 0; g < guides; ++g) {
			const size_t base = static_cast<size_t>(g) * pointsPerStrand;
			ResetGuide(g, a_targets + base);
		}
	}

	void StrandSimulator::ResetGuide(uint32_t a_guide, const Vec3* a_targets)
	{
		const size_t base = static_cast<size_t>(a_guide) * pointsPerStrand;
		for (uint32_t i = 0; i < pointsPerStrand; ++i) {
			position[base + i] = target[base + i] = a_targets[i];
			velocity[base + i] = stepOffset[base + i] = previousStepOffset[base + i] = offset[base + i] = Vec3{};
		}
		stillSteps[a_guide] = 0;
	}

	// Rod is private to this file.
	template <class Rod>
	float StrandSimulator::Return(uint32_t a_guide, const Rod& a_rod, const Pose& a_pose, size_t a_base, const Vec3& a_wind, uint32_t a_step)
	{
		auto& steps = stillSteps[a_guide];
		const Vec3 rootVelocity = (a_rod.to[0] - a_rod.from[0]) / SimClock::kStepTime;
		bool stirred = (rootVelocity - a_rod.v[0]).LengthSquared() > kStirred * kStirred;
		bool still = true, open = (a_wind - rootVelocity).LengthSquared() < kStillWind * kStillWind;
		float out = 0.0f, leans = 0.0f;  // how far the tilt of what carries it lets it hang from its place
		for (uint32_t i = 2; i < a_rod.n; ++i) {
			const Vec3 away = stepOffset[a_base + i];
			stirred = stirred || ((a_rod.to[i] - a_rod.to[0]) - (a_rod.from[i] - a_rod.from[0])).LengthSquared() > kSwung * kSwung;
			still = still && (away - previousStepOffset[a_base + i]).Length() < kStillSpeed * SimClock::kStepTime;
			leans += (a_rod.to[i] - a_rod.to[i - 1]).Length() * (a_rod.up[i] - Vec3(0.0f, 0.0f, 1.0f)).Length();
			out = std::max(out, away.Length() - leans);
		}
		const bool leaning = leans > kLeaning, returning = steps >= kStillSteps && steps != kSpent;
		const bool stuck = still && !leaning && out > kOutOfPlace, looks = (a_step + a_guide / 32) % kCheckEvery == 0;
		// Whether its place is free is only worth knowing of a strand that would go there.
		for (uint32_t i = 2; i < a_rod.n && open && !stirred && (returning || (looks && stuck)); ++i) {
			const Vec3 styled = a_pose.targets[a_base + i];
			for (uint32_t c = 0; c < a_pose.capsuleCount && open && !a_rod.Pinned(i); ++c)
				open = (styled - ClosestOnSegment(styled, a_pose.capsules[c].a, a_pose.capsules[c].b)).Length() > 0.95f * a_pose.capsules[c].radius;
		}
		if (stirred)
			steps = 0;
		else if (steps < kStillSteps)
			steps = open && stuck ? steps + (looks ? kCheckEvery : 0) : 0;
		else if (steps != kSpent)
			steps = open && !leaning ? std::min(steps + 1, kStillSteps + kReturnSteps) : kSpent;
		return steps < kStillSteps || steps == kSpent ? 0.0f : kReturnRate * SimClock::kStepTime * static_cast<float>(steps - kStillSteps + 1) / static_cast<float>(kReturnSteps + 1);
	}

	void StrandSimulator::Frame(const Pose& a_pose, const SimFrame& a_frame, const StrandMotion& a_motion)
	{
		const uint32_t n = pointsPerStrand, guides = GuideCount();
		if (n == 0 || !a_pose.targets || !a_pose.previousTargets)
			return;
		const bool collideHead = a_pose.headShape && a_pose.headShape->surface;
		const float teleport = std::max(kTeleportDistance, kTeleportSpeed * a_frame.deltaTime);
		const Vec3 skull = a_pose.headShape ? a_pose.headShape->centre : Vec3(0.0f, 0.0f, 120.0f);

		// What of the head's turn is too fast for hair to lag behind takes all that is left from last
		// frame with it, so the rest of the frame starts from there.
		RodForces forces;
		const RigidMove excess = ExcessTurn(TurnBetween(a_pose.previousHead, a_pose.head), a_pose.previousHead.Apply(skull), a_pose.head.Apply(skull), a_frame.deltaTime, a_frame.skipped, forces.turn);
		forces.turn = forces.turn * a_frame.stepFraction;
		const Affine previousHead = excess.Apply(a_pose.previousHead);
		std::vector<Vec3> previousTargets(rest.size());
		for (size_t p = 0; p < rest.size(); ++p) {
			previousTargets[p] = excess.Apply(a_pose.previousTargets[p]);
			target[p] = excess.Apply(target[p]);
			position[p] = excess.Apply(position[p]);
			velocity[p] = excess.turn.Rotate(velocity[p]);
			stepOffset[p] = excess.turn.Rotate(stepOffset[p]);
			previousStepOffset[p] = excess.turn.Rotate(previousStepOffset[p]);
		}
		std::vector<Capsule> previousCapsules;
		for (uint32_t c = 0; c < a_pose.capsuleCount; ++c)
			previousCapsules.push_back(a_pose.previousCapsules ? excess.Apply(a_pose.previousCapsules[c]) : a_pose.capsules[c]);

		// A root that jumped (teleport, load, animation snap) restarts the whole strand.
		std::vector<uint8_t> restarted(guides, 0);
		for (uint32_t g = 0; g < guides; ++g) {
			const size_t base = static_cast<size_t>(g) * n;
			if (!((a_pose.targets[base] - target[base]).Length() <= teleport)) {
				ResetGuide(g, a_pose.targets + base);
				restarted[g] = 1;
			}
		}

		forces.gravity = StrandMotion::kGravity * a_motion.gravity;
		forces.stiffness = a_motion.stiffness;
		forces.hold = a_motion.hold;
		forces.damping = a_motion.damping;
		forces.airDrag = a_motion.airDrag;
		forces.friction = a_motion.friction;
		forces.inertia = a_motion.inertia;
		forces.wind = a_pose.wind * a_motion.windResponse;
		forces.windTime = a_frame.time;

		struct Cell
		{
			float mass = 0.0f;
			Vec3 offset;
			Vec3 velocity;
		};
		std::vector<Cell> grid;
		// The styled place's cell and its weights: HairStrandsGrid::Address. The cube of cells round it
		// is split into six tetrahedra along its main diagonal; four corners of one of them count,
		// walked from the first to the last in the order of the fractions, largest first.
		const auto corners = [&](const Vec3& a_rest, auto&& a_f) {
			const Vec3 p = (a_rest - skull) / kCohesionCell + kCohesionCentre;
			const std::array<float, 3> at{ p.x, p.y, p.z };
			std::array<int32_t, 3> cell{};
			std::array<float, 3> f{};
			for (int k = 0; k < 3; ++k) {
				if (!(at[k] >= 0.0f) || !(at[k] < static_cast<float>(kCohesionSize[k] - 1)))
					return;
				cell[k] = static_cast<int32_t>(at[k]);
				f[k] = at[k] - static_cast<float>(cell[k]);
			}
			std::array<int, 3> order{ 0, 1, 2 };
			std::ranges::stable_sort(order, [&](int a, int b) { return f[a] > f[b]; });
			for (int corner = 0; corner < 4; ++corner) {
				if (corner > 0)
					++cell[order[corner - 1]];
				const float weight = (corner > 0 ? f[order[corner - 1]] : 1.0f) - (corner < 3 ? f[order[corner]] : 0.0f);
				a_f((static_cast<size_t>(cell[2]) * kCohesionSize[1] + cell[1]) * kCohesionSize[0] + cell[0], weight);
			}
		};

		std::vector<Lock> locks;
		for (uint32_t g = 0; g < guides; ++g)
			locks.push_back(LockAt(rest[static_cast<size_t>(g) * n + n * 5 / 8] - skull));

		std::vector<Vec3> nextOffset(rest.size());
		for (uint32_t step = 0; step < a_frame.steps; ++step) {
			const float f = std::clamp(a_frame.firstStep + static_cast<float>(step) * a_frame.stepFraction, 0.0f, 1.0f);
			const Affine headEnd = Lerp(previousHead, a_pose.head, f);
			// Where the head was when the last step ended: a step's length back along the frame.
			const Affine headBack = Lerp(previousHead, a_pose.head, f - a_frame.stepFraction);
			const Vec3 up = SafeNormalize(a_pose.head.ApplyLinear(Vec3(0.0f, 0.0f, 1.0f)), Vec3(0.0f, 0.0f, 1.0f));
			if (a_motion.cohesion > 0.0f) {
				grid.assign(kLayerCells * (kLockLayers + 1), {});
				for (size_t p = 0; p < rest.size(); ++p) {
					if (p % n < 2)
						continue;
					corners(rest[p], [&](size_t a_cell, float a_weight) {
						// In the shader's whole numbers.
						const auto whole = [&](const Vec3& a_v, float a_most, float a_scale) {
							const auto one = [&](float a_x) { return std::nearbyint(std::clamp(a_x, -a_most, a_most) * a_weight * a_scale) / a_scale; };
							return Vec3(one(a_v.x), one(a_v.y), one(a_v.z));
						};
						const float mass = std::nearbyint(a_weight * kCohesionScale) / kCohesionScale;
						if (mass <= 0.0f)
							return;
						for (const uint32_t layer : { locks[p / n].layer, kLockLayers }) {
							Cell& cell = grid[a_cell + layer * kLayerCells];
							cell.mass += mass;
							cell.offset += whole(stepOffset[p], 128.0f, kCohesionScale / 32.0f);
							cell.velocity += whole(stepOffset[p] - previousStepOffset[p], 8.0f, kCohesionScale / 2.0f);
						}
					});
				}
			}

			// Every guide reads the same grid, and is otherwise on its own.
#pragma omp parallel for schedule(dynamic, 16)
			for (int32_t guide = 0; guide < static_cast<int32_t>(guides); ++guide) {
				const auto g = static_cast<uint32_t>(guide);
				if (restarted[g])
					continue;
				Rod rod;
				rod.n = n;
				rod.stiffness = stiffness[g];
				const size_t base = static_cast<size_t>(g) * n;
				for (uint32_t i = 0; i < n; ++i) {
					rod.x[i] = position[base + i];
					rod.v[i] = velocity[base + i];
					rod.from[i] = position[base + i] - stepOffset[base + i];
					rod.to[i] = Vec3::Lerp(previousTargets[base + i], a_pose.targets[base + i], f);
					rod.up[i] = a_pose.ups ? a_pose.ups[base + i] : up;
					rod.place[i] = rest[base + i];
					rod.hold[i] = i < 2 ? 1.0f : hold[base + i];
					rod.pull[i] = {};
					if (i < 2 || a_motion.cohesion <= 0.0f)
						continue;
					const float bond = std::lerp(1.0f, kLooseBond, Parting(static_cast<float>(i) / static_cast<float>(n - 1)));
					// Its own lock holds together; to the rest of the hair it is bound at its roots and only loosely at its end.
					for (const uint32_t layer : { locks[g].layer, kLockLayers }) {
						float mass = 0.0f, own = 0.0f;
						Vec3 meanOffset, meanVelocity;
						corners(rest[base + i], [&](size_t a_cell, float a_weight) {
							const Cell& cell = grid[a_cell + layer * kLayerCells];
							mass += cell.mass * a_weight;
							own += a_weight * a_weight;
							meanOffset += cell.offset * a_weight;
							meanVelocity += cell.velocity * a_weight;
						});
						if (mass <= own)
							continue;
						const float share = a_motion.cohesion * std::clamp((mass - own) / own, 0.0f, 1.0f) * (layer == kLockLayers ? bond : 1.0f);
						const Vec3 move = stepOffset[base + i] - previousStepOffset[base + i];
						rod.pull[i] += (meanOffset / mass - stepOffset[base + i]) * (kCohesionPull * share) + (meanVelocity / mass - move) * (kCohesionDrag * share / SimClock::kStepTime);
					}
				}

				if (const float share = Return(g, rod, a_pose, base, forces.wind, a_frame.index + step); share > 0.0f) {
					const Vec3 move = (rod.to[0] - rod.from[0]) / SimClock::kStepTime;
					for (uint32_t i = 0; i < n; ++i) {
						nextOffset[base + i] = stepOffset[base + i] * (1.0f - share);
						position[base + i] = rod.to[i] + nextOffset[base + i];
						velocity[base + i] = move;
					}
					continue;
				}

				// A step that began before the frame did began on the way the head took then, not on this frame's: by
				// how far that lay off it, for the head and all that moves with it.
				rod.late = rod.from[0] - Vec3::Lerp(previousTargets[base], a_pose.targets[base], f - a_frame.stepFraction);
				Affine headStart = headBack;
				headStart.rows[0][3] += rod.late.x;
				headStart.rows[1][3] += rod.late.y;
				headStart.rows[2][3] += rod.late.z;
				RodForces own = forces;
				own.centre = headStart.Apply(skull);
				const auto& ways = locks[g].own;
				own.airDrag *= std::exp2(kOwnWays[0] * ways[0]);
				own.ownInertia = std::min(own.inertia * std::exp2(kOwnWays[1] * ways[1]), 1.0f);
				own.stiffness *= std::exp2(kOwnWays[2] * ways[2]);
				own.damping *= std::exp2(kOwnWays[3] * ways[3]);
				own.flutter = kFlutter;
				own.eddies = Vec3(ways[1], ways[2], ways[3]) * std::numbers::pi_v<float>;
				own.eddyFrame = headEnd;
				own.eddyTurns = std::floor(300.0f + 100.0f * ways[0]);
				own.yields = a_pose.leastDepth <= 0.0f;
				headStart = RigidMove{ Rod::CarriedTurn(own), own.centre, own.centre }.Apply(headStart);
				// The head at each substep's end, the first being the step's start.
				std::vector<HeadFrame> heads;
				for (uint32_t s = 0; s <= kSubsteps && collideHead; ++s)
					heads.emplace_back(Lerp(headStart, headEnd, static_cast<float>(s) / static_cast<float>(kSubsteps)));

				rod.Step(own, SimClock::kStepTime, kSubsteps, [&](uint32_t a_i, Vec3& io_p, const Vec3& a_styled, uint32_t a_substep) {
					const float left = 1.0f - static_cast<float>(a_substep + 1) / static_cast<float>(kSubsteps);
					const float to = f - left * a_frame.stepFraction;
					const Vec3 before = io_p;
					Contact contact = CollideCapsules(io_p, a_styled, a_pose.capsules, previousCapsules.data(), a_pose.capsuleCount, 0.0f, a_pose.leastDepth, to - a_frame.stepFraction / static_cast<float>(kSubsteps), to,
						rod.jump[a_i], left, 1.0f / static_cast<float>(kSubsteps));
					contact.kept = rod.yield[a_i];
					contact.depth *= contact.kept;
					io_p = Vec3::Lerp(before, io_p, contact.kept);
					if (collideHead) {
						const HeadFrame& head = heads[a_substep + 1];
						const Vec3 pushed = CollideHead(*a_pose.headShape, head, io_p, a_styled);
						if (const float depth = (pushed - io_p).Length(); depth > 0.0f) {
							const Vec3 carried = heads[a_substep].fromSkin.Apply(head.ToSkin(pushed));
							contact = { depth, (pushed - io_p) / depth, pushed - carried };
							io_p = pushed;
						}
					}
					return contact;
				});

				bool finite = true;
				for (uint32_t i = 0; i < n && finite; ++i)
					finite = Finite(rod.x[i]) && Finite(rod.v[i]);
				if (!finite) {
					ResetGuide(g, a_pose.targets + base);
					restarted[g] = 1;
					continue;
				}
				for (uint32_t i = 0; i < n; ++i) {
					nextOffset[base + i] = rod.x[i] - rod.to[i];
					position[base + i] = Vec3::Lerp(previousTargets[base + i], a_pose.targets[base + i], f) + nextOffset[base + i];
					velocity[base + i] = rod.v[i];
				}
			}
			for (uint32_t g = 0; g < guides; ++g) {
				const size_t base = static_cast<size_t>(g) * n;
				for (uint32_t i = 0; i < n && !restarted[g]; ++i) {
					previousStepOffset[base + i] = stepOffset[base + i];
					stepOffset[base + i] = nextOffset[base + i];
				}
			}
		}
		for (size_t p = 0; p < rest.size(); ++p) {
			offset[p] = Vec3::Lerp(previousStepOffset[p], stepOffset[p], a_frame.displayAlpha);
			target[p] = a_pose.targets[p];
		}
	}

	void StrandSimulator::Drawn(uint32_t a_guide, Vec3* o_points) const
	{
		const size_t base = static_cast<size_t>(a_guide) * pointsPerStrand;
		for (uint32_t i = 0; i < pointsPerStrand; ++i)
			o_points[i] = target[base + i] + offset[base + i];
	}

	void StrandSimulator::Follow(const Follower& a_strand, const Pose& a_pose, Vec3* o_points) const
	{
		const uint32_t n = pointsPerStrand;
		if (n == 0 || a_strand.guides[0] >= GuideCount()) {
			for (uint32_t i = 0; i < a_strand.points; ++i)
				o_points[i] = a_strand.targets[i];
			return;
		}
		const bool collideHead = a_pose.headShape && a_pose.headShape->surface;
		const HeadFrame head(a_pose.head);
		float along = 0.0f;
		for (uint32_t i = 0; i < a_strand.points; ++i) {
			const Vec3& own = a_strand.targets[i];
			if (i > 0)
				along += (a_strand.rest[i] - a_strand.rest[i - 1]).Length();
			// Followers pin their own two root points too. A longer follower's second point
			// otherwise samples a movable point on a shorter guide and bends at the scalp.
			if (i < 2) {
				o_points[i] = own;
				continue;
			}
			Vec3 moved, most;
			float loose = 0.0f, total = 0.0f;
			for (size_t k = 0; k < 3; ++k) {
				if (a_strand.weights[k] <= 0.0f)
					continue;
				const uint32_t g = a_strand.guides[k];
				const size_t base = static_cast<size_t>(g) * n;
				const float at = GuideSampling::Index(along / std::max(a_strand.guideLengths[k], 1e-4f), n);
				const uint32_t j = std::min(static_cast<uint32_t>(at), n - 2);
				const float w = at - static_cast<float>(j);
				const Vec3 away = Vec3::Lerp(offset[base + j], offset[base + j + 1], w);
				if (k == 0)
					most = away;
				const float weight = a_strand.weights[k] * Together(away - most, along / std::max(a_strand.guideLengths[0], 1e-4f));
				total += weight;
				moved += away * weight;
				loose += (1.0f - std::lerp(hold[base + j], hold[base + j + 1], w)) * weight;
			}
			moved = moved / std::max(total, 1e-6f);
			loose /= std::max(total, 1e-6f);
			// Held more firmly than its guides, it moves that much less.
			Vec3 followed = own + moved * std::clamp((1.0f - a_strand.hold[i]) / std::max(loose, 0.02f), 0.0f, 1.0f);
			const float reach = kMaxStretch * (own - a_strand.targets[i - 1]).Length();
			followed = FollowEdge(followed, o_points[i - 1], own, a_strand.targets[i - 1], reach);
			if (collideHead) {
				const Vec3 pushed = CollideHead(*a_pose.headShape, head, followed, own);
				followed = LimitEdge(pushed, o_points[i - 1], reach, pushed - followed);
			}
			o_points[i] = followed;
		}
	}

	void ChainSimulator::Reset(const ChainCurve& a_chain, const Affine& a_parent)
	{
		const size_t n = a_chain.joints.size();
		target.resize(n);
		for (size_t j = 0; j < n; ++j)
			target[j] = a_parent.Apply(a_chain.joints[j]);
		position = target;
		parent = a_parent;
		velocity.assign(n, Vec3{});
		offset.assign(n, Vec3{});
		previousOffset = offset;
	}

	void ChainSimulator::Translate(const Vec3& a_delta)
	{
		for (auto* points : { &position, &target })
			for (auto& p : *points)
				p += a_delta;
	}

	void ChainSimulator::Step(const ChainCurve& a_chain, const Affine& a_parent, float a_dt, const ChainSettings& a_settings, const Capsule* a_colliders, size_t a_colliderCount,
		const Capsule* a_previousColliders, const Vec3& a_wind, float a_windTime, float a_skipped)
	{
		const auto n = static_cast<uint32_t>(a_chain.joints.size());
		if (n < 2 || n > Limits::kMaxChainJoints || !(a_dt > 0.0f))
			return;
		if (position.size() != n) {
			Reset(a_chain, a_parent);
			return;
		}
		const uint32_t pinned = std::clamp<uint32_t>(a_chain.pinnedJoints, 1, n);

		// What of the head's turn is too fast for a braid to lag behind takes it along (StrandSimulator::Frame).
		RodForces forces;
		const RigidMove excess = ExcessTurn(TurnBetween(parent, a_parent), target[0], a_parent.Apply(a_chain.joints[0]), a_dt, a_skipped, forces.turn);
		for (uint32_t j = 0; j < n; ++j) {
			position[j] = excess.Apply(position[j]);
			target[j] = excess.Apply(target[j]);
			velocity[j] = excess.turn.Rotate(velocity[j]);
			offset[j] = excess.turn.Rotate(offset[j]);
		}
		std::vector<Capsule> previousColliders;
		for (size_t c = 0; c < a_colliderCount; ++c)
			previousColliders.push_back(a_previousColliders ? excess.Apply(a_previousColliders[c]) : a_colliders[c]);

		// A point before the root, carried by the head, keeps the way the braid leaves it.
		Rod rod;
		rod.n = n + 1;
		rod.up.fill(SafeNormalize(a_parent.ApplyLinear(Vec3(0.0f, 0.0f, 1.0f)), Vec3(0.0f, 0.0f, 1.0f)));
		for (uint32_t i = 0; i <= n; ++i) {
			const uint32_t j = i > 0 ? i - 1 : 0;
			rod.x[i] = position[j];
			rod.v[i] = velocity[j];
			rod.from[i] = target[j];
			rod.to[i] = a_parent.Apply(a_chain.joints[j]);
			rod.place[i] = a_chain.joints[j];
			rod.hold[i] = i <= pinned ? 1.0f : 0.0f;
			rod.pull[i] = {};
		}
		rod.from[0] = target[0] * 2.0f - target[1];
		rod.to[0] = rod.to[1] * 2.0f - rod.to[2];
		rod.x[0] = rod.from[0];

		forces.gravity = StrandMotion::kGravity * a_settings.gravity;
		forces.stiffness = a_settings.stiffness;
		forces.hold = 0.0f;
		forces.damping = a_settings.damping;
		forces.airDrag = a_settings.airDrag;
		forces.friction = a_settings.friction;
		forces.inertia = forces.ownInertia = a_settings.inertia;
		forces.wind = a_wind;
		forces.windTime = a_windTime;
		forces.centre = rod.from[1];
		parent = a_parent;

		rod.Step(forces, a_dt, kSubsteps, [&](uint32_t a_i, Vec3& io_p, const Vec3& a_styled, uint32_t a_substep) {
			constexpr float share = 1.0f / static_cast<float>(kSubsteps);
			const float from = static_cast<float>(a_substep) * share, to = from + share;
			return CollideCapsules(io_p, a_styled, a_colliders, previousColliders.data(), a_colliderCount, a_chain.radius, kMinChainDepth, from, to, rod.jump[a_i], 1.0f - to, share);
		});

		previousOffset = offset;
		for (uint32_t j = 0; j < n; ++j) {
			if (!Finite(rod.x[j + 1]) || !Finite(rod.v[j + 1])) {
				Reset(a_chain, a_parent);
				return;
			}
			target[j] = a_parent.Apply(a_chain.joints[j]);
			offset[j] = rod.x[j + 1] - rod.to[j + 1];
			position[j] = target[j] + offset[j];
			velocity[j] = rod.v[j + 1];
		}
	}

	void ChainSimulator::Bones(const ChainCurve& a_chain, const Affine& a_parent, float a_alpha, std::vector<Affine>& o_bones) const
	{
		const size_t n = a_chain.joints.size();
		o_bones.assign(n, a_parent);
		if (position.size() != n || n < 2)
			return;
		// The joints as drawn: carried by the parent bone as it is now, offset as simulated.
		std::vector<Vec3> drawn(n);
		for (size_t j = 0; j < n; ++j)
			drawn[j] = a_parent.Apply(a_chain.joints[j]) + Vec3::Lerp(previousOffset[j], offset[j], std::clamp(a_alpha, 0.0f, 1.0f));
		// Each joint turns with the segment leaving it (the last with the one reaching it), twisting no more than the bends need.
		// The pinned joints keep the parent bone's turn: the root joint turning with the first free
		// segment would swing the braid's cards round it and tear them from the cards on the head.
		// The first segment bends instead, from the head's pose at its root to the next joint's.
		const size_t pinned = std::clamp<size_t>(a_chain.pinnedJoints, 1, n);
		Quat turn;
		for (size_t j = 0; j < n; ++j) {
			if (j + 1 < n) {
				const Vec3 styled = a_parent.ApplyLinear(a_chain.joints[j + 1] - a_chain.joints[j]), now = drawn[j + 1] - drawn[j];
				if (styled.LengthSquared() > 1e-12f && now.LengthSquared() > 1e-12f)
					turn = Transport(turn, styled.Normalized(), now.Normalized());
			}
			const Quat jointTurn = j < pinned ? Quat{} : turn;
			auto& bone = o_bones[j];
			for (int column = 0; column < 3; ++column) {
				const Vec3 axis(column == 0 ? 1.0f : 0.0f, column == 1 ? 1.0f : 0.0f, column == 2 ? 1.0f : 0.0f);
				const Vec3 turned = jointTurn.Rotate(a_parent.ApplyLinear(axis));
				for (int row = 0; row < 3; ++row)
					bone.rows[row][column] = turned[row];
			}
			// The bind pose's joint lands on the joint as drawn.
			const Vec3 translation = drawn[j] - bone.ApplyLinear(a_chain.joints[j]);
			for (int row = 0; row < 3; ++row)
				bone.rows[row][3] = translation[row];
		}
	}
}
