#pragma once

#include "HairMesh.h"
#include "StrandAsset.h"

namespace Strands
{
	/**
	 * @brief Puts a shape worn on hair (beads on a braid, a ribbon, a second layer of bangs) on the hair's cards.
	 *
	 * Each of its pieces lying on hair that strands carry goes with that hair: a small one (a bead, a clip) as
	 * a rigid whole, by the card vertex nearest its middle; a large one (a ribbon, a lock) vertex by vertex,
	 * if most of it lies on hair that moves. Everything else (a circlet, horns, a scalp cap) stays on the head.
	 *
	 * Appends the shape's vertices to io_hair.cardVertices and its triangles to io_hair.cardIndices, and records
	 * them in io_hair.ornaments, but only if some of it moves. CPU only; any thread.
	 *
	 * @param a_shape Its mesh, in the hair's skin space and on the hair's bones.
	 * @return True if some of it goes with the hair.
	 */
	bool WearOrnament(const HairMeshData& a_shape, uint32_t a_id, StrandAssetData& io_hair);
}
