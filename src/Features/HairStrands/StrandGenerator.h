#pragma once

#include <string>
#include <vector>

#include "CardsToStrands/CardsToStrands.h"
#include "CardsToStrands/Motion.h"
#include "HairMesh.h"
#include "StrandAsset.h"
#include "StrandStyle.h"

namespace Strands
{
	/** @brief RestPoint::weights: bone weights (any sum; the fourth gets what the others leave) and hold. */
	uint32_t PackSkin(const std::array<float, 4>& a_weights, float a_hold);

	/** @brief CardVertex::weights: four unorm8 weights summing to 255, the rounding error on the strongest bone. */
	uint32_t PackWeights(const std::array<float, 4>& a_weights);

	/**
	 * @brief Converts a hair mesh into strands that grow from the scalp.
	 *
	 * Adapts the game's mesh and style to the engine-agnostic CardsToStrands module, which
	 * does the work (docs/development/hair-cards-to-strands.md), and packs its result for the
	 * GPU. Flow follows the flow map, else the way each atlas strip's strands are painted,
	 * oriented away from the head. Streamlines of that flow traced along the cards become card
	 * guides; a scalp fitted to the innermost hair is where every strand grows from, and card
	 * hair that starts away from it continues the rooted hair it lies on. Each card guide grows a
	 * clump of strands. Then every strand is given the guide strand it follows when simulated.
	 * Pure CPU; safe to run on a worker thread.
	 *
	 * @return false with o_error set if the mesh has no usable flow.
	 */
	bool GenerateStrands(const HairMeshData& a_mesh, const StrandStyle& a_style, StrandAssetData& o_asset, std::string& o_error);

	/**
	 * @brief Puts the strands generated for a hair (GeneratedStyle) under the cards that carry it, for both to be drawn: the
	 * cards where the hair lies as styled, the strands where it has moved from that.
	 *
	 * Both conversions' guides are simulated together, the strands' first. A vertex of the cards is told how thickly
	 * strands grow about it (CardVertex::Covered): where none do, as on braids, its card stays. After CutLocks and
	 * before BindGuides, which this does for both.
	 *
	 * @return false, with io_cards as it was, if the two do not go together.
	 */
	bool GrowStrands(StrandAssetData& io_cards, StrandAssetData&& a_grown);

	/**
	 * @brief What suits hair left to HairLook::Auto: Generated if its style asks for curls, which its cards may not have
	 * painted on them, else Strands, which follow what is painted, curls too.
	 */
	HairLook ChooseLook(const StrandStyle& a_style);

	/**
	 * @brief The style hair left to HairLook::Auto is generated in where ChooseLook says so: only what hangs loose becomes
	 * strands. What lies flat on the head (cornrows, slicked back hair) is painted finer than strands could follow.
	 */
	StrandStyle GeneratedStyle(StrandStyle a_style);
}
