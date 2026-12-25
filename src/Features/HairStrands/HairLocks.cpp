#include "HairLocks.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <numbers>
#include <numeric>
#include <tuple>
#include <unordered_map>

#include "CardFollow.h"
#include "CardsToStrands/PaintedAxes.h"
#include "StrandGenerator.h"

namespace Strands
{
	namespace
	{
		constexpr float kLockWidth = 0.9f;   // units (about 13 mm), on average
		constexpr float kTolerance = 0.06f;  // units a cut may lie off its place for having fewer vertices
		constexpr float kTextureTolerance = 0.001f;
		constexpr float kLeastAlike = 0.98f;  // cosine: how far the normal may be out there
		constexpr float kLeastFacing = 0.7f;  // and a triangle's
		constexpr int kMostRounds = 8;
		constexpr float kWidthVariation = 0.7f;   // of it: how far the cuts are from even
		constexpr float kSnap = 0.16f;            // of it: a vertex this near a cut is put on it, or slivers are cut off there
		constexpr size_t kMostVertices = 250000;  // past this the locks are cut wider
		constexpr int kMostCuts = 64;             // of one triangle
		constexpr float kWeld = 0.001f;           // units: positions no further apart are one
		constexpr float kAlongFlow = 20.0f;       // how much worse it is for a cut to leave the flow than for a lock to be wider or narrower
		constexpr float kAcrossRun = 1.0f;        // the same for the distance along the hair
		constexpr int kSolverRounds = 800;
		constexpr float kSolverError = 1e-4f;  // of the start's
		constexpr float kReachAlong = 0.45f;   // units along a lock over which its vertices go alike
		constexpr float kMoverStep = 0.8f;     // units along a lock between the places whose motion is worked out for it
		constexpr float kMoverStrays = 1.0f;   // points of a guide: past this a vertex has its own motion worked out
		constexpr float kOwnWay = 0.7f;        // how differently two locks side by side take after the same strands (the exponent's range)
		constexpr float kAcrossSpan = 32.0f;   // units across after which it starts again (a lock never does)
		constexpr uint32_t kNone = 0xFFFFFFFFu;
		constexpr float kCover = 3.0f;                // how many strands deep the strands cover the cards, all of them drawn
		constexpr double kMostPoints = 180000.0;      // of all strands: past this they are wider, then fewer
		constexpr double kMostCurlPoints = 400000.0;  // the same where they curl
		constexpr float kWidestStrand = 1.5f;         // times kCardStrandWidth
		constexpr float kPointEvery = 1.1f;           // units between two points of a strand, about
		constexpr float kPointFurthest = 1.6f;        // and at most
		constexpr float kPointTolerance = 0.02f;      // units it may lie off its line for having fewer
		constexpr float kPointTexture = 0.0015f;      // and in the texture
		constexpr float kShortestStrand = 1.0f;       // units
		constexpr float kStrandShorter = 0.2f;        // the share of its length by which a strand may end short of its card
		constexpr float kStrandGap = 0.05f;           // units between two triangles that a strand goes on over
		constexpr float kFreeRamp = 4.0f;             // units from where the hair on a sheet starts before it may leave the card all the way
		constexpr float kWispWidth = 0.3f;            // units across a lock whose strands keep together, as CardLighting.hlsl has it
		constexpr float kCurlStep = 0.08f;            // of a painted curl's length: how often a strand is turned to follow it
		constexpr float kCurlPoints = 7.0f;           // points of a strand to a turn of it, about
		constexpr float kCurlSteepest = 1.1f;         // radians it may run off the flow of its card
		constexpr float kCurlHome = 1.5f;             // curl lengths over which it comes back to its line, or it would drift off across the card
		constexpr float kCurlFurthest = 2.0f;         // times the curl's swing it may be from there
		constexpr float kCurlTolerance = 0.15f;       // of the swing: kPointTolerance for hair that curls
		constexpr float kCurlTexture = 0.004f;
		constexpr float kLeanMost = 0.6f;  // how much a strand goes with the lock beside its own, at most

		uint32_t Mix(uint32_t a_x)
		{
			a_x ^= a_x >> 16;
			a_x *= 0x7FEB352Du;
			a_x ^= a_x >> 15;
			a_x *= 0x846CA68Bu;
			return a_x ^ (a_x >> 16);
		}
		float Hash01(uint32_t a_a, uint32_t a_b) { return static_cast<float>(Mix(a_a * 0x9E3779B9u + Mix(a_b)) >> 8) * (1.0f / 16777216.0f); }

		float3 Normalized(const float3& a_v)
		{
			const float length = a_v.Length();
			return length > 1e-12f ? a_v / length : float3();
		}

		struct Triangle
		{
			std::array<uint32_t, 3> place;
			std::array<float3, 3> gradient;  // of each corner's weight
			float3 along;                    // the way the hair runs, in its plane
			float3 across;
			float area = 0.0f;
		};

		/**
		 * A value per place whose gradient over each triangle is a_target(triangle) times a direction, as nearly as may be, and
		 * which changes as little as may be the other way. Conjugate gradients on the normal equations.
		 */
		template <class Along, class Across>
		std::vector<float> Fit(const std::vector<Triangle>& a_triangles, size_t a_places, float a_flat, Along&& a_steep, Across&& a_level)
		{
			std::vector<float> diagonal(a_places, 0.0f), right(a_places, 0.0f), x(a_places, 0.0f);
			for (const auto& t : a_triangles)
				for (int k = 0; k < 3; ++k) {
					const float s = a_steep(t).Dot(t.gradient[k]), l = a_level(t).Dot(t.gradient[k]);
					diagonal[t.place[k]] += t.area * (s * s + a_flat * l * l);
					right[t.place[k]] += t.area * s;
				}
			for (auto& d : diagonal)
				d = d * 1.0001f + 1e-6f;
			const auto apply = [&](const std::vector<float>& a_in, std::vector<float>& o_out) {
				for (size_t i = 0; i < a_places; ++i)
					o_out[i] = diagonal[i] * 1e-4f * a_in[i];
				for (const auto& t : a_triangles) {
					float3 g;
					for (int k = 0; k < 3; ++k)
						g += t.gradient[k] * a_in[t.place[k]];
					const float3 steep = a_steep(t), level = a_level(t);
					const float s = steep.Dot(g) * t.area, l = level.Dot(g) * t.area * a_flat;
					for (int k = 0; k < 3; ++k)
						o_out[t.place[k]] += s * steep.Dot(t.gradient[k]) + l * level.Dot(t.gradient[k]);
				}
			};
			std::vector<float> r = right, z(a_places), p(a_places), q(a_places);
			const auto precondition = [&] {
				double sum = 0.0;
				for (size_t i = 0; i < a_places; ++i) {
					z[i] = r[i] / diagonal[i];
					sum += static_cast<double>(z[i]) * r[i];
				}
				return sum;
			};
			double rho = precondition();
			const double enough = rho * kSolverError * kSolverError;
			p = z;
			for (int round = 0; round < kSolverRounds && rho > enough && rho > 0.0; ++round) {
				apply(p, q);
				double pq = 0.0;
				for (size_t i = 0; i < a_places; ++i)
					pq += static_cast<double>(p[i]) * q[i];
				if (!(pq > 0.0))
					break;
				const float alpha = static_cast<float>(rho / pq);
				for (size_t i = 0; i < a_places; ++i) {
					x[i] += alpha * p[i];
					r[i] -= alpha * q[i];
				}
				const double next = precondition();
				const float beta = static_cast<float>(next / rho);
				rho = next;
				for (size_t i = 0; i < a_places; ++i)
					p[i] = z[i] + beta * p[i];
			}
			return x;
		}

		/** Where the cuts lie: at uneven steps across a sheet. */
		struct Cuts
		{
			uint32_t sheet;
			float width;

			float At(int a_k) const { return width * (static_cast<float>(a_k) + kWidthVariation * (Hash01(sheet, static_cast<uint32_t>(a_k)) - 0.5f)); }
			/** The lock a value lies in: between At(k) and At(k + 1). */
			int Lock(float a_x) const
			{
				int k = static_cast<int>(std::floor(a_x / width));
				while (a_x < At(k))
					--k;
				while (a_x >= At(k + 1))
					++k;
				return k;
			}
		};

		/** A corner of a cut card: one of its vertices, or where a cut crosses the edge between two. */
		struct Corner
		{
			uint32_t lo, hi;  // the same: a vertex
			int cut;
			float across;
		};

		class Cutter
		{
		public:
			Cutter(StrandAssetData& io_asset, const CoverageMask& a_painted, bool a_strands) :
				asset(io_asset), indices(io_asset.HairIndexCount()), painted(a_painted), laid(a_strands),
				axes(io_asset.paintedCurl ? a_painted.width : 0, a_painted.height, a_painted.shade, CardsToStrands::PaintedAxes::kStrand) {}

			void Run()
			{
				if (indices < 3)
					return;
				Weld();
				Measure();
				LockSet set{ static_cast<uint32_t>(asset.cardVertices.size()), static_cast<uint32_t>(asset.cardIndices.size()) };
				firstVertex = set.firstVertex;
				while (!Cut()) {
					asset.cardVertices.resize(set.firstVertex);
					asset.cardIndices.resize(set.firstIndex);
					asset.lockPlaces.clear();
					width *= 1.6f;
				}
				set.indexCount = static_cast<uint32_t>(asset.cardIndices.size()) - set.firstIndex;
				if (laid) {
					Bind();
					LayStrands(set);
				} else {
					FollowCards();
				}
				Simplify(set, kTolerance);
				asset.locks = set;
			}

		private:
			/** A corner of a lock, whichever of the card's sides and copies it is on. */
			struct Point
			{
				float3 position;
				float3 aside;  // across the hair, in the card
				float run = 0.0f;
				float across = 0.0f;
				float3 outward;
				float free = 0.0f;  // 0 to 1: how far hair there may leave the card
				float held = 0.0f;  // 1 on what is not cut (a braid, a band, hair that stays), with which it must go
				uint64_t lock = 0;
				uint32_t vertex = 0;  // one of those made there
				LockPlace place;      // of the vertices made there
				Follow follow;
			};

			void Weld()
			{
				uint32_t used = 0;
				for (uint32_t i = 0; i < indices; ++i)
					used = std::max(used, asset.cardIndices[i] + 1);
				placeOf.resize(used);
				// Cells some welds wide, so that few points need more than one looked in.
				std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
				const auto cell = [](float a_v) { return static_cast<int64_t>(std::floor(a_v / (8.0f * kWeld))); };
				const auto key = [](int64_t a_x, int64_t a_y, int64_t a_z) {
					return static_cast<uint64_t>(a_x & 0x1FFFFF) | static_cast<uint64_t>(a_y & 0x1FFFFF) << 21 | static_cast<uint64_t>(a_z & 0x1FFFFF) << 42;
				};
				for (uint32_t v = 0; v < used; ++v) {
					const float3 p = asset.cardVertices[v].position;
					uint32_t place = kNone;
					for (int64_t x = cell(p.x - kWeld); place == kNone && x <= cell(p.x + kWeld); ++x)
						for (int64_t y = cell(p.y - kWeld); place == kNone && y <= cell(p.y + kWeld); ++y)
							for (int64_t z = cell(p.z - kWeld); place == kNone && z <= cell(p.z + kWeld); ++z)
								if (const auto it = cells.find(key(x, y, z)); it != cells.end())
									for (const uint32_t other : it->second)
										if ((positions[other] - p).LengthSquared() <= kWeld * kWeld) {
											place = other;
											break;
										}
					if (place == kNone) {
						place = static_cast<uint32_t>(positions.size());
						positions.push_back(p);
						cells[key(cell(p.x), cell(p.y), cell(p.z))].push_back(place);
					}
					placeOf[v] = place;
				}
			}

			/** Which way is off the head at a place, square to the card there. */
			float3 Outward(uint32_t a_vertex, uint32_t a_place) const { return outward[a_place].LengthSquared() > 0.5f ? outward[a_place] : Normalized(asset.cardVertices[a_vertex].normal); }

			/** How far across and along the hair every place lies. Both sides of a card, and cards modelled twice, are one. */
			void Measure()
			{
				std::vector<Triangle> triangles;
				std::unordered_map<uint64_t, uint32_t> seen;
				std::unordered_map<uint64_t, std::vector<uint32_t>> byEdge;
				for (uint32_t i = 0; i + 2 < indices; i += 3) {
					const uint32_t* v = &asset.cardIndices[i];
					std::array<uint32_t, 3> place{ placeOf[v[0]], placeOf[v[1]], placeOf[v[2]] };
					if (place[0] == place[1] || place[1] == place[2] || place[2] == place[0])
						continue;
					auto sorted = place;
					std::ranges::sort(sorted);
					const uint64_t key = sorted[0] | (static_cast<uint64_t>(sorted[1]) << 21) | (static_cast<uint64_t>(sorted[2]) << 42);
					if (!seen.try_emplace(key, 0).second)
						continue;
					const float3 &a = positions[place[0]], &b = positions[place[1]], &c = positions[place[2]];
					float3 normal = (b - a).Cross(c - a);
					const float twice = normal.Length();
					const float longest = std::max({ (b - a).LengthSquared(), (c - b).LengthSquared(), (a - c).LengthSquared() });
					if (twice < 1e-4f * longest || twice < 1e-9f)
						continue;
					normal /= twice;
					float3 along = asset.cardVertices[v[0]].Flow() + asset.cardVertices[v[1]].Flow() + asset.cardVertices[v[2]].Flow();
					along = Normalized(along - normal * along.Dot(normal));
					if (along.LengthSquared() < 0.5f)
						continue;
					Triangle t;
					t.place = place;
					t.area = 0.5f * twice;
					t.gradient = { normal.Cross(c - b) / twice, normal.Cross(a - c) / twice, normal.Cross(b - a) / twice };
					t.along = along;
					t.across = normal.Cross(along);
					for (int k = 0; k < 3; ++k) {
						const auto [lo, hi] = std::minmax(place[k], place[(k + 1) % 3]);
						byEdge[(static_cast<uint64_t>(lo) << 32) | hi].push_back(static_cast<uint32_t>(triangles.size()));
					}
					triangles.push_back(t);
				}

				// Across is to one side all over a sheet, whichever way its triangles are wound.
				sheet.assign(positions.size(), kNone);
				std::vector<uint8_t> done(triangles.size(), 0);
				std::vector<uint32_t> queue;
				for (uint32_t first = 0; first < triangles.size(); ++first) {
					if (done[first])
						continue;
					done[first] = 1;
					queue.assign(1, first);
					for (size_t at = 0; at < queue.size(); ++at) {
						const auto& t = triangles[queue[at]];
						for (int k = 0; k < 3; ++k) {
							sheet[t.place[k]] = first;
							const auto [lo, hi] = std::minmax(t.place[k], t.place[(k + 1) % 3]);
							for (const uint32_t other : byEdge[(static_cast<uint64_t>(lo) << 32) | hi]) {
								if (done[other])
									continue;
								done[other] = 1;
								if (triangles[other].across.Dot(t.across) < 0.0f)
									triangles[other].across = -triangles[other].across;
								queue.push_back(other);
							}
						}
					}
				}
				// And so is out: along x across is the normal, which faces off the head over most of the sheet or is turned to.
				// Below the skull that is off the neck.
				std::unordered_map<uint32_t, float> faces;
				outward.assign(positions.size(), float3());
				sideways.assign(positions.size(), float3());
				for (const auto& t : triangles) {
					const float3 normal = t.along.Cross(t.across) * t.area, middle = (positions[t.place[0]] + positions[t.place[1]] + positions[t.place[2]]) / 3.0f;
					float3 off = middle - asset.headCentre;
					off.z = std::max(off.z, 0.0f);
					faces[sheet[t.place[0]]] += normal.Dot(Normalized(off));
					for (const uint32_t p : t.place) {
						outward[p] += normal;
						sideways[p] += t.across * t.area;
					}
				}
				for (size_t i = 0; i < outward.size(); ++i)
					if (sheet[i] != kNone)
						outward[i] = Normalized(outward[i]) * (faces[sheet[i]] < 0.0f ? -1.0f : 1.0f);
				across = Fit(
					triangles, positions.size(), kAlongFlow, [](const Triangle& a_t) -> const float3& { return a_t.across; }, [](const Triangle& a_t) -> const float3& { return a_t.along; });
				run = Fit(
					triangles, positions.size(), kAcrossRun, [](const Triangle& a_t) -> const float3& { return a_t.along; }, [](const Triangle& a_t) -> const float3& { return a_t.across; });
				// The distance along starts at 0 where a sheet does.
				std::unordered_map<uint32_t, float> least;
				for (size_t i = 0; i < run.size(); ++i)
					if (sheet[i] != kNone) {
						auto& l = least.try_emplace(sheet[i], FLT_MAX).first->second;
						l = std::min(l, run[i]);
					}
				for (size_t i = 0; i < run.size(); ++i)
					if (sheet[i] != kNone)
						run[i] -= least[sheet[i]];
			}

			bool Cut()
			{
				snapped = across;
				cutOf.assign(across.size(), kNoCut);
				for (size_t i = 0; i < snapped.size(); ++i) {
					if (sheet[i] == kNone)
						continue;
					const Cuts cuts{ sheet[i], width };
					const int k = cuts.Lock(snapped[i]);
					const float lo = cuts.At(k), hi = cuts.At(k + 1);
					if (snapped[i] - lo < kSnap * width) {
						snapped[i] = lo;
						cutOf[i] = k;
					} else if (hi - snapped[i] < kSnap * width) {
						snapped[i] = hi;
						cutOf[i] = k + 1;
					}
				}
				made.clear();
				pointOf.clear();
				points.clear();
				cutVertices.clear();
				crossings.clear();
				crossingAt.clear();
				crossingOf.clear();
				const size_t before = asset.cardVertices.size();
				std::vector<Corner> polygon, below;
				for (uint32_t i = 0; i + 2 < indices; i += 3) {
					const std::array<uint32_t, 3> v{ asset.cardIndices[i], asset.cardIndices[i + 1], asset.cardIndices[i + 2] };
					const std::array<uint32_t, 3> place{ placeOf[v[0]], placeOf[v[1]], placeOf[v[2]] };
					const bool known = sheet[place[0]] != kNone && sheet[place[0]] == sheet[place[1]] && sheet[place[1]] == sheet[place[2]];
					const Cuts cuts{ sheet[place[0]], width };
					int first = 0, last = 0;
					if (known) {
						const auto [lo, hi] = std::minmax({ snapped[place[0]], snapped[place[1]], snapped[place[2]] });
						first = cuts.Lock(lo);
						last = cuts.Lock(hi);
						if (last > first && cuts.At(last) >= hi)
							--last;
					}
					const bool cut = known && last - first < kMostCuts && std::ranges::any_of(v, [&](uint32_t a_v) { return Free(asset.cardVertices[a_v]); });
					if (!cut) {
						// Its place across starts again every span, on a copy of the vertices. Where a vertex was put on a cut it is on it
						// here, too, or the hairs drawn (Locks.hlsli) would jump where this borders on hair that is cut.
						const int span = known ? static_cast<int>(std::floor((across[place[0]] + across[place[1]] + across[place[2]]) / (3.0f * kAcrossSpan))) : 0;
						for (int k = 0; k < 3; ++k)
							asset.cardIndices.push_back(Make({ v[k], v[k], 0, snapped[place[k]] }, known ? sheet[place[0]] : kNone, span, false, static_cast<float>(span) * kAcrossSpan));
						continue;
					}
					polygon.clear();
					for (int k = 0; k < 3; ++k)
						polygon.push_back({ v[k], v[k], 0, snapped[place[k]] });
					for (int lock = first; lock < last && polygon.size() >= 3; ++lock) {
						Split(polygon, cuts, lock + 1, below);
						Emit(below, cuts, lock);
					}
					Emit(polygon, cuts, last);
					if (asset.cardVertices.size() - before > kMostVertices)
						return false;
				}
				return true;
			}

			/** Parts a polygon at a cut: what lies before it into o_below, the rest stays. */
			void Split(std::vector<Corner>& io_polygon, const Cuts& a_cuts, int a_cut, std::vector<Corner>& o_below)
			{
				const float at = a_cuts.At(a_cut);
				o_below.clear();
				rest.clear();
				for (size_t k = 0; k < io_polygon.size(); ++k) {
					const Corner &a = io_polygon[k], &b = io_polygon[(k + 1) % io_polygon.size()];
					if (a.across <= at)
						o_below.push_back(a);
					if (a.across >= at)
						rest.push_back(a);
					if ((a.across < at && b.across > at) || (a.across > at && b.across < at)) {
						// Only the card's own edges cross a cut: a corner made by one lies on the edge the next is on.
						const auto [lo, hi] = a.lo != a.hi ? std::pair{ a.lo, a.hi } : b.lo != b.hi ? std::pair{ b.lo, b.hi } :
						                                                                              std::pair{ std::min(a.lo, b.lo), std::max(a.lo, b.lo) };
						o_below.push_back({ lo, hi, a_cut, at });
						rest.push_back(o_below.back());
					}
				}
				io_polygon.swap(rest);
			}

			void Emit(const std::vector<Corner>& a_polygon, const Cuts& a_cuts, int a_lock)
			{
				const float base = kAcrossSpan * std::floor(0.5f * (a_cuts.At(a_lock) + a_cuts.At(a_lock + 1)) / kAcrossSpan);
				// Divided from the same corner on both sides of a card, or they come through each other as they bend.
				const auto corner = [&](const Corner& a_c) {
					const auto [lo, hi] = std::minmax(placeOf[a_c.lo], placeOf[a_c.hi]);
					return std::tuple{ lo, hi, a_c.lo == a_c.hi ? 0 : a_c.cut };
				};
				const size_t count = a_polygon.size(), first = std::ranges::min_element(a_polygon, {}, corner) - a_polygon.begin();
				for (size_t k = 1; k + 1 < count; ++k)
					for (const size_t c : { size_t{ 0 }, k, k + 1 })
						asset.cardIndices.push_back(Make(a_polygon[(first + c) % count], a_cuts.sheet, a_lock, true, base));
			}

			/** The vertex of a corner in a lock (or, whole, of the uncut card there), made the first time it is asked for. */
			uint32_t Make(const Corner& a_corner, uint32_t a_sheet, int a_lock, bool a_cut, float a_base)
			{
				const auto key = [&](uint32_t a_lo, uint32_t a_hi) {
					const auto side = static_cast<uint64_t>(a_corner.lo == a_corner.hi ? a_lock * 2 : a_corner.cut * 2 + (a_lock - a_corner.cut + 1)) + (1u << 20);
					return static_cast<uint64_t>(a_lo) | (static_cast<uint64_t>(a_hi) << 20) | ((side & 0x3FFFFF) << 40) | (a_cut ? 0ull : 1ull << 63);
				};
				const auto [it, fresh] = made.try_emplace(key(a_corner.lo, a_corner.hi), static_cast<uint32_t>(asset.cardVertices.size()));
				if (!fresh)
					return it->second;

				const uint32_t p = placeOf[a_corner.lo], q = placeOf[a_corner.hi];
				const float f = a_corner.lo == a_corner.hi ? 0.0f : std::clamp((a_corner.across - snapped[p]) / (snapped[q] - snapped[p]), 0.0f, 1.0f);
				const CardVertex a = asset.cardVertices[a_corner.lo], b = asset.cardVertices[a_corner.hi];
				CardVertex vertex = a;
				if (f > 0.0f) {
					vertex.position = float3::Lerp(a.position, b.position, f);
					vertex.normal = float3::Lerp(a.normal, b.normal, f);
					vertex.tangent = float3::Lerp(a.tangent, b.tangent, f);
					vertex.bitangent = float3::Lerp(a.bitangent, b.bitangent, f);
					vertex.u = std::lerp(a.u, b.u, f);
					vertex.v = std::lerp(a.v, b.v, f);
					MixBones(a, b, f, vertex);
					vertex.colour = MixBytes(a.colour, b.colour, f);
					vertex.hair = MixFlow(a.hair, b.hair, f) | (a.hair & 0xFF000000u);
				}
				uint32_t seed = 0;
				if (a_sheet != kNone) {
					// Locks side by side never have the same.
					seed = 1 + (Mix(a_sheet) % 65536 + static_cast<uint32_t>(a_cut ? a_lock + 65536 : 0) * 97) % 255;
					vertex.place = CardPlace(a_corner.across - a_base, std::lerp(run[p], run[q], f));
				}
				vertex.hair = (vertex.hair & 0xFF00FFFFu) | seed << 16;
				if (a_cut) {
					const auto [lo, hi] = std::minmax(p, q);
					const auto [known, newPoint] = pointOf.try_emplace(key(lo, hi), static_cast<uint32_t>(points.size()));
					if (newPoint) {
						Point point;
						point.position = vertex.position;
						point.run = std::lerp(run[p], run[q], f);
						point.across = a_corner.lo == a_corner.hi ? snapped[p] : a_corner.across;
						point.aside = Normalized(float3::Lerp(sideways[p], sideways[q], f));
						point.outward = Normalized(float3::Lerp(Outward(a_corner.lo, p), Outward(a_corner.hi, q), f));
						point.held = std::lerp(Free(a) ? 0.0f : 1.0f, Free(b) ? 0.0f : 1.0f, f);
						point.lock = (static_cast<uint64_t>(a_sheet) << 32) | static_cast<uint32_t>(a_lock);
						point.follow.hold = 0.0f;
						if (f < 1.0f)
							Add(point.follow, Unpack(a), 1.0f - f);
						if (f > 0.0f)
							Add(point.follow, Unpack(b), f);
						Settle(point.follow, 1.0f, 2 * CardsToStrands::CardVertex::kGuides);
						points.push_back(std::move(point));
					}
					cutVertices.emplace_back(it->second, known->second);
				}
				asset.cardVertices.push_back(vertex);
				asset.lockPlaces.push_back(laid ? LockPlace{ it->second, it->second } : LockPlace{ a_corner.lo, a_corner.hi, f });
				if (const int cut = p == q ? cutOf[p] : a_corner.cut; cut != kNoCut) {
					const auto [lo, hi] = std::minmax(p, q);
					const auto [at, first] = crossingAt.try_emplace(std::tuple{ lo, hi, p == q ? 0 : cut }, static_cast<uint32_t>(crossings.size()));
					if (first)
						crossings.push_back({ vertex.position, sheet[p], cut });
					crossings[at->second].fixed |= !a_cut || !Free(a) || !Free(b);
					crossingOf.push_back(at->second);
				} else {
					crossingOf.push_back(kNone);
				}
				return it->second;
			}

			/**
			 * Over strands grown beneath them the locks go as the cards they were cut from (LockPlace), so that nothing opens
			 * between them. Hair often comes to rest away from its styled place, and locks parted there would show the body
			 * through slits. In motion the strands part instead.
			 */
			void FollowCards()
			{
				for (const auto& [vertex, point] : cutVertices) {
					Follow follow = points[point].follow;
					Settle(follow, 1.0f, CardsToStrands::CardVertex::kGuides);
					Pack(follow, asset.cardVertices[vertex]);
				}
			}

			/** Every lock goes as one: across it alike, and along it by its own mix of the strands about it. */
			void Bind()
			{
				order.resize(points.size());
				std::iota(order.begin(), order.end(), 0u);
				std::ranges::sort(order, [&](uint32_t a_a, uint32_t a_b) {
					return points[a_a].lock != points[a_b].lock ? points[a_a].lock < points[a_b].lock : points[a_a].run < points[a_b].run;
				});
				std::vector<Follow> bound(points.size());
				constexpr float kFar = 2.5f * kReachAlong;
				for (size_t i = 0, first = 0; i < order.size(); ++i) {
					const Point& own = points[order[i]];
					while (points[order[first]].lock != own.lock || points[order[first]].run < own.run - kFar)
						++first;
					Follow& sum = bound[order[i]];
					sum.hold = 0.0f;
					float total = 0.0f;
					for (size_t j = first; j < order.size(); ++j) {
						const Point& other = points[order[j]];
						const float off = other.run - own.run;
						if (other.lock != own.lock || off > kFar)
							break;
						if (!Near(own, other))
							continue;
						const float weight = std::exp(-off * off / (kReachAlong * kReachAlong));
						Add(sum, other.follow, weight);
						total += weight;
					}
					const uint32_t seed = Mix(static_cast<uint32_t>(own.lock >> 32) * 0x9E3779B9u + Mix(static_cast<uint32_t>(own.lock)));
					for (auto& guide : sum.guides) {
						const float bias = std::exp(kOwnWay * (Hash01(seed, guide.guide) - 0.5f));
						guide.weight *= bias;
						guide.along *= bias;
					}
					if (own.held > 0.0f) {
						Settle(sum, total, 2 * CardsToStrands::CardVertex::kGuides);
						Follow mixed;
						mixed.hold = 0.0f;
						Add(mixed, sum, 1.0f - own.held);
						Add(mixed, own.follow, own.held);
						sum = std::move(mixed);
						total = 1.0f;
					}
					Settle(sum, total, CardsToStrands::CardVertex::kGuides);
				}
				for (const auto& [vertex, point] : cutVertices)
					Pack(bound[point], asset.cardVertices[vertex]);
				for (const auto& [vertex, point] : cutVertices)
					points[point].vertex = vertex;
				for (size_t i = 0; i < points.size(); ++i) {
					const float t = std::clamp(points[i].run / kFreeRamp, 0.0f, 1.0f);
					points[i].free = t * t * (3.0f - 2.0f * t) * (1.0f - points[i].held) * (1.0f - std::clamp(bound[i].hold, 0.0f, 1.0f));
				}
				Place(bound);
				for (const auto& [vertex, point] : cutVertices)
					asset.lockPlaces[vertex - firstVertex] = points[point].place;
			}

			/** Whether two points of a lock are on the same piece of it: the same value lies on the other side of a hole or a fork, too. */
			bool Near(const Point& a_a, const Point& a_b) const { return (a_a.position - a_b.position).Length() <= 1.6f * width + 1.5f * std::abs(a_a.run - a_b.run); }

			/** How far one way to go with the guides is from a mix of two others, in points of a guide. */
			static float Apart(const Follow& a_own, const Follow& a_before, const Follow& a_after, float a_share)
			{
				float apart = 0.0f;
				const auto has = [](const Follow& a_follow, uint32_t a_guide) { return std::ranges::find(a_follow.guides, a_guide, &Follow::Guide::guide) != a_follow.guides.end(); };
				const auto tell = [&](uint32_t a_guide) {
					float along = 0.0f;
					const auto add = [&](const Follow& a_follow, float a_sign) {
						if (const auto it = std::ranges::find(a_follow.guides, a_guide, &Follow::Guide::guide); it != a_follow.guides.end())
							along += a_sign * it->weight * it->along;
					};
					add(a_own, 1.0f);
					add(a_before, a_share - 1.0f);
					add(a_after, -a_share);
					return std::abs(along);
				};
				for (const auto& guide : a_own.guides)
					apart += tell(guide.guide);
				for (const auto& guide : a_before.guides)
					apart += has(a_own, guide.guide) ? 0.0f : tell(guide.guide);
				for (const auto& guide : a_after.guides)
					apart += has(a_own, guide.guide) || has(a_before, guide.guide) ? 0.0f : tell(guide.guide);
				return apart;
			}

			/** Picks the points along every lock that its others go with (Point::place). */
			void Place(const std::vector<Follow>& a_bound)
			{
				std::vector<uint32_t> movers, ends;
				for (size_t i = 0, last = 0; i < order.size(); i = last) {
					while (last < order.size() && points[order[last]].lock == points[order[i]].lock)
						++last;
					movers.clear();
					ends.clear();
					for (size_t k = i; k < last; ++k) {
						const Point& own = points[order[k]];
						const bool covered = own.held <= 0.0f && std::ranges::any_of(movers, [&](uint32_t a_m) { return own.run - points[a_m].run < kMoverStep && Near(own, points[a_m]); });
						if (!covered)
							movers.push_back(order[k]);
					}
					// And one at every end past the last of them.
					for (size_t k = last; k-- > i;) {
						const Point& own = points[order[k]];
						const auto beyond = [&](uint32_t a_m) { return points[a_m].run >= own.run && points[a_m].run - own.run < 2.0f * kMoverStep && Near(own, points[a_m]); };
						if (!std::ranges::any_of(movers, beyond) && !std::ranges::any_of(ends, beyond))
							ends.push_back(order[k]);
					}
					movers.insert(movers.end(), ends.begin(), ends.end());
					for (size_t k = i; k < last; ++k) {
						Point& own = points[order[k]];
						const Point *before = nullptr, *after = nullptr;
						for (const uint32_t m : movers) {
							const Point& mover = points[m];
							if (&mover == &own) {
								before = after = &own;
								break;
							}
							if (std::abs(mover.run - own.run) >= 2.0f * kMoverStep || !Near(own, mover))
								continue;
							if (mover.run <= own.run && (!before || mover.run > before->run))
								before = &mover;
							if (mover.run >= own.run && (!after || mover.run < after->run))
								after = &mover;
						}
						before = before ? before : after ? after :
						                                   &own;
						after = after ? after : before;
						const float apart = after->run - before->run;
						const float share = apart > 1e-4f ? (own.run - before->run) / apart : 0.0f;
						// Where the hair gathers or ends, what a lock goes with may change faster than its movers follow.
						const bool strays = Apart(a_bound[order[k]], a_bound[before - points.data()], a_bound[after - points.data()], share) > kMoverStrays;
						own.place = strays ? LockPlace{ own.vertex, own.vertex, 0.0f } : LockPlace{ before->vertex, after->vertex, share };
					}
				}
			}

			/**
			 * Takes out the vertices along the cuts that lie on the line between their neighbours there, as those do where
			 * a cut only crosses the diagonal of a card's quad. All locks and sides of cards at a place lose it together.
			 */
			void Simplify(LockSet& io_set, float a_tolerance)
			{
				auto& cards = asset.cardVertices;
				std::vector<uint32_t> triangles(asset.cardIndices.begin() + io_set.firstIndex, asset.cardIndices.begin() + io_set.firstIndex + io_set.indexCount);
				const auto crossing = [&](uint32_t a_vertex) { return a_vertex - firstVertex < crossingOf.size() ? crossingOf[a_vertex - firstVertex] : kNone; };
				std::vector<uint32_t> goes(cards.size() - firstVertex);
				std::iota(goes.begin(), goes.end(), firstVertex);

				struct Link
				{
					uint32_t vertex, to;
				};
				std::vector<std::vector<Link>> links(crossings.size());     // of every vertex at a crossing, to those next to it along the cut
				std::vector<std::vector<size_t>> around(crossings.size());  // the triangles there
				std::vector<uint8_t> busy(crossings.size());
				for (int round = 0; round < kMostRounds; ++round) {
					for (auto& l : links)
						l.clear();
					for (auto& a : around)
						a.clear();
					std::ranges::fill(busy, uint8_t{ 0 });
					for (size_t t = 0; t < triangles.size(); t += 3)
						for (size_t k = 0; k < 3; ++k) {
							const uint32_t a = triangles[t + k], b = triangles[t + (k + 1) % 3], ca = crossing(a), cb = crossing(b);
							if (ca != kNone) {
								links[ca].push_back({ a, a });
								around[ca].push_back(t);
							}
							if (ca == kNone || cb == kNone || ca == cb || crossings[ca].sheet != crossings[cb].sheet || crossings[ca].cut != crossings[cb].cut)
								continue;
							links[ca].push_back({ a, b });
							links[cb].push_back({ b, a });
						}
					bool any = false;
					for (uint32_t c = 0; c < crossings.size(); ++c) {
						if (crossings[c].fixed || busy[c] || links[c].empty())
							continue;
						// Between just two others.
						std::array<uint32_t, 2> beside{ kNone, kNone };
						bool between = true;
						for (const auto& link : links[c]) {
							const uint32_t other = crossing(link.to);
							if (other == c || other == beside[0] || other == beside[1])
								continue;
							if (beside[1] != kNone)
								between = false;
							(beside[0] == kNone ? beside[0] : beside[1]) = other;
						}
						if (!between || beside[1] == kNone || busy[beside[0]] || busy[beside[1]])
							continue;
						auto &from = crossings[beside[0]], &to = crossings[beside[1]];
						const float3 line = to.position - from.position;
						const float share = std::clamp((crossings[c].position - from.position).Dot(line) / std::max(line.LengthSquared(), 1e-12f), 0.0f, 1.0f);
						const float off = (from.position + line * share - crossings[c].position).Length() + std::max({ crossings[c].off, from.off, to.off });
						if (off > a_tolerance)
							continue;
						std::ranges::sort(links[c], {}, [](const Link& a_l) { return std::pair{ a_l.vertex, a_l.to }; });
						moves.clear();
						for (size_t i = 0; between && i < links[c].size();) {
							const uint32_t vertex = links[c][i].vertex;
							std::array<uint32_t, 2> next{ kNone, kNone };
							for (; i < links[c].size() && links[c][i].vertex == vertex; ++i)
								for (int side = 0; side < 2; ++side)
									if (next[side] == kNone && crossing(links[c][i].to) == beside[side])
										next[side] = links[c][i].to;
							between = next[0] != kNone && next[1] != kNone && Between(cards[next[0]], cards[next[1]], share, cards[vertex]);
							moves.push_back({ vertex, next[share < 0.5f ? 0 : 1] });
						}
						if (!between)
							continue;
						for (const auto& [vertex, onto] : moves)
							goes[vertex - firstVertex] = onto;
						if (std::ranges::any_of(around[c], [&](size_t a_t) { return Turned(&triangles[a_t], goes); })) {
							for (const auto& [vertex, onto] : moves)
								goes[vertex - firstVertex] = vertex;
							continue;
						}
						from.off = to.off = off;
						busy[c] = busy[beside[0]] = busy[beside[1]] = 1;
						any = true;
					}
					if (!any)
						break;
					size_t kept = 0;
					for (size_t t = 0; t < triangles.size(); t += 3) {
						const std::array<uint32_t, 3> v{ goes[triangles[t] - firstVertex], goes[triangles[t + 1] - firstVertex], goes[triangles[t + 2] - firstVertex] };
						if (v[0] == v[1] || v[1] == v[2] || v[2] == v[0])
							continue;
						std::ranges::copy(v, triangles.begin() + kept);
						kept += 3;
					}
					triangles.resize(kept);
				}

				// Only what is still drawn or moves the rest stays.
				std::vector<uint32_t> now(cards.size() - firstVertex, kNone);
				for (const uint32_t v : triangles)
					now[v - firstVertex] = 0;
				for (size_t v = 0; v < now.size(); ++v)
					if (now[v] != kNone) {
						const auto& place = asset.lockPlaces[v];
						for (const uint32_t mover : { place.vertex, place.next })
							if (mover >= firstVertex && now[mover - firstVertex] == kNone)
								now[mover - firstVertex] = 1;
					}
				for (const auto& point : asset.cardStrandPoints)
					for (const auto& place : point.movers)
						for (const uint32_t v : { place.vertex, place.next })
							if (now[v - firstVertex] == kNone)
								now[v - firstVertex] = 1;
				uint32_t kept = 0;
				for (size_t v = 0; v < now.size(); ++v)
					if (now[v] != kNone) {
						cards[firstVertex + kept] = cards[firstVertex + v];
						asset.lockPlaces[kept] = asset.lockPlaces[v];
						now[v] = firstVertex + kept++;
					}
				cards.resize(firstVertex + kept);
				asset.lockPlaces.resize(kept);
				const auto renumber = [&](LockPlace& io_place) {
					for (uint32_t* mover : { &io_place.vertex, &io_place.next })
						if (*mover >= firstVertex)
							*mover = now[*mover - firstVertex];
				};
				std::ranges::for_each(asset.lockPlaces, renumber);
				for (auto& point : asset.cardStrandPoints)
					std::ranges::for_each(point.movers, renumber);
				asset.cardIndices.resize(io_set.firstIndex);
				for (const uint32_t v : triangles)
					asset.cardIndices.push_back(now[v - firstVertex]);
				io_set.indexCount = static_cast<uint32_t>(triangles.size());
			}

			/** Whether a triangle would come to face another way with its vertices moved onto others. */
			bool Turned(const uint32_t* a_triangle, const std::vector<uint32_t>& a_goes) const
			{
				const auto at = [&](size_t a_k) { return a_goes[a_triangle[a_k] - firstVertex]; };
				if (at(0) == at(1) || at(1) == at(2) || at(2) == at(0))
					return false;
				const auto facing = [&](uint32_t a_a, uint32_t a_b, uint32_t a_c) {
					const float3& a = asset.cardVertices[a_a].position;
					return (asset.cardVertices[a_b].position - a).Cross(asset.cardVertices[a_c].position - a);
				};
				const float3 was = facing(a_triangle[0], a_triangle[1], a_triangle[2]), is = facing(at(0), at(1), at(2));
				return was.Dot(is) <= kLeastFacing * was.Length() * is.Length();
			}

			/** Whether a vertex looks as the line between two others would there. */
			static bool Between(const CardVertex& a_a, const CardVertex& a_b, float a_share, const CardVertex& a_vertex)
			{
				if (std::abs(std::lerp(a_a.u, a_b.u, a_share) - a_vertex.u) > kTextureTolerance || std::abs(std::lerp(a_a.v, a_b.v, a_share) - a_vertex.v) > kTextureTolerance)
					return false;
				for (int k = 0; k < 4; ++k) {
					const auto part = [&](const CardVertex& a_v) { return static_cast<float>((a_v.colour >> (8 * k)) & 0xFFu); };
					if (std::abs(std::lerp(part(a_a), part(a_b), a_share) - part(a_vertex)) > 6.0f)
						return false;
				}
				return Normalized(float3::Lerp(a_a.normal, a_b.normal, a_share)).Dot(Normalized(a_vertex.normal)) > kLeastAlike;
			}

			/**
			 * Lays strands on the locks, each along a line of the hair painted there: a value across the hair, from where the
			 * lock starts to where it ends. Where that line crosses a triangle is known exactly, so a strand lies on the card
			 * and reads its texture just where the hair it stands for is painted.
			 */
			void LayStrands(const LockSet& a_set)
			{
				struct Piece
				{
					std::array<uint32_t, 3> vertex, point;
					// How the place and the texture coordinates on it change, per unit across and along the hair.
					float3 across;
					std::array<float, 2> acrossUV{}, runUV{};
				};
				struct Lock
				{
					size_t first, last;  // of the points in order
					std::vector<Piece> pieces;
				};
				/** Where the line crosses a triangle: from so much of each corner to so much of each. */
				struct Span
				{
					float from, to;
					float3 fromPart, toPart, start, end;
					const Piece* piece;
					bool used = false;
				};

				std::vector<uint32_t> pointAt(asset.cardVertices.size() - firstVertex, kNone);
				for (const auto& [vertex, point] : cutVertices)
					pointAt[vertex - firstVertex] = point;
				std::vector<Lock> locks;
				std::unordered_map<uint64_t, uint32_t> lockOf;
				for (size_t i = 0; i < order.size();) {
					size_t j = i + 1;
					while (j < order.size() && points[order[j]].lock == points[order[i]].lock)
						++j;
					lockOf.emplace(points[order[i]].lock, static_cast<uint32_t>(locks.size()));
					locks.push_back({ i, j, {} });
					i = j;
				}
				// One side of a card is enough, and one of two copies.
				const float every = axes.Empty() ? kPointEvery : std::min(asset.paintedCurl.length / kCurlPoints, kPointEvery);  // units between points, about
				const float step = axes.Empty() ? kPointEvery : std::min(asset.paintedCurl.length * kCurlStep, kPointEvery);
				double area = 0.0;
				std::unordered_map<uint64_t, uint32_t> seen;
				for (uint32_t t = a_set.firstIndex; t < a_set.firstIndex + a_set.indexCount; t += 3) {
					Piece piece;
					for (size_t k = 0; k < 3; ++k) {
						piece.vertex[k] = asset.cardIndices[t + k];
						piece.point[k] = pointAt[piece.vertex[k] - firstVertex];
					}
					if (std::ranges::find(piece.point, kNone) != piece.point.end())
						continue;
					auto sorted = piece.point;
					std::ranges::sort(sorted);
					if (!seen.try_emplace(sorted[0] | static_cast<uint64_t>(sorted[1]) << 21 | static_cast<uint64_t>(sorted[2]) << 42, 0).second)
						continue;
					const float3 &a = points[piece.point[0]].position, &b = points[piece.point[1]].position, &c = points[piece.point[2]].position;
					area += 0.5 * (b - a).Cross(c - a).Length();
					Slopes(piece);
					locks[lockOf.at(points[piece.point[0]].lock)].pieces.push_back(piece);
				}
				const auto reach = static_cast<float>((axes.Empty() ? kMostPoints : kMostCurlPoints) * every * kCardStrandWidth / std::max(area, 1.0));  // how deep so many would be
				const float strandWidth = kCardStrandWidth * std::clamp(kCover / reach, 1.0f, kWidestStrand);
				const float cover = std::min(kCover, reach * strandWidth / kCardStrandWidth);
				asset.cardStrandWidth = strandWidth;

				struct Strand
				{
					float order;
					std::vector<CardStrandPoint> points;
				};
				std::vector<Strand> strands;
				std::vector<Span> spans;
				std::vector<const Span*> chain;
				uint32_t serial = 0;
				for (const auto& lock : locks) {
					const uint64_t key = points[order[lock.first]].lock;
					const Cuts cuts{ static_cast<uint32_t>(key >> 32), width };
					const int number = static_cast<int>(static_cast<uint32_t>(key));
					const float lo = cuts.At(number), hi = cuts.At(number + 1), base = kAcrossSpan * std::floor(0.5f * (lo + hi) / kAcrossSpan);
					const auto count = std::max(static_cast<uint32_t>(std::lround((hi - lo) * cover / strandWidth)), 1u);
					const std::array<const Lock*, 2> beside{ LockAt(locks, lockOf, key, -1), LockAt(locks, lockOf, key, 1) };
					for (uint32_t i = 0; i < count; ++i, ++serial) {
						const float at = lo + (hi - lo) * (static_cast<float>(i) + 0.1f + 0.8f * Hash01(serial, 1)) / static_cast<float>(count);
						spans.clear();
						for (const auto& piece : lock.pieces) {
							Span span{};
							int ends = 0;
							for (size_t k = 0; k < 3 && ends < 2; ++k) {
								const size_t n = (k + 1) % 3;
								const Point &a = points[piece.point[k]], &b = points[piece.point[n]];
								if ((a.across < at) == (b.across < at))
									continue;
								const float f = (at - a.across) / (b.across - a.across);
								(&(ends == 0 ? span.fromPart : span.toPart).x)[k] = 1.0f - f;
								(&(ends == 0 ? span.fromPart : span.toPart).x)[n] = f;
								(ends == 0 ? span.from : span.to) = std::lerp(a.run, b.run, f);
								(ends == 0 ? span.start : span.end) = float3::Lerp(a.position, b.position, f);
								++ends;
							}
							if (ends < 2)
								continue;
							if (span.from > span.to) {
								std::swap(span.from, span.to);
								std::swap(span.fromPart, span.toPart);
								std::swap(span.start, span.end);
							}
							span.piece = &piece;
							spans.push_back(span);
						}
						std::ranges::sort(spans, {}, &Span::from);
						for (auto& first : spans) {
							if (first.used)
								continue;
							first.used = true;
							chain.assign(1, &first);
							for (bool on = true; on;) {
								on = false;
								float nearest = kStrandGap;
								Span* next = nullptr;
								for (auto& other : spans)
									if (!other.used && other.to > chain.back()->to)
										if (const float gap = (other.start - chain.back()->end).Length(); gap < nearest) {
											nearest = gap;
											next = &other;
										}
								if (next) {
									next->used = true;
									chain.push_back(next);
									on = true;
								}
							}
							const uint32_t seed = Mix(serial * 0x9E3779B9u + static_cast<uint32_t>(strands.size()));
							const float start = chain.front()->from, whole = chain.back()->to - start;
							const float end = start + whole * (1.0f - kStrandShorter * Hash01(seed, 2));
							if (end - start < kShortestStrand)
								continue;

							// Its points: where it crosses from one triangle to the next, as few of them as keep it in place.
							struct Stop
							{
								float run;
								const Span* span;
								float3 part, position;
								float aside = 0.0f;  // units across from the strand's line, by the curl painted there
								float turn = 0.0f;
								float lift = 0.0f;
							};
							std::vector<Stop> stops;
							const auto stop = [&](const Span& a_span, float a_run) {
								// Triangles that overlap a little would lead it back.
								if (!stops.empty() && a_run <= stops.back().run)
									return;
								const float f = a_span.to - a_span.from > 1e-6f ? std::clamp((a_run - a_span.from) / (a_span.to - a_span.from), 0.0f, 1.0f) : 0.0f;
								stops.push_back({ a_run, &a_span, float3::Lerp(a_span.fromPart, a_span.toPart, f), float3::Lerp(a_span.start, a_span.end, f) });
							};
							for (const auto* span : chain) {
								if (span->from >= end)
									break;
								const float last = std::min(span->to, end);
								const int parts = std::max(static_cast<int>(std::ceil((last - span->from) / step)), 1);
								for (int k = 0; k < parts; ++k)
									stop(*span, std::lerp(span->from, last, static_cast<float>(k) / static_cast<float>(parts)));
								if (last >= end || span == chain.back())
									stop(*span, last);
							}
							if (stops.size() < 2)
								continue;
							const auto texture = [&](const Stop& a_stop) {
								std::array<float, 2> uv{ a_stop.aside * a_stop.span->piece->acrossUV[0], a_stop.aside * a_stop.span->piece->acrossUV[1] };
								for (size_t k = 0; k < 3; ++k) {
									const auto& vertex = asset.cardVertices[a_stop.span->piece->vertex[k]];
									uv[0] += vertex.u * (&a_stop.part.x)[k];
									uv[1] += vertex.v * (&a_stop.part.x)[k];
								}
								return uv;
							};
							if (!axes.Empty())
								Curl(stops, texture, beside[0] ? -FLT_MAX : lo - at, beside[1] ? FLT_MAX : hi - at, Hash01(static_cast<uint32_t>(key), cuts.sheet) < 0.5f ? -1.0f : 1.0f);
							const float tolerance = axes.Empty() ? kPointTolerance : std::max(kPointTolerance, kCurlTolerance * asset.paintedCurl.amplitude);
							const float textureTolerance = axes.Empty() ? kPointTexture : kCurlTexture;
							Strand strand;
							// The first of every lock's before the second of any.
							strand.order = Reversed(i) + 1e-4f * Hash01(seed, 9);
							// Wisps lean to the lock on their side, not single strands.
							const float off = at - 0.5f * (lo + hi);
							const uint32_t side = off < 0.0f ? 0u : 1u, wisp = Mix(static_cast<uint32_t>(static_cast<int>(std::floor(off / kWispWidth + 0.5f)))) + Mix(static_cast<uint32_t>(key) * 31u + cuts.sheet);
							const float lean = kLeanMost * Hash01(wisp, 4);
							for (size_t k = 0; k < stops.size();) {
								strand.points.push_back(StrandPoint(stops[k].span->piece->vertex, stops[k].span->piece->point, stops[k].part, pointAt, stops[k].run, beside[side]));
								auto& point = strand.points.back();
								const auto& piece = *stops[k].span->piece;
								const float aside = stops[k].aside, along = std::sin(stops[k].turn), over = std::cos(stops[k].turn);
								point.position += piece.across * aside;
								point.u += piece.acrossUV[0] * aside;
								point.v += piece.acrossUV[1] * aside;
								point.acrossU = piece.acrossUV[0] * over - piece.runUV[0] * along;
								point.acrossV = piece.acrossUV[1] * over - piece.runUV[1] * along;
								point.turn = stops[k].turn;
								point.lift = stops[k].lift;
								point.seed = seed & 0xFFFFu;
								point.lean = point.movers[1].vertex == kNone ? 0.0f : lean;
								if (point.movers[1].vertex == kNone)
									point.movers[1] = point.movers[0];
								point.across = at - base + aside;
								point.off = off;
								point.along = (stops[k].run - start) / (end - start);
								if (k + 1 == stops.size())
									break;
								size_t next = k + 1;
								const auto from = texture(stops[k]);
								while (next + 1 < stops.size() && stops[next + 1].run - stops[k].run <= kPointFurthest) {
									const auto& ahead = stops[next + 1];
									const auto to = texture(ahead);
									const bool straight = std::ranges::all_of(stops.begin() + k + 1, stops.begin() + next + 1, [&](const Stop& a_s) {
										const float f = (a_s.run - stops[k].run) / std::max(ahead.run - stops[k].run, 1e-6f);
										const auto uv = texture(a_s);
										return (float3::Lerp(stops[k].position, ahead.position, f) - a_s.position).Length() + std::abs(std::lerp(stops[k].aside, ahead.aside, f) - a_s.aside) + std::abs(std::lerp(stops[k].lift, ahead.lift, f) - a_s.lift) <= tolerance &&
										       std::abs(std::lerp(from[0], to[0], f) - uv[0]) + std::abs(std::lerp(from[1], to[1], f) - uv[1]) <= textureTolerance;
									});
									if (!straight)
										break;
									++next;
								}
								k = next;
							}
							strands.push_back(std::move(strand));
						}
					}
				}
				std::ranges::sort(strands, {}, &Strand::order);
				for (const auto& strand : strands) {
					asset.cardStrandPoints.insert(asset.cardStrandPoints.end(), strand.points.begin(), strand.points.end());
					asset.cardStrandEnds.push_back(static_cast<uint32_t>(asset.cardStrandPoints.size()));
				}
			}

			template <class Piece>
			void Slopes(Piece& io_piece) const
			{
				const Point &a = points[io_piece.point[0]], &b = points[io_piece.point[1]], &c = points[io_piece.point[2]];
				const float ba = b.across - a.across, ca = c.across - a.across, br = b.run - a.run, cr = c.run - a.run, twice = ba * cr - ca * br;
				if (std::abs(twice) <= 1e-5f)
					return;
				io_piece.across = ((b.position - a.position) * cr - (c.position - a.position) * br) / twice;
				if (io_piece.across.Length() > 2.0f)
					io_piece.across = Normalized(io_piece.across);
				const auto slopes = [&](size_t a_k, float a_a, float a_b, float a_c) {
					io_piece.acrossUV[a_k] = std::clamp(((a_b - a_a) * cr - (a_c - a_a) * br) / twice, -0.2f, 0.2f);
					io_piece.runUV[a_k] = std::clamp(((a_c - a_a) * ba - (a_b - a_a) * ca) / twice, -0.2f, 0.2f);
				};
				const auto vertex = [&](size_t a_k) -> const CardVertex& { return asset.cardVertices[io_piece.vertex[a_k]]; };
				slopes(0, vertex(0).u, vertex(1).u, vertex(2).u);
				slopes(1, vertex(0).v, vertex(1).v, vertex(2).v);
			}

			/**
			 * Leads a strand along the curls painted about its line: to the side as they are painted, and off the card a quarter
			 * of a turn apart from that, which makes a coil of it. a_least and a_most: how far it may go before the card ends.
			 */
			template <class Stop, class Texture>
			void Curl(std::vector<Stop>& io_stops, const Texture& a_texture, float a_least, float a_most, float a_hand) const
			{
				const auto& curl = asset.paintedCurl;
				const float furthest = kCurlFurthest * curl.amplitude, least = std::max(a_least, -furthest), most = std::max(std::min(a_most, furthest), least);
				float aside = 0.0f;
				for (size_t k = 0; k + 1 < io_stops.size(); ++k) {
					auto& stop = io_stops[k];
					stop.aside = aside;
					const auto uv = a_texture(stop);
					const auto& piece = *stop.span->piece;
					CardsToStrands::Vec3 tensor;
					axes.Accumulate({ uv[0], uv[1] }, 1.0f, tensor);
					float clear = 0.0f;
					const auto axis = axes.Axis(tensor, clear);
					float over = axis.x * piece.runUV[1] - axis.y * piece.runUV[0], along = axis.y * piece.acrossUV[0] - axis.x * piece.acrossUV[1];
					if (piece.acrossUV[0] * piece.runUV[1] - piece.acrossUV[1] * piece.runUV[0] < 0.0f) {
						over = -over;
						along = -along;
					}
					if (along < 0.0f) {
						over = -over;
						along = -along;
					}
					const float slope = std::tan(std::min(std::atan2(std::abs(over), along), kCurlSteepest)) * (over < 0.0f ? -1.0f : 1.0f) * clear * std::min(2.0f * painted.Sample(uv[0], uv[1]), 1.0f);
					const float step = io_stops[k + 1].run - stop.run;
					aside = std::clamp(aside + (slope - aside / (kCurlHome * curl.length)) * step, least, most);
				}
				io_stops.back().aside = aside;
				for (int round = 0; round < 2; ++round)
					for (size_t k = 1; k + 1 < io_stops.size(); ++k)
						io_stops[k].aside = 0.25f * (io_stops[k - 1].aside + 2.0f * io_stops[k].aside + io_stops[k + 1].aside);
				for (size_t k = 0; k < io_stops.size(); ++k) {
					const auto &before = io_stops[k > 0 ? k - 1 : 0], &after = io_stops[std::min(k + 1, io_stops.size() - 1)];
					const float slope = after.run - before.run > 1e-4f ? (after.aside - before.aside) / (after.run - before.run) : 0.0f;
					io_stops[k].turn = std::clamp(std::atan(slope), -kCurlSteepest, kCurlSteepest);
					io_stops[k].lift = a_hand * std::clamp(slope * curl.length / (2.0f * std::numbers::pi_v<float>), -curl.amplitude, curl.amplitude);
				}
			}

			/** The lock so many cuts beside another on its sheet, if there is one. */
			template <class Lock>
			static const Lock* LockAt(const std::vector<Lock>& a_locks, const std::unordered_map<uint64_t, uint32_t>& a_known, uint64_t a_lock, int a_by)
			{
				const auto it = a_known.find((a_lock & ~0xFFFFFFFFull) | static_cast<uint32_t>(static_cast<int>(static_cast<uint32_t>(a_lock)) + a_by));
				return it != a_known.end() ? &a_locks[it->second] : nullptr;
			}

			/** The digits of a number after the point, backwards: the first so many of them lie evenly between 0 and 1. */
			static float Reversed(uint32_t a_i)
			{
				float value = 0.0f;
				for (float digit = 0.5f; a_i > 0; a_i >>= 1, digit *= 0.5f)
					value += static_cast<float>(a_i & 1u) * digit;
				return value;
			}

			/** The point of a strand at so much of each corner of a triangle. */
			template <class Lock>
			CardStrandPoint StrandPoint(const std::array<uint32_t, 3>& a_vertices, const std::array<uint32_t, 3>& a_points, const float3& a_part, const std::vector<uint32_t>& a_pointAt, float a_run, const Lock* a_beside) const
			{
				const auto vertex = [&](size_t a_k) -> const CardVertex& { return asset.cardVertices[a_vertices[a_k]]; };
				const auto part = [&](size_t a_k) { return (&a_part.x)[a_k]; };
				CardStrandPoint point;
				point.run = a_run;
				float3 out, flow, aside;
				std::array<float, 4> colour{};
				for (size_t k = 0; k < 3; ++k) {
					const auto& corner = points[a_points[k]];
					point.position += corner.position * part(k);
					point.normal += vertex(k).normal * part(k);
					point.tangent += vertex(k).tangent * part(k);
					point.bitangent += vertex(k).bitangent * part(k);
					point.u += vertex(k).u * part(k);
					point.v += vertex(k).v * part(k);
					point.free += corner.free * part(k);
					out += corner.outward * part(k);
					aside += corner.aside * part(k);
					flow += Normalized(vertex(k).Flow()) * part(k);
					for (size_t c = 0; c < 4; ++c)
						colour[c] += static_cast<float>((vertex(k).colour >> (8 * c)) & 0xFFu) * part(k);
				}
				for (size_t c = 0; c < 4; ++c)
					point.colour = c == 0 ? static_cast<uint32_t>(std::lround(colour[0])) : point.colour | static_cast<uint32_t>(std::lround(colour[c])) << (8 * c);
				const size_t most = part(0) >= part(1) && part(0) >= part(2) ? 0 : part(1) >= part(2) ? 1 :
				                                                                                        2;
				point.flow = vertex(most).hair & 0xFFFFu;
				point.clump = vertex(most).hair >> 16 & 0xFFu;
				point.normal = Normalized(point.normal) * (point.normal.Dot(out) < 0.0f ? -1.0f : 1.0f);
				point.mirrored = point.normal.Cross(flow).Dot(aside) < 0.0f;

				float nearest = FLT_MAX;
				const auto consider = [&](const LockPlace& a_place, float a_off, LockPlace& o_place) {
					const float before = points[a_pointAt[a_place.vertex - firstVertex]].run, after = points[a_pointAt[a_place.next - firstVertex]].run;
					const float off = a_off + std::max({ before - a_run, a_run - after, 0.0f });
					if (off >= nearest)
						return;
					nearest = off;
					o_place = { a_place.vertex, a_place.next, after - before > 1e-4f ? std::clamp((a_run - before) / (after - before), 0.0f, 1.0f) : 0.0f };
				};
				for (size_t k = 0; k < 3; ++k)
					consider(points[a_points[k]].place, 0.0f, point.movers[0]);
				nearest = FLT_MAX;
				point.movers[1].vertex = kNone;
				if (a_beside) {
					const auto last = order.begin() + a_beside->last;
					for (auto it = std::lower_bound(order.begin() + a_beside->first, last, a_run - kMoverStep, [&](uint32_t a_i, float a_v) { return points[a_i].run < a_v; }); it != last && points[*it].run <= a_run + kMoverStep; ++it)
						if (const float off = (points[*it].position - point.position).Length(); off < 2.0f * width)
							consider(points[*it].place, 0.2f * off, point.movers[1]);
				}
				return point;
			}

			/** Whether a card may part at a vertex. */
			static bool Free(const CardVertex& a_vertex) { return a_vertex.Carried() && a_vertex.Loose(); }

			/** The four strongest bones of both. */
			static void MixBones(const CardVertex& a_a, const CardVertex& a_b, float a_f, CardVertex& o_vertex)
			{
				std::array<std::pair<float, uint32_t>, 8> bones{};
				size_t count = 0;
				const auto add = [&](const CardVertex& a_v, float a_share) {
					const std::array<uint32_t, 4> bone{ a_v.bones01 & 0xFFFFu, a_v.bones01 >> 16, a_v.bones23 & 0xFFFFu, a_v.bones23 >> 16 };
					for (int k = 0; k < 4; ++k) {
						const float weight = static_cast<float>((a_v.weights >> (8 * k)) & 0xFFu) / 255.0f * a_share;
						if (weight <= 0.0f)
							continue;
						const auto it = std::find_if(bones.begin(), bones.begin() + count, [&](const auto& a_e) { return a_e.second == bone[k]; });
						if (it != bones.begin() + count)
							it->first += weight;
						else
							bones[count++] = { weight, bone[k] };
					}
				};
				add(a_a, 1.0f - a_f);
				add(a_b, a_f);
				std::sort(bones.begin(), bones.begin() + count, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
				float total = 0.0f;
				for (int k = 0; k < 4; ++k)
					total += bones[k].first;
				std::array<float, 4> weights{};
				for (int k = 0; k < 4; ++k)
					weights[k] = total > 0.0f ? bones[k].first / total : 0.0f;
				o_vertex.bones01 = bones[0].second | bones[1].second << 16;
				o_vertex.bones23 = bones[2].second | bones[3].second << 16;
				o_vertex.weights = PackWeights(weights);
			}

			static uint32_t MixBytes(uint32_t a_a, uint32_t a_b, float a_f)
			{
				uint32_t mixed = 0;
				for (int k = 0; k < 4; ++k)
					mixed |= static_cast<uint32_t>(std::lround(std::lerp(static_cast<float>((a_a >> (8 * k)) & 0xFFu), static_cast<float>((a_b >> (8 * k)) & 0xFFu), a_f))) << (8 * k);
				return mixed;
			}

			static uint32_t MixFlow(uint32_t a_a, uint32_t a_b, float a_f)
			{
				const auto part = [&](int a_k) {
					const auto of = [&](uint32_t a_v) { return static_cast<float>(static_cast<int8_t>((a_v >> (8 * a_k)) & 0xFFu)); };
					return static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(std::lround(std::lerp(of(a_a), of(a_b), a_f)))));
				};
				return part(0) | part(1) << 8;
			}

			/** Where a cut meets a card: an edge it crosses, or a vertex put on it. */
			struct Crossing
			{
				float3 position;
				uint32_t sheet;
				int cut;
				float off = 0.0f;  // how far the cut has been moved about here
				bool fixed = false;
			};
			struct Move
			{
				uint32_t vertex, onto;
			};
			static constexpr int kNoCut = INT_MIN;

			StrandAssetData& asset;
			const uint32_t indices;
			const CoverageMask& painted;
			const bool laid;                         // whether strands are laid on the locks
			const CardsToStrands::PaintedAxes axes;  // which way the strands are painted; empty for hair painted without curls
			uint32_t firstVertex = 0;                // of the locks
			float width = kLockWidth;
			std::vector<uint32_t> placeOf;
			std::vector<float3> positions;
			std::vector<uint32_t> sheet;
			std::vector<float> across, run, snapped;
			std::vector<float3> outward;   // off the head, of every place; 0 where that is not known
			std::vector<float3> sideways;  // across the hair there, of any length
			std::vector<Corner> rest;
			std::unordered_map<uint64_t, uint32_t> made, pointOf;
			std::vector<Point> points;
			std::vector<int> cutOf;  // the cut a place was put on
			std::vector<Crossing> crossings;
			std::map<std::tuple<uint32_t, uint32_t, int>, uint32_t> crossingAt;
			std::vector<uint32_t> crossingOf;  // of the set's vertices
			std::vector<Move> moves;
			std::vector<uint32_t> order;  // of them, lock by lock and along each
			std::vector<std::pair<uint32_t, uint32_t>> cutVertices;
		};
	}

	uint32_t CardPlace(float a_across, float a_run)
	{
		constexpr float kAcrossSteps = 1024.0f, kRunSteps = 256.0f;  // per unit
		const auto steps = [](float a_v) { return static_cast<uint32_t>(std::lround(std::clamp(a_v, 0.0f, 65535.0f))); };
		return steps((a_across + 1.0f) * kAcrossSteps) | steps(a_run * kRunSteps) << 16;
	}

	void CutLocks(StrandAssetData& io_asset, const CoverageMask& a_painted, bool a_strands)
	{
		if (io_asset.carried && !io_asset.locks && !io_asset.cardIndices.empty())
			Cutter(io_asset, a_painted, a_strands).Run();
	}
}
