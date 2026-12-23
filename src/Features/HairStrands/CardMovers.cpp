#include "CardMovers.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Strands
{
	namespace
	{
		struct MoverHash
		{
			size_t operator()(const CardMover& a_mover) const
			{
				uint64_t hash = 0xCBF29CE484222325ull;
				for (const uint32_t word : std::bit_cast<std::array<uint32_t, sizeof(CardMover) / 4>>(a_mover))
					hash = (hash ^ word) * 0x100000001B3ull;
				return static_cast<size_t>(hash ^ (hash >> 29));
			}
		};
	}

	uint32_t PackDirection(const float3& a_direction)
	{
		const float size = std::max(std::abs(a_direction.x) + std::abs(a_direction.y) + std::abs(a_direction.z), 1e-9f);
		float x = a_direction.x / size, y = a_direction.y / size;
		if (a_direction.z < 0.0f) {
			const float folded = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
			y = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
			x = folded;
		}
		const auto snorm = [](float a_v) { return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(a_v, -1.0f, 1.0f) * 32767.0f)))); };
		return snorm(x) | snorm(y) << 16;
	}

	CardMesh BuildCardMesh(const StrandAssetData& a_asset)
	{
		const auto& cards = a_asset.cardVertices;
		CardMesh mesh;
		mesh.vertices.resize(cards.size());
		std::unordered_map<CardMover, uint32_t, MoverHash> known;
		const auto moverOf = [&](uint32_t a_vertex) {
			const auto& card = cards[a_vertex];
			const CardMover mover{ card.position, card.bones01, card.bones23, card.weights, card.guides, card.along, card.follow };
			const auto [it, added] = known.try_emplace(mover, static_cast<uint32_t>(mesh.movers.size()));
			if (added)
				mesh.movers.push_back(mover);
			return it->second;
		};
		const auto count = static_cast<uint32_t>(cards.size());
		const uint32_t locks = !a_asset.lockSets.empty() ? a_asset.lockSets.front().firstVertex : count;
		const uint32_t ornaments = !a_asset.ornaments.empty() ? a_asset.ornaments.front().firstVertex : locks;
		for (uint32_t i = 0; i < count; ++i) {
			// Each part has movers of its own, to be moved without the others.
			if (i == ornaments) {
				known.clear();
				mesh.ornamentFirstMover = static_cast<uint32_t>(mesh.movers.size());
			}
			if (const size_t set = mesh.lockFirstMovers.size(); set < a_asset.lockSets.size() && i == a_asset.lockSets[set].firstVertex) {
				known.clear();
				mesh.lockFirstMovers.push_back(static_cast<uint32_t>(mesh.movers.size()));
			}
			const auto& card = cards[i];
			auto& vertex = mesh.vertices[i];
			vertex.position = card.position;
			vertex.normal = PackDirection(card.normal);
			vertex.tangent = PackDirection(card.tangent);
			vertex.bitangent = PackDirection(card.bitangent);
			vertex.u = card.u;
			vertex.v = card.v;
			vertex.colour = card.colour;
			vertex.hair = card.hair;
			vertex.place = card.place;
			const LockPlace place = i >= locks ? a_asset.lockPlaces[i - locks] : LockPlace{ i, i };
			vertex.mover = moverOf(place.vertex);
			vertex.nextMover = place.next == place.vertex ? vertex.mover : moverOf(place.next);
			const auto depth = static_cast<int16_t>(std::lround(std::clamp(place.depth / DrawnCardVertex::kMostDepth, -1.0f, 1.0f) * 32767.0f));
			vertex.shareDepth = static_cast<uint32_t>(std::lround(std::clamp(place.share, 0.0f, 1.0f) * 65535.0f)) | static_cast<uint32_t>(static_cast<uint16_t>(depth)) << 16;
			vertex.outward = PackDirection(i >= locks ? place.outward : i < a_asset.cardOutward.size() ? a_asset.cardOutward[i] :
																										 card.normal);
		}
		if (ornaments == count)
			mesh.ornamentFirstMover = static_cast<uint32_t>(mesh.movers.size());
		return mesh;
	}
}
