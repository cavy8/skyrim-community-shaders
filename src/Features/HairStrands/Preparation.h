#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AssetCache.h"
#include "StrandStyle.h"

namespace Strands
{
	/** @brief One file whose hair is to be converted ahead of time. */
	struct PreparationJob
	{
		std::string path;      // relative to Data
		std::string headPart;  // the head part the file belongs to; empty for a wig or a head file
		std::string model;     // as HairKey has it; empty for a head file
		std::string diffuse;   // replaces the file's own texture, if set
		bool head = false;     // an NPC's head file: every head part of the NPC, each a shape named after it
	};

	/**
	 * Converts hair into an AssetCache in the background, so it is there when the hair is first met.
	 *
	 * Hair part files come first: an NPC's head file holds copies of the parts it was made from, so one
	 * conversion serves every head that wears the part. The head files follow, for the hair no part file
	 * matches (a head made with another version of the part, or stretched too far from it).
	 *
	 * What was prepared is remembered beside the cache (prepared.bin), so a later run reads the files but
	 * neither textures nor cache entries. An entry the cache dropped since is not made again until the
	 * hair is met, or the cache cleared.
	 *
	 * Knows nothing of the game: files come through a callback, on the worker threads, one call at a time.
	 */
	class Preparation
	{
	public:
		struct Settings
		{
			/** Reads a file, its path relative to Data. False if there is none. */
			std::function<bool(const std::string& a_path, std::vector<uint8_t>& o_bytes)> read;
			/** The style a hair is converted with; empty if it is not converted, or not from its cards. */
			std::function<std::optional<StrandStyle>(const HairKey& a_key)> resolve;
			/** The parts a head file may hold that are converted: the head part's name in lower case, and its model. */
			std::unordered_map<std::string, std::string> parts;
			uint64_t cacheLimit = 0;  // bytes the cache is trimmed to, before and after; 0: no limit
		};

		struct Progress
		{
			bool running = false;
			uint32_t done = 0;  // files
			uint32_t total = 0;
			uint32_t converted = 0;  // hairs added to the cache
			uint32_t known = 0;      // hairs prepared before, or served by another's entry
			uint32_t failed = 0;     // hairs that do not convert, or whose texture is missing
		};

		/** @param a_directory Where prepared.bin goes: the cache's. */
		Preparation(const AssetCache& a_cache, std::filesystem::path a_directory);
		~Preparation();
		Preparation(const Preparation&) = delete;
		Preparation& operator=(const Preparation&) = delete;

		/** @brief Starts on a_jobs, in order, after stopping a run still going. a_threads: as SetThreads. */
		void Start(std::vector<PreparationJob> a_jobs, Settings a_settings, uint32_t a_threads);
		/** @brief How many conversions may run at once, at most kMaxThreads; a worker finishes the hair it is on. */
		void SetThreads(uint32_t a_threads) { allowed = a_threads; }
		/** @brief Tells a run to end, without waiting: each worker finishes the hair it is on. */
		void RequestStop() { stopping = true; }
		/** @brief Ends a run and waits for its workers. */
		void Stop();
		/** @brief Forgets what was prepared. Not while running. */
		void Forget();

		Progress GetProgress() const;

		static constexpr uint32_t kMaxThreads = 8;

	private:
		struct Textures
		{
			CoverageMask coverage;
			FlowMap flow;
		};

		/** @brief A worker's thread: number a_worker of a_workers. */
		void Work(uint32_t a_worker, uint32_t a_workers);
		void Prepare(const PreparationJob& a_job);
		void PrepareHair(const struct NifHair& a_hair, const PreparationJob& a_job, const StrandStyle& a_style);
		bool Read(const std::string& a_path, std::vector<uint8_t>& o_bytes);
		/** @brief The decoded textures of a hair, kept for the next few hairs; null if the diffuse is missing. */
		std::shared_ptr<const Textures> LoadTextures(const std::string& a_diffuse, const std::string& a_flow, const StrandStyle& a_style);
		bool IsPrepared(uint64_t a_mark);
		void MarkPrepared(uint64_t a_mark);

		const AssetCache& cache;
		const std::filesystem::path marksPath;

		std::vector<PreparationJob> jobs;
		Settings settings;
		std::vector<std::thread> workers;
		std::atomic<bool> stopping = false;
		std::atomic<uint32_t> allowed = 0;
		std::atomic<uint32_t> next = 0;
		std::atomic<uint32_t> active = 0;
		std::atomic<uint32_t> left = 0;  // workers with nothing more to do
		std::atomic<uint32_t> done = 0, converted = 0, known = 0, failed = 0;

		std::mutex readMutex;
		std::array<std::mutex, 64> topologyMutexes;  // by topology: two copies of one hair are not converted at once
		std::mutex textureMutex;
		std::list<std::pair<std::string, std::shared_ptr<const Textures>>> textures;  // the latest first
		std::mutex marksMutex;
		std::unordered_set<uint64_t> marks;
		bool marksLoaded = false;
	};
}
