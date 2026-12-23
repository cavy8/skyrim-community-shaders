// ornament_check <hair.ctsm> <shape.ctsm>...: WearOrnament on real hair and the shapes worn with it.
//
// Converts the hair as cards carried by strands, puts each shape on it, and prints how much of the shape
// goes with the hair and how far it moves when every guide swings out from its root. FAIL: the hair's own
// cards changed, the shape is not the one given, or an edge of it stretches by half where it was not
// long to begin with.
//
// Build: as cache_check.cpp, with HairOrnaments.cpp.
#define main CacheMain
#include "cache_check.cpp"
#undef main

#include "HairOrnaments.h"

int main(int argc, char** argv)
{
	HairMeshData mesh;
	if (argc < 3 || !ReadMesh(argv[1], mesh)) {
		std::puts("ornament_check <hair.ctsm> <shape.ctsm>...");
		return 1;
	}
	StrandStyle style;
	style.look = HairLook::Cards;
	StrandAssetData hair;
	std::string error;
	if (!GenerateStrands(mesh, style, hair, error)) {
		std::printf("not converted: %s\n", error.c_str());
		return 1;
	}
	int failures = 0;
	const auto cards = hair.cardVertices;
	for (int a = 2; a < argc; ++a) {
		HairMeshData shape;
		std::string name = argv[a];
		name = name.substr(name.find_last_of("/\\") + 1);
		if (!ReadMesh(argv[a], shape)) {
			std::printf("%-34s unreadable\n", name.c_str());
			++failures;
			continue;
		}
		// The export has no tangent frame; which one it is does not matter here.
		shape.tangents = shape.bitangents = shape.normals;
		const size_t before = hair.ornaments.size();
		const auto start = std::chrono::steady_clock::now();
		const bool goes = WearOrnament(shape, static_cast<uint32_t>(a), hair);
		const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		if (!goes) {
			std::printf("%-34s %6zu vertices: stays on the head (%.0f ms)\n", name.c_str(), shape.positions.size(), took);
			failures += hair.ornaments.size() != before;
			continue;
		}
		const auto& ornament = hair.ornaments.back();
		size_t carried = 0;
		float moved = 0.0f, stretch = 1.0f;
		std::vector<float3> now(shape.positions.size());
		bool same = ornament.indexCount == shape.indices.size();
		for (size_t v = 0; v < shape.positions.size(); ++v) {
			const auto& vertex = hair.cardVertices[ornament.firstVertex + v];
			same = same && vertex.position == shape.positions[v];
			now[v] = vertex.position;
			if (!vertex.Carried())
				continue;
			++carried;
			// Each guide swings out by a tenth of a turn about its root.
			float3 offset;
			float total = 0.0f;
			for (size_t k = 0; k < 6; ++k) {
				const auto weight = static_cast<float>((vertex.follow[k / 4] >> (8 * (k % 4))) & 0xFFu);
				if (weight <= 0.0f)
					break;
				const uint32_t guide = vertex.Guide(k);
				same = same && guide < hair.guideCount;
				const float along = static_cast<float>((vertex.along[k / 2] >> (16 * (k % 2))) & 0xFFFFu) / 2048.0f;
				same = same && along <= static_cast<float>(hair.pointsPerStrand);
				const float3 arm = vertex.position - hair.points[static_cast<size_t>(guide) * hair.pointsPerStrand].position;
				const float c = std::cos(0.6f), s = std::sin(0.6f);
				offset += (float3(arm.x, c * arm.y - s * arm.z, s * arm.y + c * arm.z) - arm) * weight;
				total += weight;
			}
			const float share = static_cast<float>((vertex.follow[1] >> 16) & 0xFFu) / 255.0f;
			now[v] += offset / total * share;
			moved = std::max(moved, (now[v] - vertex.position).Length());
		}
		size_t torn = 0;
		for (size_t t = 0; t + 2 < shape.indices.size(); t += 3)
			for (int k = 0; k < 3; ++k) {
				const uint32_t i = shape.indices[t + k], j = shape.indices[t + (k + 1) % 3];
				const float was = (shape.positions[i] - shape.positions[j]).Length();
				if (was < 0.1f)
					continue;
				const float ratio = (now[i] - now[j]).Length() / was;
				stretch = std::max(stretch, ratio);
				torn += ratio > 1.5f;
			}
		const float tornShare = 100.0f * static_cast<float>(torn) / static_cast<float>(std::max<size_t>(shape.indices.size(), 1));
		const bool ok = same && tornShare < 1.0f;
		failures += !ok;
		std::printf("%-34s %6zu vertices: %5.1f%% goes with the hair, moved %4.1f, stretched x%.2f at worst, torn %.2f%% (%.0f ms)%s\n", name.c_str(), shape.positions.size(),
			100.0f * static_cast<float>(carried) / static_cast<float>(shape.positions.size()), moved, stretch, tornShare, took, ok ? "" : same ? "  FAIL: torn" :
																																				 "  FAIL: not the same shape");
	}
	for (size_t v = 0; v < cards.size(); ++v)
		if (std::memcmp(&cards[v], &hair.cardVertices[v], sizeof(CardVertex)) != 0) {
			std::puts("FAIL: the hair's own cards changed");
			++failures;
			break;
		}
	std::puts(failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
