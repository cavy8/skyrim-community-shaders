#include "HairOrnaments.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>
#include <unordered_map>

#include "StrandGenerator.h"

namespace Strands
{
	namespace
	{
		constexpr float kCell = 1.0f;           // of the grid over the hair's vertices
		constexpr float kTouch = 2.0f;          // hair this near a piece is the hair it is worn on
		constexpr float kJoined = 0.25f;        // parts this near each other are one piece (a gem and its setting)
		constexpr float kSmallPiece = 4.0f;     // no further than this from its middle: a piece moves as a rigid whole
		constexpr float kSmallMobility = 0.1f;  // a small piece on hair that moves less than this stays on the head
		constexpr float kLargeMobility = 0.2f;  // a vertex of a large piece is on moving hair from here...
		constexpr float kLargeShare = 0.5f;     // ...and this much of the piece must be for it to go with the hair
		constexpr int kSpread = 40;             // rounds a large piece's guides are smoothed over it
		constexpr size_t kGuides = CardsToStrands::CardVertex::kGuides;
		constexpr uint32_t kNone = 0xFFFFFFFFu;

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

		Follow Unpack(const CardVertex& a_vertex)
		{
			Follow follow;
			follow.known = true;
			float total = 0.0f;
			for (size_t k = 0; k < kGuides; ++k) {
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

		void Pack(const Follow& a_follow, CardVertex& o_vertex)
		{
			const auto unorm8 = [](float a_value) { return static_cast<uint32_t>(std::lround(std::clamp(a_value, 0.0f, 1.0f) * 255.0f)); };
			o_vertex.guides = {};
			o_vertex.along = {};
			o_vertex.follow = { 0, (unorm8(a_follow.share) << 16) | (unorm8(a_follow.hold) << 24) };
			for (size_t k = 0; k < std::min(kGuides, a_follow.guides.size()); ++k) {
				const auto& guide = a_follow.guides[k];
				const uint32_t shift = 16 * (k % 2);
				o_vertex.guides[k / 2] |= guide.guide << shift;
				o_vertex.along[k / 2] |= static_cast<uint32_t>(std::clamp(guide.along, 0.0f, 31.99f) * 2048.0f) << shift;
				o_vertex.follow[k / 4] |= std::max(unorm8(guide.weight), k == 0 ? 1u : 0u) << (8 * (k % 4));
			}
		}

		/** Adds a_weight of a_other to io_sum (whose along is a weighted sum until Settle). */
		void Add(Follow& io_sum, const Follow& a_other, float a_weight)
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

		void Settle(Follow& io_sum, float a_total, size_t a_most)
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

		/** Points by the cell they lie in. */
		class Grid
		{
		public:
			explicit Grid(float a_cell) :
				cell(a_cell) {}

			void Insert(const float3& a_p, uint32_t a_index) { cells[Key(Cell(a_p.x), Cell(a_p.y), Cell(a_p.z))].push_back(a_index); }

			template <class F>
			void Query(const float3& a_p, float a_radius, F&& a_visit) const
			{
				for (int z = Cell(a_p.z - a_radius); z <= Cell(a_p.z + a_radius); ++z)
					for (int y = Cell(a_p.y - a_radius); y <= Cell(a_p.y + a_radius); ++y)
						for (int x = Cell(a_p.x - a_radius); x <= Cell(a_p.x + a_radius); ++x)
							if (const auto it = cells.find(Key(x, y, z)); it != cells.end())
								for (const uint32_t index : it->second)
									a_visit(index);
			}

		private:
			int Cell(float a_v) const { return static_cast<int>(std::floor(a_v / cell)); }
			static uint64_t Key(int a_x, int a_y, int a_z)
			{
				return (static_cast<uint64_t>(a_x) & 0x1FFFFF) | ((static_cast<uint64_t>(a_y) & 0x1FFFFF) << 21) | ((static_cast<uint64_t>(a_z) & 0x1FFFFF) << 42);
			}

			float cell;
			std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
		};
	}

	bool WearOrnament(const HairMeshData& a_shape, uint32_t a_id, StrandAssetData& io_hair)
	{
		const size_t count = a_shape.positions.size();
		if (!io_hair.carried || count == 0 || a_shape.uvs.size() != count || a_shape.normals.size() != count || a_shape.tangents.size() != count || a_shape.bitangents.size() != count ||
			a_shape.boneIndices.size() != count || a_shape.boneWeights.size() != count)
			return false;

		// The hair's own vertices only: an ornament is not worn on another.
		const size_t hairVertices = io_hair.ornaments.empty() ? io_hair.cardVertices.size() : io_hair.ornaments.front().firstVertex;
		Grid hair(kCell);
		for (uint32_t v = 0; v < hairVertices; ++v)
			hair.Insert(io_hair.cardVertices[v].position, v);
		const auto nearest = [&](const float3& a_p, float a_reach) {
			// Outwards ring by ring: hair is dense, and most vertices lie on it.
			for (float reach = std::min(0.5f, a_reach);; reach = std::min(reach * 2.0f, a_reach)) {
				uint32_t best = kNone;
				float distance = reach * reach;
				hair.Query(a_p, reach, [&](uint32_t a_v) {
					if (const float d = (io_hair.cardVertices[a_v].position - a_p).LengthSquared(); d < distance) {
						distance = d;
						best = a_v;
					}
				});
				if (best != kNone || reach >= a_reach)
					return best;
			}
		};
		// How far hair at a card vertex swings: 0 on the head, 1 free.
		const auto mobility = [&](uint32_t a_v) {
			const auto& vertex = io_hair.cardVertices[a_v];
			return vertex.Carried() ? 1.0f - static_cast<float>(vertex.follow[1] >> 24) / 255.0f : 0.0f;
		};

		// Pieces: triangles joined by a vertex, or lying against each other.
		std::vector<uint32_t> piece(count);
		std::iota(piece.begin(), piece.end(), 0u);
		const auto find = [&](uint32_t a_v) {
			while (piece[a_v] != a_v)
				a_v = piece[a_v] = piece[piece[a_v]];
			return a_v;
		};
		std::vector<uint8_t> used(count, 0);
		for (size_t t = 0; t + 2 < a_shape.indices.size(); t += 3) {
			for (int k = 0; k < 3; ++k) {
				used[a_shape.indices[t + k]] = 1;
				piece[find(a_shape.indices[t + k])] = find(a_shape.indices[t]);
			}
		}
		Grid own(kJoined);
		for (uint32_t v = 0; v < count; ++v) {
			if (!used[v])
				continue;
			own.Query(a_shape.positions[v], kJoined, [&](uint32_t a_o) {
				if ((a_shape.positions[a_o] - a_shape.positions[v]).LengthSquared() <= kJoined * kJoined)
					piece[find(a_o)] = find(v);
			});
			own.Insert(a_shape.positions[v], v);
		}
		std::unordered_map<uint32_t, std::vector<uint32_t>> pieces;
		for (uint32_t v = 0; v < count; ++v)
			if (used[v])
				pieces[find(v)].push_back(v);

		std::vector<Follow> follow(count);
		bool moves = false;
		for (const auto& [root, vertices] : pieces) {
			float3 low(FLT_MAX), high(-FLT_MAX);
			for (const uint32_t v : vertices) {
				low = float3::Min(low, a_shape.positions[v]);
				high = float3::Max(high, a_shape.positions[v]);
			}
			const float3 middle = (low + high) * 0.5f;
			float reach = 0.0f;
			for (const uint32_t v : vertices)
				reach = std::max(reach, (a_shape.positions[v] - middle).Length());
			if (reach <= kSmallPiece) {
				const uint32_t at = nearest(middle, reach + kTouch);
				if (at == kNone || mobility(at) < kSmallMobility)
					continue;
				// The same guides, taken at the same place, for all of it: it neither bends nor stretches.
				const Follow whole = Unpack(io_hair.cardVertices[at]);
				for (const uint32_t v : vertices)
					follow[v] = whole;
				moves = true;
				continue;
			}
			std::unordered_map<uint32_t, uint32_t> on;
			for (const uint32_t v : vertices)
				if (const uint32_t at = nearest(a_shape.positions[v], kTouch); at != kNone && mobility(at) >= kLargeMobility)
					on.emplace(v, at);
			if (static_cast<float>(on.size()) < kLargeShare * static_cast<float>(vertices.size()))
				continue;
			// Vertices in one place move as one, and each takes after those round it.
			std::unordered_map<uint32_t, std::vector<uint32_t>> beside;
			Grid places(kJoined);
			std::unordered_map<uint32_t, uint32_t> placeOf;
			for (const uint32_t v : vertices) {
				uint32_t place = v;
				places.Query(a_shape.positions[v], 1e-3f, [&](uint32_t a_o) {
					if ((a_shape.positions[a_o] - a_shape.positions[v]).LengthSquared() <= 1e-6f)
						place = std::min(place, a_o);
				});
				if (place == v)
					places.Insert(a_shape.positions[v], v);
				placeOf[v] = place;
			}
			for (size_t t = 0; t + 2 < a_shape.indices.size(); t += 3) {
				if (find(a_shape.indices[t]) != root)
					continue;
				for (int k = 0; k < 3; ++k) {
					const uint32_t a = placeOf[a_shape.indices[t + k]], b = placeOf[a_shape.indices[t + (k + 1) % 3]];
					if (a == b)
						continue;
					for (const auto& [one, other] : { std::pair{ a, b }, std::pair{ b, a } })
						if (auto& list = beside[one]; std::ranges::find(list, other) == list.end())
							list.push_back(other);
				}
			}
			std::vector<uint32_t> order;
			for (const uint32_t v : vertices)
				if (placeOf[v] == v) {
					order.push_back(v);
					// Hair that stays counts too: near it the shape moves less.
					if (const uint32_t at = nearest(a_shape.positions[v], kTouch); at != kNone)
						follow[v] = Unpack(io_hair.cardVertices[at]);
				}
			std::vector<Follow> next(order.size());
			for (int round = 0; round < kSpread; ++round) {
				for (size_t i = 0; i < order.size(); ++i) {
					Follow sum;
					sum.hold = 0.0f;
					float total = 0.0f;
					if (follow[order[i]].known) {
						Add(sum, follow[order[i]], 1.0f);
						total = 1.0f;
					}
					const auto& list = beside[order[i]];
					for (const uint32_t b : list) {
						if (!follow[b].known)
							continue;
						const float weight = 1.0f / static_cast<float>(list.size());
						Add(sum, follow[b], weight);
						total += weight;
					}
					if (!sum.guides.empty())
						Settle(sum, total, 2 * kGuides);
					else
						sum = {};
					next[i] = std::move(sum);
				}
				for (size_t i = 0; i < order.size(); ++i)
					follow[order[i]] = std::move(next[i]);
			}
			for (const uint32_t v : order)
				if (follow[v].guides.size() > kGuides) {
					// Fading out where the next takes over.
					const float least = follow[v].guides[kGuides].weight;
					follow[v].guides.resize(kGuides);
					float total = 0.0f;
					for (auto& guide : follow[v].guides)
						total += guide.weight = std::max(guide.weight - least, 1e-4f);
					for (auto& guide : follow[v].guides)
						guide.weight /= total;
				}
			for (const uint32_t v : vertices)
				if (placeOf[v] != v)
					follow[v] = follow[placeOf[v]];
			moves = true;
		}
		if (!moves)
			return false;

		HairOrnament ornament;
		ornament.id = a_id;
		ornament.firstVertex = static_cast<uint32_t>(io_hair.cardVertices.size());
		ornament.firstIndex = static_cast<uint32_t>(io_hair.cardIndices.size());
		ornament.indexCount = static_cast<uint32_t>(a_shape.indices.size());
		io_hair.cardVertices.reserve(io_hair.cardVertices.size() + count);
		for (size_t v = 0; v < count; ++v) {
			CardVertex vertex{};
			vertex.position = a_shape.positions[v];
			vertex.normal = a_shape.normals[v];
			vertex.tangent = a_shape.tangents[v];
			vertex.bitangent = a_shape.bitangents[v];
			vertex.u = a_shape.uvs[v].x;
			vertex.v = a_shape.uvs[v].y;
			const auto& bones = a_shape.boneIndices[v];
			vertex.bones01 = bones[0] | (static_cast<uint32_t>(bones[1]) << 16);
			vertex.bones23 = bones[2] | (static_cast<uint32_t>(bones[3]) << 16);
			vertex.weights = PackWeights(a_shape.boneWeights[v]);
			if (a_shape.colours.size() == count)
				vertex.colour = std::bit_cast<uint32_t>(a_shape.colours[v]);
			if (!follow[v].guides.empty())
				Pack(follow[v], vertex);
			io_hair.cardVertices.push_back(vertex);
		}
		for (const uint32_t index : a_shape.indices)
			io_hair.cardIndices.push_back(ornament.firstVertex + index);
		io_hair.ornaments.push_back(ornament);
		return true;
	}
}
