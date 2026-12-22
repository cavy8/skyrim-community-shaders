#pragma once

#include <functional>
#include <span>
#include <string>
#include <vector>

#include "HairMesh.h"

namespace Strands
{
	/** @brief One hair as the renderer converts it: the shapes of a file on one texture, merged. */
	struct NifHair
	{
		std::vector<std::string> shapes;  // node names, the drawing shape first
		HairMeshData mesh;                // without coverage or flow map
		std::string diffuse;              // texture paths as the file has them
		std::string flow;                 // the back-lighting slot of a material that uses it; empty if none
	};

	/**
	 * @brief Reads the hairs of a Skyrim SE hair or head part file (.nif), without the game.
	 *
	 * Gives the meshes ExtractHairMesh gives once the game has loaded the file: the same vertex and
	 * triangle order, positions in the skin space of each hair's first shape. Shapes that are not hair
	 * cards (no alpha, no skin, not the hair tint shader) are left out, and so is a second copy of a shape
	 * (hair shipped as blended and alpha-tested layers of one mesh). Any thread.
	 *
	 * @param a_bytes   The file.
	 * @param a_head    True for an NPC's head file: each of its shapes is a head part, and a hair of its own
	 *                  even on the texture of another. Otherwise the shapes on one texture are one hair.
	 * @param a_isOther True for the name of a shape that never converts (a collision mesh, a clip).
	 * @return false with o_error set if the file is not one this code understands.
	 */
	bool ReadHairNif(std::span<const uint8_t> a_bytes, bool a_head, const std::function<bool(const std::string& a_shape)>& a_isOther, std::vector<NifHair>& o_hairs, std::string& o_error);
}
