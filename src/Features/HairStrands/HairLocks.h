#pragma once

#include "StrandAsset.h"

namespace Strands
{
	/**
	 * @brief Cuts the cards of a carried hair into locks, for it to be drawn as strands.
	 *
	 * A card is hair painted on a sheet: it can bend, but the hair on it cannot part. Here every card that
	 * swings is cut along the hair painted on it (CardVertex::hair) into locks a few millimetres wide, each
	 * with its own copy of the vertices on the cuts, which goes by the simulated strands as the lock's middle
	 * does. At rest the locks lie edge to edge and are the cards again; moved, they part. A card is flat, a head of
	 * hair is not: each lock also has a depth of its own off the card and a tilt, both changing along it
	 * (LockPlace::depth), which the shader gives it by how far the hair has moved from its style.
	 * What is not cut (braids, ties, hair that stays) is copied whole, so the locks are the whole hair.
	 *
	 * Each vertex is told where it lies on the hair: how far across it and how far along it (CardVertex::place),
	 * in units, the same on both sides of a card. The shader draws single hairs by that, finer than the texture.
	 *
	 * After the locks come single hairs that have strayed from them (LockSet::strayCount): each starts on a
	 * lock, goes as that does, and stands off it more and more towards its end.
	 *
	 * It is all done twice (StrandAssetData::lockSets): locks as fine as that for hair near by, and wider ones for hair
	 * so far off that the fine ones would be narrower than two pixels. Where few would be saved there are none of those.
	 * Each set also lies unseen under the next finer one, and the whole cards under the last, to fill where that parts.
	 *
	 * Appends to io_asset.cardVertices and cardIndices, after the ornaments (WearOrnament). Does nothing to an asset
	 * that is not carried. Its input is what the converter made or the cache held, so it is not kept on disk.
	 */
	void CutLocks(StrandAssetData& io_asset);
}
