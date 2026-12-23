#include "StrandStyle.h"

#include <algorithm>
#include <fstream>

#include "Utils/FileSystem.h"

namespace Strands
{
	namespace
	{
		constexpr std::array<std::string_view, static_cast<size_t>(HairPreset::Count)> kPresetNames{ "auto", "straight", "wavy", "curly", "coily", "locs" };
		constexpr std::array<std::string_view, static_cast<size_t>(HairLook::Count)> kLookNames = { "auto", "cards", "strands", "generated" };
		constexpr std::array<std::string_view, static_cast<size_t>(SeedMode::Count)> kSeedNames{ "auto", "roots", "area" };
		constexpr std::array<std::string_view, static_cast<size_t>(FlowAxis::Count)> kFlowNames{ "auto", "v", "-v", "u", "-u" };

		constexpr std::string_view kUserFileName = "UserStyles.json";

		std::string ToLower(std::string_view a_text)
		{
			std::string result{ a_text };
			std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return result;
		}

		// Model paths compare lowercase, backslash-separated and relative to Meshes.
		std::string NormalizeModel(std::string_view a_model)
		{
			std::string result = ToLower(a_model);
			std::ranges::replace(result, '/', '\\');
			for (std::string_view prefix : { "data\\meshes\\"sv, "meshes\\"sv }) {
				if (result.starts_with(prefix)) {
					result.erase(0, prefix.size());
					break;
				}
			}
			return result;
		}

		template <class E, size_t N>
		E EnumFromName(const json& a_json, const char* a_key, const std::array<std::string_view, N>& a_names, E a_default)
		{
			auto it = a_json.find(a_key);
			if (it == a_json.end() || !it->is_string())
				return a_default;
			const auto name = ToLower(it->get<std::string>());
			for (size_t i = 0; i < N; ++i) {
				if (a_names[i] == name)
					return static_cast<E>(i);
			}
			logger::warn("[HairStrands] Unknown {} '{}' in a style entry; using the default", a_key, name);
			return a_default;
		}

		void ReadFloat(const json& a_json, const char* a_key, float& io_value)
		{
			auto it = a_json.find(a_key);
			if (it != a_json.end() && it->is_number())
				io_value = it->get<float>();
		}

		// A count; Sanitize clamps it to its range afterwards.
		void ReadCount(const json& a_json, const char* a_key, uint32_t& io_value)
		{
			auto it = a_json.find(a_key);
			if (it != a_json.end() && it->is_number())
				io_value = static_cast<uint32_t>(std::clamp(it->get<double>(), 0.0, 1024.0));
		}

		void HashBytes(uint64_t& io_hash, const void* a_data, size_t a_size)
		{
			const auto* bytes = static_cast<const uint8_t*>(a_data);
			for (size_t i = 0; i < a_size; ++i) {
				io_hash ^= bytes[i];
				io_hash *= 0x100000001B3ull;
			}
		}

		template <class T>
		void Hash(uint64_t& io_hash, const T& a_value)
		{
			HashBytes(io_hash, &a_value, sizeof(T));
		}
	}

	bool StrandStyle::GenerationDiffers(const StrandStyle& a_other) const
	{
		return GenerationHash() != a_other.GenerationHash();
	}

	uint64_t StrandStyle::GenerationHash() const
	{
		uint64_t hash = 0xCBF29CE484222325ull;
		// Cards, whole or cut into locks, come from one conversion.
		Hash(hash, look == HairLook::Generated);
		Hash(hash, seeding);
		Hash(hash, flowAxis);
		Hash(hash, density);
		Hash(hash, segmentLength);
		Hash(hash, lengthScale);
		Hash(hash, volume);
		Hash(hash, layerJitter);
		Hash(hash, clumpStrength);
		Hash(hash, clumpSize);
		Hash(hash, clumpTwist);
		Hash(hash, scalpDensity);
		Hash(hash, guideSpacing);
		Hash(hash, maxGuideDistance);
		Hash(hash, fillVolume);
		Hash(hash, followCards);
		Hash(hash, subClumpSize);
		Hash(hash, subClumpStrength);
		Hash(hash, lengthVariation);
		Hash(hash, shortLength);
		Hash(hash, coverageThreshold);
		Hash(hash, seed);
		for (const auto& rect : excludeUV)
			Hash(hash, rect);
		Hash(hash, keepWoven);
		if (keepFlat && keepWoven && look == HairLook::Generated)
			Hash(hash, keepFlat);
		for (const auto& rect : chainUV)
			Hash(hash, rect);
		if (!asset.empty()) {
			// A file exported again is a new asset.
			HashBytes(hash, asset.data(), asset.size());
			std::error_code ec;
			const auto written = std::filesystem::last_write_time(Util::PathHelpers::GetDataPath() / asset, ec);
			if (!ec)
				Hash(hash, written.time_since_epoch().count());
		}
		return hash;
	}

	namespace
	{
		template <size_t N>
		bool Names(std::string_view a_name, const std::array<const char*, N>& a_tokens)
		{
			const std::string name = ToLower(a_name);
			return std::ranges::any_of(a_tokens, [&](const char* a_token) { return name.find(a_token) != std::string::npos; });
		}
	}

	bool IsProxyName(std::string_view a_name)
	{
		return ToLower(a_name).starts_with("virtual") || Names(a_name, std::array{ "collision", "collider", "proxy" });
	}

	bool IsOrnamentName(std::string_view a_name)
	{
		return Names(a_name, std::array{ "hairpin", "hairband", "hairtie", "barrette", "bead", "jewel", "ornament", "earring", "tiara" });
	}

	bool IsWovenName(std::string_view a_name)
	{
		return Names(a_name, std::array{ "dread", "locs", "cornrow", "braid", "plait" });
	}

	void Sanitize(StrandStyle& a_style)
	{
		a_style.preset = static_cast<HairPreset>(std::min(static_cast<uint32_t>(a_style.preset), static_cast<uint32_t>(HairPreset::Count) - 1));
		a_style.look = static_cast<HairLook>(std::min(static_cast<uint32_t>(a_style.look), static_cast<uint32_t>(HairLook::Count) - 1));
		a_style.seeding = static_cast<SeedMode>(std::min(static_cast<uint32_t>(a_style.seeding), static_cast<uint32_t>(SeedMode::Count) - 1));
		a_style.flowAxis = static_cast<FlowAxis>(std::min(static_cast<uint32_t>(a_style.flowAxis), static_cast<uint32_t>(FlowAxis::Count) - 1));

		a_style.density = std::clamp(a_style.density, StyleLimits::kMinDensity, StyleLimits::kMaxDensity);
		a_style.segmentLength = std::clamp(a_style.segmentLength, StyleLimits::kMinSegmentLength, StyleLimits::kMaxSegmentLength);
		a_style.lengthScale = std::clamp(a_style.lengthScale, 0.05f, 1.0f);
		a_style.volume = std::clamp(a_style.volume, 0.0f, StyleLimits::kMaxVolume);
		a_style.layerJitter = std::clamp(a_style.layerJitter, 0.0f, StyleLimits::kMaxVolume);
		a_style.clumpStrength = std::clamp(a_style.clumpStrength, 0.0f, 1.0f);
		a_style.clumpSize = std::clamp(a_style.clumpSize, 0.1f, StyleLimits::kMaxClumpSize);
		a_style.clumpTwist = std::clamp(a_style.clumpTwist, -StyleLimits::kMaxTwist, StyleLimits::kMaxTwist);
		a_style.scalpDensity = std::clamp(a_style.scalpDensity, StyleLimits::kMinScalpDensity, StyleLimits::kMaxScalpDensity);
		a_style.guideSpacing = std::clamp(a_style.guideSpacing, StyleLimits::kMinGuideSpacing, StyleLimits::kMaxGuideSpacing);
		a_style.maxGuideDistance = std::clamp(a_style.maxGuideDistance, StyleLimits::kMinGuideDistance, StyleLimits::kMaxGuideDistance);
		a_style.fillVolume = std::clamp(a_style.fillVolume, 0.0f, 1.0f);
		a_style.followCards = std::clamp(a_style.followCards, 0.0f, 1.0f);
		a_style.subClumpSize = std::clamp(a_style.subClumpSize, 0.1f, StyleLimits::kMaxClumpSize);
		a_style.subClumpStrength = std::clamp(a_style.subClumpStrength, 0.0f, 1.0f);
		a_style.lengthVariation = std::clamp(a_style.lengthVariation, 0.0f, 1.0f);
		a_style.shortLength = std::clamp(a_style.shortLength, 0.1f, StyleLimits::kMaxShortLength);
		a_style.coverageThreshold = std::clamp(a_style.coverageThreshold, 0.0f, 1.0f);

		a_style.rootWidth = std::clamp(a_style.rootWidth, StyleLimits::kMinWidth, StyleLimits::kMaxWidth);
		a_style.tipWidth = std::clamp(a_style.tipWidth, StyleLimits::kMinWidth, StyleLimits::kMaxWidth);
		a_style.waveAmplitude = std::clamp(a_style.waveAmplitude, 0.0f, StyleLimits::kMaxWaveAmplitude);
		a_style.waveLength = std::clamp(a_style.waveLength, StyleLimits::kMinPeriod, StyleLimits::kMaxPeriod);
		a_style.curlRadius = std::clamp(a_style.curlRadius, 0.0f, StyleLimits::kMaxCurlRadius);
		a_style.curlLength = std::clamp(a_style.curlLength, StyleLimits::kMinPeriod, StyleLimits::kMaxPeriod);
		a_style.curlStart = std::clamp(a_style.curlStart, 0.0f, 1.0f);
		a_style.frizz = std::clamp(a_style.frizz, 0.0f, 1.0f);
		a_style.flyaways = std::clamp(a_style.flyaways, 0.0f, 0.5f);
		a_style.fullness = std::clamp(a_style.fullness, 0.0f, StyleLimits::kMaxFullness);
		a_style.spread = std::clamp(a_style.spread, 0.0f, StyleLimits::kMaxSpread);

		a_style.gravity = std::clamp(a_style.gravity, 0.0f, StyleLimits::kMaxGravity);
		a_style.stiffness = std::clamp(a_style.stiffness, 0.0f, StyleLimits::kMaxStiffness);
		a_style.hold = std::clamp(a_style.hold, 0.0f, StyleLimits::kMaxHold);
		a_style.damping = std::clamp(a_style.damping, 0.0f, StyleLimits::kMaxDamping);
		a_style.airDrag = std::clamp(a_style.airDrag, 0.0f, StyleLimits::kMaxAirDrag);
		a_style.cohesion = std::clamp(a_style.cohesion, 0.0f, 1.0f);
		a_style.friction = std::clamp(a_style.friction, 0.0f, StyleLimits::kMaxFriction);
		a_style.inertia = std::clamp(a_style.inertia, 0.0f, 1.0f);
		a_style.windResponse = std::clamp(a_style.windResponse, 0.0f, StyleLimits::kMaxWindResponse);

		a_style.braidGravity = std::clamp(a_style.braidGravity, 0.0f, StyleLimits::kMaxGravity);
		a_style.braidStiffness = std::clamp(a_style.braidStiffness, 0.0f, StyleLimits::kMaxStiffness);
		a_style.braidDamping = std::clamp(a_style.braidDamping, 0.0f, StyleLimits::kMaxDamping);
		a_style.braidInertia = std::clamp(a_style.braidInertia, 0.0f, 1.0f);

		// Malformed or absurd rectangles would only waste time; keep bounded, ordered lists.
		for (auto* rects : { &a_style.excludeUV, &a_style.chainUV }) {
			if (rects->size() > StyleLimits::kMaxExcludeRects)
				rects->resize(StyleLimits::kMaxExcludeRects);
			for (auto& rect : *rects) {
				if (rect.minU > rect.maxU)
					std::swap(rect.minU, rect.maxU);
				if (rect.minV > rect.maxV)
					std::swap(rect.minV, rect.maxV);
			}
		}
	}

	void ScaleStyle(StrandStyle& io_style, const StyleScales& a_scales)
	{
		io_style.fullness *= a_scales.fullness;
		io_style.spread *= a_scales.spread;
		io_style.flyaways *= a_scales.flyaways;
		io_style.frizz *= a_scales.frizz;
		io_style.rootWidth *= a_scales.width;
		io_style.tipWidth *= a_scales.width;
		io_style.waveAmplitude *= a_scales.curl;
		io_style.curlRadius *= a_scales.curl;
		io_style.stiffness *= a_scales.stiffness;
		io_style.hold *= a_scales.hold;
		io_style.cohesion *= a_scales.cohesion;
		io_style.damping *= a_scales.damping;
		io_style.inertia *= a_scales.inertia;
		io_style.gravity *= a_scales.gravity;
		io_style.friction *= a_scales.friction;
		io_style.airDrag *= a_scales.airDrag;
		io_style.windResponse *= a_scales.windResponse;
		io_style.braidStiffness *= a_scales.braidStiffness;
		io_style.braidDamping *= a_scales.braidDamping;
		io_style.braidInertia *= a_scales.braidInertia;
		Sanitize(io_style);
	}

	StrandStyle MakePresetStyle(HairPreset a_preset)
	{
		StrandStyle style{};
		style.preset = a_preset;
		switch (a_preset) {
		case HairPreset::Wavy:
			style.waveAmplitude = 0.35f;
			style.waveLength = 4.0f;
			style.clumpStrength = 0.35f;
			style.volume = 0.25f;
			style.frizz = 0.04f;
			style.flyaways = 0.015f;
			style.stiffness = 4.5f;
			style.damping = 2.8f;
			break;
		case HairPreset::Curly:
			style.density = 14.0f;
			style.segmentLength = 0.8f;
			style.curlRadius = 0.35f;
			style.curlLength = 1.6f;
			style.curlStart = 0.15f;
			style.clumpStrength = 0.55f;
			style.clumpSize = 0.8f;
			style.volume = 0.4f;
			style.frizz = 0.08f;
			style.flyaways = 0.02f;
			// Curls are springy: they keep their shape and bounce rather than swing.
			style.stiffness = 5.5f;
			style.damping = 3.4f;
			style.cohesion = 0.45f;
			style.inertia = 0.7f;
			break;
		case HairPreset::Coily:
			// Afro-textured hair: tight coils that start at the root, almost no clumping
			// (coils interlock into a cloud rather than ringlets), lots of volume and frizz,
			// and denser, slightly thicker strands so the scalp does not show through.
			style.density = 20.0f;
			style.segmentLength = 0.75f;
			style.curlRadius = 0.18f;
			style.curlLength = 0.45f;
			style.curlStart = 0.02f;
			style.clumpStrength = 0.1f;
			style.clumpSize = 0.6f;
			style.volume = 0.8f;
			style.layerJitter = 0.3f;
			style.frizz = 0.3f;
			style.flyaways = 0.04f;
			style.rootWidth = 0.07f;
			style.tipWidth = 0.03f;
			// A coily cloud holds its shape and barely sways.
			style.stiffness = 10.0f;
			style.hold = 4.0f;
			style.damping = 8.0f;
			style.airDrag = 0.5f;
			style.cohesion = 0.8f;
			style.inertia = 0.35f;
			style.windResponse = 0.4f;
			break;
		case HairPreset::Locs:
			// Strands collapse onto their clump centre and twist around it: ropes.
			style.density = 16.0f;
			style.clumpStrength = 0.95f;
			style.clumpSize = 0.9f;
			style.clumpTwist = 0.35f;
			style.volume = 0.1f;
			style.frizz = 0.12f;
			style.flyaways = 0.025f;
			style.rootWidth = 0.07f;
			style.tipWidth = 0.05f;
			// Heavy ropes: each swings on its own, and the wind hardly lifts them.
			style.stiffness = 8.0f;
			style.damping = 2.5f;
			style.airDrag = 0.35f;
			style.cohesion = 0.2f;
			style.windResponse = 0.7f;
			break;
		case HairPreset::Auto:
		case HairPreset::Straight:
		default:
			break;
		}
		return style;
	}

	void ApplyPaintedCurl(StrandStyle& io_style, float a_amplitude, float a_length, bool a_coiled, const StyleScales& a_scales)
	{
		auto like = MakePresetStyle(a_coiled ? HairPreset::Curly : HairPreset::Wavy);
		ScaleStyle(like, a_scales);
		a_amplitude *= a_scales.curl;
		const float length = std::clamp(a_length, StyleLimits::kMinPeriod, StyleLimits::kMaxPeriod);
		if (a_coiled) {
			io_style.curlRadius = std::min(a_amplitude, StyleLimits::kMaxCurlRadius);
			io_style.curlLength = length;
			io_style.curlStart = 0.05f;
		} else {
			io_style.waveAmplitude = std::min(a_amplitude, StyleLimits::kMaxWaveAmplitude);
			io_style.waveLength = length;
		}
		io_style.stiffness = like.stiffness;
		io_style.damping = like.damping;
		io_style.cohesion = like.cohesion;
		io_style.inertia = like.inertia;
	}

	HairPreset GuessPreset(std::string_view a_headPart, std::string_view a_model, std::string_view a_shape)
	{
		const std::string names = ToLower(a_headPart) + '|' + ToLower(a_model) + '|' + ToLower(a_shape);
		const auto has = [&](std::initializer_list<std::string_view> a_words) {
			return std::ranges::any_of(a_words, [&](std::string_view w) { return names.find(w) != std::string::npos; });
		};
		if (has({ "afro", "coil", "kink", "4c" }))
			return HairPreset::Coily;
		if (has({ "locs", "dread", "braid", "twist", "cornrow" }))
			return HairPreset::Locs;
		if (has({ "curl", "ringlet" }))
			return HairPreset::Curly;
		if (has({ "wavy", "wave" }))
			return HairPreset::Wavy;
		return HairPreset::Straight;
	}

	std::string_view PresetName(HairPreset a_preset)
	{
		return kPresetNames[std::min(static_cast<size_t>(a_preset), kPresetNames.size() - 1)];
	}

	void StyleToJson(const StrandStyle& a_style, json& o_json)
	{
		o_json["enabled"] = a_style.enabled;
		o_json["preset"] = PresetName(a_style.preset);
		o_json["look"] = kLookNames[static_cast<size_t>(a_style.look)];
		o_json["seeding"] = kSeedNames[static_cast<size_t>(a_style.seeding)];
		o_json["flowAxis"] = kFlowNames[static_cast<size_t>(a_style.flowAxis)];
		o_json["density"] = a_style.density;
		o_json["segmentLength"] = a_style.segmentLength;
		o_json["lengthScale"] = a_style.lengthScale;
		o_json["volume"] = a_style.volume;
		o_json["layerJitter"] = a_style.layerJitter;
		o_json["clumpStrength"] = a_style.clumpStrength;
		o_json["clumpSize"] = a_style.clumpSize;
		o_json["clumpTwist"] = a_style.clumpTwist;
		o_json["scalpDensity"] = a_style.scalpDensity;
		o_json["guideSpacing"] = a_style.guideSpacing;
		o_json["maxGuideDistance"] = a_style.maxGuideDistance;
		o_json["fillVolume"] = a_style.fillVolume;
		o_json["followCards"] = a_style.followCards;
		o_json["subClumpSize"] = a_style.subClumpSize;
		o_json["subClumpStrength"] = a_style.subClumpStrength;
		o_json["lengthVariation"] = a_style.lengthVariation;
		o_json["shortLength"] = a_style.shortLength;
		o_json["coverageThreshold"] = a_style.coverageThreshold;
		o_json["seed"] = a_style.seed;
		o_json["rootWidth"] = a_style.rootWidth;
		o_json["tipWidth"] = a_style.tipWidth;
		o_json["waveAmplitude"] = a_style.waveAmplitude;
		o_json["waveLength"] = a_style.waveLength;
		o_json["curlRadius"] = a_style.curlRadius;
		o_json["curlLength"] = a_style.curlLength;
		o_json["curlStart"] = a_style.curlStart;
		o_json["frizz"] = a_style.frizz;
		o_json["flyaways"] = a_style.flyaways;
		o_json["fullness"] = a_style.fullness;
		o_json["spread"] = a_style.spread;
		o_json["simulate"] = a_style.simulate;
		// In objects of their own: earlier versions' motion settings were other quantities, some under
		// the same names, and are ignored.
		o_json["motion"] = {
			{ "gravity", a_style.gravity },
			{ "stiffness", a_style.stiffness },
			{ "hold", a_style.hold },
			{ "damping", a_style.damping },
			{ "airDrag", a_style.airDrag },
			{ "cohesion", a_style.cohesion },
			{ "friction", a_style.friction },
			{ "inertia", a_style.inertia },
			{ "windResponse", a_style.windResponse }
		};
		o_json["braidMotion"] = {
			{ "gravity", a_style.braidGravity },
			{ "stiffness", a_style.braidStiffness },
			{ "damping", a_style.braidDamping },
			{ "inertia", a_style.braidInertia }
		};
		o_json["keepWoven"] = a_style.keepWoven;
		o_json["keepFlat"] = a_style.keepFlat;
		const auto rects = [](const std::vector<UVRect>& a_rects) {
			json array = json::array();
			for (const auto& rect : a_rects)
				array.push_back({ rect.minU, rect.minV, rect.maxU, rect.maxV });
			return array;
		};
		o_json["excludeUV"] = rects(a_style.excludeUV);
		o_json["chainUV"] = rects(a_style.chainUV);
		if (!a_style.asset.empty())
			o_json["asset"] = a_style.asset;
	}

	StrandStyle StyleFromJson(const json& a_json, HairPreset a_autoPreset)
	{
		if (!a_json.is_object())
			return MakePresetStyle(a_autoPreset);

		const auto preset = EnumFromName(a_json, "preset", kPresetNames, HairPreset::Auto);
		StrandStyle style = MakePresetStyle(preset == HairPreset::Auto ? a_autoPreset : preset);
		// Keep Auto visible to the editor: the preset it resolved to is only a default.
		style.preset = preset;

		if (auto it = a_json.find("enabled"); it != a_json.end() && it->is_boolean())
			style.enabled = it->get<bool>();
		style.look = EnumFromName(a_json, "look", kLookNames, style.look);
		style.seeding = EnumFromName(a_json, "seeding", kSeedNames, style.seeding);
		style.flowAxis = EnumFromName(a_json, "flowAxis", kFlowNames, style.flowAxis);

		ReadFloat(a_json, "density", style.density);
		ReadFloat(a_json, "segmentLength", style.segmentLength);
		ReadFloat(a_json, "lengthScale", style.lengthScale);
		ReadFloat(a_json, "volume", style.volume);
		ReadFloat(a_json, "layerJitter", style.layerJitter);
		ReadFloat(a_json, "clumpStrength", style.clumpStrength);
		ReadFloat(a_json, "clumpSize", style.clumpSize);
		ReadFloat(a_json, "clumpTwist", style.clumpTwist);
		ReadFloat(a_json, "scalpDensity", style.scalpDensity);
		ReadFloat(a_json, "guideSpacing", style.guideSpacing);
		ReadFloat(a_json, "maxGuideDistance", style.maxGuideDistance);
		ReadFloat(a_json, "fillVolume", style.fillVolume);
		ReadFloat(a_json, "followCards", style.followCards);
		ReadFloat(a_json, "subClumpSize", style.subClumpSize);
		ReadFloat(a_json, "subClumpStrength", style.subClumpStrength);
		ReadFloat(a_json, "lengthVariation", style.lengthVariation);
		ReadFloat(a_json, "shortLength", style.shortLength);
		ReadFloat(a_json, "coverageThreshold", style.coverageThreshold);
		if (auto it = a_json.find("seed"); it != a_json.end() && it->is_number_integer())
			style.seed = static_cast<uint32_t>(it->get<int64_t>());

		ReadFloat(a_json, "rootWidth", style.rootWidth);
		ReadFloat(a_json, "tipWidth", style.tipWidth);
		ReadFloat(a_json, "waveAmplitude", style.waveAmplitude);
		ReadFloat(a_json, "waveLength", style.waveLength);
		ReadFloat(a_json, "curlRadius", style.curlRadius);
		ReadFloat(a_json, "curlLength", style.curlLength);
		ReadFloat(a_json, "curlStart", style.curlStart);
		ReadFloat(a_json, "frizz", style.frizz);
		ReadFloat(a_json, "flyaways", style.flyaways);
		ReadFloat(a_json, "fullness", style.fullness);
		ReadFloat(a_json, "spread", style.spread);

		if (auto it = a_json.find("simulate"); it != a_json.end() && it->is_boolean())
			style.simulate = it->get<bool>();
		if (auto it = a_json.find("motion"); it != a_json.end() && it->is_object()) {
			ReadFloat(*it, "gravity", style.gravity);
			ReadFloat(*it, "stiffness", style.stiffness);
			ReadFloat(*it, "hold", style.hold);
			ReadFloat(*it, "damping", style.damping);
			ReadFloat(*it, "airDrag", style.airDrag);
			ReadFloat(*it, "cohesion", style.cohesion);
			ReadFloat(*it, "friction", style.friction);
			ReadFloat(*it, "inertia", style.inertia);
			ReadFloat(*it, "windResponse", style.windResponse);
		}
		if (auto it = a_json.find("braidMotion"); it != a_json.end() && it->is_object()) {
			ReadFloat(*it, "gravity", style.braidGravity);
			ReadFloat(*it, "stiffness", style.braidStiffness);
			ReadFloat(*it, "damping", style.braidDamping);
			ReadFloat(*it, "inertia", style.braidInertia);
		}

		if (auto it = a_json.find("keepWoven"); it != a_json.end() && it->is_boolean())
			style.keepWoven = it->get<bool>();
		if (auto it = a_json.find("keepFlat"); it != a_json.end() && it->is_boolean())
			style.keepFlat = it->get<bool>();
		const auto readRects = [&](const char* a_key, std::vector<UVRect>& o_rects) {
			auto it = a_json.find(a_key);
			if (it == a_json.end() || !it->is_array())
				return;
			for (const auto& rect : *it) {
				if (!rect.is_array() || rect.size() != 4 || !std::ranges::all_of(rect, [](const json& v) { return v.is_number(); })) {
					logger::warn("[HairStrands] Skipping a {} rectangle that is not [minU, minV, maxU, maxV]", a_key);
					continue;
				}
				o_rects.push_back({ rect[0].get<float>(), rect[1].get<float>(), rect[2].get<float>(), rect[3].get<float>() });
			}
		};
		readRects("excludeUV", style.excludeUV);
		readRects("chainUV", style.chainUV);
		if (auto it = a_json.find("asset"); it != a_json.end() && it->is_string()) {
			const std::filesystem::path path(it->get<std::string>());
			// Inside Data only: no drive, no root, no way up.
			if (path.empty() || path.has_root_name() || path.has_root_directory() || std::ranges::any_of(path, [](const std::filesystem::path& a_part) { return a_part == ".."; }))
				logger::warn("[HairStrands] Ignoring asset \"{}\": it must be a path relative to Data", it->get<std::string>());
			else
				style.asset = it->get<std::string>();
		}

		Sanitize(style);
		return style;
	}

	std::string HairKey::ToString() const
	{
		return std::format("{} | {} | {} ({} verts, {} tris)", headPart.empty() ? "-" : headPart, model.empty() ? "-" : model, shape, vertexCount, triangleCount);
	}

	int StyleEntry::Specificity(const HairKey& a_key) const
	{
		int count = 0;
		if (!matchHeadPart.empty()) {
			if (ToLower(a_key.headPart) != matchHeadPart)
				return -1;
			++count;
		}
		if (!matchModel.empty()) {
			if (NormalizeModel(a_key.model) != matchModel)
				return -1;
			++count;
		}
		if (!matchShape.empty()) {
			if (ToLower(a_key.shape) != matchShape)
				return -1;
			++count;
		}
		return count;
	}

	std::filesystem::path StyleLibrary::GetDirectory()
	{
		return Util::PathHelpers::GetCommunityShaderPath() / "HairStrands";
	}

	std::filesystem::path StyleLibrary::GetUserFile()
	{
		return GetDirectory() / kUserFileName;
	}

	void StyleLibrary::LoadFile(const std::filesystem::path& a_path, std::vector<StyleEntry>& o_entries, size_t& io_order) const
	{
		std::ifstream file(a_path);
		if (!file.is_open()) {
			logger::warn("[HairStrands] Could not open style file {}", a_path.string());
			return;
		}
		const json root = json::parse(file, nullptr, false, true);
		if (root.is_discarded() || !root.is_object()) {
			logger::warn("[HairStrands] Skipping style file {}: not a JSON object", a_path.string());
			return;
		}
		auto styles = root.find("styles");
		if (styles == root.end() || !styles->is_array()) {
			logger::warn("[HairStrands] Skipping style file {}: no \"styles\" array", a_path.string());
			return;
		}

		size_t loaded = 0;
		for (const auto& item : *styles) {
			if (!item.is_object()) {
				logger::warn("[HairStrands] Skipping a style entry in {} that is not an object", a_path.string());
				continue;
			}
			StyleEntry entry;
			if (auto match = item.find("match"); match != item.end() && match->is_object()) {
				const auto read = [&](const char* a_key) -> std::string {
					auto it = match->find(a_key);
					return it != match->end() && it->is_string() ? it->get<std::string>() : std::string{};
				};
				entry.matchHeadPart = ToLower(read("headPart"));
				entry.matchModel = NormalizeModel(read("model"));
				entry.matchShape = ToLower(read("shape"));
			}
			entry.style = item;
			entry.style.erase("match");
			entry.sourceFile = a_path.filename().string();
			entry.order = io_order++;
			o_entries.push_back(std::move(entry));
			++loaded;
		}
		logger::info("[HairStrands] Loaded {} style entr{} from {}", loaded, loaded == 1 ? "y" : "ies", a_path.filename().string());
	}

	void StyleLibrary::Reload()
	{
		std::vector<StyleEntry> loaded;
		size_t order = 0;

		const auto directory = GetDirectory();
		std::error_code ec;
		if (std::filesystem::is_directory(directory, ec)) {
			std::vector<std::filesystem::path> files;
			for (const auto& item : std::filesystem::directory_iterator(directory, ec)) {
				if (!item.is_regular_file(ec))
					continue;
				const auto& path = item.path();
				if (ToLower(path.extension().string()) != ".json" || ToLower(path.filename().string()) == ToLower(kUserFileName))
					continue;
				files.push_back(path);
			}
			std::ranges::sort(files, [](const auto& a, const auto& b) { return ToLower(a.filename().string()) < ToLower(b.filename().string()); });
			for (const auto& path : files)
				LoadFile(path, loaded, order);
			if (std::filesystem::exists(GetUserFile(), ec))
				LoadFile(GetUserFile(), loaded, order);
		}

		{
			std::unique_lock lock(mutex);
			entries = std::move(loaded);
		}
		++generation;
	}

	ResolvedStyle StyleLibrary::Resolve(const HairKey& a_key) const
	{
		if (const auto entry = Find(a_key))
			return { StyleFromJson(entry->style, GuessPreset(a_key.headPart, a_key.model, a_key.shape)), true, entry->sourceFile };
		ResolvedStyle result{ MakePresetStyle(HairPreset::Auto), false, {} };
		// No style entry: a designer export beside the nif (hair.nif -> hair.skhair) is used as is.
		if (!a_key.model.empty()) {
			auto sidecar = std::filesystem::path("meshes") / a_key.model;
			sidecar.replace_extension(".skhair");
			std::error_code ec;
			if (std::filesystem::is_regular_file(Util::PathHelpers::GetDataPath() / sidecar, ec)) {
				result.style.asset = sidecar.string();
				result.authored = true;
				result.source = result.style.asset;
			}
		}
		return result;
	}

	std::optional<StyleEntry> StyleLibrary::Find(const HairKey& a_key) const
	{
		std::shared_lock lock(mutex);
		const StyleEntry* best = nullptr;
		int bestSpecificity = -1;
		for (const auto& entry : entries) {
			const int specificity = entry.Specificity(a_key);
			if (specificity < 0)
				continue;
			if (specificity > bestSpecificity || (specificity == bestSpecificity && best && entry.order > best->order)) {
				best = &entry;
				bestSpecificity = specificity;
			}
		}
		return best ? std::optional<StyleEntry>{ *best } : std::nullopt;
	}

	size_t StyleLibrary::GetEntryCount() const
	{
		std::shared_lock lock(mutex);
		return entries.size();
	}

	namespace
	{
		json ReadUserRoot()
		{
			json root;
			std::ifstream file(StyleLibrary::GetUserFile());
			if (file.is_open())
				root = json::parse(file, nullptr, false, true);
			if (root.is_discarded() || !root.is_object())
				root = json::object();
			if (!root.contains("styles") || !root["styles"].is_array())
				root["styles"] = json::array();
			root["version"] = 1;
			return root;
		}

		json MakeMatch(const HairKey& a_key)
		{
			json match = json::object();
			if (!a_key.headPart.empty())
				match["headPart"] = a_key.headPart;
			if (!a_key.model.empty())
				match["model"] = NormalizeModel(a_key.model);
			if (!a_key.shape.empty())
				match["shape"] = a_key.shape;
			return match;
		}

		// Match objects compare case-insensitively, like StyleEntry::Specificity.
		bool SameMatch(const json& a_item, const json& a_match)
		{
			auto it = a_item.find("match");
			const json empty = json::object();
			const json& match = it != a_item.end() && it->is_object() ? *it : empty;
			for (const char* key : { "headPart", "model", "shape" }) {
				const auto read = [&](const json& a_obj) {
					auto field = a_obj.find(key);
					return field != a_obj.end() && field->is_string() ? ToLower(field->get<std::string>()) : std::string{};
				};
				if (read(match) != read(a_match))
					return false;
			}
			return true;
		}

		bool WriteUserRoot(const json& a_root)
		{
			std::error_code ec;
			std::filesystem::create_directories(StyleLibrary::GetDirectory(), ec);
			std::ofstream file(StyleLibrary::GetUserFile(), std::ios::trunc);
			if (!file.is_open()) {
				logger::error("[HairStrands] Could not write {}", StyleLibrary::GetUserFile().string());
				return false;
			}
			file << a_root.dump(4);
			return file.good();
		}
	}

	bool StyleLibrary::SaveUserStyle(const HairKey& a_key, const StrandStyle& a_style)
	{
		json root = ReadUserRoot();
		const json match = MakeMatch(a_key);
		auto& styles = root["styles"];
		for (auto it = styles.begin(); it != styles.end();) {
			it = it->is_object() && SameMatch(*it, match) ? styles.erase(it) : it + 1;
		}
		json item = json::object();
		item["match"] = match;
		StyleToJson(a_style, item);
		styles.push_back(std::move(item));

		const bool written = WriteUserRoot(root);
		Reload();
		return written;
	}

	bool StyleLibrary::RemoveUserStyle(const HairKey& a_key)
	{
		json root = ReadUserRoot();
		const json match = MakeMatch(a_key);
		auto& styles = root["styles"];
		const auto before = styles.size();
		for (auto it = styles.begin(); it != styles.end();) {
			it = it->is_object() && SameMatch(*it, match) ? styles.erase(it) : it + 1;
		}
		bool written = true;
		if (styles.size() != before)
			written = WriteUserRoot(root);
		Reload();
		return written;
	}
}
