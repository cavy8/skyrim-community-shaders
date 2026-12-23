#pragma once

#include <filesystem>
#include <mutex>
#include <string>

#include "HairMesh.h"
#include "StrandAsset.h"

namespace Strands
{
	/** @brief What a conversion depends on, but for where the vertices are. */
	struct CacheKey
	{
		uint64_t topology = 0;  // the mesh's texture coordinates and triangles
		uint64_t inputs = 0;    // the texture as the converter reads it, the style's generation fields, the converter's version

		bool operator==(const CacheKey&) const = default;
	};

	/**
	 * Converted hair kept on disk, so that a hair is converted once and not each time it is met.
	 *
	 * An NPC's head file holds a copy of each hair part it was built from: the same triangles and
	 * texture coordinates, its vertices moved to fit that head. So hair is looked up by those, not by
	 * its vertices, and an entry made from the hair part (or from another NPC's head) is fitted to the
	 * head at hand: every strand point, card vertex and chain joint moves as the mesh round it did. A mesh too far from
	 * every entry on its topology is converted and becomes another entry.
	 *
	 * Entries are compressed and quantised (a point to 1/1024 of a unit). One is written in place, its header
	 * last, so what is there of it before then opens as nothing. Loading one sets its write time, which Trim
	 * goes by. Safe to use from any thread.
	 *
	 * The directory is outside the game's (DefaultDirectory): a mod manager that shows the game a virtual Data
	 * folder keeps a list of its files that every thread reads and each file made or renamed there changes, and
	 * thousands made from several threads have crashed the game in it.
	 */
	class AssetCache
	{
	public:
		enum class Hit
		{
			None,
			Exact,  // made from these very vertices, possibly in another place
			Fitted  // moved from an entry with other vertices
		};

		explicit AssetCache(std::filesystem::path a_directory) :
			directory(std::move(a_directory)) {}

		/** @brief This converter version's directory under the user's local application data; empty if there is none. */
		static std::filesystem::path DefaultDirectory();

		/** @brief The key of a mesh with its coverage and flow map decoded, converted with a style whose GenerationHash is a_style. */
		static CacheKey MakeKey(const HairMeshData& a_mesh, uint64_t a_style);

		/** @brief Loads the entry nearest a_mesh, on its bones and fitted to its vertices. Its points are not yet bound to their guides (StrandAssetData::BindGuides). */
		Hit Load(const HairMeshData& a_mesh, const CacheKey& a_key, StrandAssetData& o_asset) const;
		/** @brief True if Load would find an entry; reads only the entries' meshes. */
		bool Contains(const HairMeshData& a_mesh, const CacheKey& a_key) const;
		/** @brief Adds a conversion of a_mesh. False if it could not be written, or there are enough entries on this topology. */
		bool Store(const HairMeshData& a_mesh, const CacheKey& a_key, const StrandAssetData& a_asset) const;

		struct Usage
		{
			uint32_t entries = 0;
			uint64_t bytes = 0;
		};
		/** @brief Counts the files; reads the directory. */
		Usage Measure() const;
		/** @brief Deletes the directories other converter versions left beside this one's: nothing in them is looked up again. */
		void DropOldVersions() const;
		/** @brief Deletes the entries unused the longest until the rest take at most a_bytes. */
		void Trim(uint64_t a_bytes) const;
		/** @brief Deletes every entry. */
		void Clear() const;

	private:
		std::filesystem::path EntryPath(const CacheKey& a_key, uint32_t a_index) const;

		std::filesystem::path directory;
		mutable std::mutex writeMutex;  // one entry is written at a time
	};
}
