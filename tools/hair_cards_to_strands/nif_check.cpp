// nif_check compare <mesh.ctsm> <hair.nif> ...  : ReadHairNif against meshes another reader exported
// nif_check heads <folder> <parts.txt> <heads.txt> : NPC head files' hair found in an AssetCache made
//     from hair part files alone (<folder> a new one; each .txt lists one .nif a line)
//
// The second is what background preparation relies on: that a head file holds its hair parts as they
// are but for where the vertices lie. Built like cache_check, with HairNif.cpp.
#include <chrono>
#include <cstdio>
#include <execution>
#include <map>
#include <mutex>

#include "AssetCache.h"
#include "HairNif.h"
#include "StrandGenerator.h"

using namespace Strands;

namespace
{
	std::vector<uint8_t> ReadFile(const std::string& a_path)
	{
		std::ifstream in(a_path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), {} };
	}
	bool IsOther(const std::string& a_name) { return _strnicmp(a_name.c_str(), "virtual", 7) == 0; }

	/** @brief Head parts that are hair tinted but never become strands, by the names they usually have. */
	bool IsNotHair(std::string a_name)
	{
		std::ranges::transform(a_name, a_name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return std::ranges::any_of(std::array{ "beard", "brow", "lash", "hairline", "shaved", "stubble", "moustache", "mustache", "earring" },
			[&](const char* a_word) { return a_name.find(a_word) != std::string::npos; });
	}

	std::vector<std::string> Lines(const char* a_path)
	{
		std::ifstream in(a_path);
		std::vector<std::string> lines;
		for (std::string line; std::getline(in, line);)
			if (!line.empty())
				lines.push_back(line);
		return lines;
	}

	int Compare(int a_argc, char** a_argv)
	{
		int failures = 0;
		for (int k = 2; k + 1 < a_argc; k += 2) {
			std::ifstream in(a_argv[k], std::ios::binary);
			std::array<uint32_t, 6> head{};
			in.read(reinterpret_cast<char*>(head.data()), sizeof(head));
			const uint32_t count = head[2];
			std::vector<float3> positions(count);
			in.read(reinterpret_cast<char*>(positions.data()), static_cast<std::streamsize>(count * sizeof(float3)));
			if (head[5])
				in.seekg(count * sizeof(float3), std::ios::cur);
			std::vector<float2> uvs(count);
			in.read(reinterpret_cast<char*>(uvs.data()), static_cast<std::streamsize>(count * sizeof(float2)));
			std::vector<NifHair> hairs;
			std::string error;
			const auto bytes = ReadFile(a_argv[k + 1]);
			const bool ok = ReadHairNif(bytes, false, IsOther, hairs, error);
			bool same = false;
			for (const auto& hair : hairs) {
				if (hair.mesh.positions.size() != count || hair.mesh.indices.size() != head[3] || hair.mesh.boneNames.size() != head[4])
					continue;
				same = true;
				// An export may have the mesh in another place: the file's shape has a transform of its own.
				const float3 shift = count ? hair.mesh.positions[0] - positions[0] : float3();
				for (uint32_t v = 0; v < count; ++v)
					same = same && (hair.mesh.positions[v] - positions[v] - shift).Length() < 2e-3f && (hair.mesh.uvs[v] - uvs[v]).Length() < 1e-4f;
			}
			if (!same) {
				std::printf("FAIL %s: read %d, %zu hairs, %s; none is the exported mesh (%u vertices, %u indices)\n", a_argv[k + 1], ok, hairs.size(), error.c_str(), count, head[3]);
				for (const auto& hair : hairs)
					std::printf("     %zu shapes, %zu vertices, %zu indices, %zu bones, %s\n", hair.shapes.size(), hair.mesh.positions.size(), hair.mesh.indices.size(), hair.mesh.boneNames.size(), hair.diffuse.c_str());
				++failures;
			}
		}
		std::printf("%s\n", failures ? "FAILED" : "all passed");
		return failures ? 1 : 0;
	}

	int Heads(char** a_argv)
	{
		const AssetCache cache(a_argv[2]);
		const auto parts = Lines(a_argv[3]), heads = Lines(a_argv[4]);
		std::mutex mutex;
		std::map<uint64_t, std::pair<std::string, HairMeshData>> known;
		std::for_each(std::execution::par, parts.begin(), parts.end(), [&](const std::string& a_part) {
			std::vector<NifHair> hairs;
			std::string error;
			ReadHairNif(ReadFile(a_part), false, IsOther, hairs, error);
			for (auto& hair : hairs) {
				const auto key = AssetCache::MakeKey(hair.mesh, 1);
				const std::scoped_lock lock(mutex);
				known.try_emplace(key.topology, a_part, std::move(hair.mesh));
			}
		});
		std::map<std::string, int> tally;
		std::map<uint64_t, std::once_flag> once;
		std::map<uint64_t, bool> converts;
		for (const auto& [topology, part] : known)
			once[topology], converts[topology] = false;
		double fitting = 0.0;
		std::for_each(std::execution::par, heads.begin(), heads.end(), [&](const std::string& a_head) {
			std::vector<NifHair> hairs;
			std::string error;
			if (!ReadHairNif(ReadFile(a_head), true, IsOther, hairs, error)) {
				const std::scoped_lock lock(mutex);
				++tally["unread: " + error];
				return;
			}
			for (const auto& hair : hairs) {
				if (IsNotHair(hair.shapes.front()))
					continue;
				const auto key = AssetCache::MakeKey(hair.mesh, 1);
				const auto part = known.find(key.topology);
				std::string found = "no such part";
				if (part != known.end()) {
					std::call_once(once.at(key.topology), [&] {
						StrandAssetData made;
						std::string why;
						if (GenerateStrands(part->second.second, StrandStyle{}, made, why))
							converts.at(key.topology) = cache.Store(part->second.second, key, made);
					});
					StrandAssetData got;
					const auto start = std::chrono::steady_clock::now();
					const auto hit = cache.Load(hair.mesh, key, got);
					const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
					found = hit == AssetCache::Hit::Exact ? "exact" : hit == AssetCache::Hit::Fitted ? "fitted" :
					                                              converts.at(key.topology)          ? "too far" :
					                                                                                   "part does not convert";
					const std::scoped_lock lock(mutex);
					fitting = std::max(fitting, took);
				}
				const std::scoped_lock lock(mutex);
				++tally[found];
				if (found != "exact" && found != "fitted")
					std::printf("%s: %s: %s (%s)\n", found.c_str(), a_head.c_str(), hair.shapes.front().c_str(), part != known.end() ? part->second.first.c_str() : "none");
			}
		});
		for (const auto& [what, count] : tally)
			std::printf("%d\t%s\n", count, what.c_str());
		const auto usage = cache.Measure();
		std::printf("%zu parts known; %u entries, %.1f MB; slowest load %.0f ms\n", known.size(), usage.entries, static_cast<double>(usage.bytes) / 1048576.0, fitting * 1000.0);
		return 0;
	}
}

int main(int a_argc, char** a_argv)
{
	if (a_argc >= 4 && std::string(a_argv[1]) == "compare")
		return Compare(a_argc, a_argv);
	if (a_argc == 5 && std::string(a_argv[1]) == "heads")
		return Heads(a_argv);
	return 2;
}
