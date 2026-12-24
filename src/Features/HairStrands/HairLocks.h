#pragma once

#include "HairMesh.h"
#include "StrandAsset.h"

namespace Strands
{
	/**
	 * @brief Cuts the cards of a carried hair into locks and lays strands on them, for it to be drawn as strands.
	 *
	 * A card is hair painted on a sheet: it can bend, but the hair on it cannot part. Here every card that
	 * swings is cut along the hair painted on it (CardVertex::hair) into locks (StrandAssetData::locks), each
	 * with its own copy of the vertices on the cuts, which goes by the simulated strands as the lock's middle
	 * does. At rest the locks lie edge to edge and are the cards again; moved, they part.
	 * What is not cut (braids, ties, hair that stays) is copied whole, so the locks are the whole hair.
	 *
	 * Each vertex is told where it lies on the hair: how far across it and how far along it (CardVertex::place),
	 * in units, the same on both sides of a card. The shader draws single hairs by that, finer than the texture.
	 *
	 * On every lock strands are laid, a few deep (StrandAssetData::cardStrandPoints), each along a line of the painted
	 * hair and round the curls painted there. They are what is seen where the hair moves: the shader takes them off the
	 * card, and the card away, by how far the hair has come loose.
	 *
	 * Appends to io_asset.cardVertices and cardIndices, after the ornaments (WearOrnament). Does nothing to an asset
	 * that is not carried. Its input is what the converter made or the cache held, so it is not kept on disk.
	 *
	 * @param a_strands Whether strands are laid on the locks: not where others are grown under them (GrowStrands).
	 * @param a_painted The hair texture's alpha and streaks; empty if it has none, and strands go straight through curls.
	 */
	void CutLocks(StrandAssetData& io_asset, const CoverageMask& a_painted, bool a_strands = true);
}
