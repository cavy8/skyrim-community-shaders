#pragma once

#include "StrandAsset.h"

namespace Strands
{
	/** @brief Mirrors CardVertex in HairStrands/Common.hlsli: a vertex of the cards as it is drawn. */
	struct DrawnCardVertex
	{
		float3 position;     // bind pose, skin space
		uint32_t normal;     // PackDirection, as the next two
		uint32_t tangent;    // the first row of the TBN
		uint32_t bitangent;  // the second
		float u = 0.0f;
		float v = 0.0f;
		uint32_t colour = 0;  // CardVertex::colour, hair and place
		uint32_t hair = 0;
		uint32_t place = 0;
		uint32_t mover = 0;       // it goes with this mover...
		uint32_t nextMover = 0;   // ...and this one,
		uint32_t shareDepth = 0;  // by this much (unorm16); and LockPlace::depth (snorm16 of kMostDepth)
		uint32_t outward = 0;     // LockPlace::outward, PackDirection

		static constexpr float kMostDepth = 2.0f;  // units
		float Share() const { return static_cast<float>(shareDepth & 0xFFFFu) / 65535.0f; }
	};
	static_assert(sizeof(DrawnCardVertex) == 60);

	/** @brief Mirrors CardMover in HairStrands/Common.hlsli: a place on the hair whose motion is worked out (CardSkin.cs.hlsl). */
	struct CardMover
	{
		float3 position;  // CardVertex's fields of these names
		uint32_t bones01 = 0;
		uint32_t bones23 = 0;
		uint32_t weights = 0;
		std::array<uint32_t, 3> guides{};
		std::array<uint32_t, 3> along{};
		std::array<uint32_t, 2> follow{};

		bool operator==(const CardMover&) const = default;
	};
	static_assert(sizeof(CardMover) == 56);

	/** @brief What is drawn of an asset's cards, and what moves it. */
	struct CardMesh
	{
		std::vector<DrawnCardVertex> vertices;  // StrandAssetData::cardVertices, in order
		std::vector<CardMover> movers;          // of the hair's own cards, then of the ornaments, then of each set of locks with its single hairs
		uint32_t ornamentFirstMover = 0;
		std::vector<uint32_t> lockFirstMovers;  // of each of StrandAssetData::lockSets
	};

	/**
	 * @brief Works out the fewest places whose motion moves every vertex of an asset's cards.
	 *
	 * Vertices at one place that go alike (both sides of a card, a seam in the texture) share a mover, and all of
	 * a lock goes with the few along its middle StrandAssetData::lockPlaces names. After BindGuides.
	 */
	CardMesh BuildCardMesh(const StrandAssetData& a_asset);

	/** @brief Mirrors HairStrands::PackDirection: two snorm16 on an octahedron unfolded to a square. */
	uint32_t PackDirection(const float3& a_direction);
}
