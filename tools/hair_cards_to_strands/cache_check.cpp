// cache_check <folder> <mesh.ctsm>...: AssetCache against conversions of real hair.
//
// Each mesh is converted, stored in <folder> (a new one, please) and loaded back: as it is, moved as a
// whole, bent a little with its bones in another order (as an NPC's head file holds it), and from a
// file cut short. Prints one line per mesh and FAIL with a reason for whatever is out of bounds.
//
// Build: cl /std:c++latest /O2 /EHsc /FI"offline.h" cache_check.cpp AssetCache.cpp StrandGenerator.cpp
//        CardsToStrands.cpp Groom.cpp Motion.cpp, with DirectXTK's and nlohmann-json's include folders,
//        src/Features/HairStrands and its CardsToStrands folder.
#include <chrono>
#include <cstdio>

#include "AssetCache.h"
#include "StrandGenerator.h"

using namespace Strands;

namespace
{
	bool ReadMesh(const char* a_path, HairMeshData& o_mesh)
	{
		std::ifstream in(a_path, std::ios::binary);
		const auto number = [&] { uint32_t v = 0; in.read(reinterpret_cast<char*>(&v), 4); return v; };
		const auto fill = [&](auto& o_values, size_t a_count) {
			o_values.resize(a_count);
			in.read(reinterpret_cast<char*>(o_values.data()), static_cast<std::streamsize>(a_count * sizeof(o_values[0])));
		};
		if (number() != 0x4D535443u || number() != 1)
			return false;
		const uint32_t vertices = number(), indices = number(), bones = number(), normals = number();
		fill(o_mesh.positions, vertices);
		if (normals)
			fill(o_mesh.normals, vertices);
		fill(o_mesh.uvs, vertices);
		fill(o_mesh.boneIndices, vertices);
		fill(o_mesh.boneWeights, vertices);
		fill(o_mesh.indices, indices);
		for (uint32_t b = 0; b < bones; ++b) {
			std::vector<char> name;
			fill(name, number());
			o_mesh.boneNames.emplace_back(name.begin(), name.end());
			float3 p;
			in.read(reinterpret_cast<char*>(&p), 12);
			o_mesh.boneBindPositions.push_back(p);
		}
		auto& c = o_mesh.coverage;
		c.width = number();
		c.height = number();
		fill(c.alpha, size_t(c.width) * c.height);
		fill(c.shade, size_t(c.width) * c.height);
		o_mesh.flow.width = number();
		o_mesh.flow.height = number();
		fill(o_mesh.flow.rg, size_t(o_mesh.flow.width) * o_mesh.flow.height * 2);
		return static_cast<bool>(in);
	}

	// A head a little wider, longer and turned further up the hair, as faces differ.
	float3 Bend(const float3& a_p, const float3& a_centre)
	{
		const float3 d = a_p - a_centre;
		return a_centre + float3(d.x * 1.08f + 0.02f * d.z, d.y * 1.05f + 0.6f * std::sin(0.25f * d.z), d.z * 0.96f + 0.4f * std::sin(0.3f * d.x)) + float3(0.0f, 0.5f, -1.0f);
	}

	struct Worst
	{
		float most = 0.0f;
		double sum = 0.0;
		size_t count = 0;
		void Add(float a_v) { most = std::max(most, a_v), sum += a_v, ++count; }
		float Mean() const { return count ? static_cast<float>(sum / static_cast<double>(count)) : 0.0f; }
	};
}

int main(int a_argc, char** a_argv)
{
	int failures = 0;
	if (a_argc < 3)
		return 2;
	const AssetCache cache(a_argv[1]);
	for (int k = 2; k < a_argc; ++k) {
		const auto fail = [&](const std::string& a_why) {
			std::printf("FAIL %s: %s\n", a_argv[k], a_why.c_str());
			++failures;
		};
		HairMeshData mesh;
		if (!ReadMesh(a_argv[k], mesh)) {
			fail("cannot read");
			continue;
		}
		const auto seconds = [](auto a_from) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - a_from).count(); };
		StrandAssetData made, got;
		std::string error;
		auto start = std::chrono::steady_clock::now();
		if (!GenerateStrands(mesh, StrandStyle{}, made, error))
			continue;  // not a hairstyle: nothing to cache
		const double converting = seconds(start);
		const auto key = AssetCache::MakeKey(mesh, 1);
		if (cache.Load(mesh, key, got) != AssetCache::Hit::None)
			fail("found before it was stored");
		start = std::chrono::steady_clock::now();
		if (!cache.Store(mesh, key, made)) {
			fail("not stored");
			continue;
		}
		const double storing = seconds(start);
		start = std::chrono::steady_clock::now();
		if (cache.Load(mesh, key, got) != AssetCache::Hit::Exact) {
			fail("not found as stored");
			continue;
		}
		const double loading = seconds(start);

		// As stored.
		Worst place, normal, uv;
		bool same = got.points.size() == made.points.size() && got.strands.size() == made.strands.size() && got.cardVertices.size() == made.cardVertices.size() && got.cardIndices == made.cardIndices &&
		            got.chains.size() == made.chains.size() && got.guideCount == made.guideCount && got.headBone == made.headBone && got.chainBoneBase == made.chainBoneBase &&
		            std::memcmp(got.strands.data(), made.strands.data(), made.strands.size() * sizeof(StrandInfo)) == 0;
		for (size_t i = 0; same && i < made.points.size(); ++i) {
			const auto &a = made.points[i], &b = got.points[i];
			place.Add((a.position - b.position).Length());
			normal.Add(a.normal.LengthSquared() > 0.5f ? (a.normal - b.normal).Length() : 0.0f);
			uv.Add(std::max(std::abs(a.u - b.u), std::abs(a.v - b.v)));
			same = a.bones01 == b.bones01 && a.bones23 == b.bones23 && a.weights == b.weights;
		}
		for (size_t i = 0; same && i < made.cardVertices.size(); ++i) {
			const auto &a = made.cardVertices[i], &b = got.cardVertices[i];
			place.Add((a.position - b.position).Length());
			normal.Add(std::max({ (a.normal - b.normal).Length(), (a.tangent - b.tangent).Length(), (a.bitangent - b.bitangent).Length() }));
			uv.Add(std::max(std::abs(a.u - b.u), std::abs(a.v - b.v)));
			same = a.bones01 == b.bones01 && a.bones23 == b.bones23 && a.weights == b.weights && a.guides == b.guides && a.along == b.along && a.follow == b.follow && a.colour == b.colour;
		}
		if (!same || place.most > 0.002f || normal.most > 0.01f || uv.most > 1e-4f)
			fail(std::format("changed: same {} place {:.4f} normal {:.4f} uv {:.6f}", same, place.most, normal.most, uv.most));

		// The same head in another place.
		HairMeshData moved = mesh;
		const float3 away(1.0f, -3.0f, -120.0f);
		for (auto& p : moved.positions)
			p += away;
		StrandAssetData there;
		if (cache.Load(moved, AssetCache::MakeKey(moved, 1), there) != AssetCache::Hit::Exact || there.points.size() != made.points.size())
			fail("not found in another place");
		else
			for (size_t i = 0; i < made.points.size(); ++i)
				if ((there.points[i].position - made.points[i].position - away).Length() > 0.01f) {
					fail("not moved with its mesh");
					break;
				}

		// Another head, its bones the other way round.
		HairMeshData bent = mesh;
		const auto bones = static_cast<uint16_t>(mesh.boneNames.size());
		for (auto& p : bent.positions)
			p = Bend(p, made.headCentre);
		std::ranges::reverse(bent.boneNames);
		std::ranges::reverse(bent.boneBindPositions);
		for (auto& b : bent.boneIndices)
			for (auto& i : b)
				i = static_cast<uint16_t>(bones - 1 - i);
		start = std::chrono::steady_clock::now();
		StrandAssetData fitted;
		const auto hit = cache.Load(bent, AssetCache::MakeKey(bent, 1), fitted);
		const double fitting = seconds(start);
		Worst off;
		if (hit == AssetCache::Hit::Fitted) {
			for (size_t i = 0; i < made.points.size(); ++i)
				off.Add((fitted.points[i].position - Bend(made.points[i].position, made.headCentre)).Length());
			for (size_t i = 0; i < made.cardVertices.size(); ++i)
				off.Add((fitted.cardVertices[i].position - Bend(made.cardVertices[i].position, made.headCentre)).Length());
			bool boned = fitted.chainBoneBase == made.chainBoneBase;
			for (size_t i = 0; i < made.points.size() && boned; ++i) {
				const uint32_t was = made.points[i].bones01 & 0xFFFF, now = fitted.points[i].bones01 & 0xFFFF;
				boned = now == (was < bones ? bones - 1u - was : was);
			}
			if (!boned)
				fail("on the wrong bones");
			if (off.Mean() > 0.1f || off.most > 1.5f)
				fail(std::format("fitted badly: mean {:.3f} most {:.3f}", off.Mean(), off.most));
		} else {
			// Long hair bends further than an entry is fitted: that is a conversion of its own.
			Worst apart;
			for (size_t i = 0; i < mesh.positions.size(); ++i)
				apart.Add((bent.positions[i] - mesh.positions[i]).Length());
			if (apart.most < 4.0f)
				fail("not fitted to another head");
		}

		// Cut short.
		const auto file = std::filesystem::path(a_argv[1]) / std::format("{:016x}_{:016x}_0.hair", key.topology, key.inputs);
		const auto size = std::filesystem::file_size(file);
		std::filesystem::resize_file(file, size - 100);
		if (cache.Load(mesh, key, got) != AssetCache::Hit::None)
			fail("a file cut short was read");

		const size_t raw = made.points.size() * sizeof(RestPoint) + made.strands.size() * sizeof(StrandInfo) + made.cardVertices.size() * sizeof(CardVertex) + made.cardIndices.size() * 4;
		std::printf("%s\t%.2f MB of %.2f\tconvert %.0f ms\tstore %.0f\tload %.0f\tfit %.0f\t%s mean %.3f most %.2f\n", a_argv[k], static_cast<double>(size) / 1048576.0, static_cast<double>(raw) / 1048576.0,
			converting * 1000.0, storing * 1000.0, loading * 1000.0, fitting * 1000.0, hit == AssetCache::Hit::Fitted ? "fitted" : "too far", off.Mean(), off.most);
	}
	std::printf("%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
