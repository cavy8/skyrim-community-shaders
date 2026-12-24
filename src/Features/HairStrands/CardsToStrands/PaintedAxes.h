#pragma once

#include "CardsToStrands.h"

namespace CardsToStrands
{
	/**
	 * The direction the painted strands run across the hair texture: the structure tensor of
	 * its alpha-weighted luminance, smoothed over a few texels. Strands are streaks, so the
	 * brightness changes fastest across them.
	 */
	class PaintedAxes
	{
	public:
		static constexpr uint32_t kLock = 85;     // smoothing radii to a texture: the way whole locks run...
		static constexpr uint32_t kStrand = 256;  // ...and the way the strands do, round each curl

		PaintedAxes(uint32_t a_width, uint32_t a_height, const std::vector<uint8_t>& a_shade, uint32_t a_detail)
		{
			if (a_width < 8 || a_height < 8 || a_shade.size() != static_cast<size_t>(a_width) * a_height)
				return;
			width = a_width;
			height = a_height;
			const size_t count = static_cast<size_t>(width) * height;
			xx.resize(count);
			xy.resize(count);
			yy.resize(count);
			const auto at = [&](uint32_t a_x, uint32_t a_y) { return a_shade[static_cast<size_t>(a_y) * width + a_x] / 255.0f; };
			for (uint32_t y = 0; y < height; ++y) {
				for (uint32_t x = 0; x < width; ++x) {
					const float gx = at((x + 1) % width, y) - at((x + width - 1) % width, y);
					const float gy = at(x, (y + 1) % height) - at(x, (y + height - 1) % height);
					const size_t i = static_cast<size_t>(y) * width + x;
					xx[i] = gx * gx;
					xy[i] = gx * gy;
					yy[i] = gy * gy;
				}
			}
			for (auto* channel : { &xx, &xy, &yy })
				Smooth(*channel, static_cast<int32_t>(std::max(1u, std::max(width, height) / a_detail)));
		}

		bool Empty() const { return xx.empty(); }

		/** @brief Adds the tensor (xx, xy, yy) at a texture coordinate, times a_weight, to io_sum. */
		void Accumulate(const Vec2& a_uv, float a_weight, Vec3& io_sum) const
		{
			if (!std::isfinite(a_uv.x) || !std::isfinite(a_uv.y))
				return;
			const auto x = std::min(static_cast<uint32_t>((a_uv.x - std::floor(a_uv.x)) * width), width - 1);
			const auto y = std::min(static_cast<uint32_t>((a_uv.y - std::floor(a_uv.y)) * height), height - 1);
			const size_t i = static_cast<size_t>(y) * width + x;
			io_sum += Vec3(xx[i], xy[i], yy[i]) * a_weight;
		}

		/**
		 * @brief The strand direction (either sign) in texture coordinates for a summed tensor.
		 * @param o_coherence How clearly the streaks agree: 0 none, 1 all parallel.
		 */
		Vec2 Axis(const Vec3& a_tensor, float& o_coherence) const
		{
			const float trace = a_tensor.x + a_tensor.z;
			const float spread = std::sqrt((a_tensor.x - a_tensor.z) * (a_tensor.x - a_tensor.z) + 4.0f * a_tensor.y * a_tensor.y);
			o_coherence = trace > 1e-12f ? spread / trace : 0.0f;
			const float across = 0.5f * std::atan2(2.0f * a_tensor.y, a_tensor.x - a_tensor.z);
			// At right angles to the gradient, from texels to texture units.
			Vec2 axis(-std::sin(across) / width, std::cos(across) / height);
			axis.Normalize();
			return axis;
		}

	private:
		/** Box filter over (2r+1)^2 texels, wrapping like the hair's sampler. */
		void Smooth(std::vector<float>& io_values, int32_t a_radius) const
		{
			std::vector<float> line;
			const auto pass = [&](uint32_t a_count, uint32_t a_lines, size_t a_step, size_t a_lineStep) {
				const auto n = static_cast<int32_t>(a_count);
				const auto wrap = [&](int32_t a_i) { return static_cast<size_t>(((a_i % n) + n) % n) * a_step; };
				line.resize(a_count);
				for (uint32_t l = 0; l < a_lines; ++l) {
					float* values = io_values.data() + l * a_lineStep;
					float sum = 0.0f;
					for (int32_t k = -a_radius; k <= a_radius; ++k)
						sum += values[wrap(k)];
					for (uint32_t i = 0; i < a_count; ++i) {
						line[i] = sum;
						sum += values[wrap(static_cast<int32_t>(i) + a_radius + 1)] - values[wrap(static_cast<int32_t>(i) - a_radius)];
					}
					for (uint32_t i = 0; i < a_count; ++i)
						values[i * a_step] = line[i];
				}
			};
			pass(width, height, 1, width);
			pass(height, width, width, 1);
		}

		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<float> xx, xy, yy;
	};
}
