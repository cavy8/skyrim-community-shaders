#include "HairLocks.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>
#include <tuple>
#include <unordered_map>

#include "CardFollow.h"
#include "StrandGenerator.h"

namespace Strands
{
	namespace
	{
		constexpr float kLockWidth = 0.3f;        // units (about 4 mm), on average
		constexpr float kWidthVariation = 0.7f;   // of it: how far the cuts are from even
		constexpr float kSnap = 0.16f;            // of it: a vertex this near a cut is put on it, or slivers are cut off there
		constexpr size_t kMostVertices = 250000;  // past this the locks are cut wider
		constexpr int kMostCuts = 64;             // of one triangle
		constexpr float kWeld = 0.001f;           // units: positions no further apart are one
		constexpr float kAlongFlow = 20.0f;       // how much worse it is for a cut to leave the flow than for a lock to be wider or narrower
		constexpr float kAcrossRun = 1.0f;        // the same for the distance along the hair
		constexpr int kSolverRounds = 800;
		constexpr float kSolverError = 1e-4f;    // of the start's
		constexpr float kReachAlong = 0.45f;     // units along a lock over which its vertices go alike
		constexpr float kOwnWay = 0.7f;          // how differently two locks side by side take after the same strands (the exponent's range)
		constexpr float kAcrossSteps = 1024.0f;  // of CardVertex::place, per unit, across the hair
		constexpr float kRunSteps = 256.0f;      // and along it
		constexpr float kAcrossSpan = 32.0f;     // units across after which it starts again (a lock never does)
		constexpr uint32_t kNone = 0xFFFFFFFFu;
		constexpr uint32_t kMostStrays = 1800;  // on a whole head
		constexpr float kStrayEvery = 4.0f;     // units of lock there are to one, at least
		constexpr float kStrayShortest = 2.0f;  // units
		constexpr float kStrayLongest = 16.0f;
		constexpr float kStrayOff = 0.9f;     // units: how far off its lock the end of the furthest is
		constexpr float kStrayReach = 0.35f;  // units along a lock over which its middle is taken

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
			explicit Cutter(StrandAssetData& io_asset) :
				asset(io_asset), indices(io_asset.HairIndexCount()) {}

			void Run()
			{
				if (indices < 3)
					return;
				Weld();
				Measure();
				const size_t vertices = asset.cardVertices.size(), count = asset.cardIndices.size();
				while (!Cut()) {
					asset.cardVertices.resize(vertices);
					asset.cardIndices.resize(count);
					width *= 1.6f;
				}
				Bind();
				Stray();
				asset.lockFirstVertex = static_cast<uint32_t>(vertices);
				asset.lockFirstIndex = static_cast<uint32_t>(count);
			}

		private:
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
				for (size_t i = 0; i < snapped.size(); ++i) {
					if (sheet[i] == kNone)
						continue;
					const Cuts cuts{ sheet[i], width };
					const int k = cuts.Lock(snapped[i]);
					const float lo = cuts.At(k), hi = cuts.At(k + 1);
					if (snapped[i] - lo < kSnap * width)
						snapped[i] = lo;
					else if (hi - snapped[i] < kSnap * width)
						snapped[i] = hi;
				}
				made.clear();
				pointOf.clear();
				points.clear();
				cutVertices.clear();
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
						// Its place across starts again every span, on a copy of the vertices.
						const int span = known ? static_cast<int>(std::floor((across[place[0]] + across[place[1]] + across[place[2]]) / (3.0f * kAcrossSpan))) : 0;
						for (int k = 0; k < 3; ++k)
							asset.cardIndices.push_back(Make({ v[k], v[k], 0, across[place[k]] }, known ? sheet[place[0]] : kNone, span, false, static_cast<float>(span) * kAcrossSpan));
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
					const float x = std::clamp((a_corner.across - a_base + 1.0f) * kAcrossSteps, 0.0f, 65535.0f), y = std::clamp(std::lerp(run[p], run[q], f) * kRunSteps, 0.0f, 65535.0f);
					vertex.place = static_cast<uint32_t>(std::lround(x)) | static_cast<uint32_t>(std::lround(y)) << 16;
				}
				vertex.hair = (vertex.hair & 0xFF00FFFFu) | seed << 16;
				if (a_cut) {
					const auto [lo, hi] = std::minmax(p, q);
					const auto [known, newPoint] = pointOf.try_emplace(key(lo, hi), static_cast<uint32_t>(points.size()));
					if (newPoint) {
						Point point;
						point.position = vertex.position;
						point.run = std::lerp(run[p], run[q], f);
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
				return it->second;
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
						// The same value lies on the other side of a hole or a fork, too.
						if ((other.position - own.position).Length() > 4.0f * width + 1.5f * std::abs(off))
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
			}

			/** Single hairs off the locks. */
			void Stray()
			{
				struct Lock
				{
					size_t first, last;
					float length;
				};
				std::vector<Lock> locks;
				double length = 0.0;
				for (size_t i = 0; i < order.size();) {
					size_t j = i + 1;
					while (j < order.size() && points[order[j]].lock == points[order[i]].lock)
						++j;
					if (const float l = points[order[j - 1]].run - points[order[i]].run; l >= kStrayShortest) {
						locks.push_back({ i, j, l });
						length += l;
					}
					i = j;
				}
				const auto wanted = static_cast<uint32_t>(std::min(length / kStrayEvery, static_cast<double>(kMostStrays)));
				if (wanted == 0)
					return;

				struct Hair
				{
					uint32_t order;
					std::array<CardVertex, StrandAssetData::kStrayPoints> points;
				};
				std::vector<Hair> hairs;
				size_t at = 0;
				double passed = 0.0;
				for (uint32_t i = 0; i < wanted; ++i) {
					const double here = (i + Hash01(i, 1)) * length / wanted;
					while (at + 1 < locks.size() && passed + locks[at].length < here)
						passed += locks[at++].length;
					Hair hair;
					hair.order = Mix(i * 0x9E3779B9u + 77u);
					// Another start where the lock is broken past the first.
					for (uint32_t go = 0; go < 3; ++go)
						if (Follows(locks[at].first, locks[at].last, i + go * wanted, hair.points)) {
							hairs.push_back(std::move(hair));
							break;
						}
				}
				std::ranges::sort(hairs, {}, &Hair::order);
				for (const auto& hair : hairs) {
					const auto base = static_cast<uint32_t>(asset.cardVertices.size());
					for (auto vertex : hair.points)
						for (const uint32_t side : { 2u << 24, 6u << 24 }) {
							vertex.hair = (vertex.hair & 0xFFFFFFu) | side;
							asset.cardVertices.push_back(vertex);
						}
					// Seen from either side, whatever the hair's material culls.
					for (uint32_t k = 0; k + 1 < StrandAssetData::kStrayPoints; ++k)
						for (const uint32_t corner : { 0u, 1u, 2u, 2u, 1u, 3u, 0u, 2u, 1u, 2u, 3u, 1u })
							asset.cardIndices.push_back(base + 2 * k + corner);
				}
				asset.strayCount = static_cast<uint32_t>(hairs.size());
			}

			/** The points of a single hair that leaves the lock a_first to a_last of the points in order. False where the lock is broken. */
			bool Follows(size_t a_first, size_t a_last, uint32_t a_seed, std::array<CardVertex, StrandAssetData::kStrayPoints>& o_points) const
			{
				constexpr auto count = StrandAssetData::kStrayPoints;
				const float from = points[order[a_first]].run, to = points[order[a_last - 1]].run;
				const float start = std::max(from + (to - from) * 0.5f * Hash01(a_seed, 2), to - kStrayLongest);
				const float step = (to - start) * (0.7f + 0.3f * Hash01(a_seed, 3)) / (count - 1);
				std::array<float3, count> place, out;
				for (uint32_t k = 0; k < count; ++k) {
					const float here = start + step * static_cast<float>(k);
					const auto begin = std::lower_bound(order.begin() + a_first, order.begin() + a_last, here - kStrayReach, [&](uint32_t a_i, float a_run) { return points[a_i].run < a_run; });
					float total = 0.0f, u = 0.0f, v = 0.0f, nearest = FLT_MAX;
					float3 sum;
					uint32_t own = kNone;
					// Of the pieces of the lock at one place, the one the hair is on.
					for (auto it = begin; it != order.begin() + a_last && points[*it].run <= here + kStrayReach; ++it) {
						const auto& point = points[*it];
						const float off = std::abs(point.run - here) + (k > 0 ? (point.position - place[k - 1]).Length() : 0.0f);
						if (off < nearest) {
							nearest = off;
							own = *it;
						}
					}
					if (own == kNone || nearest > 2.0f * kStrayReach + 1.5f * step)
						return false;
					const auto& vertex = asset.cardVertices[points[own].vertex];
					for (auto it = begin; it != order.begin() + a_last && points[*it].run <= here + kStrayReach; ++it) {
						const auto& other = asset.cardVertices[points[*it].vertex];
						if ((other.position - vertex.position).Length() > 2.0f * kStrayReach + width || std::abs(other.u - vertex.u) + std::abs(other.v - vertex.v) > 0.1f)
							continue;
						const float weight = std::max(1.0f - std::abs(points[*it].run - here) / kStrayReach, 0.05f);
						sum += other.position * weight;
						u += other.u * weight;
						v += other.v * weight;
						total += weight;
					}
					auto& point = o_points[k];
					point = vertex;
					place[k] = sum / total;
					// Onto another piece of the lock across a gap: not one hair.
					if (k > 0 && (place[k] - place[k - 1]).Length() > 1.3f * step + kStrayReach)
						return false;
					point.u = u / total;
					point.v = v / total;
					out[k] = Normalized(vertex.normal);
					if (out[k].Dot(place[k] - asset.headCentre) < 0.0f)
						out[k] = -out[k];
				}
				const float off = kStrayOff * (0.1f + 0.9f * Hash01(a_seed, 4) * Hash01(a_seed, 5)) * std::min(step * (count - 1) / 6.0f, 1.0f);
				const float aside = 2.0f * Hash01(a_seed, 6) - 1.0f, turns = 4.0f + 6.0f * Hash01(a_seed, 7), phase = 6.2832f * Hash01(a_seed, 8);
				std::array<float3, count> drawn;
				for (uint32_t k = 0; k < count; ++k) {
					const float t = static_cast<float>(k) / (count - 1);
					const float3 along = Normalized(place[std::min(k + 1, count - 1)] - place[k > 0 ? k - 1 : 0]);
					const float3 side = along.Cross(out[k]);
					const float gone = off * std::pow(t, 1.4f);
					drawn[k] = place[k] + out[k] * (0.02f + gone + 0.12f * off * t * std::sin(turns * t + phase)) + side * (gone * aside + 0.15f * off * t * std::cos(turns * t + phase));
				}
				const uint32_t shade = 1 + Mix(a_seed + 991u) % 255;
				for (uint32_t k = 0; k < count; ++k) {
					auto& point = o_points[k];
					const float3 along = Normalized(drawn[std::min(k + 1, count - 1)] - drawn[k > 0 ? k - 1 : 0]);
					if (along.LengthSquared() < 0.5f)
						return false;
					point.position = drawn[k];
					point.normal = Normalized(out[k] - along * out[k].Dot(along));
					point.bitangent = along;
					point.tangent = along.Cross(point.normal);
					point.hair = 127u << 8 | shade << 16;
					point.place = (Mix(a_seed + 5u) & 0xFFFFu) | static_cast<uint32_t>(std::lround(256.0f * static_cast<float>(k) / (count - 1))) << 16;
				}
				return true;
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

			/** A corner of a lock, whichever of the card's sides and copies it is on. */
			struct Point
			{
				float3 position;
				float run = 0.0f;
				float held = 0.0f;  // 1 on what is not cut (a braid, a band, hair that stays), with which it must go
				uint64_t lock = 0;
				uint32_t vertex = 0;  // one of those made there
				Follow follow;
			};

			StrandAssetData& asset;
			const uint32_t indices;
			float width = kLockWidth;
			std::vector<uint32_t> placeOf;
			std::vector<float3> positions;
			std::vector<uint32_t> sheet;
			std::vector<float> across, run, snapped;
			std::vector<Corner> rest;
			std::unordered_map<uint64_t, uint32_t> made, pointOf;
			std::vector<Point> points;
			std::vector<uint32_t> order;  // of them, lock by lock and along each
			std::vector<std::pair<uint32_t, uint32_t>> cutVertices;
		};
	}

	void CutLocks(StrandAssetData& io_asset)
	{
		if (io_asset.carried && io_asset.lockFirstIndex == 0 && !io_asset.cardIndices.empty())
			Cutter(io_asset).Run();
	}
}
