#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <dxgiformat.h>

#include "HairMesh.h"

namespace Strands
{
	/**
	 * The hair texture's colour for strands, at the coverage mask's size. Strands have no
	 * alpha, and a strand's texture coordinates cross transparent texels (gaps between painted
	 * locks, tapered tips), whose colour is whatever the artist left there: black in many hair
	 * textures. Here every texel is filled from the painted hair around it, weighted by alpha.
	 */
	struct StrandColourImage
	{
		uint32_t width = 0;
		uint32_t height = 0;
		bool srgb = false;                        // in the source texture's colour space
		std::vector<std::vector<uint32_t>> mips;  // RGBA8 (alpha 255), width x height down to 1 x 1

		bool Empty() const { return mips.empty(); }
	};

	/** @brief One mip of a texture as it is stored, any format, block-compressed included. */
	struct TextureImage
	{
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t fullWidth = 0;  // of the texture's first mip, for an image read from a file
		uint32_t fullHeight = 0;
		size_t rowPitch = 0;
		size_t slicePitch = 0;
		std::vector<uint8_t> bytes;
	};

	/**
	 * @brief The mip of a hair texture the converter reads: the first at most 512 texels across, or
	 * the last a block-compressed texture has in whole blocks. The same for a texture on the GPU and for
	 * its file, so both give the same mask (and the same AssetCache key).
	 */
	uint32_t PickMip(uint32_t a_width, uint32_t a_height, uint32_t a_mips, DXGI_FORMAT a_format);
	/** @brief Reads that mip from a .dds file's bytes. */
	bool ReadTextureFile(std::span<const uint8_t> a_file, TextureImage& o_image, std::string& o_error);
	/**
	 * @brief Decodes a diffuse texture. Any thread.
	 * @param o_mask   Receives the alpha and the alpha-weighted luminance.
	 * @param o_colour Receives the colour with transparent texels filled; left empty if nothing is painted. Null: not wanted.
	 */
	bool DecodeCoverage(const TextureImage& a_image, CoverageMask& o_mask, StrandColourImage* o_colour, std::string& o_error);
	/** @brief Decodes a flow map. Any thread. */
	bool DecodeFlow(const TextureImage& a_image, FlowMap& o_flow, std::string& o_error);
}
