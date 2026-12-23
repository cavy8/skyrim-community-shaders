// lock_check [-o <dir>] <mesh.ctsm>...: CutLocks on real hair.
//
// Converts each hair as cards carried by strands and cuts it into locks. FAIL: at rest the locks are not the
// cards again (their area, texture and all, to half a hundredth), an index or a guide is out of range, or the two sides of a card
// are not cut alike, or moving the locks by their movers (BuildCardMesh) puts them elsewhere than moving each
// vertex by its own guides. Prints how much finer the mesh became, the time the cutting took, how wide the locks
// are, how much of the hair that hangs loose was cut, how many movers it has and how far off they put it.
//
// -o writes each hair's locks for drawing: <name>.locks and <name>.wide.locks, per triangle corner position, uv, lock, across, along.
//
// Build: as cache_check.cpp, with HairLocks.cpp and CardMovers.cpp.
#define main CacheMain
#include "cache_check.cpp"
#undef main

#include "CardMovers.h"
#include "HairLocks.h"

#include <map>
#include <set>

namespace
{
	/** Whether two ways to go by the guides (CardVertex::guides, along and follow) are more than a rounding apart. */
	bool Differ(const std::array<uint32_t, 8>& a_a, const std::array<uint32_t, 8>& a_b)
	{
		std::map<uint32_t, std::array<double, 2>> weights, alongs;
		for (int side = 0; side < 2; ++side) {
			const auto& way = side ? a_b : a_a;
			for (uint32_t k = 0; k < 6; ++k) {
				const uint32_t guide = way[k / 2] >> (16 * (k % 2)) & 0xFFFFu;
				const double weight = (way[6 + k / 4] >> (8 * (k % 4)) & 0xFFu) / 255.0;
				weights[guide][side] += weight;
				alongs[guide][side] += weight * ((way[3 + k / 2] >> (16 * (k % 2))) & 0xFFFFu) / 2048.0;
			}
		}
		double off = 0.0;
		for (const auto& [guide, weight] : weights)
			off += std::abs(weight[0] - weight[1]) + std::abs(alongs[guide][0] - alongs[guide][1]);
		return off > 0.25;
	}

	/** Where a point of a hair swung about by its guides, each bending its own way, goes from a_position. */
	float3 Swung(const StrandAssetData& a_hair, const CardMover& a_mover, const float3& a_position)
	{
		float3 moved;
		float total = 0.0f;
		for (uint32_t k = 0; k < CardsToStrands::CardVertex::kGuides; ++k) {
			const auto weight = static_cast<float>((a_mover.follow[k / 4] >> (8 * (k % 4))) & 0xFFu);
			if (weight <= 0.0f)
				break;
			const uint32_t guide = (a_mover.guides[k / 2] >> (16 * (k % 2))) & 0xFFFFu;
			const float along = static_cast<float>((a_mover.along[k / 2] >> (16 * (k % 2))) & 0xFFFFu) / 2048.0f / static_cast<float>(a_hair.pointsPerStrand - 1);
			const float3 root = a_hair.points[guide * a_hair.pointsPerStrand].position, off = a_position - root;
			float3 axis(std::sin(root.x * 0.6f + guide), std::cos(root.y * 0.6f + guide), 0.4f);
			axis.Normalize();
			const float angle = 0.8f * std::pow(along, 1.5f), s = std::sin(angle), c = std::cos(angle);
			moved += (axis.Cross(off) * s + axis.Cross(axis.Cross(off)) * (1.0f - c)) * weight;
			total += weight;
		}
		return total > 0.0f ? a_position + moved * (static_cast<float>((a_mover.follow[1] >> 16) & 0xFFu) / 255.0f / total) : a_position;
	}
}

int main(int argc, char** argv)
{
	std::string folder;
	int failures = 0;
	for (int a = 1; a < argc; ++a) {
		if (std::string(argv[a]) == "-o" && a + 1 < argc) {
			folder = argv[++a];
			continue;
		}
		HairMeshData mesh;
		std::string name = argv[a], error;
		name = name.substr(name.find_last_of("/\\") + 1);
		StrandStyle style;
		StrandAssetData hair;
		if (!ReadMesh(argv[a], mesh)) {
			std::printf("%-34s unreadable\n", name.c_str());
			++failures;
			continue;
		}
		if (!GenerateStrands(mesh, style, hair, error)) {
			std::printf("%-34s not converted: %s\n", name.c_str(), error.c_str());
			continue;
		}
		const size_t ownVertices = hair.cardVertices.size(), ownIndices = hair.cardIndices.size();
		if (const auto& curl = hair.paintedCurl)
			std::printf("%-34s painted with %s %.2f long swinging %.2f\n", name.c_str(), curl.coiled ? "curls" : "waves", curl.length, curl.amplitude);
		const auto start = std::chrono::steady_clock::now();
		CutLocks(hair);
		const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

		const auto& v = hair.cardVertices;
		// Single hairs come last: they are no part of the cards. Their points follow on one another.
		bool ok = !hair.lockSets.empty() && hair.lockSets.size() <= 2 && hair.lockSets.front().firstVertex == ownVertices && hair.lockSets.front().firstIndex == ownIndices && hair.lockPlaces.size() == v.size() - ownVertices;
		for (size_t s = 0; ok && s < hair.lockSets.size(); ++s) {
			const LockSet& set = hair.lockSets[s];
			const size_t vertices = set.firstVertex, indices = set.firstIndex;
			const size_t endVertex = s + 1 < hair.lockSets.size() ? hair.lockSets[s + 1].firstVertex : v.size(), endIndex = s + 1 < hair.lockSets.size() ? hair.lockSets[s + 1].firstIndex : hair.cardIndices.size();
			const size_t lastVertex = endVertex - set.strayCount * 2 * StrandAssetData::kStrayPoints, lastIndex = indices + set.indexCount;
			ok = lastIndex > indices && endIndex == lastIndex + set.strayCount * StrandAssetData::kStrayIndices;
			for (size_t i = indices; i < endIndex; ++i)
				ok = ok && hair.cardIndices[i] >= (i < lastIndex ? vertices : lastVertex) && hair.cardIndices[i] < endVertex;
			float longest = 0.0f;
			for (size_t i = lastVertex; i + 2 < endVertex; i += 2)
				if ((i - lastVertex) / 2 % StrandAssetData::kStrayPoints + 1 < StrandAssetData::kStrayPoints)
					longest = std::max(longest, (v[i + 2].position - v[i].position).Length());
			ok = ok && longest < 4.0f && std::ranges::all_of(v, [](const CardVertex& a_v) { return std::isfinite(a_v.position.x + a_v.position.y + a_v.position.z + a_v.normal.x + a_v.tangent.x); });
			// The area in space, and in the texture weighed by where it lies there.
			const auto measure = [&](size_t a_from, size_t a_to, bool a_loose) {
				std::array<double, 4> sum{};
				for (size_t t = a_from; t + 2 < a_to; t += 3) {
					const uint32_t* i = &hair.cardIndices[t];
					if (std::max({ i[0], i[1], i[2] }) >= lastVertex) {
						ok = false;
						return sum;
					}
					if (a_loose && !(v[i[0]].Loose() && v[i[1]].Loose() && v[i[2]].Loose() && v[i[0]].Carried() && v[i[1]].Carried() && v[i[2]].Carried()))
						continue;
					const double space = 0.5 * (v[i[1]].position - v[i[0]].position).Cross(v[i[2]].position - v[i[0]].position).Length();
					const double texture = 0.5 * ((v[i[1]].u - v[i[0]].u) * (v[i[2]].v - v[i[0]].v) - (v[i[2]].u - v[i[0]].u) * (v[i[1]].v - v[i[0]].v));
					sum[0] += space;
					sum[1] += texture;
					sum[2] += texture * (v[i[0]].u + v[i[1]].u + v[i[2]].u) / 3.0;
					sum[3] += space * (v[i[0]].v + v[i[1]].v + v[i[2]].v) / 3.0;
				}
				return sum;
			};
			const auto cards = measure(0, ownIndices, false), locks = measure(indices, lastIndex, false), loose = measure(0, ownIndices, true);
			double texture = 0.0;
			for (int k = 0; k < 4; ++k) {
				const double size = std::max(std::abs(cards[k]), k == 1 || k == 2 ? 0.05 : 1.0);
				texture = std::max(texture, std::abs(cards[k] - locks[k]) / size);
			}
			ok = ok && texture < 5e-3;
			// Seams: a side of a triangle that no other goes along is a rim. Locks have the rims of the cards and no more,
			// unless one kept a vertex its neighbour gave up. The
			// normals tell the sides of a card apart, so a triangle turned over shows as a rim, too.
			const auto rim = [&](size_t a_from, size_t a_to) {
				std::map<std::array<int64_t, 7>, std::pair<int, double>> edges;
				for (size_t t = a_from; t + 2 < a_to; t += 3) {
					const uint32_t* i = &hair.cardIndices[t];
					const bool front = (v[i[1]].position - v[i[0]].position).Cross(v[i[2]].position - v[i[0]].position).Dot(v[i[0]].normal + v[i[1]].normal + v[i[2]].normal) > 0.0f;
					for (size_t k = 0; k < 3; ++k) {
						const float3 &a = v[i[k]].position, &b = v[i[(k + 1) % 3]].position;
						const auto q = [](float a_x) { return static_cast<int64_t>(std::llround(a_x * 1000.0f)); };
						const std::array<int64_t, 3> from{ q(a.x), q(a.y), q(a.z) }, to{ q(b.x), q(b.y), q(b.z) };
						if (from == to)
							continue;
						const auto& [lo, hi] = std::minmax(from, to);
						auto& edge = edges[{ lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], front }];
						edge.first += from < to ? 1 : -1;
						edge.second = (b - a).Length();
					}
				}
				std::array<double, 2> length{};
				for (const auto& [key, edge] : edges) {
					length[0] += std::abs(edge.first) * edge.second;
					length[1] += edge.second;
				}
				return length;
			};
			const auto rimCards = rim(0, ownIndices), rimLocks = rim(indices, lastIndex);
			const double seams = 100.0 * (rimLocks[0] - rimCards[0]) / rimLocks[1];
			ok = ok && seams < 1.0;
			for (size_t i = vertices; i < lastVertex; ++i)
				for (size_t k = 0; v[i].Carried() && k < CardsToStrands::CardVertex::kGuides; ++k)
					ok = ok && v[i].Guide(k) < hair.guideCount;

			// The two sides of a card modelled twice stay copies of each other, in the cards and in the locks.
			const auto paired = [](size_t a_from, size_t a_to, const auto& a_at) {
				std::map<std::array<std::array<int64_t, 3>, 3>, std::pair<int, double>> found;
				for (size_t t = a_from; t + 2 < a_to; t += 3) {
					std::array<std::array<int64_t, 3>, 3> key;
					for (size_t k = 0; k < 3; ++k) {
						const auto p = a_at(t + k);
						key[k] = { std::llround(p.x * 10000.0), std::llround(p.y * 10000.0), std::llround(p.z * 10000.0) };
					}
					std::ranges::sort(key);
					auto& here = found[key];
					++here.first;
					here.second += 0.5 * (a_at(t + 1) - a_at(t)).Cross(a_at(t + 2) - a_at(t)).Length();
				}
				double all = 0.0, twice = 0.0;
				for (const auto& [key, here] : found) {
					all += here.second;
					twice += here.first > 1 ? here.second : 0.0;
				}
				return all > 0.0 ? 100.0 * twice / all : 0.0;
			};
			const auto converted = [&](size_t a_i) { return v[hair.cardIndices[a_i]].position; };
			const double twiceMesh = paired(0, mesh.indices.size(), [&](size_t a_i) { return mesh.positions[mesh.indices[a_i]]; });
			const double twiceCards = paired(0, ownIndices, converted), twiceLocks = paired(indices, lastIndex, converted);
			ok = ok && twiceCards > twiceMesh - 1.0 && twiceLocks > twiceMesh - 1.0;

			// The vertices of one lock at one place go alike, whichever side of the card they are on, or it
			// would tear. A lock is told by a byte, which locks side by side never share.
			std::map<std::array<int64_t, 3>, std::set<std::pair<uint32_t, std::array<uint32_t, 8>>>> ways;
			for (size_t i = vertices; i < lastVertex; ++i) {
				const uint32_t lock = (v[i].hair >> 16) & 0xFFu;
				if (lock == 0 || !v[i].Loose())
					continue;
				const auto q = [](float a_x) { return static_cast<int64_t>(std::llround(a_x * 1000.0f)); };
				ways[{ q(v[i].position.x), q(v[i].position.y), q(v[i].position.z) }].insert({ lock, { v[i].guides[0], v[i].guides[1], v[i].guides[2], v[i].along[0], v[i].along[1], v[i].along[2], v[i].follow[0], v[i].follow[1] } });
			}
			size_t apart = 0;
			for (const auto& [place, here] : ways)
				for (auto first = here.begin(); first != here.end(); ++first)
					for (auto second = std::next(first); second != here.end() && second->first == first->first; ++second)
						apart += Differ(first->second, second->second);
			// How far across the hair the cut triangles reach: a lock's width, or less.
			double cut = 0.0;
			std::vector<double> widths;
			for (size_t t = indices; t + 2 < lastIndex; t += 3) {
				const uint32_t* i = &hair.cardIndices[t];
				const auto place = [&](int a_k) { return std::pair{ static_cast<float>(v[i[a_k]].place & 0xFFFF) / 1024.0f, static_cast<float>(v[i[a_k]].place >> 16) / 256.0f }; };
				const auto [least, most] = std::minmax({ place(0).first, place(1).first, place(2).first });
				if (!v[i[0]].Loose() || ((v[i[0]].hair >> 16) & 0xFF) == 0 || most - least < 1e-3f)
					continue;
				const double space = 0.5 * (v[i[1]].position - v[i[0]].position).Cross(v[i[2]].position - v[i[0]].position).Length();
				cut += space;
				widths.push_back(most - least);
			}
			// The locks swung by their movers, and every vertex by its own guides.
			const auto moving = BuildCardMesh(hair);
			const size_t firstMover = moving.lockFirstMovers[s], endMover = s + 1 < moving.lockFirstMovers.size() ? moving.lockFirstMovers[s + 1] : moving.movers.size();
			std::vector<float> misses;
			float swung = 0.0f;
			for (size_t i = vertices; i < lastVertex; ++i) {
				const auto& vertex = moving.vertices[i];
				ok = ok && vertex.mover >= firstMover && vertex.mover < endMover && vertex.nextMover >= firstMover && vertex.nextMover < endMover && vertex.share >= 0.0f && vertex.share <= 1.0f;
				if (vertex.mover >= moving.movers.size() || vertex.nextMover >= moving.movers.size() || !v[i].Carried())
					continue;
				const float3 own = Swung(hair, { v[i].position, v[i].bones01, v[i].bones23, v[i].weights, v[i].guides, v[i].along, v[i].follow }, v[i].position);
				misses.push_back((float3::Lerp(Swung(hair, moving.movers[vertex.mover], v[i].position), Swung(hair, moving.movers[vertex.nextMover], v[i].position), vertex.share) - own).Length());
				swung = std::max(swung, (own - v[i].position).Length());
			}
			std::ranges::sort(misses);
			const auto miss = [&](double a_p) { return misses.empty() ? 0.0f : misses[static_cast<size_t>(a_p * static_cast<double>(misses.size() - 1))]; };
			ok = ok && miss(0.5) < 0.02f && miss(0.99) < 0.2f;
			std::printf("%-34s %zu movers for the cards, %zu for the locks; swung up to %.1f units they miss by %.4f (median), %.3f (99%%), %.2f (most)\n", name.c_str(), static_cast<size_t>(moving.lockFirstMovers.front()), endMover - firstMover, swung, miss(0.5), miss(0.99), miss(1.0));
			std::ranges::sort(widths);
			const auto at = [&](double a_p) { return widths.empty() ? 0.0 : widths[static_cast<size_t>(a_p * static_cast<double>(widths.size() - 1))]; };
			ok = ok && apart <= 5;
			size_t swinging = 0, unknown = 0;
			for (size_t i = 0; i < ownVertices; ++i) {
				swinging += v[i].Carried();
				unknown += (v[i].hair & 0xFFFFu) == 0;
			}
			std::printf("%-34s %3zu%% swings, flow unknown on %zu, %6zu>%7zu vertices, %6zu>%7zu triangles, %5.0f ms, spans %.2f %.2f %.2f, %3.0f%% cut, off %.1e, %zu apart, %u single (steps to %.1f), %u woven pieces, triangles %u swing as ropes and %u stay, two-sided %.0f %.0f %.0f%%, seams %.2f%%%s\n", name.c_str(), 100 * swinging / std::max<size_t>(ownVertices, 1), unknown, ownVertices, lastVertex - vertices, ownIndices / 3,
				(lastIndex - indices) / 3, took, at(0.1), at(0.5), at(0.95), loose[0] > 0.0 ? 100.0 * cut / loose[0] : 0.0, texture, apart, set.strayCount, longest, hair.conversion.wovenPieces, hair.conversion.chainTriangles, hair.conversion.cardTriangles, twiceMesh, twiceCards, twiceLocks, seams, ok ? "" : "  FAIL");
			if (!folder.empty()) {
				std::ofstream file(folder + "/" + name + (s > 0 ? ".wide.locks" : ".locks"), std::ios::binary);
				for (size_t t = indices; t < lastIndex; ++t) {
					const auto& x = v[hair.cardIndices[t]];
					const float row[8] = { x.position.x, x.position.y, x.position.z, x.u, x.v, static_cast<float>((x.hair >> 16) & 0xFF), static_cast<float>(x.place & 0xFFFF) / 1024.0f, static_cast<float>(x.place >> 16) / 256.0f };
					file.write(reinterpret_cast<const char*>(row), sizeof(row));
				}
			}
		}
		failures += !ok;
	}
	return failures > 0;
}
