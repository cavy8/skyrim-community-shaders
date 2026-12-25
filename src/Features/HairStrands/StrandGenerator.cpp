#include "StrandGenerator.h"

#include <bit>
#include <unordered_map>

namespace Strands
{
	namespace
	{
		CardsToStrands::Vec3 ToVec3(const float3& a_v) { return { a_v.x, a_v.y, a_v.z }; }
		float3 ToFloat3(const CardsToStrands::Vec3& a_v) { return { a_v.x, a_v.y, a_v.z }; }

		CardsToStrands::CardMesh ToCardMesh(const HairMeshData& a_mesh)
		{
			CardsToStrands::CardMesh mesh;
			mesh.positions.reserve(a_mesh.positions.size());
			for (const auto& p : a_mesh.positions)
				mesh.positions.push_back(ToVec3(p));
			mesh.normals.reserve(a_mesh.normals.size());
			for (const auto& n : a_mesh.normals)
				mesh.normals.push_back(ToVec3(n));
			for (const auto& t : a_mesh.tangents)
				mesh.tangents.push_back(ToVec3(t));
			for (const auto& b : a_mesh.bitangents)
				mesh.bitangents.push_back(ToVec3(b));
			mesh.colours = a_mesh.colours;
			mesh.uvs.reserve(a_mesh.uvs.size());
			for (const auto& uv : a_mesh.uvs)
				mesh.uvs.push_back({ uv.x, uv.y });
			mesh.boneIndices = a_mesh.boneIndices;
			mesh.boneWeights = a_mesh.boneWeights;
			mesh.indices = a_mesh.indices;
			mesh.boneNames = a_mesh.boneNames;
			for (const auto& p : a_mesh.boneBindPositions)
				mesh.boneBindPositions.push_back(ToVec3(p));
			mesh.coverage.width = a_mesh.coverage.width;
			mesh.coverage.height = a_mesh.coverage.height;
			mesh.coverage.alpha = a_mesh.coverage.alpha;
			mesh.coverage.shade = a_mesh.coverage.shade;
			mesh.flow.width = a_mesh.flow.width;
			mesh.flow.height = a_mesh.flow.height;
			mesh.flow.rg = a_mesh.flow.rg;
			return mesh;
		}

		CardsToStrands::Settings ToSettings(const StrandStyle& a_style)
		{
			CardsToStrands::Settings settings;
			settings.seeding = a_style.seeding == SeedMode::Area ? CardsToStrands::Seeding::Area : (a_style.seeding == SeedMode::Roots ? CardsToStrands::Seeding::Scalp : CardsToStrands::Seeding::Auto);
			switch (a_style.flowAxis) {
			case FlowAxis::V:
				settings.flowAxis = CardsToStrands::FlowAxis::V;
				break;
			case FlowAxis::NegV:
				settings.flowAxis = CardsToStrands::FlowAxis::NegV;
				break;
			case FlowAxis::U:
				settings.flowAxis = CardsToStrands::FlowAxis::U;
				break;
			case FlowAxis::NegU:
				settings.flowAxis = CardsToStrands::FlowAxis::NegU;
				break;
			default:
				settings.flowAxis = CardsToStrands::FlowAxis::Auto;
				break;
			}
			settings.density = a_style.density;
			settings.segmentLength = a_style.segmentLength;
			settings.lengthScale = a_style.lengthScale;
			settings.volume = a_style.volume;
			settings.layerJitter = a_style.layerJitter;
			settings.clumpStrength = a_style.clumpStrength;
			settings.clumpSize = a_style.clumpSize;
			settings.clumpTwist = a_style.clumpTwist;
			// Hair rooted on the scalp grows from guides as one field. Frizz and flyaways stay 0: the
			// game adds its own as it draws (StrandStyle's render fields).
			auto& groom = settings.groom;
			groom.density = a_style.scalpDensity;
			groom.guideSpacing = a_style.guideSpacing;
			groom.maxGuideDistance = a_style.maxGuideDistance;
			groom.fillVolume = a_style.fillVolume;
			groom.followCards = a_style.followCards;
			groom.clumpSize = a_style.clumpSize;
			groom.clumpStrength = a_style.clumpStrength;
			groom.subClumpSize = a_style.subClumpSize;
			groom.subClumpStrength = a_style.subClumpStrength;
			groom.twist = a_style.clumpTwist;
			groom.lengthVariation = a_style.lengthVariation;
			settings.shortLength = a_style.shortLength;
			settings.coverageThreshold = a_style.coverageThreshold;
			settings.seed = a_style.seed;
			for (const auto& r : a_style.excludeUV)
				settings.excludeUV.push_back({ r.minU, r.minV, r.maxU, r.maxV });
			for (const auto& r : a_style.chainUV)
				settings.chainUV.push_back({ r.minU, r.minV, r.maxU, r.maxV });
			settings.keepWoven = a_style.keepWoven;
			settings.carryCards = a_style.look != HairLook::Generated;
			settings.keepFlat = a_style.keepFlat && !settings.carryCards;
			return settings;
		}

		RestPoint Pack(const CardsToStrands::StrandPoint& a_point)
		{
			RestPoint point{};
			point.position = ToFloat3(a_point.position);
			point.normal = ToFloat3(a_point.normal);
			point.u = a_point.uv.x;
			point.v = a_point.uv.y;
			point.bones01 = a_point.bones[0] | (static_cast<uint32_t>(a_point.bones[1]) << 16);
			point.bones23 = a_point.bones[2] | (static_cast<uint32_t>(a_point.bones[3]) << 16);
			point.weights = PackSkin(a_point.weights, a_point.hold);
			return point;
		}

		CardVertex Pack(const CardsToStrands::CardVertex& a_vertex)
		{
			CardVertex vertex{};
			vertex.position = ToFloat3(a_vertex.position);
			vertex.normal = ToFloat3(a_vertex.normal);
			vertex.tangent = ToFloat3(a_vertex.tangent);
			vertex.bitangent = ToFloat3(a_vertex.bitangent);
			vertex.u = a_vertex.uv.x;
			vertex.v = a_vertex.uv.y;
			vertex.bones01 = a_vertex.bones[0] | (static_cast<uint32_t>(a_vertex.bones[1]) << 16);
			vertex.bones23 = a_vertex.bones[2] | (static_cast<uint32_t>(a_vertex.bones[3]) << 16);
			vertex.weights = PackWeights(a_vertex.weights);
			vertex.colour = std::bit_cast<uint32_t>(a_vertex.colour);
			{
				// The flow as so much of the tangent and so much of the bitangent, which need not be square to each other.
				const float tt = a_vertex.tangent.LengthSquared(), bb = a_vertex.bitangent.LengthSquared(), tb = a_vertex.tangent.Dot(a_vertex.bitangent);
				const float ft = a_vertex.flow.Dot(a_vertex.tangent), fb = a_vertex.flow.Dot(a_vertex.bitangent), det = tt * bb - tb * tb;
				float a = det > 1e-6f ? (ft * bb - fb * tb) / det : 0.0f, b = det > 1e-6f ? (fb * tt - ft * tb) / det : 0.0f;
				if (const float most = std::max(std::abs(a), std::abs(b)); most > 1e-6f)
					vertex.hair = static_cast<uint8_t>(static_cast<int8_t>(std::lround(a / most * 127.0f))) | static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(std::lround(b / most * 127.0f)))) << 8;
				vertex.hair |= a_vertex.loose ? 1u << 24 : 0u;
			}
			if (a_vertex.Carried()) {
				const auto unorm8 = [](float a_value) { return static_cast<uint32_t>(std::lround(std::clamp(a_value, 0.0f, 1.0f) * 255.0f)); };
				vertex.follow = { 0, (unorm8(a_vertex.share) << 16) | (unorm8(a_vertex.hold) << 24) };
				for (size_t k = 0; k < CardsToStrands::CardVertex::kGuides; ++k) {
					const uint32_t shift = 16 * (k % 2);
					vertex.guides[k / 2] |= a_vertex.guides[k] << shift;
					vertex.along[k / 2] |= static_cast<uint32_t>(std::clamp(a_vertex.along[k], 0.0f, 31.99f) * 2048.0f) << shift;
					// The shader divides by their sum, so rounding loses nothing.
					vertex.follow[k / 4] |= std::max(unorm8(a_vertex.guideWeights[k]), k == 0 ? 1u : 0u) << (8 * (k % 4));
				}
			}
			return vertex;
		}
	}

	uint32_t PackWeights(const std::array<float, 4>& a_weights)
	{
		std::array<uint32_t, 4> packed{};
		uint32_t packedTotal = 0;
		for (size_t i = 0; i < 4; ++i) {
			packed[i] = static_cast<uint32_t>(std::lround(std::clamp(a_weights[i], 0.0f, 1.0f) * 255.0f));
			packedTotal += packed[i];
		}
		packed[0] = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(packed[0]) + 255 - static_cast<int>(packedTotal), 0, 255));
		return packed[0] | (packed[1] << 8) | (packed[2] << 16) | (packed[3] << 24);
	}

	uint32_t PackSkin(const std::array<float, 4>& a_weights, float a_hold)
	{
		// The first three bones' weights, the largest taking the rounding error if they pass one
		// between them; the shader gives the fourth the rest.
		float total = 0.0f;
		for (float w : a_weights)
			total += std::max(w, 0.0f);
		std::array<uint32_t, 3> packed{};
		uint32_t sum = 0;
		for (size_t i = 0; i < 3; ++i) {
			packed[i] = static_cast<uint32_t>(std::lround(total > 0.0f ? std::max(a_weights[i], 0.0f) / total * 255.0f : (i == 0 ? 255.0f : 0.0f)));
			sum += packed[i];
		}
		// Without a fourth bone nothing may be left over for it.
		if (sum > 255 || !(a_weights[3] > 0.0f)) {
			auto& largest = *std::ranges::max_element(packed);
			largest = largest + 255 - sum;
		}
		return packed[0] | (packed[1] << 8) | (packed[2] << 16) | (static_cast<uint32_t>(std::lround(std::clamp(a_hold, 0.0f, 1.0f) * 255.0f)) << 24);
	}

	void StrandAssetData::BindGuides(uint32_t a_leastPoints)
	{
		constexpr auto kMax = CardsToStrands::Limits::kMaxPointsPerStrand;
		if (!guidePoints.empty() || pointsPerStrand < 2 || pointsPerStrand > kMax)
			return;
		const uint32_t n = pointsPerStrand;
		std::array<CardsToStrands::Vec3, kMax> own;
		// The last word of an on-disk point is the old float t.
		std::array<uint32_t, kMax> binding{};
		for (uint32_t s = 0; s < StrandCount(); ++s) {
			for (uint32_t i = 0; i < n; ++i)
				own[i] = ToVec3(points[s * n + i].position);
			CardsToStrands::BindStrand(own.data(), n, binding.data());
			for (uint32_t i = 0; i < n; ++i)
				points[s * n + i].binding = binding[i];
		}
		if (guideCount == 0)
			return;

		// Every guide of a hair has as many points: enough for all but its longest few.
		std::vector<float> lengths(guideCount);
		for (uint32_t g = 0; g < guideCount; ++g)
			lengths[g] = strands[g].length;
		const auto most = lengths.begin() + guideCount * 9 / 10;
		std::ranges::nth_element(lengths, most);
		guidePointCount = std::max(CardsToStrands::GuideSampling::Points(*most), a_leastPoints);
		guidePoints.resize(static_cast<size_t>(guideCount) * guidePointCount);
		std::array<float, kMax> hold;
		std::array<CardsToStrands::Vec3, CardsToStrands::GuideSampling::kMaxPoints> sampled;
		std::array<float, CardsToStrands::GuideSampling::kMaxPoints> sampledHold;
		for (uint32_t g = 0; g < guideCount; ++g) {
			const RestPoint* strand = &points[g * n];
			for (uint32_t i = 0; i < n; ++i) {
				own[i] = ToVec3(strand[i].position);
				hold[i] = static_cast<float>(strand[i].weights >> 24) / 255.0f;
			}
			CardsToStrands::GuideSampling::Sample(own.data(), hold.data(), n, guidePointCount, sampled.data(), sampledHold.data());
			for (uint32_t k = 0; k < guidePointCount; ++k) {
				// Its bones are those of the strand's point nearest it.
				const float t = CardsToStrands::GuideSampling::Fraction(k, guidePointCount) * 65535.0f;
				const RestPoint& nearest = *std::min_element(strand, strand + n, [&](const RestPoint& a_a, const RestPoint& a_b) {
					return std::abs(static_cast<float>(a_a.binding) - t) < std::abs(static_cast<float>(a_b.binding) - t);
				});
				RestPoint& point = guidePoints[g * guidePointCount + k];
				point = nearest;
				point.position = ToFloat3(sampled[k]);
				point.weights = (nearest.weights & 0xFFFFFFu) | static_cast<uint32_t>(std::lround(std::clamp(sampledHold[k], 0.0f, 1.0f) * 255.0f)) << 24;
			}
		}

		// The cards know where along the strand they are carried, in its own points.
		for (auto& vertex : cardVertices) {
			for (size_t k = 0; k < CardsToStrands::CardVertex::kGuides && ((vertex.follow[k / 4] >> (8 * (k % 4))) & 0xFFu) != 0; ++k) {
				const uint32_t shift = 16 * (k % 2), g = vertex.Guide(k);
				if (g >= guideCount)
					continue;
				const float along = static_cast<float>((vertex.along[k / 2] >> shift) & 0xFFFFu) / 2048.0f;
				const uint32_t i = std::min(static_cast<uint32_t>(along), n - 2);
				const RestPoint* strand = &points[g * n];
				const float t = std::lerp(static_cast<float>(strand[i].binding), static_cast<float>(strand[i + 1].binding), std::min(along - i, 1.0f)) / 65535.0f;
				const float at = CardsToStrands::GuideSampling::Index(t, guidePointCount);
				vertex.along[k / 2] = (vertex.along[k / 2] & ~(0xFFFFu << shift)) | static_cast<uint32_t>(std::lround(at * 2048.0f)) << shift;
			}
		}
	}

	bool GenerateStrands(const HairMeshData& a_mesh, const StrandStyle& a_style, StrandAssetData& o_asset, std::string& o_error)
	{
		o_asset = {};
		CardsToStrands::Result result;
		if (!CardsToStrands::Convert(ToCardMesh(a_mesh), ToSettings(a_style), result, o_error))
			return false;

		o_asset.pointsPerStrand = result.pointsPerStrand;
		o_asset.points.reserve(result.points.size());
		for (const auto& point : result.points)
			o_asset.points.push_back(Pack(point));
		o_asset.strands.reserve(result.strands.size());
		for (const auto& strand : result.strands) {
			uint32_t curl = 0;
			for (size_t i = 0; i < strand.curl.size(); ++i)
				curl |= static_cast<uint32_t>(std::lround(std::clamp(strand.curl[i], 0.0f, 1.0f) * 255.0f)) << (8 * i);
			// Weights in [0, 1] adding to at most one, so the first guide's rest is never negative.
			const auto share = [&](size_t a_near) { return static_cast<uint32_t>(std::clamp(strand.nearWeights[a_near], 0.0f, 1.0f) * 65535.0f); };
			o_asset.strands.push_back({ strand.length, strand.random, strand.guide, strand.clumpRandom, 1.0f, curl, strand.curlShift,
				strand.nearGuides[0] | (strand.nearGuides[1] << 16), share(0) | (share(1) << 16), strand.stiffness });
		}
		o_asset.guideCount = result.guideCount;
		o_asset.headBone = result.headBone;
		o_asset.headCentre = ToFloat3(result.headCentre);
		o_asset.headRadius = result.headRadius;
		o_asset.averageLength = result.averageLength;
		o_asset.flowMapShare = result.stats.flowMapShare;
		o_asset.seedingUsed = result.stats.seedingUsed == CardsToStrands::Seeding::Area ? SeedMode::Area : SeedMode::Roots;
		o_asset.convertedTriangles = result.stats.convertedTriangles;
		o_asset.totalTriangles = result.stats.totalTriangles;
		o_asset.conversion = result.stats;
		o_asset.paintedCurl = result.paintedCurl;
		o_asset.cardVertices.reserve(result.cardVertices.size());
		for (const auto& vertex : result.cardVertices)
			o_asset.cardVertices.push_back(Pack(vertex));
		o_asset.cardIndices = std::move(result.cardIndices);
		o_asset.carried = a_style.look != HairLook::Generated;
		o_asset.chains = std::move(result.chains);
		o_asset.chainBoneBase = result.chainBoneBase;
		o_asset.chainBoneCount = result.chainBoneCount;
		return true;
	}

	namespace
	{
		// How thickly strands must lie about hair to take its place, and with how few they cannot at all. One strand
		// near it hides nothing: strands as wide as kStrandWidth lying two and a half deep leave a tenth of what is under
		// them to be seen.
		constexpr float kCoverCell = 1.0f;  // units
		constexpr float kStrandWidth = 0.06f;
		constexpr float kCoversNothing = 0.8f;  // strands deep, on the mean
		constexpr float kCovers = 2.5f;

		// A strand whose root is further from the head's centre than this, in its radii, starts in the open, off the scalp.
		constexpr float kOpenRoot = 1.35f;

		// How far from its root a strand starts to be seen. Mirrors HairStrands::OpenStart and its use in StrandLighting.hlsl.
		float StartsAt(const StrandInfo& a_strand)
		{
			if (a_strand.width >= 0.0f)
				return 0.0f;
			const float own = a_strand.random * 31.7f;
			return std::min(6.0f, 0.4f * a_strand.length) * (own - std::floor(own));
		}

		constexpr float kSharpest = 1.0471976f;   // 60 degrees between two parts of a strand: it went over to another card there
		constexpr float kSharperThanCurl = 2.0f;  // ...unless it bends nearly as much on both sides, as a coil does

		// Whether a strand turns sharply in an otherwise smooth run, as no hair does. Tight curls turn as much at every point.
		bool TurnsCorner(const RestPoint* a_points, uint32_t a_count)
		{
			const auto bend = [&](uint32_t a_i) {
				if (a_i == 0 || a_i + 1 >= a_count)
					return 0.0f;
				const float3 from = a_points[a_i].position - a_points[a_i - 1].position, to = a_points[a_i + 1].position - a_points[a_i].position;
				const float lengths = from.Length() * to.Length();
				return lengths > 1e-8f ? std::acos(std::clamp(from.Dot(to) / lengths, -1.0f, 1.0f)) : 0.0f;
			};
			float before = 0.0f, own = bend(1);
			for (uint32_t i = 1; i + 1 < a_count; ++i) {
				const float after = bend(i + 1);
				if (own > kSharpest && own > kSharperThanCurl * std::min(before, after))
					return true;
				before = own;
				own = after;
			}
			return false;
		}

		// The strands grown, in short pieces, by where they lie.
		class StrandCells
		{
		public:
			struct Piece
			{
				float3 at, way;
				float length;
				uint32_t strand, point;  // of it, the one before
			};

			explicit StrandCells(const StrandAssetData& a_grown)
			{
				float3 most(-1e9f, -1e9f, -1e9f);
				least = -most;
				for (const auto& point : a_grown.points) {
					least = float3::Min(least, point.position);
					most = float3::Max(most, point.position);
				}
				// Room for what is set over (FillGaps) and to look about it.
				least -= float3(2.0f * kCoverCell, 2.0f * kCoverCell, 2.0f * kCoverCell);
				for (int k = 0; k < 3; ++k)
					size[k] = std::clamp(static_cast<int>(((&most.x)[k] - (&least.x)[k]) / kCoverCell) + 3, 3, 512);
				cells.resize(static_cast<size_t>(size[0]) * size[1] * size[2]);
				for (uint32_t s = 0; s < a_grown.StrandCount(); ++s)
					Add(a_grown, s);
			}

			void Add(const StrandAssetData& a_grown, uint32_t a_strand)
			{
				const uint32_t n = a_grown.pointsPerStrand;
				const RestPoint* points = &a_grown.points[static_cast<size_t>(a_strand) * n];
				float unseen = StartsAt(a_grown.strands[a_strand]);
				for (uint32_t i = 0; i + 1 < n; ++i) {
					const float3 &from = points[i].position, &to = points[i + 1].position;
					const float length = (to - from).Length();
					unseen -= length;
					if (unseen > 0.0f || length < 1e-4f)
						continue;
					const int parts = std::max(1, static_cast<int>(std::ceil(length / kPiece)));
					for (int k = 0; k < parts; ++k) {
						const float3 at = float3::Lerp(from, to, (static_cast<float>(k) + 0.5f) / static_cast<float>(parts));
						cells[Cell(Down(at, 0), Down(at, 1), Down(at, 2))].push_back({ at, (to - from) / length, length / static_cast<float>(parts), a_strand, i });
					}
				}
			}

			// Every piece within a cell of a place, and some further off, till a_do has had enough and returns false.
			template <class F>
			void About(const float3& a_at, F&& a_do) const
			{
				const int x = Down(a_at, 0), y = Down(a_at, 1), z = Down(a_at, 2);
				for (int k : { 13, 4, 10, 12, 14, 16, 22, 1, 3, 5, 7, 9, 11, 15, 17, 19, 21, 23, 25, 0, 2, 6, 8, 18, 20, 24, 26 })  // the nearest first
					for (const Piece& piece : cells[Cell(x + k % 3 - 1, y + k / 3 % 3 - 1, z + k / 9 - 1)])
						if (!a_do(piece))
							return;
			}

			// How deep strands lie over and under a card, within a_radius of a line through it. Only those that run as its hair
			// does (a_way; any, if that is not known) can stand for it: others go elsewhere when the hair moves.
			// a_enough: no more is counted than this.
			float Deep(const float3& a_at, const float3& a_normal, const float3& a_way, float a_radius, float a_enough) const
			{
				float sum = 0.0f;
				const float area = 3.14159265f * a_radius * a_radius / kStrandWidth;
				const bool any = a_way.LengthSquared() < 0.25f;
				About(a_at, [&](const Piece& a_piece) {
					const float3 off = a_piece.at - a_at;
					const float height = off.Dot(a_normal);
					if (std::abs(height) < kCoverCell && (off - a_normal * height).LengthSquared() < a_radius * a_radius && (any || std::abs(a_piece.way.Dot(a_way)) > kSameWay))
						sum += a_piece.length;
					return sum < a_enough * area;
				});
				return sum / area;
			}

			static constexpr float kSameWay = 0.87f;  // cosine

		private:
			// Of the cells but the outermost, which stay empty.
			int Down(const float3& a_at, int a_axis) const { return std::clamp(static_cast<int>(((&a_at.x)[a_axis] - (&least.x)[a_axis]) / kCoverCell), 1, size[a_axis] - 2); }
			size_t Cell(int a_x, int a_y, int a_z) const { return (static_cast<size_t>(a_z) * size[1] + a_y) * size[0] + a_x; }
			static constexpr float kPiece = 0.4f;  // units

			float3 least;
			int size[3];
			std::vector<std::vector<Piece>> cells;
		};

		float3 Unit(const float3& a_v)
		{
			const float length = a_v.Length();
			return length > 1e-6f ? a_v / length : float3(0.0f, 0.0f, 0.0f);
		}

		constexpr float kPlaces = 8.0f;  // looked at in a square unit of card

		// Calls a_do with random places on the cards' hair: its triangle's vertices, the shares of each and how opaque it is there.
		template <class Random, class F>
		void OverCards(const StrandAssetData& a_cards, const CoverageMask& a_coverage, Random&& a_random, F&& a_do)
		{
			const uint32_t begin = a_cards.locks ? a_cards.locks.firstIndex : 0, end = a_cards.locks ? begin + a_cards.locks.indexCount : a_cards.HairIndexCount();
			for (uint32_t t = begin; t + 2 < end; t += 3) {
				const std::array<const CardVertex*, 3> v{ &a_cards.cardVertices[a_cards.cardIndices[t]], &a_cards.cardVertices[a_cards.cardIndices[t + 1]], &a_cards.cardVertices[a_cards.cardIndices[t + 2]] };
				const float area = 0.5f * (v[1]->position - v[0]->position).Cross(v[2]->position - v[0]->position).Length();
				for (float left = area * kPlaces; left > 0.0f && (left >= 1.0f || a_random() < left); left -= 1.0f) {
					float b = a_random(), c = a_random();
					if (b + c > 1.0f) {
						b = 1.0f - b;
						c = 1.0f - c;
					}
					const float3 shares(1.0f - b - c, b, c);
					a_do(v, shares, a_coverage.Sample(shares.x * v[0]->u + b * v[1]->u + c * v[2]->u, shares.x * v[0]->v + b * v[1]->v + c * v[2]->v));
				}
			}
		}

		// Even random numbers from 0 to 1, the same ones every time.
		struct Even
		{
			uint32_t seed = 0x9E3779B9u;
			float operator()()
			{
				seed ^= seed << 13;
				seed ^= seed >> 17;
				seed ^= seed << 5;
				return static_cast<float>(seed >> 8) / 16777216.0f;
			}
		};

		// The converter spreads strands evenly over the cards on the whole, not everywhere: along the seam of two cards, or where
		// one it could not follow lies, a line is left with hardly any, and shows as a slit once the cards give way. There more are
		// grown: a strand beside the line again, set over to it from its root on. Best by as much to its own side
		// and off the scalp all along: one step in space lifts it off a head that curves away. Never does it come to lie over the
		// cards, where it would stand up off the crown.
		void FillGaps(const StrandAssetData& a_cards, StrandAssetData& io_grown, StrandCells& io_cells, const CoverageMask& a_coverage)
		{
			struct Place
			{
				float3 at, normal, way;
				float deep;
			};
			constexpr float kFull = 1.8f;       // strands deep: enough,
			constexpr float kRadius = 0.3f;     // units, so close about a place
			constexpr float kFromRoot = 3.0f;   // units over which a strand is set over
			constexpr float kMostOver = 0.9f;   // and how far at most
			constexpr size_t kTries = 12;       // strands beside a place to try
			constexpr float kMostMore = 0.35f;  // of the strands there are
			constexpr float kOnCards = 0.8f;    // the share of it that must lie where cards show hair
			constexpr float kOverCards = 0.3f;  // units it may lie over them, if the strand beside lies no further
			constexpr float kBlock = 0.5f;      // units
			Even random;
			const auto block = [](const float3& a_at, int a_x, int a_y, int a_z) {
				const auto axis = [](float a_v, int a_off) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(a_v / kBlock)) + a_off) & 0x1FFFFF; };
				return axis(a_at.x, a_x) | axis(a_at.y, a_y) << 21 | axis(a_at.z, a_z) << 42;
			};
			std::vector<Place> places;
			std::unordered_map<uint64_t, std::vector<float3>> shown;  // where cards show hair
			// How far a place lies over the outermost card there, away from the head; kNoCard: there is none.
			constexpr float kNoCard = -1e9f;
			const auto overCards = [&](const float3& a_at) {
				float3 out = a_at - io_grown.headCentre;
				out.z = std::max(out.z, 0.0f);
				out = Unit(out);
				float least = FLT_MAX;
				for (int k = 0; k < 27; ++k)
					if (const auto cell = shown.find(block(a_at, k % 3 - 1, k / 3 % 3 - 1, k / 9 - 1)); cell != shown.end())
						for (const float3& at : cell->second) {
							const float3 off = a_at - at;
							const float height = off.Dot(out);
							if (height < least && (off - out * height).LengthSquared() < kBlock * kBlock)
								least = height;
						}
				return least < FLT_MAX ? least : kNoCard;
			};
			OverCards(a_cards, a_coverage, random, [&](const auto& a_v, const float3& a_shares, float a_alpha) {
				if (a_alpha < 0.35f)
					return;
				const float3 at = a_v[0]->position * a_shares.x + a_v[1]->position * a_shares.y + a_v[2]->position * a_shares.z;
				shown[block(at, 0, 0, 0)].push_back(at);
				if (a_v[0]->Loose() && a_v[1]->Loose() && a_v[2]->Loose())
					places.push_back({ at, Unit((a_v[1]->position - a_v[0]->position).Cross(a_v[2]->position - a_v[0]->position)), Unit(Unit(a_v[0]->Flow()) * a_shares.x + Unit(a_v[1]->Flow()) * a_shares.y + Unit(a_v[2]->Flow()) * a_shares.z), 0.0f });
			});
			const uint32_t n = io_grown.pointsPerStrand, before = io_grown.StrandCount();
			const uint32_t most = before + static_cast<uint32_t>(kMostMore * static_cast<float>(before));
			std::vector<RestPoint> moved(n);
			std::vector<float3> out(n), side(n);
			// Whether a strand can be set over to a place, as moved: along its own sides (a_turning) or by one step in space.
			const auto setOver = [&](const StrandCells::Piece& a_beside, const float3& a_at, bool a_turning) {
				const float3 off = a_at - a_beside.at, over = off - a_beside.way * off.Dot(a_beside.way);
				const RestPoint* points = &io_grown.points[static_cast<size_t>(a_beside.strand) * n];
				// Which way is out and which to the side at each of its points.
				for (uint32_t i = 0; i < n; ++i) {
					const float3 way = Unit(points[std::min(i + 1, n - 1)].position - points[i > 0 ? i - 1 : 0].position);
					out[i] = Unit(points[i].normal - way * points[i].normal.Dot(way));
					if (i > 0 && out[i].Dot(out[i - 1]) < 0.0f)
						out[i] = -out[i];
					side[i] = way.Cross(out[i]);
				}
				const float aside = over.Dot(side[a_beside.point]), up = over.Dot(out[a_beside.point]);
				uint32_t on = 0;
				float run = 0.0f;
				for (uint32_t i = 0; i < n; ++i) {
					run += i > 0 ? (points[i].position - points[i - 1].position).Length() : 0.0f;
					moved[i] = points[i];
					moved[i].position += (a_turning ? side[i] * aside + out[i] * up : over) * std::min(run / kFromRoot, 1.0f);
					const float height = overCards(moved[i].position), was = overCards(points[i].position);
					on += height != kNoCard;
					if ((height > kOverCards && height > std::min(was, kBlock)) || (!a_turning && height == kNoCard && was != kNoCard))
						return false;
				}
				return static_cast<float>(on) >= kOnCards * static_cast<float>(n) && !TurnsCorner(moved.data(), n);
			};
			for (int pass = 0; pass < 4 && io_grown.StrandCount() < most; ++pass) {
				std::erase_if(places, [&](Place& a_place) { return (a_place.deep = io_cells.Deep(a_place.at, a_place.normal, a_place.way, kRadius, kFull)) >= kFull; });
				std::ranges::stable_sort(places, {}, &Place::deep);
				for (const Place& place : places) {
					if (io_grown.StrandCount() >= most)
						break;
					if (io_cells.Deep(place.at, place.normal, place.way, kRadius, kFull) >= kFull)
						continue;
					// The strands beside it, the nearest first.
					const bool any = place.way.LengthSquared() < 0.25f;
					std::array<std::pair<float, StrandCells::Piece>, kTries> beside;
					beside.fill({ kMostOver * kMostOver, { .strand = UINT32_MAX } });
					io_cells.About(place.at, [&](const StrandCells::Piece& a_piece) {
						const float apart = (a_piece.at - place.at).LengthSquared() * (1.0f + random());
						if (apart >= beside.back().first || !(any || a_piece.way.Dot(place.way) > StrandCells::kSameWay))
							return true;
						size_t k = 0;
						while (k + 1 < kTries && beside[k].second.strand != a_piece.strand)
							++k;
						if (apart < beside[k].first) {
							for (; k > 0 && apart < beside[k - 1].first; --k)
								beside[k] = beside[k - 1];
							beside[k] = { apart, a_piece };
						}
						return true;
					});
					const auto one = std::ranges::find_if(beside, [&](const auto& a_near) { return a_near.second.strand != UINT32_MAX && (setOver(a_near.second, place.at, true) || setOver(a_near.second, place.at, false)); });
					if (one == beside.end())
						continue;
					StrandInfo strand = io_grown.strands[one->second.strand];
					strand.random = random();
					io_grown.points.insert(io_grown.points.end(), moved.begin(), moved.end());
					io_grown.strands.push_back(strand);
					io_cells.Add(io_grown, io_grown.StrandCount() - 1);
				}
			}
			// Any first part of the strands is an even thinning of them.
			for (uint32_t s = before; s < io_grown.StrandCount(); ++s) {
				const uint32_t other = io_grown.guideCount + std::min(static_cast<uint32_t>(random() * static_cast<float>(s + 1 - io_grown.guideCount)), s - io_grown.guideCount);
				if (other != s) {
					std::swap(io_grown.strands[s], io_grown.strands[other]);
					std::swap_ranges(&io_grown.points[static_cast<size_t>(s) * n], &io_grown.points[static_cast<size_t>(s) * n] + n, &io_grown.points[static_cast<size_t>(other) * n]);
				}
			}
		}

		// Tells every loose vertex of the cards how thickly the strands grown lie about it (CardVertex::Covered).
		void MarkCovered(StrandAssetData& io_cards, const StrandCells& a_cells)
		{
			constexpr float kRadius = 0.6f;  // units
			for (auto& vertex : io_cards.cardVertices) {
				vertex.hair &= 0x01FFFFFFu;
				if (!vertex.Loose())
					continue;
				const float covered = std::clamp((a_cells.Deep(vertex.position, Unit(vertex.normal), Unit(vertex.Flow()), kRadius, kCovers) - kCoversNothing) / (kCovers - kCoversNothing), 0.0f, 1.0f);
				vertex.hair |= static_cast<uint32_t>(std::lround(covered * 127.0f)) << 25;
			}
		}

		constexpr float kSameJoint = 3.0f;  // units: joints of two conversions no further apart are of one braid

		// Strands that hang on a braid go with the joints of its chain. Each conversion finds its own chains: a_grown's
		// joints become a_cards' nearest, or the bone the braid hangs on where a_cards has none there.
		void HangOnChains(StrandAssetData& io_grown, const StrandAssetData& a_cards)
		{
			if (io_grown.chainBoneCount == 0)
				return;
			const uint32_t base = io_grown.chainBoneBase, head = static_cast<uint32_t>(std::max(io_grown.headBone, 0));
			std::vector<uint32_t> bones(io_grown.chainBoneCount, head);
			for (const auto& chain : io_grown.chains)
				for (size_t j = 0; j < chain.joints.size(); ++j) {
					uint32_t& bone = bones[chain.firstBone - base + j];
					bone = chain.parentBone >= 0 ? static_cast<uint32_t>(chain.parentBone) : head;
					float nearest = kSameJoint * kSameJoint;
					for (const auto& other : a_cards.chains)
						for (size_t k = 0; k < other.joints.size(); ++k)
							if (const float apart = (other.joints[k] - chain.joints[j]).LengthSquared(); apart < nearest) {
								nearest = apart;
								bone = other.firstBone + static_cast<uint32_t>(k);
							}
				}
			const auto renamed = [&](uint32_t a_pair) {
				const auto of = [&](uint32_t a_bone) { return a_bone >= base && a_bone - base < bones.size() ? bones[a_bone - base] : a_bone; };
				return of(a_pair & 0xFFFFu) | of(a_pair >> 16) << 16;
			};
			for (auto& point : io_grown.points) {
				point.bones01 = renamed(point.bones01);
				point.bones23 = renamed(point.bones23);
			}
		}
	}

	namespace
	{
		constexpr float kLeastLength = 3.0f;  // units: a shorter strand is a scrap of a card, and shows as a dash
		constexpr float kLeastShare = 0.3f;   // ...or of the length most of the hair has, in short hair

		// Which strands would show as scraps and spikes where the cards over them give way.
		std::vector<bool> Unfit(const StrandAssetData& a_grown)
		{
			const uint32_t n = a_grown.pointsPerStrand, count = a_grown.StrandCount();
			float sum = 0.0f, squares = 0.0f;
			for (const auto& strand : a_grown.strands) {
				sum += strand.length;
				squares += strand.length * strand.length;
			}
			const float least = std::min(kLeastLength, kLeastShare * squares / std::max(sum, 1e-6f));
			std::vector<bool> unfit(count);
			for (uint32_t s = 0; s < count; ++s)
				unfit[s] = a_grown.strands[s].length < least || TurnsCorner(&a_grown.points[static_cast<size_t>(s) * n], n);
			return unfit;
		}
	}

	namespace
	{
		constexpr float kSparse = 0.8f;        // cards deep: hair painted thinner than this
		constexpr float kSparseWithin = 0.6f;  // units about a strand
		constexpr float kSparseShare = 0.4f;   // of a strand's length on such hair for it to go

		// Which strands have little painted hair about them that runs as they do. On a wisp of a few hairs strands, as thick
		// wherever they are grown, would make a solid ribbon; and one that crosses from lock to lock shows as a zigzag.
		std::vector<bool> Sparse(const StrandAssetData& a_cards, const StrandAssetData& a_grown, const CoverageMask& a_coverage)
		{
			const auto block = [](const float3& a_at, int a_x, int a_y, int a_z) {
				const auto axis = [](float a_v, int a_off) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(a_v / kSparseWithin)) + a_off) & 0x1FFFFF; };
				return axis(a_at.x, a_x) | axis(a_at.y, a_y) << 21 | axis(a_at.z, a_z) << 42;
			};
			struct Place
			{
				float3 at, way;  // no way: it is not known
				float alpha;
			};
			std::unordered_map<uint64_t, std::vector<Place>> painted;
			OverCards(a_cards, a_coverage, Even{}, [&](const auto& a_v, const float3& a_shares, float a_alpha) {
				const float3 at = a_v[0]->position * a_shares.x + a_v[1]->position * a_shares.y + a_v[2]->position * a_shares.z;
				if (a_alpha > 0.0f)
					painted[block(at, 0, 0, 0)].push_back({ at, Unit(Unit(a_v[0]->Flow()) * a_shares.x + Unit(a_v[1]->Flow()) * a_shares.y + Unit(a_v[2]->Flow()) * a_shares.z), a_alpha });
			});
			constexpr float kFull = kSparse * kPlaces * 3.14159265f * kSparseWithin * kSparseWithin;
			const uint32_t n = a_grown.pointsPerStrand;
			std::vector<bool> sparse(a_grown.StrandCount());
			for (uint32_t s = 0; s < a_grown.StrandCount(); ++s) {
				const RestPoint* points = &a_grown.points[static_cast<size_t>(s) * n];
				uint32_t thin = 0;
				for (uint32_t i = 0; i < n; ++i) {
					const float3 way = Unit(points[std::min(i + 1, n - 1)].position - points[i > 0 ? i - 1 : 0].position);
					float sum = 0.0f;
					for (int k = 0; k < 27 && sum < kFull; ++k)
						if (const auto cell = painted.find(block(points[i].position, k % 3 - 1, k / 3 % 3 - 1, k / 9 - 1)); cell != painted.end())
							for (const Place& place : cell->second)
								if ((place.at - points[i].position).LengthSquared() < kSparseWithin * kSparseWithin && (place.way.LengthSquared() < 0.25f || std::abs(place.way.Dot(way)) > StrandCells::kSameWay))
									sum += place.alpha;
					thin += sum < kFull;
				}
				sparse[s] = static_cast<float>(thin) > kSparseShare * static_cast<float>(n);
			}
			return sparse;
		}
	}

	bool GrowStrands(StrandAssetData& io_cards, StrandAssetData&& a_grown, const CoverageMask& a_coverage)
	{
		if (!io_cards.carried || io_cards.grown || a_grown.guideCount == 0 || a_grown.pointsPerStrand < 2 || !io_cards.guidePoints.empty() || !a_grown.guidePoints.empty())
			return false;
		const uint32_t first = a_grown.guideCount, carriers = io_cards.guideCount, n = a_grown.pointsPerStrand;
		if (first + carriers > 0xFFFFu)
			return false;
		HangOnChains(a_grown, io_cards);

		// Both kinds of guide are simulated as one, so they have as many points.
		a_grown.BindGuides();
		io_cards.BindGuides(a_grown.guidePointCount);
		if (carriers > 0 && io_cards.guidePointCount > a_grown.guidePointCount) {
			a_grown.guidePoints.clear();
			a_grown.BindGuides(io_cards.guidePointCount);
		}

		// Strands not fit to be seen go; those that are guides stay for what follows them, with every point at the root.
		std::vector<bool> unfit = Unfit(a_grown);
		const std::vector<bool> sparse = Sparse(io_cards, a_grown, a_coverage);
		for (size_t s = 0; s < unfit.size(); ++s)
			unfit[s] = unfit[s] || sparse[s];
		uint32_t kept = first;
		for (uint32_t s = 0; s < a_grown.StrandCount(); ++s) {
			RestPoint* points = &a_grown.points[static_cast<size_t>(s) * n];
			if (float& width = a_grown.strands[s].width; a_grown.headRadius > 0.0f && float3::Distance(points[0].position, a_grown.headCentre) > kOpenRoot * a_grown.headRadius)
				width = -std::abs(width);
			if (s < first) {
				// On the root's bones and bound to its guide's root, too, or its points would part as those of the guide do.
				if (unfit[s]) {
					points[0].binding = 0;
					std::fill_n(points + 1, n - 1, points[0]);
				}
			} else if (!unfit[s]) {
				std::copy_n(points, n, &a_grown.points[static_cast<size_t>(kept) * n]);
				a_grown.strands[kept++] = a_grown.strands[s];
			}
		}
		a_grown.strands.resize(kept);
		a_grown.points.resize(static_cast<size_t>(kept) * n);
		StrandCells cells(a_grown);
		FillGaps(io_cards, a_grown, cells, a_coverage);
		MarkCovered(io_cards, cells);

		// The cards' guides after the strands' own. They are not to be seen: every point of one is at its root.
		std::vector<RestPoint> points;
		points.reserve(a_grown.points.size() + static_cast<size_t>(carriers) * n);
		points.assign(a_grown.points.begin(), a_grown.points.begin() + static_cast<size_t>(first) * n);
		for (uint32_t g = 0; g < carriers; ++g) {
			RestPoint root = io_cards.points[static_cast<size_t>(g) * io_cards.pointsPerStrand];
			root.binding = 0;
			points.insert(points.end(), n, root);
		}
		points.insert(points.end(), a_grown.points.begin() + static_cast<size_t>(first) * n, a_grown.points.end());
		std::vector<StrandInfo> strands(a_grown.strands.begin(), a_grown.strands.begin() + first);
		for (uint32_t g = 0; g < carriers; ++g) {
			auto& strand = strands.emplace_back(io_cards.strands[g]);
			strand.guide = first + g;
			strand.nearGuides = strand.nearWeights = 0;
		}
		strands.insert(strands.end(), a_grown.strands.begin() + first, a_grown.strands.end());
		for (auto& vertex : io_cards.cardVertices)
			if (vertex.Carried())
				for (size_t k = 0; k < CardsToStrands::CardVertex::kGuides && ((vertex.follow[k / 4] >> (8 * (k % 4))) & 0xFFu) != 0; ++k)
					vertex.guides[k / 2] += first << (16 * (k % 2));

		a_grown.guidePoints.insert(a_grown.guidePoints.end(), io_cards.guidePoints.begin(), io_cards.guidePoints.end());
		io_cards.guidePoints = std::move(a_grown.guidePoints);
		io_cards.guidePointCount = a_grown.guidePointCount;
		io_cards.guideCount = first + carriers;
		io_cards.points = std::move(points);
		io_cards.strands = std::move(strands);
		io_cards.pointsPerStrand = n;
		io_cards.averageLength = a_grown.averageLength;
		io_cards.paintedCurl = a_grown.paintedCurl;
		io_cards.seedingUsed = a_grown.seedingUsed;
		io_cards.grown = first;
		return true;
	}

	HairLook ChooseLook(const StrandStyle& a_style)
	{
		return a_style.preset == HairPreset::Curly || a_style.preset == HairPreset::Coily ? HairLook::Generated : HairLook::Strands;
	}

	StrandStyle GeneratedStyle(StrandStyle a_style)
	{
		a_style.look = HairLook::Generated;
		a_style.keepFlat = true;
		return a_style;
	}
}
