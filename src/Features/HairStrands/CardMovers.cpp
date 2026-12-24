#include "CardMovers.h"

#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <numbers>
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
			const CardMover mover{ card.position, card.bones01, card.bones23, card.weights, card.guides, card.along, card.follow, a_vertex >= a_asset.locks.firstVertex && a_asset.locks ? card.hair >> 16 & 0xFFu : 0u };
			const auto [it, added] = known.try_emplace(mover, static_cast<uint32_t>(mesh.movers.size()));
			if (added)
				mesh.movers.push_back(mover);
			return it->second;
		};
		const auto count = static_cast<uint32_t>(cards.size());
		const uint32_t locks = a_asset.locks ? a_asset.locks.firstVertex : count;
		const uint32_t ornaments = !a_asset.ornaments.empty() ? a_asset.ornaments.front().firstVertex : locks;
		for (uint32_t i = 0; i < count; ++i) {
			// Each part has movers of its own, to be moved without the others.
			if (i == ornaments) {
				known.clear();
				mesh.ornamentFirstMover = static_cast<uint32_t>(mesh.movers.size());
			}
			if (i == locks) {
				known.clear();
				mesh.lockFirstMover = static_cast<uint32_t>(mesh.movers.size());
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
			vertex.share = static_cast<uint32_t>(std::lround(std::clamp(place.share, 0.0f, 1.0f) * 65535.0f));
		}
		if (ornaments == count)
			mesh.ornamentFirstMover = static_cast<uint32_t>(mesh.movers.size());
		if (locks == count)
			mesh.lockFirstMover = static_cast<uint32_t>(mesh.movers.size());

		const auto unorm = [](float a_v, float a_most) { return static_cast<uint32_t>(std::lround(std::clamp(a_v, 0.0f, 1.0f) * a_most)); };
		const auto snorm = [](float a_v) { return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(a_v, -1.0f, 1.0f) * 32767.0f)))); };
		mesh.strandPoints.reserve(a_asset.cardStrandPoints.size());
		for (const auto& point : a_asset.cardStrandPoints) {
			auto& drawn = mesh.strandPoints.emplace_back();
			drawn.position = point.position;
			drawn.normal = PackDirection(point.normal);
			drawn.tangent = PackDirection(point.tangent);
			drawn.bitangent = PackDirection(point.bitangent);
			drawn.u = point.u;
			drawn.v = point.v;
			drawn.acrossUV = DirectX::PackedVector::XMConvertFloatToHalf(point.acrossU) | static_cast<uint32_t>(DirectX::PackedVector::XMConvertFloatToHalf(point.acrossV)) << 16;
			drawn.colour = point.colour;
			for (size_t k = 0; k < 2; ++k) {
				drawn.movers[2 * k] = moverOf(point.movers[k].vertex);
				drawn.movers[2 * k + 1] = moverOf(point.movers[k].next);
				drawn.shares |= unorm(point.movers[k].share, 65535.0f) << (16 * k);
			}
			drawn.place = CardPlace(point.across, point.run);
			drawn.flow = point.flow | point.clump << 16 | unorm(point.free, 255.0f) << 24;
			drawn.strand = point.seed | unorm(point.along, 65535.0f) << 16;
			drawn.off = snorm(point.off / DrawnStrandPoint::kMostOff) | unorm(point.lean, 255.0f) << 16 | (point.mirrored ? 1u << 24 : 0u);
			drawn.curl = snorm(point.turn / (0.5f * std::numbers::pi_v<float>)) | snorm(point.lift) << 16;
		}
		return mesh;
	}
}
