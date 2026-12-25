#pragma once

#include <string>
#include <vector>

#include "CardsToStrands/CardsToStrands.h"
#include "StrandStyle.h"

namespace Strands
{
	/** @brief One strand control point in the bind pose. Mirrors RestPoint in HairStrands/Common.hlsli. */
	struct RestPoint
	{
		float3 position;
		float u;
		float3 normal;
		float v;
		uint32_t bones01;  // skin-instance bone indices 0 and 1 (16 bits each)
		uint32_t bones23;
		uint32_t weights;  // three unorm8 weights (the fourth bone has the rest), then the unorm8 hold (CardsToStrands::StrandPoint::hold)
		uint32_t binding;  // how far along the strand it lies (unorm16), in place of the file's float t: see CardsToStrands::BindStrand
	};
	static_assert(sizeof(RestPoint) == 48);

	/** @brief Per-strand data. Mirrors StrandInfo in HairStrands/Common.hlsli. */
	struct StrandInfo
	{
		float length;
		float random;    // uniform [0, 1), stable per strand
		uint32_t guide;  // the simulated strand this one follows most (itself for a guide)
		float clumpRandom;
		float width;                  // relative: scales the style's root and tip widths (1 for converted hair; the designer's Set Thickness); below 0: as much, but it starts in the open (GrowStrands)
		uint32_t curl = 0xFFFFFFFFu;  // how curly the cards are painted along it (CardsToStrands::Strand::curl), four unorm8 from root to tip
		float curlShift = 0.0f;       // added to the distance its waves and curls are drawn from (CardsToStrands::Strand::curlShift)
		uint32_t nearGuides = 0;      // two more guides it follows, 16 bits each,
		uint32_t nearWeights = 0;     // and how much (unorm16 each); the first guide has the rest
		float stiffness = 1.0f;       // scales the style's stiffness (CardsToStrands::Strand::stiffness)
	};
	static_assert(sizeof(StrandInfo) == 40);

	/**
	 * @brief Mirrors CardVertex in HairStrands/Common.hlsli: a vertex of the cards drawn. Those of kept
	 * cards (braids, ties, gathered hair) go with their bones; hair carried by strands goes with those too.
	 */
	struct CardVertex
	{
		float3 position;  // bind pose, skin space
		float u;
		float3 normal;
		float v;
		float3 tangent;    // the first row of the Lighting shader's TBN
		uint32_t bones01;  // palette bones 0 and 1 (16 bits each): skin-instance bones, then chain joints
		float3 bitangent;  // the second row
		uint32_t bones23;
		uint32_t weights;                                  // four unorm8 weights
		std::array<uint32_t, 3> guides{};                  // the simulated strands that carry it (CardsToStrands::CardVertex), 16 bits each
		std::array<uint32_t, 3> along{};                   // where along each it is, in points (of the strand; of the guide simulated for it after BindGuides), 5.11 bits each
		std::array<uint32_t, 2> follow{ 0, 0xFF000000u };  // how much of each, six unorm8 (none: it goes with its bones alone), then unorm8 how much of their motion it takes, and the unorm8 hold
		uint32_t colour = 0xFFFFFFFFu;                     // RGBA8
		uint32_t hair = 0;                                 // the way the hair on it runs, along tangent and bitangent (snorm8 each); unorm8 of the lock it is on (CutLocks), 0: no single hairs are drawn on it; then 1 if it may be cut into locks; then seven bits of how thickly strands grow about it (GrowStrands)
		uint32_t place = 0;                                // CutLocks: how far across the hair it lies (6.10 bits, from -1 unit) and how far along (8.8 bits), units

		bool Carried() const { return (follow[0] & 0xFFu) != 0; }

		uint32_t Guide(size_t a_k) const { return (guides[a_k / 2] >> (16 * (a_k % 2))) & 0xFFFFu; }

		bool Loose() const { return (hair >> 24 & 1u) != 0; }

		/** @brief 0 to 1: how far strands can take the card's place here. */
		float Covered() const { return static_cast<float>(hair >> 25) / 127.0f; }

		/** @brief The way the hair on it runs, root to tip, of any length; 0 where that is not known. */
		float3 Flow() const { return tangent * static_cast<float>(static_cast<int8_t>(hair & 0xFFu)) + bitangent * static_cast<float>(static_cast<int8_t>((hair >> 8) & 0xFFu)); }
	};
	static_assert(sizeof(CardVertex) == 112);

	/** @brief CardVertex::place of so many units across and along the hair. */
	uint32_t CardPlace(float a_across, float a_run);

	/** @brief A shape worn on the hair (WearOrnament), drawn in its own passes with its own material. */
	struct HairOrnament
	{
		uint32_t id = 0;           // the caller's name for the shape
		uint32_t firstVertex = 0;  // of StrandAssetData::cardVertices, up to the next ornament's
		uint32_t firstIndex = 0;   // of StrandAssetData::cardIndices
		uint32_t indexCount = 0;
	};

	/** @brief What moves a vertex of a lock: two of StrandAssetData::cardVertices, along the lock or of the card it was cut from, or itself. */
	struct LockPlace
	{
		uint32_t vertex = 0;
		uint32_t next = 0;
		float share = 0.0f;  // of next
	};

	/** @brief The cards of a hair cut into locks (CutLocks): their part of the asset's card vertices and indices. */
	struct LockSet
	{
		uint32_t firstVertex = 0;
		uint32_t firstIndex = 0;
		uint32_t indexCount = 0;

		explicit operator bool() const { return indexCount > 0; }
	};

	/** @brief How wide a strand laid on a card is (units, about 1.4 mm): a lock of some twenty hairs. */
	inline constexpr float kCardStrandWidth = 0.1f;

	/** @brief A point of a strand laid along the hair painted on a card (CutLocks). */
	struct CardStrandPoint
	{
		float3 position;  // on the card, bind pose, skin space
		float3 normal;    // the card's, facing off the head
		float3 tangent;   // the rows of its TBN
		float3 bitangent;
		float u = 0.0f;
		float v = 0.0f;
		float acrossU = 0.0f;  // how the texture runs across the hair, per unit
		float acrossV = 0.0f;
		uint32_t colour = 0xFFFFFFFFu;
		uint32_t flow = 0;                // CardVertex::hair's first 16 bits
		uint32_t seed = 0;                // of the strand, 16 bits
		uint32_t clump = 0;               // of the lock it is part of, 8 bits
		std::array<LockPlace, 2> movers;  // the lock's, and those of the one beside it that it leans to
		float lean = 0.0f;                // how much it goes with that one
		float across = 0.0f;              // units, as CardVertex::place
		float run = 0.0f;
		float off = 0.0f;       // units across from the middle of its lock
		float free = 0.0f;      // 0 to 1: how far it may leave the card
		float along = 0.0f;     // 0 at its root, 1 at its tip
		bool mirrored = false;  // across is against normal x flow
		float turn = 0.0f;      // radians the curl painted there turns it from the flow, towards across
		float lift = 0.0f;      // units off the card, where it has left it: the depth of that curl
	};

	/** @brief A generated strand asset: strandCount strands of pointsPerStrand points each. */
	struct StrandAssetData
	{
		uint32_t pointsPerStrand = 0;
		std::vector<RestPoint> points;
		std::vector<StrandInfo> strands;  // shuffled, so any prefix is an even thinning

		// The first guideCount strands are the simulated guides (an even thinning, like any
		// prefix); every strand names the guide it follows.
		uint32_t guideCount = 0;
		// What is simulated of them: guidePointCount points each, along the sweep of the strand (CardsToStrands::GuideSampling).
		uint32_t guidePointCount = 0;
		std::vector<RestPoint> guidePoints;
		// Head collider, in skin space: a sphere round the skull centre, just inside the hair.
		int32_t headBone = -1;  // skin-instance bone of the head, -1 if the mesh has none
		float3 headCentre;
		float headRadius = 0.0f;

		float averageLength = 0.0f;
		float flowMapShare = 0.0f;  // of the converted card area, the part whose flow came from the flow map
		SeedMode seedingUsed = SeedMode::Roots;
		uint32_t convertedTriangles = 0;
		uint32_t totalTriangles = 0;
		CardsToStrands::Stats conversion;  // how the card guides were bound to the scalp
		CardsToStrands::PaintedCurl paintedCurl;

		// The cards drawn in place of the hair's own: with `carried`, all of them, moved by the
		// strands, which are not drawn; else those kept as cards (braids, ties, buns, the hair
		// gathered into them) beside the strands. And the chains the hanging braids among them swing on. A
		// chain's joints are palette bones from chainBoneBase on, after the skin instance's.
		bool carried = false;
		uint32_t grown = 0;  // with `carried`: its first guides, so many, are of strands drawn beneath the cards (GrowStrands), the rest carry the cards
		std::vector<CardVertex> cardVertices;
		std::vector<uint32_t> cardIndices;
		std::vector<HairOrnament> ornaments;            // after the hair's own cards in both; not in the cache or a .skhair file
		LockSet locks;                                  // the same cards cut into locks (CutLocks), after the ornaments in both; nor are they in the cache or a file
		std::vector<LockPlace> lockPlaces;              // of each vertex of the locks
		std::vector<CardStrandPoint> cardStrandPoints;  // the strands laid on the locks, one after another, any prefix of them an even thinning
		float cardStrandWidth = kCardStrandWidth;       // how wide each is, units
		std::vector<uint32_t> cardStrandEnds;           // where in those each ends
		std::vector<CardsToStrands::ChainCurve> chains;
		uint32_t chainBoneBase = 0;
		uint32_t chainBoneCount = 0;

		std::string sourceFile;  // the .skhair file it was loaded from; empty if converted here

		uint32_t StrandCount() const { return static_cast<uint32_t>(strands.size()); }
		/** @brief How many of cardIndices are the hair's own cards. */
		uint32_t HairIndexCount() const { return !ornaments.empty() ? ornaments.front().firstIndex : locks ? locks.firstIndex :
			                                                                                                 static_cast<uint32_t>(cardIndices.size()); }
		/**
		 * @brief Works out what is simulated (guidePoints) and where on it every strand and every card
		 * vertex is carried. Once, after all styling and cutting.
		 * @param a_leastPoints Guides have at least so many points.
		 */
		void BindGuides(uint32_t a_leastPoints = 0);
	};
}
