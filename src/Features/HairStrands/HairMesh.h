#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace Strands
{
	/**
	 * The hair texture's alpha at a reduced size: where the cards actually show hair. Hair
	 * cards are mostly transparent (gaps between locks, tapered tips, whole empty regions of
	 * beard and brow meshes), so the card geometry alone overstates the hair's shape.
	 */
	struct CoverageMask
	{
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<uint8_t> alpha;
		std::vector<uint8_t> shade;  // luminance x alpha: the painted strands' streaks, for the way they run

		bool Empty() const { return alpha.empty(); }

		/** @brief Bilinear alpha in [0, 1] at a texture coordinate, wrapping like the hair's sampler. */
		float Sample(float a_u, float a_v) const
		{
			if (alpha.empty())
				return 1.0f;
			if (!std::isfinite(a_u) || !std::isfinite(a_v))
				return 0.0f;
			const float x = (a_u - std::floor(a_u)) * width - 0.5f;
			const float y = (a_v - std::floor(a_v)) * height - 0.5f;
			const float fx = std::floor(x), fy = std::floor(y);
			const float tx = x - fx, ty = y - fy;
			const auto wrap = [](int32_t a_index, uint32_t a_size) {
				const auto size = static_cast<int32_t>(a_size);
				return static_cast<uint32_t>(((a_index % size) + size) % size);
			};
			const uint32_t x0 = wrap(static_cast<int32_t>(fx), width), x1 = wrap(static_cast<int32_t>(fx) + 1, width);
			const uint32_t y0 = wrap(static_cast<int32_t>(fy), height), y1 = wrap(static_cast<int32_t>(fy) + 1, height);
			const auto at = [&](uint32_t a_x, uint32_t a_y) { return alpha[static_cast<size_t>(a_y) * width + a_x] / 255.0f; };
			return std::lerp(std::lerp(at(x0, y0), at(x1, y0), tx), std::lerp(at(x0, y1), at(x1, y1), tx), ty);
		}
	};

	/**
	 * The hair's flow map, where it has one: the texture in slot 7 that Hair Specular reads when
	 * the material has the back-lighting flag. RG x 2 - 1 is the direction from tip to root in
	 * texture space; black texels have none.
	 */
	struct FlowMap
	{
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<uint8_t> rg;  // two bytes per texel

		bool Empty() const { return rg.empty(); }

		/** @brief The tip-to-root direction at a texture coordinate (nearest texel, wrapping); zero where the map is black. */
		float2 Sample(float a_u, float a_v) const
		{
			if (rg.empty() || !std::isfinite(a_u) || !std::isfinite(a_v))
				return float2::Zero;
			const auto x = std::min(static_cast<uint32_t>((a_u - std::floor(a_u)) * width), width - 1);
			const auto y = std::min(static_cast<uint32_t>((a_v - std::floor(a_v)) * height), height - 1);
			const uint8_t* texel = &rg[(static_cast<size_t>(y) * width + x) * 2];
			if (texel[0] <= 2 && texel[1] <= 2)
				return float2::Zero;
			return { texel[0] / 127.5f - 1.0f, texel[1] / 127.5f - 1.0f };
		}
	};

	/**
	 * A CPU copy of a skinned hair shape in its bind pose (the shape's skin space), with
	 * the skin instance's bone indices.
	 * Copied once on the render thread; the strand generator then runs on a worker. Body
	 * collision decodes worn meshes into it too (without names, coverage or flow).
	 */
	struct HairMeshData
	{
		std::vector<float3> positions;
		std::vector<float3> normals;  // empty if the shape has none
		// The tangent frame the normal map is read in, as the Lighting vertex shader builds it: the
		// first row of its TBN (the bitangent spread over the position's, normal's and tangent's
		// fourth components) and the second (the tangent's xyz). Empty if the shape has none.
		std::vector<float3> tangents;
		std::vector<float3> bitangents;
		std::vector<std::array<uint8_t, 4>> colours;  // RGBA; empty if the shape has none (white)
		std::vector<float2> uvs;
		std::vector<std::array<uint16_t, 4>> boneIndices;
		std::vector<std::array<float, 4>> boneWeights;
		std::vector<uint32_t> indices;  // triangle list

		std::vector<std::string> boneNames;     // per skin-instance bone
		std::vector<float3> boneBindPositions;  // each bone's origin in skin space

		CoverageMask coverage;  // empty: every part of the cards counts as hair
		FlowMap flow;           // empty: flow follows the texture

		uint32_t TriangleCount() const { return static_cast<uint32_t>(indices.size() / 3); }
	};
}
