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
		// How near a strand lies to hair it can take the place of, and how far from hair it cannot (units).
		constexpr float kCovers = 0.6f;
		constexpr float kCoversNothing = 1.5f;

		// Tells every loose vertex of the cards how near the strands grown lie to it (CardVertex::Covered).
		void MarkCovered(StrandAssetData& io_cards, const StrandAssetData& a_grown)
		{
			const auto cell = [](const float3& a_p) {
				const auto axis = [](float a_v) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(a_v / kCoversNothing)) & 0x1FFFFF); };
				return axis(a_p.x) | axis(a_p.y) << 21 | axis(a_p.z) << 42;
			};
			std::unordered_map<uint64_t, std::vector<float3>> cells;
			const uint32_t n = a_grown.pointsPerStrand;
			for (uint32_t s = 0; s < a_grown.StrandCount(); ++s)
				for (uint32_t i = 0; i < n; ++i) {
					const float3& at = a_grown.points[s * n + i].position;
					cells[cell(at)].push_back(at);
					if (i + 1 < n) {
						const float3 half = (at + a_grown.points[s * n + i + 1].position) * 0.5f;
						cells[cell(half)].push_back(half);
					}
				}
			for (auto& vertex : io_cards.cardVertices) {
				vertex.hair &= 0x01FFFFFFu;
				if (!vertex.Loose())
					continue;
				// The vertex's own cell first (13 of 27): most find a strand near enough in it.
				float nearest = kCoversNothing * kCoversNothing;
				for (int k = 13; k < 40 && nearest > kCovers * kCovers; ++k) {
					const float3 beside(static_cast<float>(k % 27 % 3 - 1), static_cast<float>(k % 27 / 3 % 3 - 1), static_cast<float>(k % 27 / 9 - 1));
					const auto it = cells.find(cell(vertex.position + beside * kCoversNothing));
					if (it == cells.end())
						continue;
					for (const auto& at : it->second)
						if (nearest = std::min(nearest, (at - vertex.position).LengthSquared()); nearest <= kCovers * kCovers)
							break;
				}
				const float covered = std::clamp((kCoversNothing - std::sqrt(nearest)) / (kCoversNothing - kCovers), 0.0f, 1.0f);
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

	bool GrowStrands(StrandAssetData& io_cards, StrandAssetData&& a_grown)
	{
		if (!io_cards.carried || io_cards.grown || a_grown.guideCount == 0 || a_grown.pointsPerStrand < 2 || !io_cards.guidePoints.empty() || !a_grown.guidePoints.empty())
			return false;
		const uint32_t first = a_grown.guideCount, carriers = io_cards.guideCount, n = a_grown.pointsPerStrand;
		if (first + carriers > 0xFFFFu)
			return false;
		MarkCovered(io_cards, a_grown);
		HangOnChains(a_grown, io_cards);

		// Both kinds of guide are simulated as one, so they have as many points.
		a_grown.BindGuides();
		io_cards.BindGuides(a_grown.guidePointCount);
		if (carriers > 0 && io_cards.guidePointCount > a_grown.guidePointCount) {
			a_grown.guidePoints.clear();
			a_grown.BindGuides(io_cards.guidePointCount);
		}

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
