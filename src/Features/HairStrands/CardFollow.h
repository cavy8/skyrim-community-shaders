#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "StrandAsset.h"

/** What moves a card vertex, taken apart to be mixed with others' and put back. */
namespace Strands
{
	/** How a vertex goes with the hair: CardVertex's guides, along and follow, unpacked. */
	struct Follow
	{
		struct Guide
		{
			uint32_t guide;
			float weight;
			float along;
		};
		std::vector<Guide> guides;
		float share = 0.0f;
		float hold = 1.0f;
		bool known = false;  // it lies on hair, or takes after a vertex that does; without guides, on hair that stays (a share of 0)
	};

	inline Follow Unpack(const CardVertex& a_vertex)
	{
		Follow follow;
		follow.known = true;
		float total = 0.0f;
		for (size_t k = 0; k < CardsToStrands::CardVertex::kGuides; ++k) {
			const auto weight = static_cast<float>((a_vertex.follow[k / 4] >> (8 * (k % 4))) & 0xFFu);
			if (weight <= 0.0f)
				break;
			follow.guides.push_back({ a_vertex.Guide(k), weight, static_cast<float>((a_vertex.along[k / 2] >> (16 * (k % 2))) & 0xFFFFu) / 2048.0f });
			total += weight;
		}
		for (auto& guide : follow.guides)
			guide.weight /= total;
		if (follow.guides.empty())
			return follow;
		follow.share = static_cast<float>((a_vertex.follow[1] >> 16) & 0xFFu) / 255.0f;
		follow.hold = static_cast<float>(a_vertex.follow[1] >> 24) / 255.0f;
		return follow;
	}

	inline void Pack(const Follow& a_follow, CardVertex& o_vertex)
	{
		const auto unorm8 = [](float a_value) { return static_cast<uint32_t>(std::lround(std::clamp(a_value, 0.0f, 1.0f) * 255.0f)); };
		o_vertex.guides = {};
		o_vertex.along = {};
		o_vertex.follow = { 0, (unorm8(a_follow.share) << 16) | (unorm8(a_follow.hold) << 24) };
		for (size_t k = 0; k < std::min(CardsToStrands::CardVertex::kGuides, a_follow.guides.size()); ++k) {
			const auto& guide = a_follow.guides[k];
			const uint32_t shift = 16 * (k % 2);
			o_vertex.guides[k / 2] |= guide.guide << shift;
			o_vertex.along[k / 2] |= static_cast<uint32_t>(std::clamp(guide.along, 0.0f, 31.99f) * 2048.0f) << shift;
			o_vertex.follow[k / 4] |= std::max(unorm8(guide.weight), k == 0 ? 1u : 0u) << (8 * (k % 4));
		}
	}

	/** Adds a_weight of a_other to io_sum (whose along is a weighted sum until Settle). */
	inline void Add(Follow& io_sum, const Follow& a_other, float a_weight)
	{
		for (const auto& guide : a_other.guides) {
			const float part = guide.weight * a_weight;
			if (const auto it = std::ranges::find(io_sum.guides, guide.guide, &Follow::Guide::guide); it != io_sum.guides.end()) {
				it->weight += part;
				it->along += guide.along * part;
			} else {
				io_sum.guides.push_back({ guide.guide, part, guide.along * part });
			}
		}
		io_sum.share += a_other.share * a_weight;
		io_sum.hold += a_other.hold * a_weight;
	}

	inline void Settle(Follow& io_sum, float a_total, size_t a_most)
	{
		std::ranges::sort(io_sum.guides, [](const auto& a, const auto& b) { return a.weight != b.weight ? a.weight > b.weight : a.guide < b.guide; });
		if (io_sum.guides.size() > a_most)
			io_sum.guides.resize(a_most);
		float kept = 0.0f;
		for (const auto& guide : io_sum.guides)
			kept += guide.weight;
		for (auto& guide : io_sum.guides) {
			guide.along /= std::max(guide.weight, 1e-12f);
			guide.weight /= std::max(kept, 1e-12f);
		}
		io_sum.known = true;
		io_sum.share /= std::max(a_total, 1e-12f);
		io_sum.hold /= std::max(a_total, 1e-12f);
	}
}
