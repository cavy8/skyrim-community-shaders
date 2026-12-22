#include "CardsToStrands.h"

#include <cfloat>
#include <numeric>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

// Hair grown from guides as one field over a surface (Grower), and good guides made from card
// guides (MakeGuides). See docs/development/hair-cards-to-strands.md, Grow strands.

namespace CardsToStrands
{
	namespace
	{
		constexpr float kPi = 3.14159265358979f;
		constexpr float kMinLength = 0.25f;  // Limits::kMinStrandLength

		// Growing (Grower).
		constexpr uint32_t kNeighbours = Grower::kMaxInfluences;      // guides a root's field blends
		constexpr std::array<float, 3> kQueries{ 2.5f, 4.0f, 8.0f };  // looked for this near, then further until enough are found
		constexpr float kInfluence = kQueries.back();                 // at most this near
		constexpr float kGuidePull = 0.5f;                            // a strand's shape: this share its own guide's, the rest the field's...
		constexpr float kGuidePullSpread = 0.3f;                      // ...give or take this much, strand by strand
		constexpr float kLockDepth = 0.7f;                            // card-made hair rooted this far along the flow from its guide's root lies this share of it under the guide's hair (before it: over), up to kLayerGap
		constexpr float kRootShare = 0.5f;                            // x guideSpacing: a card-made guide's lock is taken to be at least this wide each way at its roots
		constexpr float kAlikeShape = 0.3f;                           // guides parting by less than this share of their common length blend
		constexpr float kRegionFade = 0.25f;                          // hair thins out over the last share of maxGuideDistance
		constexpr float kTurnNear = 0.5f;                             // a guide carried to a root turns with the surface fully up to this far along it...
		constexpr float kTurnFar = 2.5f;                              // ...and not at all from here on
		constexpr float kJoinSlope = 2.5f;                            // a root ahead of its guide is on it this many times its lead further on
		constexpr float kUVJitter = 0.03f;                            // strands sample the texture up to this far either side of their guide's line
		constexpr float kRootClearance = 1.0f;                        // the clearance grows to its full over this length from the root
		constexpr float kVolumeHeight = 3.0f;                         // the cards' hair counts cards up to this far off the surface
		constexpr float kHeldHeight = 2.5f;                           // held hair this close to the scalp covers it
		constexpr float kHeldMargin = 0.15f;                          // a root this much nearer to loose hair than to held may grow
		constexpr float kCardCell = 0.5f;                             // CardHair's grid
		constexpr uint32_t kCoarseCells = 64;                         // a side of a cube face, for finding the cells near a guide
		constexpr float kMaxOblique = 2.0f;                           // a cell's area counts the surface's slant up to this
		constexpr uint32_t kMaxPerSide = 16383;                       // cells a side: what a cell key holds
		constexpr float kNormalStep = 0.03f;                          // radians, for the surface's normal
		constexpr uint32_t kRootStream = 0x6A09E667u;
		constexpr uint32_t kClumpStream = 0xBB67AE85u;
		constexpr uint32_t kSubClumpStream = 0x3C6EF372u;
		constexpr uint32_t kGuideStream = 0xA54FF53Au;

		// Making guides (MakeGuides).
		constexpr float kSampleStep = 0.5f;        // card hair is sampled this often along the stretch a card guide lies on the surface
		constexpr float kOnSurface = 1.25f;        // a card guide lies on the surface this close above it (BindToScalp's kAttachHeight)
		constexpr float kMaxStretch = 0.6f;        // and no further along than this share of its length (BuildStrands' kMaxRootAlong)
		constexpr float kRootBlend = 2.0f;         // a sample eases from the surface onto its card guide over this length
		constexpr uint32_t kSectors = 8;           // directions round a guide's root that must all hold cards' hair, for it to lie inside their edge
		constexpr float kInsetShare = 0.75f;       // x maxGuideDistance: how far inside, where hair growing from it is still at full density
		constexpr float kSectorReach = 1.5f;       // that hair may lie this much further out
		constexpr uint32_t kSmoothing = 2;         // 1-2-1 passes over a made guide's points
		constexpr float kPartingApart = 0.7f;      // neighbouring card hair whose roots run apart at least this squarely (cosine) has a parting between
		constexpr float kPartingReach = 1.0f;      // x guideSpacing: parting points this near join one line
		constexpr float kPartingLead = 1.0f;       // card hair's way at its root: from the root to this far along it
		constexpr float kPartingFollow = 0.5f;     // parting points join only along the way the parting runs at both (cosine)
		constexpr uint32_t kMinPartingPoints = 5;  // a parting line joins at least this many (half a spacing apart)
		constexpr float kFragmentShare = 0.35f;    // card hair shorter than this share of longer card hair it runs along, near it, is a fragment of it (BuildStrands' kFragmentLength)
		constexpr float kLayerGap = 0.5f;          // card hair lying this far over or under other hair running alike (along its cards' normal) is a layer of its own
		constexpr float kOnHair = 0.5f;            // card hair this near other card hair all along lies on it: the same hair

		uint32_t Mix(uint32_t a_x)
		{
			a_x ^= a_x >> 16;
			a_x *= 0x7FEB352Du;
			a_x ^= a_x >> 15;
			a_x *= 0x846CA68Bu;
			a_x ^= a_x >> 16;
			return a_x;
		}

		float Hash01(uint32_t a_x) { return (Mix(a_x) >> 8) * (1.0f / 16777216.0f); }

		/** A uniform number in [0, 1) for a root, from where it lies. */
		float RootRandom(const Vec3& a_root)
		{
			uint32_t key = 0x510E527Fu;
			for (int c = 0; c < 3; ++c)
				key = Mix(key ^ static_cast<uint32_t>(static_cast<int32_t>(std::lround(a_root[c] * 1000.0f))));
			return Hash01(key);
		}

		/** Uniform numbers in [0, 1) for one thing (a cell, a guide) from its own key (as CardsToStrands.cpp's KeyedRandom). */
		class KeyedRandom
		{
		public:
			KeyedRandom(uint32_t a_stream, uint32_t a_key, uint32_t a_seed) :
				state(Mix(Mix(a_key ^ Mix(a_stream * 0x9E3779B9u)) ^ a_seed)) {}
			float operator()()
			{
				state = Mix(state + 0x9E3779B9u);
				return (state >> 8) * (1.0f / 16777216.0f);
			}

		private:
			uint32_t state;
		};

		float Smoothstep(float a_x)
		{
			a_x = std::clamp(a_x, 0.0f, 1.0f);
			return a_x * a_x * (3.0f - 2.0f * a_x);
		}

		float SmoothBetween(float a_edge0, float a_edge1, float a_x)
		{
			if (a_edge1 <= a_edge0)
				return a_x >= a_edge1 ? 1.0f : 0.0f;
			return Smoothstep((a_x - a_edge0) / (a_edge1 - a_edge0));
		}

		Vec3 NormalizedOr(const Vec3& a_v, const Vec3& a_fallback)
		{
			const float l = a_v.Length();
			return l > 1e-8f ? a_v / l : a_fallback;
		}

		Vec3 AnyPerpendicular(const Vec3& a_v)
		{
			const Vec3 other = std::abs(a_v.x) < 0.9f ? Vec3(1.0f, 0.0f, 0.0f) : Vec3(0.0f, 1.0f, 0.0f);
			return a_v.Cross(other).Normalized();
		}

		/** Automatic hair grows on the crown/temples/nape, not on the face or ears. +Y is forward. */
		bool OnScalp(const Vec3& a_direction)
		{
			const float front = std::max(a_direction.y, 0.0f), back = std::max(-a_direction.y, 0.0f);
			return a_direction.z >= 0.12f + 0.48f * front * front - 0.32f * back * back;
		}

		/** Rodrigues' rotation of a_v about a unit axis. */
		Vec3 Rotate(const Vec3& a_v, const Vec3& a_axis, float a_cos, float a_sin)
		{
			return a_v * a_cos + a_axis.Cross(a_v) * a_sin + a_axis * (a_axis.Dot(a_v) * (1.0f - a_cos));
		}

		/** A turn from one unit vector to another, as an axis and the angle's cosine and sine. */
		struct Turn
		{
			Vec3 axis;
			float cos = 1.0f;
			float sin = 0.0f;
			bool none = true;

			Turn() = default;
			Turn(const Vec3& a_from, const Vec3& a_to)
			{
				const Vec3 c = a_from.Cross(a_to);
				const float s = c.Length();
				if (s < 1e-7f)
					return;
				axis = c / s;
				sin = s;
				cos = std::clamp(a_from.Dot(a_to), -1.0f, 1.0f);
				none = false;
			}
			Vec3 Apply(const Vec3& a_v) const { return none ? a_v : Rotate(a_v, axis, cos, sin); }
		};

		Vec3 Hash3(float a_n)
		{
			const auto f = [](float x) { return x - std::floor(x); };
			return { f(std::sin(a_n) * 43758.5453f), f(std::sin(a_n + 1.31f) * 43758.5453f), f(std::sin(a_n + 2.77f) * 43758.5453f) };
		}

		/** Smooth value noise along a strand, in [-1, 1] (the game's frizz noise, as the Skyrim Hair Designer draws it). */
		Vec3 Noise3(float a_x, float a_seed)
		{
			const float i = std::floor(a_x), f = a_x - i, u = f * f * (3.0f - 2.0f * f);
			return Vec3::Lerp(Hash3(i + a_seed), Hash3(i + 1.0f + a_seed), u) * 2.0f - Vec3(1.0f);
		}

		/** Arclength from the first point to each point. */
		void ArcLengths(const Vec3* a_points, size_t a_count, std::vector<float>& o_arc)
		{
			o_arc.resize(a_count);
			if (a_count == 0)
				return;
			o_arc[0] = 0.0f;
			for (size_t i = 1; i < a_count; ++i)
				o_arc[i] = o_arc[i - 1] + (a_points[i] - a_points[i - 1]).Length();
		}

		/** Where along a polyline arclength a_s falls: the segment and the share of it. */
		uint32_t Locate(const std::vector<float>& a_arc, float a_s, float& o_f)
		{
			const auto n = static_cast<uint32_t>(a_arc.size());
			if (n < 2) {
				o_f = 0.0f;
				return 0;
			}
			const auto it = std::upper_bound(a_arc.begin(), a_arc.end(), a_s);
			uint32_t i = it == a_arc.begin() ? 0u : static_cast<uint32_t>(it - a_arc.begin()) - 1u;
			i = std::min(i, n - 2);
			const float span = a_arc[i + 1] - a_arc[i];
			o_f = span > 1e-8f ? std::clamp((a_s - a_arc[i]) / span, 0.0f, 1.0f) : 0.0f;
			return i;
		}

		/** A curve's attributes (normal, uv, bones, weights) at arclength a_s; t left to the caller. */
		StrandPoint FeatureAt(const std::vector<StrandPoint>& a_points, const std::vector<float>& a_arc, float a_s)
		{
			float f = 0.0f;
			const uint32_t i = Locate(a_arc, a_s, f);
			const StrandPoint& a = a_points[i];
			const StrandPoint& b = a_points[std::min<size_t>(i + 1, a_points.size() - 1)];
			StrandPoint out = f < 0.5f ? a : b;
			out.position = Vec3::Lerp(a.position, b.position, f);
			out.normal = NormalizedOr(Vec3::Lerp(a.normal, b.normal, f), out.normal);
			out.uv = a.uv + (b.uv - a.uv) * f;
			return out;
		}

		Guide::Width Between(const Guide::Width& a_a, const Guide::Width& a_b, float a_f)
		{
			// Across the same way at both.
			const bool turned = a_a.across.Dot(a_b.across) < 0.0f;
			const Vec3 across = turned ? -a_b.across : a_b.across;
			return { NormalizedOr(Vec3::Lerp(a_a.across, across, a_f), a_a.across), std::lerp(a_a.left, turned ? a_b.right : a_b.left, a_f), std::lerp(a_a.right, turned ? a_b.left : a_b.right, a_f) };
		}

		Guide::Width WidthAt(const std::vector<Guide::Width>& a_widths, const std::vector<float>& a_arc, float a_s)
		{
			float f = 0.0f;
			const uint32_t i = Locate(a_arc, a_s, f);
			return Between(a_widths[i], a_widths[std::min<size_t>(i + 1, a_widths.size() - 1)], f);
		}

		/** A point at arclength a_s along evenly spaced points (a_length long in all), clamped to its ends. */
		Vec3 EvenAt(const Vec3* a_points, uint32_t a_count, float a_length, float a_s)
		{
			const float x = std::clamp(a_length > 1e-6f ? a_s / a_length : 0.0f, 0.0f, 1.0f) * static_cast<float>(a_count - 1);
			const uint32_t i = std::min(static_cast<uint32_t>(x), a_count - 2);
			return Vec3::Lerp(a_points[i], a_points[i + 1], x - static_cast<float>(i));
		}

		/**
		 * Whether two shapes (offsets from their roots, evenly spaced) run alike: never further apart
		 * than kAlikeShape of the length they share, nor one ending more than that share of the
		 * longer before the other (a shorter layer over a longer one: blended, both would end between),
		 * unless a_overCommon (the shape only).
		 */
		bool Alike(const Vec3* a_a, float a_lengthA, const Vec3* a_b, float a_lengthB, uint32_t a_count, bool a_overCommon = false)
		{
			if (!a_overCommon && std::abs(a_lengthA - a_lengthB) > kAlikeShape * std::max(a_lengthA, a_lengthB))
				return false;
			const float common = std::min(a_lengthA, a_lengthB);
			const float limit = kAlikeShape * std::max(common, 1.0f);
			for (const float f : { 0.15f, 0.4f, 0.7f, 1.0f })
				if ((EvenAt(a_a, a_count, a_lengthA, f * common) - EvenAt(a_b, a_count, a_lengthB, f * common)).LengthSquared() > limit * limit)
					return false;
			return true;
		}

		/**
		 * Whether two shapes running alike lie a layer apart near their roots: further apart than
		 * kLayerGap over the first part of the length they share (one standing off the hair under
		 * it, as at a parting, the two coming together further down).
		 */
		bool Layered(const Vec3* a_a, float a_lengthA, const Vec3* a_b, float a_lengthB, uint32_t a_count)
		{
			const float common = std::min(a_lengthA, a_lengthB);
			for (const float f : { 0.1f, 0.2f, 0.3f, 0.45f })
				if ((EvenAt(a_a, a_count, a_lengthA, f * common) - EvenAt(a_b, a_count, a_lengthB, f * common)).LengthSquared() > kLayerGap * kLayerGap)
					return true;
			return false;
		}

		// ---- The surface ----

		float SurfaceRadius(const HeadShape& a_shape, const Vec3& a_direction)
		{
			return a_shape.surface ? a_shape.surface(a_direction) : 0.0f;
		}

		/** The surface's outward normal towards a unit direction from its centre, from the radii around it. */
		Vec3 SurfaceNormal(const HeadShape& a_shape, const Vec3& a_direction, float a_radius)
		{
			const Vec3 t1 = AnyPerpendicular(a_direction), t2 = a_direction.Cross(t1);
			const auto point = [&](const Vec3& a_d) {
				const Vec3 d = a_d.Normalized();
				const float r = SurfaceRadius(a_shape, d);
				return d * (r > 0.0f ? r : a_radius);
			};
			Vec3 n = (point(a_direction + t1 * kNormalStep) - point(a_direction - t1 * kNormalStep)).Cross(point(a_direction + t2 * kNormalStep) - point(a_direction - t2 * kNormalStep));
			n = NormalizedOr(n, a_direction);
			return n.Dot(a_direction) < 0.0f ? -n : n;
		}

		/** Where a point lies over the surface: its direction from the centre, the surface's radius there (0 or less: none). */
		float Under(const HeadShape& a_shape, const Vec3& a_point, Vec3& o_direction)
		{
			o_direction = NormalizedOr(a_point - a_shape.centre, Vec3(0.0f, 0.0f, 1.0f));
			return SurfaceRadius(a_shape, o_direction);
		}

		/** Keep a hanging card's shape, but move its automatic root onto the nearest scalp edge. */
		Vec3 ScalpRoot(const HeadShape& a_shape, Vec3& io_direction)
		{
			if (!OnScalp(io_direction)) {
				const Vec3 horizontal = NormalizedOr(Vec3(io_direction.x, io_direction.y, 0.0f), Vec3(0.0f, -1.0f, 0.0f));
				float lo = -0.25f, hi = 0.65f;
				for (int k = 0; k < 16; ++k) {
					const float z = 0.5f * (lo + hi);
					const Vec3 d = horizontal * std::sqrt(1.0f - z * z) + Vec3(0.0f, 0.0f, z);
					(OnScalp(d) ? hi : lo) = z;
				}
				io_direction = horizontal * std::sqrt(1.0f - hi * hi) + Vec3(0.0f, 0.0f, hi);
			}
			return a_shape.centre + io_direction * SurfaceRadius(a_shape, io_direction);
		}

		/**
		 * Keeps a strand out of a surface, its root where it is: the Skyrim Hair Designer's KeepOutside.
		 * With a_keepSource the strand has a shape to keep (hair laid by a card, which may lie inside the
		 * fitted shell near its new root and hang freely below it): its points inside are lifted straight
		 * out and the others stay. Turning segments, as is right for hair drawn freehand, would swing a
		 * point past the next one, and the strand would run back on itself.
		 */
		void KeepOutside(Vec3* io_points, uint32_t a_count, const HeadShape& a_shape, float a_clearance, bool a_keepSource = false)
		{
			const auto inside = [&](const Vec3& a_p, float a_c, Vec3& o_out) {
				const Vec3 d = a_p - a_shape.centre;
				const float r = d.Length();
				if (r < 1e-5f)
					return false;
				const Vec3 dir = d / r;
				const float s = SurfaceRadius(a_shape, dir);
				if (s <= 0.0f || r >= s + a_c)
					return false;
				o_out = a_shape.centre + dir * (s + a_c);
				return true;
			};
			float along = 0.0f;
			for (uint32_t j = 1; j < a_count; ++j) {
				const float length = (io_points[j] - io_points[j - 1]).Length();
				along += length;
				const float clearance = a_clearance * Smoothstep(along / kRootClearance);
				Vec3 out;
				if (!inside(io_points[j], clearance, out))
					continue;
				if (a_keepSource) {
					io_points[j] = out;
					continue;
				}
				// Turn the segment about the point before it, outwards, just far enough that its end
				// lies outside; unless no turn reaches outside (the point before lies against the
				// surface too), when the point is simply pushed out.
				Vec3 target = out;
				const Vec3 previous = io_points[j - 1];
				const Vec3 segment = io_points[j] - previous;
				const Vec3 outward = NormalizedOr(out - io_points[j], NormalizedOr(out - previous, Vec3(0.0f, 0.0f, 1.0f)));
				const auto turned = [&](float a_turn) { return previous + NormalizedOr(segment + outward * (a_turn * length), outward) * length; };
				Vec3 unused;
				if (length > 1e-5f && !inside(turned(4.0f), clearance * 0.99f, unused)) {
					float lo = 0.0f, hi = 4.0f;
					for (int k = 0; k < 14; ++k) {
						const float mid = 0.5f * (lo + hi);
						(inside(turned(mid), clearance * 0.99f, unused) ? lo : hi) = mid;
					}
					target = turned(hi);
				}
				const Vec3 delta = target - io_points[j];
				for (uint32_t k = j; k < a_count; ++k)
					io_points[k] += delta;
			}
		}

		// ---- Cells: the six faces of a cube round the centre, each an equal-angle grid ----

		// Per face: the axis it faces, and its u and v axes.
		constexpr std::array<std::array<Vec3, 3>, 6> kFaces{ { { Vec3{ 1, 0, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, 0, 1 } },
			{ Vec3{ -1, 0, 0 }, Vec3{ 0, -1, 0 }, Vec3{ 0, 0, 1 } }, { Vec3{ 0, 1, 0 }, Vec3{ -1, 0, 0 }, Vec3{ 0, 0, 1 } },
			{ Vec3{ 0, -1, 0 }, Vec3{ 1, 0, 0 }, Vec3{ 0, 0, 1 } }, { Vec3{ 0, 0, 1 }, Vec3{ 1, 0, 0 }, Vec3{ 0, 1, 0 } },
			{ Vec3{ 0, 0, -1 }, Vec3{ 1, 0, 0 }, Vec3{ 0, -1, 0 } } } };

		/** A cell's number: its row (face x perSide + i) and its place j along the row. */
		uint32_t CellKey(uint32_t a_row, uint32_t a_j) { return a_row << 14 | (a_j & 0x3FFFu); }

		/** The direction through (a_u, a_v) cells across a face, and the solid angle a cell spans there. */
		Vec3 CellDirection(uint32_t a_perSide, uint32_t a_face, float a_u, float a_v, float& o_solidAngle)
		{
			const float h = 2.0f / static_cast<float>(a_perSide);
			const float a = std::tan((a_u * h - 1.0f) * 0.25f * kPi), b = std::tan((a_v * h - 1.0f) * 0.25f * kPi);
			const auto& f = kFaces[a_face];
			const float q = 1.0f + a * a + b * b;
			o_solidAngle = 0.0625f * kPi * kPi * (1.0f + a * a) * (1.0f + b * b) / (q * std::sqrt(q)) * h * h;
			return (f[0] + f[1] * a + f[2] * b).Normalized();
		}

		/** The face a direction falls on and where across it, in cells (0 to a_perSide). */
		void CellAt(const Vec3& a_direction, uint32_t a_perSide, uint32_t& o_face, float& o_u, float& o_v)
		{
			float best = -FLT_MAX;
			for (uint32_t f = 0; f < 6; ++f) {
				if (const float d = a_direction.Dot(kFaces[f][0]); d > best) {
					best = d;
					o_face = f;
				}
			}
			const auto& f = kFaces[o_face];
			const float a = a_direction.Dot(f[1]) / best, b = a_direction.Dot(f[2]) / best;
			const float h = 2.0f / static_cast<float>(a_perSide);
			o_u = (std::atan(a) / (0.25f * kPi) + 1.0f) / h;
			o_v = (std::atan(b) / (0.25f * kPi) + 1.0f) / h;
		}

		/** Cells a side for a_count roots a square unit at most over a surface reaching a_radius from its centre. */
		uint32_t CellsPerSide(float a_count, float a_radius)
		{
			// A cell spans (pi / 2 / perSide)^2 steradians at most (a face's centre), times r^2 and
			// the slant (up to kMaxOblique): at most one root a cell.
			const float n = std::ceil(0.5f * kPi * a_radius * std::sqrt(kMaxOblique * std::max(a_count, 1e-4f)));
			return static_cast<uint32_t>(std::clamp(n, 8.0f, static_cast<float>(kMaxPerSide)));
		}

		/** The random numbers a cell draws, in a fixed order. */
		struct CellRandom
		{
			float u, v, accept, pull, length, random, flyaway, frizz, uvJitter;

			CellRandom(uint32_t a_stream, uint32_t a_cell, uint32_t a_seed)
			{
				KeyedRandom draw(a_stream, a_cell, a_seed);
				u = draw();
				v = draw();
				accept = draw();
				pull = draw();
				length = draw();
				random = draw();
				flyaway = draw();
				frizz = draw() * 97.0f;
				uvJitter = draw() * 2.0f - 1.0f;
				draw();  // reserve the former card-depth stream
			}
		};

		/** A cell's root if its random numbers grow one at a_density (a square unit) times the mask there. */
		bool CellRoot(const HeadShape& a_surface, uint32_t a_perSide, uint32_t a_stream, uint32_t a_seed, float a_density,
			const std::function<float(const Vec3&)>* a_mask, uint32_t a_cell, Grower::Root& o_root)
		{
			const uint32_t row = a_cell >> 14, j = a_cell & 0x3FFFu;
			const uint32_t face = row / a_perSide, i = row % a_perSide;
			const CellRandom random(a_stream, a_cell, a_seed);
			float solidAngle = 0.0f;
			const Vec3 d = CellDirection(a_perSide, face, static_cast<float>(i) + random.u, static_cast<float>(j) + random.v, solidAngle);
			const float r = SurfaceRadius(a_surface, d);
			if (r <= 0.0f || random.accept >= a_density * solidAngle * r * r * kMaxOblique)
				return false;
			const Vec3 normal = SurfaceNormal(a_surface, d, r);
			const float area = solidAngle * r * r / std::max(normal.Dot(d), 1.0f / kMaxOblique);
			const Vec3 p = a_surface.centre + d * r;
			const float expected = a_density * area * (a_mask && *a_mask ? std::clamp((*a_mask)(p), 0.0f, 1.0f) : 1.0f);
			if (random.accept >= expected)
				return false;
			o_root.position = p;
			o_root.normal = normal;
			o_root.cell = a_cell;
			o_root.keep = random.accept / expected;
			return true;
		}

		/** The reach of a surface: its largest radius over a fixed set of directions. */
		float Reach(const HeadShape& a_surface)
		{
			float reach = 0.0f;
			for (int e = 0; e <= 16; ++e) {
				const float elevation = (static_cast<float>(e) / 16.0f - 0.5f) * kPi;
				for (int a = 0; a < 32; ++a) {
					const float azimuth = static_cast<float>(a) / 32.0f * 2.0f * kPi;
					reach = std::max(reach, SurfaceRadius(a_surface, Vec3(std::cos(elevation) * std::cos(azimuth), std::cos(elevation) * std::sin(azimuth), std::sin(elevation))));
				}
			}
			return reach;
		}

		// ---- Parting lines ----

		/** The partings near a root, as segments in its gnomonic plane (great circles are straight lines there). */
		class PartingTest
		{
		public:
			PartingTest(const std::vector<PartingLine>& a_partings, const Vec3& a_centre, const Vec3& a_root, float a_radius) :
				centre(a_centre)
			{
				if (a_partings.empty())
					return;
				axis = NormalizedOr(a_root - a_centre, Vec3(0.0f, 0.0f, 1.0f));
				e1 = AnyPerpendicular(axis);
				e2 = axis.Cross(e1);
				root = Project(a_root);
				for (const auto& line : a_partings) {
					for (size_t k = 0; k + 1 < line.points.size(); ++k) {
						const Vec3& a = line.points[k];
						const Vec3& b = line.points[k + 1];
						const Vec3 mid = (a + b) * 0.5f;
						if ((mid - a_root).Length() > 0.5f * (b - a).Length() + a_radius)
							continue;
						Vec2 pa, pb;
						if (Project(a, pa) && Project(b, pb))
							segments.push_back({ pa, pb });
					}
				}
			}
			bool Empty() const { return segments.empty(); }
			/** @brief Whether a parting lies between the root and a point. */
			bool Across(const Vec3& a_point) const
			{
				Vec2 p;
				if (segments.empty() || !Project(a_point, p))
					return false;
				for (const auto& [a, b] : segments)
					if (Cross(root, p, a, b))
						return true;
				return false;
			}

		private:
			Vec2 Project(const Vec3& a_point) const
			{
				Vec2 p;
				Project(a_point, p);
				return p;
			}
			bool Project(const Vec3& a_point, Vec2& o_p) const
			{
				const Vec3 d = a_point - centre;
				const float w = d.Dot(axis);
				if (w <= 1e-4f)
					return false;
				o_p = { d.Dot(e1) / w, d.Dot(e2) / w };
				return true;
			}
			static float Side(const Vec2& a_a, const Vec2& a_b, const Vec2& a_p) { return (a_b.x - a_a.x) * (a_p.y - a_a.y) - (a_b.y - a_a.y) * (a_p.x - a_a.x); }
			static bool Cross(const Vec2& a_p, const Vec2& a_q, const Vec2& a_a, const Vec2& a_b)
			{
				const float d1 = Side(a_a, a_b, a_p), d2 = Side(a_a, a_b, a_q), d3 = Side(a_p, a_q, a_a), d4 = Side(a_p, a_q, a_b);
				return ((d1 > 0.0f) != (d2 > 0.0f)) && ((d3 > 0.0f) != (d4 > 0.0f));
			}

			Vec3 centre, axis, e1, e2;
			Vec2 root;
			std::vector<std::pair<Vec2, Vec2>> segments;
		};

		/** Points in a hashed grid that grows, for MakeGuides. */
		class GrowingGrid
		{
		public:
			explicit GrowingGrid(float a_cell) :
				cell(a_cell) {}
			void Insert(const Vec3& a_p, uint32_t a_value) { cells[Key(Coord(a_p.x), Coord(a_p.y), Coord(a_p.z))].push_back({ a_p, a_value }); }
			/** @brief Whether any point lies within a_radius of a_p. */
			bool Any(const Vec3& a_p, float a_radius) const
			{
				bool found = false;
				Query(a_p, a_radius, [&](const Vec3&, uint32_t, float) { found = true; });
				return found;
			}
			template <class F>
			void Query(const Vec3& a_p, float a_radius, F&& a_f) const
			{
				const int32_t r = static_cast<int32_t>(std::ceil(a_radius / cell));
				const int32_t cx = Coord(a_p.x), cy = Coord(a_p.y), cz = Coord(a_p.z);
				for (int32_t dz = -r; dz <= r; ++dz)
					for (int32_t dy = -r; dy <= r; ++dy)
						for (int32_t dx = -r; dx <= r; ++dx)
							if (const auto it = cells.find(Key(cx + dx, cy + dy, cz + dz)); it != cells.end())
								for (const auto& [p, value] : it->second)
									if (const float d2 = (p - a_p).LengthSquared(); d2 <= a_radius * a_radius)
										a_f(p, value, d2);
			}

		private:
			int32_t Coord(float a_v) const { return static_cast<int32_t>(std::floor(a_v / cell)); }
			static uint64_t Key(int32_t a_x, int32_t a_y, int32_t a_z)
			{
				return (static_cast<uint64_t>(a_x) & 0x1FFFFF) | ((static_cast<uint64_t>(a_y) & 0x1FFFFF) << 21) | ((static_cast<uint64_t>(a_z) & 0x1FFFFF) << 42);
			}
			float cell;
			std::unordered_map<uint64_t, std::vector<std::pair<Vec3, uint32_t>>> cells;
		};
	}

	// ---- Grower ----

	void CellGrid::Build(const std::vector<Vec3>& a_points, float a_cell)
	{
		*this = {};
		cell = std::max(a_cell, 0.05f);
		if (a_points.empty())
			return;
		Vec3 lo(FLT_MAX), hi(-FLT_MAX);
		for (const auto& p : a_points) {
			lo = Vec3::Min(lo, p);
			hi = Vec3::Max(hi, p);
		}
		// At most about a million cells, however spread out the points are.
		const Vec3 extent = hi - lo;
		while ((extent.x / cell + 1.0f) * (extent.y / cell + 1.0f) * (extent.z / cell + 1.0f) > 1.0e6f)
			cell *= 2.0f;
		origin = lo;
		nx = static_cast<int32_t>(extent.x / cell) + 1;
		ny = static_cast<int32_t>(extent.y / cell) + 1;
		nz = static_cast<int32_t>(extent.z / cell) + 1;
		const auto index = [&](const Vec3& a_p) {
			const int32_t x = std::clamp(static_cast<int32_t>((a_p.x - origin.x) / cell), 0, nx - 1);
			const int32_t y = std::clamp(static_cast<int32_t>((a_p.y - origin.y) / cell), 0, ny - 1);
			const int32_t z = std::clamp(static_cast<int32_t>((a_p.z - origin.z) / cell), 0, nz - 1);
			return static_cast<size_t>((z * ny + y) * nx + x);
		};
		start.assign(static_cast<size_t>(nx) * ny * nz + 1, 0);
		for (const auto& p : a_points)
			++start[index(p) + 1];
		std::partial_sum(start.begin(), start.end(), start.begin());
		items.resize(a_points.size());
		std::vector<uint32_t> fill(start.begin(), start.end() - 1);
		for (uint32_t i = 0; i < a_points.size(); ++i)
			items[fill[index(a_points[i])]++] = i;
	}

	template <class F>
	void CellGrid::Query(const Vec3& a_p, float a_radius, F&& a_f) const
	{
		if (items.empty())
			return;
		const auto range = [&](float a_v, float a_o, int32_t a_n, int32_t& o_lo, int32_t& o_hi) {
			o_lo = std::max(static_cast<int32_t>(std::floor((a_v - a_radius - a_o) / cell)), 0);
			o_hi = std::min(static_cast<int32_t>(std::floor((a_v + a_radius - a_o) / cell)), a_n - 1);
		};
		int32_t x0, x1, y0, y1, z0, z1;
		range(a_p.x, origin.x, nx, x0, x1);
		range(a_p.y, origin.y, ny, y0, y1);
		range(a_p.z, origin.z, nz, z0, z1);
		for (int32_t z = z0; z <= z1; ++z)
			for (int32_t y = y0; y <= y1; ++y)
				for (int32_t x = x0; x <= x1; ++x) {
					const size_t c = static_cast<size_t>((z * ny + y) * nx + x);
					for (uint32_t k = start[c]; k < start[c + 1]; ++k)
						a_f(items[k]);
				}
	}

	namespace
	{
		uint32_t VolumeBin(const Vec3& a_direction)
		{
			const float longitude = std::atan2(a_direction.y, a_direction.x), latitude = std::asin(std::clamp(a_direction.z, -1.0f, 1.0f));
			const auto i = static_cast<uint32_t>(std::clamp((longitude + kPi) / (2.0f * kPi) * CardHair::kLongitudes, 0.0f, CardHair::kLongitudes - 1.0f));
			const auto j = static_cast<uint32_t>(std::clamp((latitude + 0.5f * kPi) / kPi * CardHair::kLatitudes, 0.0f, CardHair::kLatitudes - 1.0f));
			return j * CardHair::kLongitudes + i;
		}

		/** Walk forwards along the corrected polyline at fixed chord lengths. A nearby target
		 * cannot turn the strand backwards when the preceding point has already passed it. */
		void Relengthen(Vec3* io_points, const Vec3* a_targets, const float* a_segments, uint32_t a_count)
		{
			uint32_t next = 1;
			Vec3 cursor = a_targets[0];
			for (uint32_t k = 1; k < a_count; ++k) {
				const Vec3 previous = io_points[k - 1];
				const float length = a_segments[k];
				while (next + 1 < a_count && (a_targets[next] - previous).LengthSquared() < length * length) {
					cursor = a_targets[next++];
				}
				const Vec3 direction = NormalizedOr(a_targets[next] - cursor, NormalizedOr(a_targets[next] - a_targets[next - 1], Vec3(0.0f, 0.0f, -1.0f)));
				const Vec3 offset = cursor - previous;
				const float projection = offset.Dot(direction);
				const float step = -projection + std::sqrt(std::max(projection * projection + length * length - offset.LengthSquared(), 0.0f));
				cursor += direction * std::max(step, 0.0f);
				io_points[k] = cursor;
				// Past the end, continue along the final tangent rather than returning to the tip.
				if (next + 1 == a_count && (cursor - a_targets[next]).Dot(direction) >= 0.0f) {
					for (++k; k < a_count; ++k)
						io_points[k] = io_points[k - 1] + direction * a_segments[k];
					break;
				}
			}
		}

	}

	std::shared_ptr<const CardHair> MakeCardHair(std::vector<Vec3> a_points, const HeadShape& a_surface, const std::vector<Vec3>& a_held)
	{
		auto hair = std::make_shared<CardHair>();
		hair->centre = a_surface.centre;
		hair->volume.assign(CardHair::kLongitudes * CardHair::kLatitudes, -1.0f);
		for (const Vec3& p : a_points) {
			const Vec3 d = NormalizedOr(p - a_surface.centre, Vec3(0.0f, 0.0f, 1.0f));
			const float r = SurfaceRadius(a_surface, d);
			const float height = (p - a_surface.centre).Length() - r;
			if (r > 0.0f && height < kVolumeHeight) {
				float& most = hair->volume[VolumeBin(d)];
				most = std::max(most, height);
				if (height >= -0.5f) {
					Vec3 direction = d;
					hair->scalpPoints.push_back(ScalpRoot(a_surface, direction));
				}
			}
		}
		// Each direction the most of it and those round it, so none falls between the points.
		std::vector<float> spread(hair->volume.size(), -1.0f);
		for (int32_t j = 0; j < static_cast<int32_t>(CardHair::kLatitudes); ++j)
			for (int32_t i = 0; i < static_cast<int32_t>(CardHair::kLongitudes); ++i) {
				float& most = spread[static_cast<size_t>(j) * CardHair::kLongitudes + i];
				for (int32_t dj = -1; dj <= 1; ++dj) {
					const int32_t aj = j + dj;
					if (aj < 0 || aj >= static_cast<int32_t>(CardHair::kLatitudes))
						continue;
					for (int32_t di = -1; di <= 1; ++di) {
						const int32_t ai = (i + di + static_cast<int32_t>(CardHair::kLongitudes)) % static_cast<int32_t>(CardHair::kLongitudes);
						most = std::max(most, hair->volume[static_cast<size_t>(aj) * CardHair::kLongitudes + ai]);
					}
				}
			}
		hair->volume = std::move(spread);
		hair->scalpGrid.Build(hair->scalpPoints, kCardCell);
		for (const Vec3& p : a_held) {
			Vec3 direction = NormalizedOr(p - a_surface.centre, Vec3(0.0f, 0.0f, 1.0f));
			if ((p - a_surface.centre).Length() - SurfaceRadius(a_surface, direction) < kHeldHeight)
				hair->heldPoints.push_back(ScalpRoot(a_surface, direction));
		}
		if (!hair->heldPoints.empty())
			hair->heldGrid.Build(hair->heldPoints, kCardCell);
		hair->points = std::move(a_points);
		CellGrid& grid = hair->grid;
		grid.Build(hair->points, kCardCell);
		// Rings out from the cells holding points, breadth first over the 26 neighbours: a cell r out
		// lies at least (r - 1) cells from every point, so a search can start there or skip it.
		const size_t cells = static_cast<size_t>(grid.nx) * grid.ny * grid.nz;
		hair->rings.assign(hair->points.empty() ? 0 : cells, 255);
		std::vector<uint32_t> frontier, next;
		for (size_t c = 0; c < hair->rings.size(); ++c)
			if (grid.start[c + 1] > grid.start[c]) {
				hair->rings[c] = 0;
				frontier.push_back(static_cast<uint32_t>(c));
			}
		for (uint8_t ring = 1; ring < 255 && !frontier.empty(); ++ring) {
			next.clear();
			for (const uint32_t c : frontier) {
				const int32_t x = static_cast<int32_t>(c % grid.nx), y = static_cast<int32_t>(c / grid.nx % grid.ny), z = static_cast<int32_t>(c / (grid.nx * grid.ny));
				for (int32_t dz = -1; dz <= 1; ++dz)
					for (int32_t dy = -1; dy <= 1; ++dy)
						for (int32_t dx = -1; dx <= 1; ++dx) {
							const int32_t ax = x + dx, ay = y + dy, az = z + dz;
							if (ax < 0 || ay < 0 || az < 0 || ax >= grid.nx || ay >= grid.ny || az >= grid.nz)
								continue;
							uint8_t& r = hair->rings[static_cast<size_t>((az * grid.ny + ay) * grid.nx + ax)];
							if (r == 255) {
								r = ring;
								next.push_back(static_cast<uint32_t>((az * grid.ny + ay) * grid.nx + ax));
							}
						}
			}
			frontier.swap(next);
		}
		return hair;
	}

	Grower::Grower(Groom a_groom, HeadShape a_surface, uint32_t a_pointsPerStrand, const HeadShape* a_collider) :
		groom(std::move(a_groom)), surface(std::move(a_surface)), collider(a_collider ? *a_collider : surface),
		points(std::clamp(a_pointsPerStrand, 2u, Limits::kMaxPointsPerStrand))
	{
		const GroomSettings& settings = groom.settings;
		const float reach = Reach(surface);
		if (reach <= 0.0f)
			return;
		perSide = CellsPerSide(settings.density, reach);
		const float maxDistance = std::max(settings.maxGuideDistance, 0.05f);

		// The guides, resampled evenly to the strands' point count.
		guides.resize(groom.guides.size());
		std::vector<Vec3> roots(groom.guides.size());
		std::vector<float> arc;
		std::vector<Vec3> path;
		for (size_t g = 0; g < groom.guides.size(); ++g) {
			const auto& in = groom.guides[g].points;
			Prepared& out = guides[g];
			roots[g] = in.empty() ? surface.centre : in.front().position;
			if (in.size() < 2)
				continue;
			path.resize(in.size());
			for (size_t k = 0; k < in.size(); ++k)
				path[k] = in[k].position;
			ArcLengths(path.data(), path.size(), arc);
			Vec3 direction;
			const float r = Under(surface, path[0], direction);
			if (arc.back() < kMinLength || r <= 0.0f)
				continue;
			out.root = surface.centre + direction * r;
			out.normal = SurfaceNormal(surface, direction, r);
			out.length = arc.back();
			out.offsets.resize(points);
			out.features.resize(points);
			for (uint32_t k = 0; k < points; ++k) {
				const float s = out.length * static_cast<float>(k) / static_cast<float>(points - 1);
				out.features[k] = FeatureAt(in, arc, s);
				out.features[k].t = static_cast<float>(k) / static_cast<float>(points - 1);
				// Carried with its root onto the surface.
				out.offsets[k] = out.features[k].position - path[0];
			}
			out.offsets[0] = {};
			if (const auto& widths = groom.guides[g].widths; widths.size() == in.size()) {
				out.widths.resize(points);
				for (uint32_t k = 0; k < points; ++k)
					out.widths[k] = WidthAt(widths, arc, out.length * static_cast<float>(k) / static_cast<float>(points - 1));
			}
			out.valid = true;
			roots[g] = out.root;
		}
		guideGrid.Build(roots, 1.25f);

		// The coarse cells a guide's root is near enough to grow roots in.
		nearGuide.assign(6 * kCoarseCells * kCoarseCells, 0);
		const float coarse = 0.5f * kPi * reach / static_cast<float>(kCoarseCells) * 1.5f;  // over half a coarse cell's diagonal
		for (uint32_t face = 0; face < 6; ++face) {
			for (uint32_t i = 0; i < kCoarseCells; ++i) {
				for (uint32_t j = 0; j < kCoarseCells; ++j) {
					float solidAngle = 0.0f;
					const Vec3 d = CellDirection(kCoarseCells, face, i + 0.5f, j + 0.5f, solidAngle);
					const float r = SurfaceRadius(surface, d);
					const Vec3 p = surface.centre + d * (r > 0.0f ? r : reach);
					bool close = false;
					guideGrid.Query(p, maxDistance + coarse, [&](uint32_t g) {
						close = close || (guides[g].valid && (guides[g].root - p).Length() <= maxDistance + coarse);
					});
					nearGuide[(face * kCoarseCells + i) * kCoarseCells + j] = close ? 1 : 0;
				}
			}
		}

		ReserveRoots(reach);

		// Clumps, then sub-clumps within them: centres scattered like roots, clumpSize apart, wherever
		// hair grows, each shaped by the field.
		const auto scatter = [&](float a_size, uint32_t a_stream, std::vector<Centre>& o_centres, Grid& o_grid, bool a_sub) {
			const uint32_t side = CellsPerSide(1.0f / (a_size * a_size), reach);
			std::vector<Vec3> at;
			for (uint32_t row = 0; row < 6 * side; ++row) {
				for (uint32_t j = 0; j < side; ++j) {
					Root root;
					if (!CellRoot(surface, side, a_stream, settings.seed, 1.0f / (a_size * a_size), nullptr, CellKey(row, j), root))
						continue;
					Centre c;
					c.root = root.position;
					c.cell = root.cell;
					c.points.resize(points);
					const CellRandom random(a_stream, root.cell, settings.seed);
					float nearest = 0.0f;
					if (!Shape(root.position, root.normal, random.pull, c.points.data(), c.length, nearest, c.influence))
						continue;
					if (a_sub) {
						// Gathered into its clump as any strand is.
						if (const Centre* parent = NearestCentre(clumps, clumpGrid, c.root, 2.0f * settings.clumpSize, c.influence.main, Strand::kNone)) {
							c.parent = parent->cell;
							const float strength = std::clamp(settings.clumpStrength, 0.0f, 1.0f);
							for (uint32_t k = 1; k < points; ++k) {
								const float s = c.length * static_cast<float>(k) / static_cast<float>(points - 1);
								const Vec3 centre = EvenAt(parent->points.data(), points, parent->length, s);
								const float pull = strength * std::pow(std::clamp(s / std::max(parent->length, 1e-3f), 0.0f, 1.0f), std::max(settings.clumpProfile, 0.05f));
								c.points[k] = centre + (c.points[k] - centre) * (1.0f - pull);
							}
						}
					}
					at.push_back(c.root);
					o_centres.push_back(std::move(c));
				}
			}
			o_grid.Build(at, a_size);
		};
		if (settings.clumpStrength > 0.0f && settings.clumpSize > 0.05f) {
			scatter(settings.clumpSize, kClumpStream, clumps, clumpGrid, false);
			if (settings.subClumpStrength > 0.0f && settings.subClumpSize > 0.05f)
				scatter(settings.subClumpSize, kSubClumpStream, subClumps, subClumpGrid, true);
		}
	}

	float Grower::CardSupport(const Vec3& a_root) const
	{
		constexpr float reach = 0.6f;
		float distance = reach;
		groom.cards->scalpGrid.Query(a_root, reach, [&](uint32_t i) {
			distance = std::min(distance, (groom.cards->scalpPoints[i] - a_root).Length());
		});
		// Held hair covers its scalp: a lock lying over it springs from among it, not from a patch of
		// roots on top.
		bool covered = false;
		if (!groom.cards->heldPoints.empty())
			groom.cards->heldGrid.Query(a_root, reach, [&](uint32_t i) {
				covered = covered || (groom.cards->heldPoints[i] - a_root).Length() < std::min(distance + kHeldMargin, reach);
			});
		return covered ? 0.0f : 1.0f - SmoothBetween(0.3f, reach, distance);
	}

	// Rebinding separate locks onto the scalp can give hundreds of guides the
	// same root. A nearest-guide field then erases all but one of their tails.
	// Assign nearby cells in rounds before interpolating the rest. Use spare
	// cells only for crowded long locks, within the painted scalp footprint.
	void Grower::ReserveRoots(float a_reach)
	{
		if (!groom.cards || groom.cards->Empty() || guides.size() < 2 ||
			std::ranges::any_of(groom.guides, [](const Guide& g) { return g.cardGuide < 0; }))
			return;
		const float radius = std::min(2.0f, groom.settings.maxGuideDistance);
		if (radius < 0.05f)
			return;
		GrowingGrid grid(radius);
		struct Cell
		{
			uint32_t id;
			float keep;
			bool spare;
		};
		std::vector<Cell> roots;
		size_t ordinary = 0;
		for (uint32_t i = 0; i < Rows(); ++i) {
			for (uint32_t j = 0; j < perSide; ++j) {
				Root root;
				bool spare = false;
				if (!SampleRoot(CellKey(i, j), root, &spare))
					continue;
				if (OnScalp(NormalizedOr(root.position - surface.centre, root.normal)) && root.keep < CardSupport(root.position)) {
					grid.Insert(root.position, static_cast<uint32_t>(roots.size()));
					roots.push_back({ root.cell, root.keep, spare });
					if (!spare)
						++ordinary;
				}
			}
		}

		// Give the longest paths first choice. One pass per strand keeps a
		// dense cluster from exhausting its roots on its first few guides.
		std::vector<uint32_t> order(guides.size());
		std::iota(order.begin(), order.end(), 0u);
		std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return guides[a].length > guides[b].length; });
		const float maxDistance = groom.settings.maxGuideDistance;
		// Prefer ordinary cells, then distance, then stable cell ID. Bound the
		// scratch space retained per guide even at very high scalp density.
		using Candidate = std::tuple<bool, float, uint32_t>;
		constexpr size_t maxCandidates = 512;
		std::vector<std::vector<Candidate>> candidates(guides.size());
		std::vector<Candidate> nearby;
		for (uint32_t g : order) {
			const auto& guide = guides[g];
			if (!guide.valid)
				continue;
			const PartingTest partings(groom.partings, surface.centre, guide.root, kInfluence);
			nearby.clear();
			grid.Query(guide.root, radius, [&](const Vec3& p, uint32_t id, float d2) {
				const float support = 1.0f - SmoothBetween((1.0f - kRegionFade) * maxDistance, maxDistance, std::sqrt(d2));
				if (roots[id].keep < support && !partings.Across(p))
					nearby.emplace_back(roots[id].spare, d2, roots[id].id);
			});
			if (nearby.size() > maxCandidates) {
				std::nth_element(nearby.begin(), nearby.begin() + maxCandidates, nearby.end());
				nearby.resize(maxCandidates);
			}
			std::sort(nearby.rbegin(), nearby.rend());
			candidates[g] = nearby;
		}
		// Locks longer than a head diameter need more fibres to fill their
		// silhouette. Short layers still have the ordinary field above them.
		constexpr uint32_t longQuota = 24, shortQuota = 2;
		size_t spareBudget = ordinary / 8;
		for (uint32_t pass = 0; pass < longQuota; ++pass) {
			for (uint32_t g : order) {
				const bool longLock = guides[g].length >= a_reach * 2.0f;
				if (!longLock && pass >= shortQuota)
					break;
				auto& cells = candidates[g];
				while (!cells.empty()) {
					const auto [spare, distance, cell] = cells.back();
					if (spare && (!longLock || pass >= longQuota / 2 || !spareBudget))
						break;
					cells.pop_back();
					if (reserved.emplace(cell, g).second) {
						if (spare)
							--spareBudget;
						break;
					}
				}
			}
		}
	}

	bool Grower::Shape(const Vec3& a_root, const Vec3& a_normal, float a_pull, Vec3* o_points, float& o_length, float& o_nearest, Influence& o_influence,
		float* o_fromCards, uint32_t a_reserved) const
	{
		const float maxDistance = std::max(groom.settings.maxGuideDistance, 0.05f);
		// The guides nearest the root, nearest first (ties: the lower index), those across a
		// parting from it left out; looked for further out only until there are enough.
		std::array<std::pair<float, uint32_t>, 64> found;
		size_t count = 0;
		const PartingTest partings(groom.partings, surface.centre, a_root, kInfluence);
		for (const float radius : kQueries) {
			if (a_reserved != Strand::kNone) {
				found[count++] = { (guides[a_reserved].root - a_root).LengthSquared(), a_reserved };
				break;
			}
			count = 0;
			guideGrid.Query(a_root, radius, [&](uint32_t g) {
				if (!guides[g].valid)
					return;
				const float d2 = (guides[g].root - a_root).LengthSquared();
				if (d2 > radius * radius)
					return;
				if (count < found.size()) {
					found[count++] = { d2, g };
				} else if (auto farthest = std::max_element(found.begin(), found.end()); std::pair(d2, g) < *farthest) {
					*farthest = { d2, g };
				}
			});
			std::sort(found.begin(), found.begin() + count);
			size_t keep = 0;
			for (size_t i = 0; i < count && keep <= kNeighbours; ++i)
				if (partings.Empty() || !partings.Across(guides[found[i].second].root))
					found[keep++] = found[i];
			count = keep;
			if (count > kNeighbours)
				break;
		}
		if (count == 0 || found[0].first > maxDistance * maxDistance)
			return false;
		// Unreserved roots belong to the nearest guide.
		const uint32_t owner = found[0].second;
		o_nearest = std::sqrt(found[0].first);

		// A guide carried to the root and turned with the surface near it; o_start: where along
		// the guide it starts. Card-made hair starts at its own scalp root, then joins the source
		// guide in space; hand-styled guides keep transport.
		const auto carry = [&](uint32_t a_guide, Vec3* o_curve, float& o_start) {
			const Prepared& g = guides[a_guide];
			const bool cardMade = groom.cards && groom.guides[a_guide].cardGuide >= 0;
			float start = 0.0f;
			if (cardMade) {
				// A scattered root along the flow starts there, not at the guide's first point.
				// Pulling it back to that point over a fixed short distance makes a reverse bend.
				float nearestPhase = (g.root - a_root).LengthSquared();
				const float step = g.length / static_cast<float>(points - 1);
				for (uint32_t k = 0; k + 1 < points; ++k) {
					const Vec3 a = g.root + g.offsets[k], ab = g.offsets[k + 1] - g.offsets[k];
					const float t = ab.LengthSquared() > 1e-12f ? std::clamp((a_root - a).Dot(ab) / ab.LengthSquared(), 0.0f, 1.0f) : 0.0f;
					const Vec3 p = a + ab * t;
					Vec3 direction;
					const float r = Under(surface, p, direction);
					if (r <= 0.0f || !OnScalp(direction) || (p - surface.centre).Length() - r > kOnSurface)
						break;
					if (const float distance = (p - a_root).LengthSquared(); distance < nearestPhase) {
						nearestPhase = distance;
						start = std::min((static_cast<float>(k) + t) * step, std::max(g.length - kMinLength, 0.0f));
					}
				}
			}
			const float ownLength = g.length - start;
			const Turn turn(g.normal, a_normal);
			const Vec3 anchor = g.root + EvenAt(g.offsets.data(), points, g.length, start);
			const Vec3 firstWay = NormalizedOr(EvenAt(g.offsets.data(), points, g.length, start + 0.1f) - EvenAt(g.offsets.data(), points, g.length, start), g.normal);
			const Vec3 across = NormalizedOr(firstWay.Cross(g.normal), AnyPerpendicular(firstWay));
			// The root's place in the guide's lock: across it as at the root, and, for the way along
			// the flow (taken up by starting further along the guide), under or over the guide's hair,
			// so the lock has depth and not only width; no deeper than a layer, which would be one of its own.
			const Vec3 outward = NormalizedOr(across.Cross(firstWay), g.normal);
			const float flow = start > 0.0f ? start : std::min((a_root - g.root).Dot(firstWay), 0.0f);
			Vec3 spread = across * (a_root - anchor).Dot(across) - outward * std::clamp(kLockDepth * flow, -kLayerGap, kLayerGap);
			// Where the root lies across the lock, -1 to 1: it keeps that place as the lock widens
			// and narrows with the card.
			const auto widthAt = [&](float a_s) {
				const float x = std::clamp(a_s / std::max(g.length, 1e-6f), 0.0f, 1.0f) * static_cast<float>(points - 1);
				const uint32_t k = std::min(static_cast<uint32_t>(x), points - 2);
				return Between(g.widths[k], g.widths[k + 1], x - static_cast<float>(k));
			};
			const bool wide = cardMade && !g.widths.empty();
			float place = 0.0f;
			Vec3 depth;
			if (wide) {
				const Guide::Width at = widthAt(start);
				const float side = (a_root - anchor).Dot(at.across);
				const float reach = std::max(side < 0.0f ? at.left : at.right, kRootShare * groom.settings.guideSpacing);
				// Roots borrowed from round about for a lock wider than its roots lie anywhere in it.
				place = a_reserved != Strand::kNone && std::abs(side) > reach ? 2.0f * RootRandom(a_root) - 1.0f : std::clamp(side / reach, -1.0f, 1.0f);
				depth = spread - across * spread.Dot(across);
			} else if (a_reserved != Strand::kNone) {
				spread *= kLayerGap / std::max(kLayerGap, spread.Length());
			}
			// Its depth in the lock turns with the guide from point to point: from the root's direction
			// straight to a point's, hair rising off its root to hang back down has no one way to turn.
			Vec3 carried = wide ? depth : spread, before = firstWay;
			// A root ahead of its guide's start (a guide off the surface there has no point beside it to
			// start from) joins it far enough on that the hair never runs back to do so.
			const float joined = cardMade ? std::max(kTurnFar, kTurnNear + kJoinSlope * (a_root - anchor).Dot(firstWay)) : kTurnFar;
			for (uint32_t k = 0; k < points; ++k) {
				const float along = ownLength * static_cast<float>(k) / static_cast<float>(points - 1);
				const Vec3 o = cardMade ? g.root + EvenAt(g.offsets.data(), points, g.length, start + along) - anchor : g.offsets[k];
				const float settle = SmoothBetween(kTurnNear, joined, along);
				// Translating a card-made guide's entire length by the root offset widens the curtain
				// and carries the front locks across the face.
				const Vec3 way = NormalizedOr(EvenAt(g.offsets.data(), points, g.length, start + along + 0.1f) - EvenAt(g.offsets.data(), points, g.length, start + along - 0.1f), before);
				carried = Turn(before, way).Apply(carried);
				before = way;
				Vec3 rootOffset;
				if (wide) {
					const Guide::Width at = widthAt(start + along);
					rootOffset = (anchor - a_root + at.across * (place * (place < 0.0f ? at.left : at.right)) + carried) * settle;
				} else if (cardMade) {
					rootOffset = (anchor - a_root + carried) * settle;
				}
				o_curve[k] = Vec3::Lerp(turn.Apply(o), o, settle) + rootOffset;
			}
			o_start = start;
			return ownLength;
		};

		// The field: the owner and the neighbours running alike with it (not a layer over or under
		// it), blended with weights falling to nothing at the next guide out (Franke and Little's),
		// so a guide's own root has its shape exactly and the hair between guides lies between them.
		// Unlike guides never blend: hair at a parting or a layer's edge keeps to its own side.
		const size_t n = std::min<size_t>(count, kNeighbours);
		const float h = count > kNeighbours ? std::sqrt(found[kNeighbours].first) : std::sqrt(found[count - 1].first) * 1.5f + 0.5f;
		const Prepared& own = guides[owner];
		std::array<Vec3, Limits::kMaxPointsPerStrand> curve, ownCurve;
		float total = 0.0f, length = 0.0f, ownLength = 0.0f, fromCards = 0.0f;
		o_influence = {};
		o_influence.main = owner;
		for (uint32_t k = 0; k < points; ++k)
			o_points[k] = {};
		for (size_t i = 0; i < n; ++i) {
			const uint32_t gi = found[i].second;
			const Prepared& g = guides[gi];
			// Every neighbour looked at: an edit can make one that runs unlike run alike.
			o_influence.guides[o_influence.count++] = gi;
			if (i > 0 && (!Alike(g.offsets.data(), g.length, own.offsets.data(), own.length, points) || Layered(g.offsets.data(), g.length, own.offsets.data(), own.length, points)))
				continue;
			const float d = std::max(std::sqrt(found[i].first), 1e-3f);
			const float w = std::max(h - d, 0.0f) / (h * d);
			const float weight = w * w + (i == 0 ? 1e-12f : 0.0f);
			if (weight <= 0.0f)
				continue;
			float start = 0.0f;
			const float l = carry(gi, curve.data(), start);
			if (i == 0) {
				std::copy_n(curve.begin(), points, ownCurve.begin());
				ownLength = l;
				o_influence.mainStart = start;
			}
			for (uint32_t k = 0; k < points; ++k)
				o_points[k] += curve[k] * weight;
			length += l * weight;
			fromCards += groom.guides[gi].cardGuide >= 0 ? weight : 0.0f;
			total += weight;
		}
		length /= total;
		fromCards /= total;
		// Drawn towards its own guide's shape, each strand by a share of its own: the hair of a guide
		// follows it as its lock, with no seam where the next guide's begins, no two strands exactly
		// alike, and the lock as wide as its roots (drawn onto the guide's line, it would narrow).
		const float pull = std::clamp(kGuidePull + kGuidePullSpread * (2.0f * a_pull - 1.0f), 0.0f, 1.0f);
		for (uint32_t k = 0; k < points; ++k)
			o_points[k] = Vec3::Lerp(o_points[k] / total, ownCurve[k], pull);
		length = std::lerp(length, ownLength, pull);
		fromCards = std::lerp(fromCards, groom.guides[owner].cardGuide >= 0 ? 1.0f : 0.0f, pull);
		// Rejoining a source lock changes the distance from a scattered root to its tip.
		std::array<Vec3, Limits::kMaxPointsPerStrand> targets;
		std::array<float, Limits::kMaxPointsPerStrand> segments;
		for (uint32_t k = 0; k < points; ++k)
			targets[k] = a_root + o_points[k];
		o_points[0] = a_root;
		if (groom.cards && fromCards > 0.0f) {
			segments[0] = 0.0f;
			for (uint32_t k = 1; k < points; ++k)
				segments[k] = segments[k - 1] + (targets[k] - targets[k - 1]).Length();
			length = std::lerp(length, segments[points - 1], fromCards);
		}
		const float segment = length / static_cast<float>(points - 1);
		if (groom.cards && fromCards == 1.0f) {
			// A fixed chord can step over an entire tight curl and continue far
			// past the tip. Sample the actual path, including its last point.
			uint32_t j = 1;
			for (uint32_t k = 1; k + 1 < points; ++k) {
				const float s = segment * static_cast<float>(k);
				while (j + 1 < points && segments[j] < s)
					++j;
				const float span = segments[j] - segments[j - 1];
				const float f = span > 1e-8f ? std::clamp((s - segments[j - 1]) / span, 0.0f, 1.0f) : 0.0f;
				o_points[k] = Vec3::Lerp(targets[j - 1], targets[j], f);
			}
			o_points[points - 1] = targets[points - 1];
		} else {
			std::fill_n(segments.begin(), points, segment);
			Relengthen(o_points, targets.data(), segments.data(), points);
		}
		o_length = length;
		if (o_fromCards)
			*o_fromCards = fromCards;
		return true;
	}

	const Grower::Centre* Grower::NearestCentre(const std::vector<Centre>& a_centres, const Grid& a_grid, const Vec3& a_root, float a_radius,
		uint32_t a_owner, uint32_t a_parent) const
	{
		const Centre* best = nullptr;
		float distance = a_radius * a_radius;
		a_grid.Query(a_root, a_radius, [&](uint32_t i) {
			const Centre& c = a_centres[i];
			if (c.influence.main != a_owner || (a_parent != Strand::kNone && c.parent != a_parent))
				return;
			const float d2 = (c.root - a_root).LengthSquared();
			if (d2 < distance || (d2 == distance && (!best || c.cell < best->cell))) {
				distance = d2;
				best = &c;
			}
		});
		return best;
	}

	void Grower::Roots(uint32_t a_row, std::vector<Root>& o_roots) const
	{
		o_roots.clear();
		if (a_row >= Rows())
			return;
		for (uint32_t j = 0; j < perSide; ++j) {
			Root root;
			if (RootOf(CellKey(a_row, j), root))
				o_roots.push_back(root);
		}
	}

	bool Grower::RootOf(uint32_t a_cell, Root& o_root) const
	{
		return SampleRoot(a_cell, o_root);
	}

	bool Grower::SampleRoot(uint32_t a_cell, Root& o_root, bool* o_spare) const
	{
		const uint32_t row = a_cell >> 14, j = a_cell & 0x3FFFu;
		if (row >= Rows() || j >= perSide)
			return false;
		const uint32_t face = row / perSide, i = row % perSide;
		if (!nearGuide[(face * kCoarseCells + i * kCoarseCells / perSide) * kCoarseCells + j * kCoarseCells / perSide])
			return false;
		if (CellRoot(surface, perSide, kRootStream, groom.settings.seed, groom.settings.density, &groom.densityMask, a_cell, o_root)) {
			if (o_spare)
				*o_spare = false;
			return true;
		}
		// The reservation pass can inspect unused cells at higher local density.
		// On regrowth only a successful reservation may activate such a cell.
		if (o_spare)
			*o_spare = true;
		else if (!reserved.contains(a_cell))
			return false;
		return CellRoot(surface, perSide, kRootStream, groom.settings.seed, groom.settings.density * 3.0f, &groom.densityMask, a_cell, o_root);
	}

	bool Grower::Influences(const Root& a_root, Influence& o_influence) const
	{
		std::array<StrandPoint, Limits::kMaxPointsPerStrand> unusedPoints;
		Strand unused;
		return Grow(a_root, unusedPoints.data(), unused, &o_influence);
	}

	bool Grower::Grow(const Root& a_root, StrandPoint* o_points, Strand& o_strand, Influence* o_influence) const
	{
		const GroomSettings& settings = groom.settings;
		const CellRandom random(kRootStream, a_root.cell, settings.seed);
		std::array<Vec3, Limits::kMaxPointsPerStrand> base, own;
		float length = 0.0f, nearest = 0.0f;
		Influence influence;
		float fromCards = 0.0f;
		const auto it = reserved.find(a_root.cell);
		const auto owner = it == reserved.end() ? Strand::kNone : it->second;
		if (!Shape(a_root.position, a_root.normal, random.pull, base.data(), length, nearest, influence, &fromCards, owner))
			return false;
		// Only near a guide, thinning out over the last stretch.
		const float maxDistance = std::max(settings.maxGuideDistance, 0.05f);
		if (a_root.keep >= 1.0f - SmoothBetween((1.0f - kRegionFade) * maxDistance, maxDistance, nearest))
			return false;
		// A guide's reach is interpolation support, not permission to grow past the source
		// hairline. Painted cards near the scalp bound card-made roots; edited guides are free.
		if (groom.cards && !groom.cards->Empty() && fromCards > 0.0f) {
			if (!OnScalp(NormalizedOr(a_root.position - surface.centre, a_root.normal)) && a_root.keep < fromCards)
				return false;
			if (a_root.keep >= std::lerp(1.0f, CardSupport(a_root.position), fromCards))
				return false;
		}

		// Length: the mask, and a random share short, by trimming.
		const float mask = groom.lengthMask ? std::clamp(groom.lengthMask(a_root.position), 0.0f, 2.0f) : 1.0f;
		// Retain the ends of painted locks. The variation control still sets
		// the maximum trim, with most fibres ending near their source tip.
		const float trim = std::lerp(random.length, random.length * random.length * random.length, fromCards);
		const float ownLength = std::max(kMinLength, length * mask * (1.0f - std::clamp(settings.lengthVariation, 0.0f, 1.0f) * trim));
		const uint32_t n = points;
		for (uint32_t k = 0; k < n; ++k)
			own[k] = EvenAt(base.data(), n, length, ownLength * static_cast<float>(k) / static_cast<float>(n - 1));
		// Mask scales past the guides' length carry on straight.
		if (ownLength > length) {
			const Vec3 tip = base[n - 1], way = NormalizedOr(base[n - 1] - base[n - 2], a_root.normal);
			for (uint32_t k = 0; k < n; ++k) {
				const float s = ownLength * static_cast<float>(k) / static_cast<float>(n - 1);
				if (s > length)
					own[k] = tip + way * (s - length);
			}
		}

		// Towards a clump with the same guide owner, then its sub-clump.
		const auto gather = [&](const Centre& a_c, float a_strength, float a_twist) {
			for (uint32_t k = 1; k < n; ++k) {
				const float s = ownLength * static_cast<float>(k) / static_cast<float>(n - 1);
				const Vec3 centre = EvenAt(a_c.points.data(), n, a_c.length, s);
				Vec3 offset = own[k] - centre;
				if (a_twist != 0.0f) {
					const Vec3 tangent = NormalizedOr(EvenAt(a_c.points.data(), n, a_c.length, s + 0.1f) - EvenAt(a_c.points.data(), n, a_c.length, s - 0.1f), a_root.normal);
					const float angle = 2.0f * kPi * a_twist * s;
					offset = Rotate(offset, tangent, std::cos(angle), std::sin(angle));
				}
				const float pull = a_strength * std::pow(std::clamp(s / std::max(a_c.length, 1e-3f), 0.0f, 1.0f), std::max(settings.clumpProfile, 0.05f));
				own[k] = centre + offset * (1.0f - pull);
			}
		};
		const Centre* clump = nullptr;
		if (!clumps.empty()) {
			clump = NearestCentre(clumps, clumpGrid, a_root.position, 2.0f * settings.clumpSize, influence.main, Strand::kNone);
			if (clump) {
				influence.clump = clump->cell;
				gather(*clump, std::clamp(settings.clumpStrength, 0.0f, 1.0f), settings.twist);
				if (!subClumps.empty()) {
					if (const Centre* sub = NearestCentre(subClumps, subClumpGrid, a_root.position, 2.0f * settings.subClumpSize, influence.main, clump->cell)) {
						influence.subClump = sub->cell;
						gather(*sub, std::clamp(settings.subClumpStrength, 0.0f, 1.0f), 0.0f);
					}
				}
			}
		}

		// Frizz and flyaways, in a frame carried along the strand.
		const bool flyaway = random.flyaway < settings.flyaways;
		const float frizzAmount = std::max(settings.frizz, 0.0f);
		if (frizzAmount > 0.0f || flyaway) {
			Vec3 tangent = NormalizedOr(own[1] - own[0], a_root.normal);
			Vec3 normal = NormalizedOr(a_root.normal - tangent * a_root.normal.Dot(tangent), AnyPerpendicular(tangent));
			std::array<Vec3, Limits::kMaxPointsPerStrand> moved;
			moved[0] = own[0];
			for (uint32_t k = 1; k < n; ++k) {
				const Vec3 next = NormalizedOr(own[std::min(k + 1, n - 1)] - own[k - 1], tangent);
				normal = Turn(tangent, next).Apply(normal);
				tangent = next;
				normal = NormalizedOr(normal - tangent * normal.Dot(tangent), AnyPerpendicular(tangent));
				const Vec3 binormal = tangent.Cross(normal);
				const float t = static_cast<float>(k) / static_cast<float>(n - 1);
				const float s = ownLength * t;
				const float frizz = frizzAmount * t * t + (flyaway ? 0.25f * t : 0.0f);
				Vec3 offset;
				if (frizz > 0.0f) {
					const Vec3 noise = Noise3(s * 1.5f, random.frizz);
					offset += (normal * noise.x + binormal * noise.y + tangent * (0.5f * noise.z)) * frizz;
				}
				if (flyaway)
					offset += normal * (0.35f * t * t);
				moved[k] = own[k] + offset;
			}
			std::copy_n(moved.begin(), n, own.begin());
		}
		if (settings.keepOutside)
			KeepOutside(own.data(), n, collider, std::max(settings.clearance, 0.0f), groom.cards && fromCards > 0.0f);

		// Attributes from the assigned guide, at the same share of its remaining length.
		const Prepared& main = guides[influence.main];
		const Turn turn(main.normal, a_root.normal);
		float arc = 0.0f;
		for (uint32_t k = 0; k < n; ++k) {
			if (k > 0)
				arc += (own[k] - own[k - 1]).Length();
			const float t = static_cast<float>(k) / static_cast<float>(n - 1);
			const float sourceAlong = influence.mainStart + (main.length - influence.mainStart) * t;
			const float at = sourceAlong / std::max(main.length, 1e-5f) * static_cast<float>(n - 1);
			const uint32_t j = std::min(static_cast<uint32_t>(at), n - 2);
			const float f = at - static_cast<float>(j);
			StrandPoint from = main.features[f < 0.5f ? j : j + 1];
			from.uv = main.features[j].uv + (main.features[j + 1].uv - main.features[j].uv) * f;
			from.normal = NormalizedOr(Vec3::Lerp(main.features[j].normal, main.features[j + 1].normal, f), from.normal);
			StrandPoint& p = o_points[k];
			p = from;
			p.position = own[k];
			p.t = t;
			p.normal = NormalizedOr(Vec3::Lerp(turn.Apply(from.normal), from.normal, SmoothBetween(kTurnNear, kTurnFar, main.length * t)), from.normal);
			// Across the guide's line in the texture, a little, so strands do not all read one line of it.
			const Vec2 along = main.features[j + 1].uv - main.features[j].uv;
			const float l = along.Length();
			if (l > 1e-6f)
				p.uv += Vec2(-along.y / l, along.x / l) * (random.uvJitter * kUVJitter);
		}
		o_strand = {};
		o_strand.length = std::max(arc, kMinLength);
		o_strand.random = random.random;
		o_strand.clumpRandom = Hash01((clump ? clump->cell : a_root.cell) ^ settings.seed);
		o_strand.cardGuide = groom.guides[influence.main].cardGuide >= 0 ? static_cast<uint32_t>(groom.guides[influence.main].cardGuide) : 0u;
		o_strand.scalpRooted = true;
		o_strand.cell = a_root.cell;
		o_strand.groomGuide = influence.main;
		if (o_influence)
			*o_influence = influence;
		return true;
	}

	void Grower::GrowRow(uint32_t a_row, std::vector<StrandPoint>& o_points, std::vector<Strand>& o_strands) const
	{
		std::vector<Root> roots;
		Roots(a_row, roots);
		std::array<StrandPoint, Limits::kMaxPointsPerStrand> strandPoints;
		for (const Root& root : roots) {
			Strand strand;
			if (!Grow(root, strandPoints.data(), strand))
				continue;
			o_points.insert(o_points.end(), strandPoints.begin(), strandPoints.begin() + points);
			o_strands.push_back(strand);
		}
	}

	void Grower::GrowAll(std::vector<StrandPoint>& o_points, std::vector<Strand>& o_strands) const
	{
		for (uint32_t row = 0; row < Rows(); ++row)
			GrowRow(row, o_points, o_strands);
	}

	void Grower::Clumps(bool a_subClump, std::vector<ClumpInfo>& o_clumps) const
	{
		o_clumps.clear();
		// Scattered row by row, so in cell order.
		for (const Centre& c : a_subClump ? subClumps : clumps)
			o_clumps.push_back({ c.cell, c.root, c.parent, c.influence });
	}

	// ---- MakeGuides ----

	void MakeGuides(const std::vector<Guide>& a_cardGuides, const HeadShape& a_surface, const GroomSettings& a_settings, std::vector<Guide>& o_guides,
		std::vector<PartingLine>& o_partings, const HeadShape* a_collider)
	{
		o_guides.clear();
		o_partings.clear();
		const HeadShape& collider = a_collider ? *a_collider : a_surface;
		const uint32_t m = std::clamp(a_settings.guidePoints, 4u, Limits::kMaxPointsPerStrand);
		const float spacing = std::max(a_settings.guideSpacing, 0.1f);
		const float maxDistance = std::max(a_settings.maxGuideDistance, 0.05f);

		// The cards' hair where it lies on the surface: every card guide's root, and again every
		// kSampleStep along the stretch it lies on the surface (hair rooted under the card carries
		// on as the card does), each shaped as the card guide from there.
		struct Sample
		{
			Vec3 root, normal;
			float length = 0.0f;
			std::vector<StrandPoint> points;   // m, evenly spaced, the first on the surface
			std::vector<Vec3> offsets;         // those points from the root
			std::vector<Guide::Width> widths;  // the lock's at those points, if the card guide has them
			int32_t cardGuide = -1;
		};
		std::vector<Sample> samples;
		std::vector<float> arc;
		std::vector<Vec3> path;
		for (const Guide& card : a_cardGuides) {
			if (card.points.size() < 2)
				continue;
			path.resize(card.points.size());
			for (size_t k = 0; k < path.size(); ++k)
				path[k] = card.points[k].position;
			ArcLengths(path.data(), path.size(), arc);
			const float total = arc.back();
			if (total < kMinLength)
				continue;
			float run = 0.0f;
			for (size_t k = 0; k < path.size(); ++k) {
				Vec3 d;
				const float r = Under(a_surface, path[k], d);
				if (r <= 0.0f || !OnScalp(d) || (path[k] - a_surface.centre).Length() - r > kOnSurface)
					break;
				run = arc[k];
			}
			run = std::min(run, kMaxStretch * total);
			for (float start = 0.0f; start <= run + 1e-4f; start += kSampleStep) {
				Sample sample;
				sample.cardGuide = card.cardGuide;
				const StrandPoint from = FeatureAt(card.points, arc, start);
				Vec3 direction;
				const float r = Under(a_surface, from.position, direction);
				sample.length = total - start;
				if (r <= 0.0f || sample.length < kMinLength)
					break;
				sample.root = ScalpRoot(a_surface, direction);
				sample.normal = SurfaceNormal(a_surface, direction, SurfaceRadius(a_surface, direction));
				// From the root on the surface under the card guide, easing onto it.
				const Vec3 correction = sample.root - from.position;
				const float blend = std::min(kRootBlend, 0.3f * sample.length);
				sample.points.resize(m);
				for (uint32_t k = 0; k < m; ++k) {
					const float s = sample.length * static_cast<float>(k) / static_cast<float>(m - 1);
					StrandPoint p = FeatureAt(card.points, arc, start + s);
					p.position += correction * (1.0f - Smoothstep(blend > 1e-4f ? s / blend : 1.0f));
					p.t = static_cast<float>(k) / static_cast<float>(m - 1);
					sample.points[k] = p;
				}
				sample.points[0].position = sample.root;
				if (card.widths.size() == card.points.size()) {
					sample.widths.resize(m);
					for (uint32_t k = 0; k < m; ++k)
						sample.widths[k] = WidthAt(card.widths, arc, start + sample.length * static_cast<float>(k) / static_cast<float>(m - 1));
				}
				sample.offsets.resize(m);
				for (uint32_t k = 0; k < m; ++k)
					sample.offsets[k] = sample.points[k].position - sample.root;
				samples.push_back(std::move(sample));
			}
		}
		if (samples.empty())
			return;
		GrowingGrid sampleGrid(1.0f);
		for (uint32_t i = 0; i < samples.size(); ++i)
			sampleGrid.Insert(samples[i].root, i);

		// How far a sample's hair lies from another's: from points along it to the nearest point of
		// the other's, the most in all and the most over or under it (along the other's cards'
		// normal). Hair rooted under a card further along it lies on the card's own hair; hair beside
		// it lies across from it, not over it. Near the root too: a layer standing off the hair
		// under it (as at a parting) comes together with it further down.
		struct Gap
		{
			float distance = 0.0f;
			float depth = 0.0f;
		};
		const auto gap = [&](const Sample& a_a, const Sample& a_b) {
			Gap most;
			for (const float f : { 0.1f, 0.2f, 0.3f, 0.5f, 0.75f, 1.0f }) {
				const Vec3 q = a_b.points[std::min(static_cast<uint32_t>(std::lround(f * static_cast<float>(m - 1))), m - 1)].position;
				float best = FLT_MAX;
				Vec3 d, normal;
				bool beside = false;  // nearest along it, not before its root or past its tip
				for (uint32_t k = 0; k + 1 < m; ++k) {
					const Vec3 a = a_a.points[k].position, ab = a_a.points[k + 1].position - a;
					const float l2 = ab.LengthSquared();
					const float along = l2 > 1e-12f ? (q - a).Dot(ab) / l2 : 0.0f;
					const float t = std::clamp(along, 0.0f, 1.0f);
					const Vec3 e = q - (a + ab * t);
					if (const float e2 = e.LengthSquared(); e2 < best) {
						best = e2;
						d = e;
						normal = a_a.points[t < 0.5f ? k : k + 1].normal;
						beside = (k > 0 || along >= 0.0f) && (k + 2 < m || along <= 1.0f);
					}
				}
				most.distance = std::max(most.distance, std::sqrt(best));
				// Over or under it only beside it: hair beyond its root lies ahead of it, not over it.
				if (beside)
					most.depth = std::max(most.depth, std::abs(d.Dot(normal)));
			}
			return most;
		};
		// The same hair, one guide standing for both: hair lying on the other's (rooted under a card,
		// further along it: its shape from its root differs, the card turning sooner), or running
		// alike and neither lying over the other (the next card along). A layer over or under
		// other hair (an under-layer hanging inside the hair over it) runs alike and blends, but
		// needs guides of its own for its hair to grow.
		// Whether b is a's hair further along: past where it eases onto its card, beside a's hair (not
		// over or under it), and from there running as a's does from the same point (a sample further
		// along the next card along; from their roots the two run differently, b turning sooner).
		const auto further = [&](const Sample& a_a, const Sample& a_b) {
			const float from = std::min(kRootBlend, 0.3f * a_b.length);
			const Vec3 q = a_b.root + EvenAt(a_b.offsets.data(), m, a_b.length, from);
			const float step = a_a.length / static_cast<float>(m - 1);
			float best = FLT_MAX, at = 0.0f;
			Vec3 d, normal;
			bool beside = false;
			for (uint32_t k = 0; k + 1 < m; ++k) {
				const Vec3 p = a_a.points[k].position, pq = a_a.points[k + 1].position - p;
				const float l2 = pq.LengthSquared();
				const float along = l2 > 1e-12f ? (q - p).Dot(pq) / l2 : 0.0f;
				const float t = std::clamp(along, 0.0f, 1.0f);
				const Vec3 e = q - (p + pq * t);
				if (const float e2 = e.LengthSquared(); e2 < best) {
					best = e2;
					d = e;
					at = (static_cast<float>(k) + t) * step;
					normal = a_a.points[t < 0.5f ? k : k + 1].normal;
					beside = (k > 0 || along >= 0.0f) && (k + 2 < m || along <= 1.0f);
				}
			}
			if (!beside || at <= from + 1e-3f || std::sqrt(best) > spacing || std::abs(d.Dot(normal)) > kLayerGap)
				return false;
			const float rest = a_a.length - at, own = a_b.length - from;
			if (std::abs(rest - own) > kAlikeShape * std::max(rest, own))
				return false;
			const float common = std::min(rest, own);
			const float limit = kAlikeShape * std::max(common, 1.0f);
			const Vec3 fromA = EvenAt(a_a.offsets.data(), m, a_a.length, at), fromB = EvenAt(a_b.offsets.data(), m, a_b.length, from);
			for (const float f : { 0.15f, 0.4f, 0.7f, 1.0f })
				if (((EvenAt(a_a.offsets.data(), m, a_a.length, at + f * common) - fromA) - (EvenAt(a_b.offsets.data(), m, a_b.length, from + f * common) - fromB)).LengthSquared() > limit * limit)
					return false;
			return true;
		};
		const auto same = [&](const Sample& a_a, const Sample& a_b) {
			// Similar root-relative shapes can still end at different locks/layers. Rebinding
			// their roots onto one scalp edge must not erase those distinct source tips.
			// Root spacing controls scalp density. Along the length a single guide
			// represents only half that pitch on either side. Test both the ends
			// and the intervening arcs so a loop returning to the same tip survives.
			const float reach = 0.5f * spacing;
			if ((a_a.points.back().position - a_b.points.back().position).LengthSquared() > reach * reach)
				return false;
			const Gap ab = gap(a_a, a_b), ba = gap(a_b, a_a);
			if (std::min(ab.distance, ba.distance) > reach)
				return false;
			if (ab.distance <= kOnHair || ba.distance <= kOnHair || further(a_a, a_b) || further(a_b, a_a))
				return true;
			// Either way round: a sample further along a card lies on the hair of one nearer its
			// root, not the other way (that one's root part lies under the card, off the other's hair).
			return Alike(a_a.offsets.data(), a_a.length, a_b.offsets.data(), a_b.length, m) && std::min(ab.depth, ba.depth) <= kLayerGap;
		};
		// Whether the cards' hair surrounds a sample: in every one of kSectors directions round it,
		// some lies at least a_inset away (and not too far beyond). Any hair: the other side of a
		// parting, or another layer, covers the scalp there, so the edge of the hair is not there.
		const auto surrounded = [&](const Sample& a_at, float a_inset) {
			if (a_inset <= 0.0f)
				return true;
			const Vec3 e1 = AnyPerpendicular(a_at.normal), e2 = a_at.normal.Cross(e1);
			uint32_t sectors = 0;
			sampleGrid.Query(a_at.root, a_inset + kSectorReach, [&](const Vec3& a_p, uint32_t, float a_d2) {
				if (a_d2 < 0.64f * a_inset * a_inset)
					return;
				const Vec3 v = a_p - a_at.root;
				const float angle = std::atan2(v.Dot(e2), v.Dot(e1));
				const auto sector = std::min(static_cast<uint32_t>((angle + kPi) / (2.0f * kPi) * kSectors), kSectors - 1);
				if (sectors & (1u << sector))
					return;
				sectors |= 1u << sector;
			});
			return sectors == (1u << kSectors) - 1;
		};

		// Guide roots, Poisson-disc sampled from the samples in an order of their own (keyed by where
		// they lie), spaced apart from the guides of the same hair (each layer has guides of its own):
		// first only where the cards' hair surrounds them far enough
		// out that the hair grown from them is at full density to the cards' edge, so the hairline
		// stays where the cards put it; then, where hair is still far from any guide running like
		// it (a lock narrower than that, a tuft, a row of roots along a hairline), less far
		// inside, then anywhere.
		std::vector<uint32_t> order(samples.size());
		std::iota(order.begin(), order.end(), 0u);
		std::vector<uint32_t> keys(samples.size());
		for (uint32_t i = 0; i < samples.size(); ++i) {
			uint32_t key = 0x2545F491u;
			for (int c = 0; c < 3; ++c)
				key = Mix(key ^ static_cast<uint32_t>(static_cast<int32_t>(std::lround(samples[i].root[c] * 100.0f))));
			keys[i] = Mix(key ^ a_settings.seed);
		}
		std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return keys[a] != keys[b] ? keys[a] < keys[b] : a < b; });
		// No guide from a fragment of longer hair beside it (a piece traced between gaps in the
		// texture, the end of a lock): a layer of its own, it would grow stubs.
		std::erase_if(order, [&](uint32_t i) {
			bool fragment = false;
			sampleGrid.Query(samples[i].root, maxDistance, [&](const Vec3&, uint32_t j, float) {
				fragment = fragment || (samples[i].length < kFragmentShare * samples[j].length &&
										   Alike(samples[i].offsets.data(), samples[i].length, samples[j].offsets.data(), samples[j].length, m, true));
			});
			return fragment;
		});
		const float inset = kInsetShare * maxDistance;
		const float covered = inset + 0.5f * spacing;
		GrowingGrid guideGrid(spacing);
		std::vector<uint32_t> chosen;
		for (const float passInset : { inset, 0.5f * inset, 0.0f }) {
			const bool first = passInset == inset;
			for (uint32_t i : order) {
				const Sample& s = samples[i];
				bool close = false;
				guideGrid.Query(s.root, first ? spacing : covered, [&](const Vec3&, uint32_t a_g, float) { close = close || same(s, samples[chosen[a_g]]); });
				if (close || !surrounded(s, passInset))
					continue;
				guideGrid.Insert(s.root, static_cast<uint32_t>(chosen.size()));
				chosen.push_back(i);
			}
		}

		// Each guide is the cards' hair at its root (the field of the samples there is the sample
		// itself), smoothed lightly and kept out of the surface.
		std::vector<Vec3> smoothed(m);
		for (uint32_t i : chosen) {
			const Sample& s = samples[i];
			Guide guide;
			guide.cardGuide = s.cardGuide;
			guide.points = s.points;
			guide.widths = s.widths;
			for (uint32_t pass = 0; pass < kSmoothing; ++pass) {
				for (uint32_t k = 0; k < m; ++k)
					smoothed[k] = guide.points[k].position;
				for (uint32_t k = 1; k + 1 < m; ++k) {
					// Bound the shrinkage of tight ringlets on long guides.
					const Vec3 correction = (smoothed[k - 1] + smoothed[k + 1] - smoothed[k] * 2.0f) * 0.25f;
					guide.points[k].position += correction * (0.08f / std::max(0.08f, correction.Length()));
				}
			}
			std::array<Vec3, Limits::kMaxPointsPerStrand> keep;
			for (uint32_t k = 0; k < m; ++k)
				keep[k] = guide.points[k].position;
			if (a_settings.keepOutside)
				KeepOutside(keep.data(), m, collider, std::max(a_settings.clearance, 0.0f), true);
			for (uint32_t k = 0; k < m; ++k)
				guide.points[k].position = keep[k];
			o_guides.push_back(std::move(guide));
		}

		// Parting lines: between neighbouring card hair whose roots run apart (each away from the
		// other, and against each other), through the points halfway between. Found from the card
		// samples, which lie right at a parting on either side (the guides lie inside its edge),
		// thinned to points half a spacing apart.
		struct PartingPoint
		{
			Vec3 position;
			Vec3 along;  // the way the parting runs there
		};
		std::vector<PartingPoint> parting;
		std::vector<Vec3> lead(samples.size());
		for (size_t i = 0; i < samples.size(); ++i) {
			const Sample& sample = samples[i];
			const Vec3 ahead = EvenAt(sample.offsets.data(), m, sample.length, std::min(kPartingLead, sample.length));
			lead[i] = NormalizedOr(ahead - sample.normal * ahead.Dot(sample.normal), Vec3());
		}
		GrowingGrid partingGrid(0.5f * spacing);
		for (uint32_t a : order) {
			const Vec3 pa = samples[a].root;
			sampleGrid.Query(pa, spacing, [&](const Vec3& a_pb, uint32_t b, float) {
				if (b <= a || lead[a] == Vec3() || lead[b] == Vec3())
					return;
				const Vec3 normal = samples[a].normal;
				Vec3 apart = pa - a_pb;
				apart = NormalizedOr(apart - normal * apart.Dot(normal), Vec3());
				if (lead[a].Dot(apart) < kPartingApart || lead[b].Dot(-apart) < kPartingApart || lead[a].Dot(lead[b]) > -kPartingApart)
					return;
				Vec3 d;
				const float r = Under(a_surface, (pa + a_pb) * 0.5f, d);
				if (r <= 0.0f)
					return;
				const Vec3 mid = a_surface.centre + d * r;
				if (partingGrid.Any(mid, 0.5f * spacing))
					return;
				partingGrid.Insert(mid, static_cast<uint32_t>(parting.size()));
				parting.push_back({ mid, NormalizedOr(normal.Cross(apart), AnyPerpendicular(normal)) });
			});
		}
		if (parting.empty())
			return;
		const float join = kPartingReach * spacing;
		// The way a parting runs at each of its points: the longer axis of the parting points round
		// it, in the surface's plane (a pair's own is noisy: the hair either side lies at a slant).
		for (auto& point : parting) {
			const Vec3 normal = NormalizedOr(point.position - a_surface.centre, Vec3(0.0f, 0.0f, 1.0f));
			const Vec3 e1 = NormalizedOr(point.along - normal * point.along.Dot(normal), AnyPerpendicular(normal)), e2 = normal.Cross(e1);
			float xx = 0.0f, xy = 0.0f, yy = 0.0f;
			uint32_t neighbours = 0;
			partingGrid.Query(point.position, join, [&](const Vec3& a_q, uint32_t, float) {
				const Vec3 d = a_q - point.position;
				const float x = d.Dot(e1), y = d.Dot(e2);
				xx += x * x;
				xy += x * y;
				yy += y * y;
				++neighbours;
			});
			if (neighbours < 3)
				continue;
			const float angle = 0.5f * std::atan2(2.0f * xy, xx - yy);
			point.along = e1 * std::cos(angle) + e2 * std::sin(angle);
		}

		// Joined into lines: the shortest links between parting points no further apart than
		// kPartingReach spacings (a minimum spanning forest), walked from end to end.
		struct Link
		{
			float length;
			uint32_t a, b;
		};
		std::vector<Link> links;
		for (uint32_t i = 0; i < parting.size(); ++i)
			partingGrid.Query(parting[i].position, join, [&](const Vec3&, uint32_t j, float a_d2) {
				// Along the way the parting runs at both ends, not across it (a parting zigzags, and
				// points either side of a bend would cross it).
				const Vec3 way = NormalizedOr(parting[j].position - parting[i].position, Vec3());
				if (j > i && std::abs(way.Dot(parting[i].along)) >= kPartingFollow && std::abs(way.Dot(parting[j].along)) >= kPartingFollow)
					links.push_back({ std::sqrt(a_d2), i, j });
			});
		std::sort(links.begin(), links.end(), [](const Link& l, const Link& r) { return l.length != r.length ? l.length < r.length : (l.a != r.a ? l.a < r.a : l.b < r.b); });
		std::vector<uint32_t> set(parting.size());
		std::iota(set.begin(), set.end(), 0u);
		const auto find = [&](uint32_t x) {
			while (set[x] != x)
				x = set[x] = set[set[x]];
			return x;
		};
		std::vector<std::vector<uint32_t>> adjacent(parting.size());
		for (const Link& l : links) {
			const uint32_t ra = find(l.a), rb = find(l.b);
			if (ra == rb)
				continue;
			set[ra] = rb;
			adjacent[l.a].push_back(l.b);
			adjacent[l.b].push_back(l.a);
		}
		const auto onSurface = [&](const Vec3& a_p) {
			Vec3 d;
			const float r = Under(a_surface, a_p, d);
			return r > 0.0f ? a_surface.centre + d * r : a_p;
		};
		// A parting is a line: pieces of fewer points are noise (two locks running apart by chance).
		std::vector<uint32_t> treeSize(parting.size(), 0);
		for (uint32_t i = 0; i < parting.size(); ++i)
			++treeSize[find(i)];
		const auto emit = [&](std::vector<uint32_t> a_chain) {
			if (treeSize[find(a_chain.front())] < kMinPartingPoints)
				return;
			PartingLine line;
			// Reaching on past its ends by half a spacing, so it parts the hair round its last guides too.
			const auto beyond = [&](uint32_t a_end, uint32_t a_inner) {
				// Along the parting's way there, away from the line (the last link may zigzag).
				const Vec3& along = parting[a_end].along;
				const Vec3 way = along.Dot(parting[a_end].position - parting[a_inner].position) < 0.0f ? -along : along;
				return onSurface(parting[a_end].position + way * (0.5f * spacing));
			};
			line.points.push_back(beyond(a_chain.front(), a_chain[1]));
			for (uint32_t i : a_chain)
				line.points.push_back(parting[i].position);
			line.points.push_back(beyond(a_chain.back(), a_chain[a_chain.size() - 2]));
			o_partings.push_back(std::move(line));
		};
		// From each end or branch, along each link out not yet walked, to the next end or branch. A
		// forest has no loops, so that walks every link once.
		std::unordered_set<uint64_t> walked;
		const auto link = [](uint32_t a_a, uint32_t a_b) { return static_cast<uint64_t>(std::min(a_a, a_b)) << 32 | std::max(a_a, a_b); };
		for (uint32_t start = 0; start < parting.size(); ++start) {
			if (adjacent[start].size() == 2)
				continue;
			if (adjacent[start].empty())
				continue;
			for (uint32_t next : adjacent[start]) {
				if (!walked.insert(link(start, next)).second)
					continue;
				std::vector<uint32_t> chain{ start };
				uint32_t previous = start, at = next;
				while (true) {
					chain.push_back(at);
					if (adjacent[at].size() != 2)
						break;
					const uint32_t following = adjacent[at][0] == previous ? adjacent[at][1] : adjacent[at][0];
					walked.insert(link(at, following));
					previous = at;
					at = following;
				}
				emit(std::move(chain));
			}
		}
	}
}
