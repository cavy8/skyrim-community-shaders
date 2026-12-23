// lock_check [-o <dir>] <mesh.ctsm>...: CutLocks on real hair.
//
// Converts each hair as cards carried by strands and cuts it into locks. FAIL: at rest the locks are not the
// cards again (their area, texture and all), an index or a guide is out of range, or the two sides of a card
// are not cut alike. Prints how much finer the mesh became, the time the cutting took, how wide the locks
// are, and how much of the hair that hangs loose was cut.
//
// -o writes each hair's locks for drawing: <name>.locks, per triangle corner position, uv, lock, across, along.
//
// Build: as cache_check.cpp, with HairLocks.cpp.
#define main CacheMain
#include "cache_check.cpp"
#undef main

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
		const size_t vertices = hair.cardVertices.size(), indices = hair.cardIndices.size();
		const auto start = std::chrono::steady_clock::now();
		CutLocks(hair);
		const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

		const auto& v = hair.cardVertices;
		// Single hairs come last: they are no part of the cards. Their points follow on one another.
		const size_t lastVertex = v.size() - hair.strayCount * 2 * StrandAssetData::kStrayPoints, lastIndex = hair.cardIndices.size() - hair.strayCount * StrandAssetData::kStrayIndices;
		bool ok = hair.lockFirstIndex == indices && hair.lockFirstVertex == vertices && lastIndex > indices;
		for (size_t i = lastIndex; i < hair.cardIndices.size(); ++i)
			ok = ok && hair.cardIndices[i] >= lastVertex && hair.cardIndices[i] < v.size();
		float longest = 0.0f;
		for (size_t i = lastVertex; i + 2 < v.size(); i += 2)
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
		const auto cards = measure(0, indices, false), locks = measure(indices, lastIndex, false), loose = measure(0, indices, true);
		double texture = 0.0;
		for (int k = 0; k < 4; ++k) {
			const double size = std::max(std::abs(cards[k]), k == 1 || k == 2 ? 0.05 : 1.0);
			texture = std::max(texture, std::abs(cards[k] - locks[k]) / size);
		}
		ok = ok && texture < 2e-3;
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
		const double twiceCards = paired(0, indices, converted), twiceLocks = paired(indices, lastIndex, converted);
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
		std::ranges::sort(widths);
		const auto at = [&](double a_p) { return widths.empty() ? 0.0 : widths[static_cast<size_t>(a_p * static_cast<double>(widths.size() - 1))]; };
		ok = ok && apart <= 5;
		size_t swinging = 0, unknown = 0;
		for (size_t i = 0; i < vertices; ++i) {
			swinging += v[i].Carried();
			unknown += (v[i].hair & 0xFFFFu) == 0;
		}
		std::printf("%-34s %3zu%% swings, flow unknown on %zu, %6zu>%7zu vertices, %6zu>%7zu triangles, %5.0f ms, spans %.2f %.2f %.2f, %3.0f%% cut, off %.1e, %zu apart, %u single (steps to %.1f), %u woven pieces, triangles %u swing as ropes and %u stay, two-sided %.0f %.0f %.0f%%%s\n", name.c_str(), 100 * swinging / std::max<size_t>(vertices, 1), unknown, vertices, lastVertex - vertices, indices / 3,
			(lastIndex - indices) / 3, took, at(0.1), at(0.5), at(0.95), loose[0] > 0.0 ? 100.0 * cut / loose[0] : 0.0, texture, apart, hair.strayCount, longest, hair.conversion.wovenPieces, hair.conversion.chainTriangles, hair.conversion.cardTriangles, twiceMesh, twiceCards, twiceLocks, ok ? "" : "  FAIL");
		failures += !ok;
		if (!folder.empty()) {
			std::ofstream file(folder + "/" + name + ".locks", std::ios::binary);
			for (size_t t = indices; t < lastIndex; ++t) {
				const auto& x = v[hair.cardIndices[t]];
				const float row[8] = { x.position.x, x.position.y, x.position.z, x.u, x.v, static_cast<float>((x.hair >> 16) & 0xFF), static_cast<float>(x.place & 0xFFFF) / 1024.0f, static_cast<float>(x.place >> 16) / 256.0f };
				file.write(reinterpret_cast<const char*>(row), sizeof(row));
			}
		}
	}
	return failures > 0;
}
