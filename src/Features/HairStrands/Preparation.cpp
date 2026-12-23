#include "Preparation.h"

#include <algorithm>
#include <chrono>
#include <fstream>

#include <dxgiformat.h>

#include "HairNif.h"
#include "HairTexture.h"
#include "StrandGenerator.h"

namespace Strands
{
	namespace
	{
		constexpr size_t kKeptTextures = 24;
		constexpr uint32_t kMinFlowSize = 32;  // as BeginFlowReadback: the engine's default textures are no larger
		constexpr auto kIdle = std::chrono::milliseconds(200);

		std::string ToLower(std::string_view a_text)
		{
			std::string result{ a_text };
			std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return result;
		}

		/** A texture path as a file has it, relative to Data. */
		std::string TexturePath(std::string_view a_path)
		{
			std::string path = ToLower(a_path);
			std::ranges::replace(path, '/', '\\');
			while (path.starts_with('\\'))
				path.erase(0, 1);
			if (path.starts_with("data\\"))
				path.erase(0, 5);
			return path.empty() || path.starts_with("textures\\") ? path : "textures\\" + path;
		}

		bool HasAlpha(const TextureImage& a_image)
		{
			switch (a_image.format) {
			case DXGI_FORMAT_B8G8R8X8_UNORM:
			case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
			case DXGI_FORMAT_B5G6R5_UNORM:
			case DXGI_FORMAT_BC4_UNORM:
			case DXGI_FORMAT_BC5_UNORM:
			case DXGI_FORMAT_BC6H_UF16:
			case DXGI_FORMAT_BC6H_SF16:
			case DXGI_FORMAT_R8_UNORM:
			case DXGI_FORMAT_R8G8_UNORM:
				return false;
			default:
				return true;
			}
		}

		uint64_t Mix(uint64_t a_hash, uint64_t a_value)
		{
			a_hash = (a_hash ^ a_value) * 0x100000001B3ull;
			return a_hash ^ (a_hash >> 29);
		}

		uint64_t Mix(uint64_t a_hash, std::string_view a_text)
		{
			for (const char c : a_text)
				a_hash = Mix(a_hash, static_cast<uint8_t>(c));
			return a_hash;
		}
	}

	Preparation::Preparation(const AssetCache& a_cache, std::filesystem::path a_directory) :
		cache(a_cache), marksPath(std::move(a_directory) / "prepared.bin") {}

	Preparation::~Preparation()
	{
		Stop();
	}

	void Preparation::Stop()
	{
		stopping = true;
		for (auto& worker : workers)
			worker.join();
		workers.clear();
	}

	void Preparation::Start(std::vector<PreparationJob> a_jobs, Settings a_settings, uint32_t a_threads)
	{
		Stop();
		jobs = std::move(a_jobs);
		settings = std::move(a_settings);
		allowed = a_threads;
		next = done = converted = known = failed = 0;
		left = 0;
		stopping = false;
		const uint32_t count = std::clamp(std::thread::hardware_concurrency(), 1u, kMaxThreads);
		active = count;
		for (uint32_t i = 0; i < count; ++i)
			workers.emplace_back([this, i, count] { Work(i, count); });
	}

	Preparation::Progress Preparation::GetProgress() const
	{
		return { active > 0, done, static_cast<uint32_t>(jobs.size()), converted, known, failed };
	}

	void Preparation::Work(uint32_t a_worker, uint32_t a_workers)
	{
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
		if (a_worker == 0) {
			cache.DropOldVersions();
			if (settings.cacheLimit)
				cache.Trim(settings.cacheLimit);
		}
		while (!stopping) {
			if (a_worker >= allowed) {
				if (next >= jobs.size())
					break;
				std::this_thread::sleep_for(kIdle);
				continue;
			}
			const uint32_t job = next++;
			if (job >= jobs.size())
				break;
			try {
				Prepare(jobs[job]);
			} catch (const std::exception&) {
				++failed;  // out of memory on an absurd file: the hair converts when it is met, or not at all
			}
			++done;
		}
		// The last one out; the run counts as going on until it is done here too.
		if (++left == a_workers) {
			if (settings.cacheLimit && converted > 0)
				cache.Trim(settings.cacheLimit);
			const std::scoped_lock lock(textureMutex);
			textures.clear();
		}
		--active;
	}

	bool Preparation::Read(const std::string& a_path, std::vector<uint8_t>& o_bytes)
	{
		const std::scoped_lock lock(readMutex);
		return settings.read(a_path, o_bytes) && !o_bytes.empty();
	}

	void Preparation::Prepare(const PreparationJob& a_job)
	{
		std::vector<uint8_t> bytes;
		if (!Read(a_job.path, bytes)) {
			failed += a_job.head ? 0 : 1;  // most NPCs that share another's face have no head file
			return;
		}
		// A head part's shape takes the part's name once it is on a head, so that is the name that tells.
		const auto notHair = [](const std::string& a_name) { return IsProxyName(a_name) || IsOrnamentName(a_name); };
		const auto isOther = [&](const std::string& a_shape) {
			if (a_job.head)
				return !settings.parts.contains(ToLower(a_shape)) || notHair(a_shape);
			return a_job.headPart.empty() ? notHair(a_shape) : _strnicmp(a_shape.c_str(), "virtual", 7) == 0;
		};
		if (!a_job.headPart.empty() && notHair(a_job.headPart))
			return;
		std::vector<NifHair> hairs;
		std::string error;
		if (!ReadHairNif(bytes, a_job.head, isOther, hairs, error)) {
			++failed;
			return;
		}
		bytes = {};
		for (const auto& hair : hairs) {
			if (stopping)
				return;
			HairKey key;
			key.shape = hair.shapes.front();
			key.headPart = a_job.head ? key.shape : a_job.headPart;
			key.model = a_job.head ? settings.parts.at(ToLower(key.shape)) : a_job.model;
			key.vertexCount = static_cast<uint32_t>(hair.mesh.positions.size());
			key.triangleCount = hair.mesh.TriangleCount();
			// As StrandRenderer::ResolveStyle: strands are not generated for woven hair.
			const std::string& name = a_job.headPart.empty() ? key.shape : a_job.headPart;
			auto style = settings.resolve(key);
			if (!style || (style->look == HairLook::Generated && IsWovenName(name)))
				continue;
			if (style->look == HairLook::Auto && (IsWovenName(name) || std::ranges::any_of(hair.shapes, [](const auto& a_shape) { return IsWovenName(a_shape); })))
				style->look = HairLook::Strands;
			PrepareHair(hair, a_job, *style);
		}
	}

	void Preparation::PrepareHair(const NifHair& a_hair, const PreparationJob& a_job, const StrandStyle& a_style)
	{
		const auto bare = AssetCache::MakeKey(a_hair.mesh, a_style.GenerationHash());  // the mesh has no textures yet
		const std::string diffuse = TexturePath(a_job.diffuse.empty() ? a_hair.diffuse : a_job.diffuse), flow = TexturePath(a_hair.flow);
		uint64_t mark = Mix(Mix(Mix(bare.topology, bare.inputs), diffuse), flow);
		if (a_style.look == HairLook::Auto)
			mark = Mix(mark, std::string_view("auto"));
		for (const auto& p : a_hair.mesh.positions)
			mark = Mix(Mix(mark, std::bit_cast<uint32_t>(p.x) | static_cast<uint64_t>(std::bit_cast<uint32_t>(p.y)) << 32), std::bit_cast<uint32_t>(p.z));
		if (IsPrepared(mark)) {
			++known;
			return;
		}
		const auto decoded = LoadTextures(diffuse, flow, a_style);
		if (!decoded) {
			++failed;
			return;
		}
		HairMeshData mesh = a_hair.mesh;
		mesh.coverage = decoded->coverage;
		mesh.flow = decoded->flow;
		const auto key = AssetCache::MakeKey(mesh, a_style.GenerationHash());

		// What suits hair left to Auto is only known from its cards' conversion: the other is wanted, too, if that is it.
		auto look = HairLook::Strands;
		{
			const std::scoped_lock lock(topologyMutexes[key.topology % topologyMutexes.size()]);
			StrandAssetData asset;
			if (a_style.look == HairLook::Auto ? cache.Load(mesh, key, asset) != AssetCache::Hit::None : cache.Contains(mesh, key)) {
				++known;
			} else {
				std::string error;
				if (stopping)
					return;
				if (GenerateStrands(mesh, a_style, asset, error) && cache.Store(mesh, key, asset))
					++converted;
				else
					++failed;
			}
			if (a_style.look == HairLook::Auto && !asset.points.empty())
				look = ChooseLook(a_style, asset);
		}
		if (look == HairLook::Generated) {
			PrepareHair(a_hair, a_job, GeneratedStyle(a_style));
			if (stopping)
				return;
		}
		MarkPrepared(mark);
	}

	std::shared_ptr<const Preparation::Textures> Preparation::LoadTextures(const std::string& a_diffuse, const std::string& a_flow, const StrandStyle& a_style)
	{
		const bool wantCoverage = a_style.coverageThreshold > 0.0f;
		const bool wantFlow = a_style.flowAxis == FlowAxis::Auto && !a_flow.empty();
		const std::string key = (wantCoverage ? a_diffuse : std::string()) + "|" + (wantFlow ? a_flow : std::string());
		{
			const std::scoped_lock lock(textureMutex);
			if (const auto it = std::ranges::find(textures, key, [](const auto& a_t) { return a_t.first; }); it != textures.end()) {
				textures.splice(textures.begin(), textures, it);
				return textures.front().second;
			}
		}
		auto result = std::make_shared<Textures>();
		std::vector<uint8_t> bytes;
		TextureImage image;
		std::string error;
		// Exactly what the renderer gives the converter: a texture it cannot use leaves the mask empty.
		if (wantCoverage) {
			if (!Read(a_diffuse, bytes))
				return nullptr;
			if (!ReadTextureFile(bytes, image, error) || !HasAlpha(image) || !DecodeCoverage(image, result->coverage, nullptr, error))
				result->coverage = {};
		}
		if (wantFlow && Read(a_flow, bytes)) {
			if (!ReadTextureFile(bytes, image, error) || image.fullWidth <= kMinFlowSize || image.fullHeight <= kMinFlowSize || !DecodeFlow(image, result->flow, error))
				result->flow = {};
		}
		const std::scoped_lock lock(textureMutex);
		textures.emplace_front(key, result);
		if (textures.size() > kKeptTextures)
			textures.pop_back();
		return result;
	}

	bool Preparation::IsPrepared(uint64_t a_mark)
	{
		const std::scoped_lock lock(marksMutex);
		if (!marksLoaded) {
			marksLoaded = true;
			std::ifstream file(marksPath, std::ios::binary);
			for (uint64_t mark; file.read(reinterpret_cast<char*>(&mark), sizeof(mark));)
				marks.insert(mark);
		}
		return marks.contains(a_mark);
	}

	void Preparation::MarkPrepared(uint64_t a_mark)
	{
		const std::scoped_lock lock(marksMutex);
		if (!marks.insert(a_mark).second)
			return;
		std::error_code ec;
		std::filesystem::create_directories(marksPath.parent_path(), ec);
		// A write cut short leaves a tail that reads as one more, harmless mark.
		std::ofstream(marksPath, std::ios::binary | std::ios::app).write(reinterpret_cast<const char*>(&a_mark), sizeof(a_mark));
	}

	void Preparation::Forget()
	{
		const std::scoped_lock lock(marksMutex);
		marks.clear();
		marksLoaded = true;
		std::error_code ec;
		std::filesystem::remove(marksPath, ec);
	}
}
