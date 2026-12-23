#include "StrandGenerator.h"

#include <bit>

namespace Strands
{
	namespace
	{
		// Curls painted this tight, and swinging this far for their length, are drawn as strands of their own
		// (ChooseLook): cards cut along the hair show straight slits through them. Looser ones survive the cuts, and
		// keep the artist's gloss and shape better as cards.
		constexpr float kTightCurl = 1.8f;  // units, a turn
		constexpr float kDeepCurl = 0.1f;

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

	void StrandAssetData::BindGuides()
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
		guidePointCount = CardsToStrands::GuideSampling::Points(*most);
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

	HairLook ChooseLook(const StrandStyle& a_style, const StrandAssetData& a_converted)
	{
		const auto& curl = a_converted.paintedCurl;
		const bool curly = a_style.preset == HairPreset::Curly || a_style.preset == HairPreset::Coily;
		const bool painted = a_style.preset == HairPreset::Auto && curl.coiled && curl.length <= kTightCurl && curl.amplitude >= kDeepCurl * curl.length;
		return curly || painted ? HairLook::Generated : HairLook::Strands;
	}

	StrandStyle GeneratedStyle(StrandStyle a_style)
	{
		a_style.look = HairLook::Generated;
		a_style.keepFlat = true;
		return a_style;
	}
}
