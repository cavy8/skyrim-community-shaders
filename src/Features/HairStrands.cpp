#include "HairStrands.h"

#include <algorithm>

#include "Features/HairStrands/HairForms.h"
#include "I18n/I18n.h"
#include "Utils/Notifications.h"

#define I18N_KEY_PREFIX "feature.hair_strands."

namespace Strands
{
	NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
		StyleScales,
		fullness,
		spread,
		flyaways,
		frizz,
		width,
		curl,
		stiffness,
		hold,
		cohesion,
		damping,
		inertia,
		gravity,
		friction,
		airDrag,
		windResponse,
		braidStiffness,
		braidDamping,
		braidInertia)
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	HairStrands::Settings,
	Enable,
	AutoConvert,
	PlayerLook,
	FollowerLook,
	OtherLook,
	StrandDistance,
	LockPixels,
	MaxActors,
	DensityScale,
	LodStart,
	LodEnd,
	MinStrandFraction,
	MinPixelWidth,
	MaxWidthScale,
	MaxSubdivisions,
	MaxStrandsPerFrame,
	PhysicsMode,
	PhysicsDistance,
	PhysicsBones,
	WindStrength,
	BodyCollision,
	CardCollision,
	Cache,
	Prepare,
	CacheLimit,
	AutoScales);

namespace
{
	constexpr float kUnitsPerMetre = 70.0f;
	constexpr float kMaxLodDistance = 150.0f * kUnitsPerMetre;
	constexpr uint kMaxActorsLimit = 32;
	constexpr float kMinLockPixels = 0.5f;
	constexpr float kMaxLockPixels = 6.0f;
	constexpr uint kMaxSubdivisionsLimit = 8;
	constexpr uint kMinStrandBudget = 10000;
	constexpr uint kMaxStrandBudget = 1000000;
	constexpr float kMinDensityScale = 0.05f;
	constexpr float kMinPixelWidthLimit = 0.25f;
	constexpr float kMaxPixelWidthLimit = 4.0f;
	constexpr float kMaxWidthScaleLimit = 10.0f;
	constexpr float kMaxPhysicsDistance = 100.0f * kUnitsPerMetre;
	constexpr uint kPhysicsOff = 0;
	constexpr uint kPhysicsSimple = 1;
	constexpr uint kPhysicsAdvanced = 2;
	constexpr float kMaxWindStrength = 3.0f;
	constexpr float kMaxAutoScale = 3.0f;
	constexpr uint kPrepareNothing = 0;
	constexpr uint kPrepareWorn = 1;
	constexpr uint kPrepareAll = 2;
	constexpr uint kMinCacheLimit = 256;
	constexpr uint kMaxCacheLimit = 32768;
	constexpr double kCacheMeasureSeconds = 5.0;

	/** Conversions at once: many while there is no game to slow down, few while there is. */
	uint32_t PreparationThreads(bool a_playing)
	{
		const uint32_t cores = std::max(std::thread::hardware_concurrency(), 1u);
		return a_playing ? std::clamp(cores / 8, 1u, 2u) : std::clamp(cores / 2, 1u, 6u);
	}

	struct QualityPreset
	{
		float density;
		uint actors;
		uint strands;
		uint subdivisions;
		float minFraction;
		float hairMetres;
		float strandMetres;
		float physicsMetres;
		float lockPixels;
		bool simplePhysics;
	};
	// Low, Medium, High (the defaults), Ultra.
	constexpr QualityPreset kQualityPresets[] = {
		{ 0.35f, 4, 60000, 2, 0.10f, 15.0f, 0.0f, 10.0f, 4.0f, true },
		{ 0.6f, 8, 120000, 3, 0.15f, 30.0f, 8.0f, 15.0f, 2.0f, false },
		{ 1.0f, 16, 200000, 4, 0.15f, 40.0f, 15.0f, 25.0f, 1.5f, false },
		{ 1.0f, 32, 400000, 6, 0.25f, 80.0f, 30.0f, 50.0f, 1.0f, false },
	};

	/** A distance, set in metres. */
	bool DistanceSlider(const char* a_label, float& io_units, float a_most)
	{
		float metres = io_units / kUnitsPerMetre;
		if (!ImGui::SliderFloat(a_label, &metres, 0.0f, a_most / kUnitsPerMetre, T(TKEY("metres"), "%.0f m"), ImGuiSliderFlags_AlwaysClamp))
			return false;
		io_units = metres * kUnitsPerMetre;
		return true;
	}

	template <class E>
	bool EnumCombo(const char* a_label, E& a_value, std::initializer_list<const char*> a_names)
	{
		std::vector<const char*> names(a_names);
		int index = std::clamp(static_cast<int>(a_value), 0, static_cast<int>(names.size()) - 1);
		if (ImGui::Combo(a_label, &index, names.data(), static_cast<int>(names.size()))) {
			a_value = static_cast<E>(index);
			return true;
		}
		return false;
	}

	std::string HairName(const Strands::HairKey& a_key)
	{
		return a_key.headPart.empty() ? a_key.shape : a_key.headPart;
	}
}

void HairStrands::PostPostLoad()
{
	library.Reload();
	renderer = std::make_unique<Strands::StrandRenderer>(library, cache);
	// Chained after every other Lighting SetupGeometry hook, so the pass's state is final.
	stl::write_vfunc<0x6, Hooks::BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
	stl::write_vfunc<0x7, Hooks::BSLightingShader_RestoreGeometry>(RE::VTABLE_BSLightingShader[0]);
	// The depth prepass (Utility shader) must not keep the outline of cards the strands replace.
	stl::write_vfunc<0x6, Hooks::BSUtilityShader_SetupGeometry>(RE::VTABLE_BSUtilityShader[0]);
	stl::write_vfunc<0x7, Hooks::BSUtilityShader_RestoreGeometry>(RE::VTABLE_BSUtilityShader[0]);
	// Effect shaders drawn over the hair (magic effect membranes, dirt and blood) follow the cards.
	stl::write_vfunc<0x6, Hooks::BSEffectShader_SetupGeometry>(RE::VTABLE_BSEffectShader[0]);
	stl::write_vfunc<0x7, Hooks::BSEffectShader_RestoreGeometry>(RE::VTABLE_BSEffectShader[0]);
	hooksInstalled = true;
	logger::info("[HairStrands] Installed hooks; {} authored style entries", library.GetEntryCount());
}

void HairStrands::Hooks::BSLightingShader_SetupGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	func(This, Pass, RenderFlags);
	auto& feature = globals::features::hairStrands;
	if (feature.settings.Enable && feature.renderer)
		feature.renderer->OnSetupGeometry(Pass);
}

void HairStrands::Hooks::BSLightingShader_RestoreGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	// Before the game restores anything: the hair pass's state is still bound for the strands.
	auto& feature = globals::features::hairStrands;
	if (feature.settings.Enable && feature.renderer)
		feature.renderer->OnRestoreGeometry(Pass);
	func(This, Pass, RenderFlags);
}

void HairStrands::Hooks::BSUtilityShader_SetupGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	func(This, Pass, RenderFlags);
	auto& feature = globals::features::hairStrands;
	if (feature.settings.Enable && feature.renderer)
		feature.renderer->OnUtilitySetupGeometry(Pass);
}

void HairStrands::Hooks::BSUtilityShader_RestoreGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	auto& feature = globals::features::hairStrands;
	if (feature.settings.Enable && feature.renderer)
		feature.renderer->OnRestoreGeometry(Pass);
	func(This, Pass, RenderFlags);
}

void HairStrands::Hooks::BSEffectShader_SetupGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	func(This, Pass, RenderFlags);
	auto& feature = globals::features::hairStrands;
	if (feature.settings.Enable && feature.renderer)
		feature.renderer->OnEffectSetupGeometry(Pass);
}

void HairStrands::Hooks::BSEffectShader_RestoreGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	auto& feature = globals::features::hairStrands;
	if (feature.settings.Enable && feature.renderer)
		feature.renderer->OnRestoreGeometry(Pass);
	func(This, Pass, RenderFlags);
}

Strands::RenderSettings HairStrands::MakeRenderSettings() const
{
	Strands::RenderSettings result;
	result.autoConvert = settings.AutoConvert;
	result.look = { static_cast<Strands::ActorLook>(settings.PlayerLook), static_cast<Strands::ActorLook>(settings.FollowerLook), static_cast<Strands::ActorLook>(settings.OtherLook) };
	result.strandDistance = settings.StrandDistance;
	result.lockPixels = settings.LockPixels;
	result.useCache = settings.Cache;
	result.scales = settings.AutoScales;
	result.maxActors = settings.MaxActors;
	result.densityScale = settings.DensityScale;
	result.lodStart = settings.LodStart;
	result.lodEnd = settings.LodEnd;
	result.minStrandFraction = settings.MinStrandFraction;
	result.minPixelWidth = settings.MinPixelWidth;
	result.maxWidthScale = settings.MaxWidthScale;
	result.maxSubdivisions = settings.MaxSubdivisions;
	result.maxStrandsPerFrame = settings.MaxStrandsPerFrame;
	result.physics = settings.PhysicsMode != kPhysicsOff;
	result.physicsDistance = settings.PhysicsDistance;
	result.physicsBones = settings.PhysicsBones;
	result.windStrength = settings.WindStrength;
	result.collision = settings.BodyCollision;
	result.simpleCollision = settings.PhysicsMode == kPhysicsSimple;
	result.cardCollision = settings.CardCollision;
	return result;
}

void HairStrands::DataLoaded()
{
	dataLoaded = true;
	StartPreparation();
}

void HairStrands::StartPreparation()
{
	preparationWaits = false;
	if (!dataLoaded || !settings.Enable || !settings.Cache || settings.Prepare == kPrepareNothing)
		return;
	if (preparation && preparation->GetProgress().running) {
		preparation->RequestStop();
		preparationWaits = true;
		return;
	}
	auto forms = Strands::CollectHairForms(settings.Prepare == kPrepareAll);
	logger::info("[HairStrands] Preparing hair in the background: {} files", forms.jobs.size());
	Strands::Preparation::Settings run;
	run.read = Strands::ReadGameFile;
	// Hairstyles are drawn as they have it themselves only where a look is left to Auto (StrandRenderer::ResolveStyle).
	std::optional<Strands::HairLook> look;
	if (const std::array looks{ settings.PlayerLook, settings.FollowerLook, settings.OtherLook }; std::ranges::find(looks, static_cast<uint>(Strands::ActorLook::Auto)) == looks.end())
		look = std::ranges::find(looks, static_cast<uint>(Strands::ActorLook::Generated)) == looks.end() ? Strands::HairLook::Strands : Strands::HairLook::Generated;
	run.resolve = [this, look, automatic = settings.AutoConvert](const Strands::HairKey& a_key) -> std::optional<Strands::StrandStyle> {
		auto resolved = library.Resolve(a_key);
		// Hair with an asset file is loaded from it.
		if (!resolved.style.enabled || !resolved.style.asset.empty() || !(resolved.authored || automatic))
			return std::nullopt;
		resolved.style.look = look.value_or(resolved.style.look);
		return std::move(resolved.style);
	};
	run.parts = std::move(forms.parts);
	run.cacheLimit = static_cast<uint64_t>(settings.CacheLimit) << 20;
	if (!preparation)
		preparation = std::make_unique<Strands::Preparation>(cache, Strands::AssetCache::DefaultDirectory());
	preparation->Start(std::move(forms.jobs), std::move(run), PreparationThreads(false));
	preparing = true;
	preparationShown = false;
}

void HairStrands::StopPreparation()
{
	preparationWaits = false;
	if (preparation)
		preparation->RequestStop();
}

void HairStrands::WatchPreparation()
{
	if (!preparing || !preparation)
		return;
	const auto progress = preparation->GetProgress();
	if (progress.running) {
		preparation->SetThreads(PreparationThreads(!RE::UI::GetSingleton()->IsMenuOpen(RE::MainMenu::MENU_NAME)));
		// Only a run with something to convert is worth a word.
		if (!preparationShown && progress.converted > 0) {
			preparationShown = true;
			Util::Notifications::Show(T(TKEY("preparing_started"), "Hair Strands is preparing hairstyles in the background."), Util::Colors::GetInfo());
		}
		return;
	}
	preparing = false;
	logger::info("[HairStrands] Preparation ended: {} of {} files, {} hairs converted, {} known, {} not converted", progress.done, progress.total, progress.converted, progress.known, progress.failed);
	if (preparationShown)
		Util::Notifications::Show(I18n::GetSingleton()->Format("feature.hair_strands.preparing_finished", { { "count", std::to_string(progress.converted) } }, "Hair Strands prepared {count} hairstyles."), Util::Colors::GetInfo());
	if (preparationWaits)
		StartPreparation();
}

void HairStrands::Prepass()
{
	WatchPreparation();
	if (renderer && settings.Enable)
		renderer->BeginFrame(MakeRenderSettings());
}

void HairStrands::ClearShaderCache()
{
	if (renderer)
		renderer->ClearShaders();
}

void HairStrands::DrawSettings()
{
	if (ImGui::Checkbox(T(TKEY("enable"), "Enable"), &settings.Enable) && !settings.Enable && renderer)
		renderer->Reset();
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_tooltip"), "Hair moves and is drawn as chosen under Appearance. Turning it off gives every\nhair back to the game and frees the memory used."));
	}

	int conversion = settings.AutoConvert ? 1 : 0;
	const char* conversionNames[] = { T(TKEY("conversion_authored"), "Authored styles only"), T(TKEY("conversion_all"), "All hair (automatic)") };
	if (ImGui::Combo(T(TKEY("conversion"), "Convert"), &conversion, conversionNames, 2)) {
		settings.AutoConvert = conversion == 1;
		if (renderer)
			renderer->InvalidateStyles();
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("conversion_tooltip"), "All hair: every hairstyle is converted, using its authored style if it has one.\nAuthored styles only: only hairstyles with a style file entry (or edited in the\nhairstyle editor below) are converted; every other hair keeps its cards."));
	}

	ImGui::SeparatorText(T(TKEY("looks"), "Appearance"));
	using Strands::ActorLook;
	constexpr ActorLook looks[] = { ActorLook::Auto, ActorLook::Strands, ActorLook::Generated, ActorLook::Cards, ActorLook::Game };
	const char* lookNames[] = { T(TKEY("look_auto"), "Auto"), T(TKEY("look_strands"), "Strands"), T(TKEY("look_generated"), "Generated strands (experimental)"), T(TKEY("look_cards"), "Cards, moving"), T(TKEY("look_game"), "As the game has it") };
	static_assert(IM_ARRAYSIZE(looks) == static_cast<size_t>(ActorLook::Count) && IM_ARRAYSIZE(lookNames) == IM_ARRAYSIZE(looks));
	const auto lookCombo = [&](const char* a_label, uint& io_look) {
		int look = static_cast<int>(std::ranges::find(looks, static_cast<ActorLook>(io_look)) - std::begin(looks));
		if (ImGui::Combo(a_label, &look, lookNames, IM_ARRAYSIZE(lookNames))) {
			io_look = static_cast<uint>(looks[look]);
			if (renderer)
				renderer->InvalidateStyles();
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("look_tooltip"), "Auto: each hairstyle as suits it, generated strands for tight curls and strands for\nthe rest, or as chosen for it in the hairstyle editor below.\nStrands: the hair is parted into fine locks along the hair painted on it, and single\nhairs are drawn on those. It lies as its artist made it and parts, sways and falls as\nhair does when it moves.\nCards, moving: the same motion, on the hairstyle's own cards. Costs less.\nGenerated strands: ribbons grown along the cards and drawn in place of them. Further\nfrom the artist's look, and dearer.\nAs the game has it: not converted."));
		}
	};
	lookCombo(T(TKEY("look_player"), "Player"), settings.PlayerLook);
	lookCombo(T(TKEY("look_followers"), "Followers"), settings.FollowerLook);
	lookCombo(T(TKEY("look_others"), "Everyone Else"), settings.OtherLook);

	ImGui::SeparatorText(T(TKEY("automatic"), "Automatic Hairstyles"));
	DrawAutomaticSettings();

	ImGui::SeparatorText(T(TKEY("performance"), "Performance"));
	DrawPerformanceSettings();

	ImGui::SeparatorText(T(TKEY("physics"), "Physics"));
	DrawPhysicsSettings();

	ImGui::SeparatorText(T(TKEY("cache"), "Hair Cache"));
	DrawCacheSettings();

	ImGui::SeparatorText(T(TKEY("statistics"), "Statistics"));
	DrawStatistics();

	ImGui::SeparatorText(T(TKEY("editor"), "Hairstyle Editor"));
	DrawEditor();
}

void HairStrands::DrawAutomaticSettings()
{
	ImGui::TextWrapped("%s", T(TKEY("automatic_help"), "Multipliers on what automatic conversion gives each hairstyle. Hairstyles with a style of their own (saved in the editor below, or shipped with a mod) keep their values."));
	bool changed = false;
	const auto slider = [&](const char* a_label, float& io_scale, const char* a_tooltip) {
		changed |= ImGui::SliderFloat(a_label, &io_scale, 0.0f, kMaxAutoScale, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", a_tooltip);
	};
	auto& scales = settings.AutoScales;
	ImGui::PushID("automatic");
	if (ImGui::TreeNodeEx(T(TKEY("automatic_strands"), "Strands"), ImGuiTreeNodeFlags_DefaultOpen)) {
		slider(T(TKEY("scale_fullness"), "Fullness"), scales.fullness, T(TKEY("scale_fullness_tooltip"), "How thick the hair is that shows between the strands of the Strands look, where they\npart. 0: gaps show what lies behind the hair."));
		slider(T(TKEY("scale_spread"), "Depth"), scales.spread, T(TKEY("scale_spread_tooltip"), "How far strands leave the flat cards they are cut from: a little as styled, more as the\nhair moves. 0: they stay in the plane of their card."));
		slider(T(TKEY("scale_flyaways"), "Flyaways"), scales.flyaways, T(TKEY("scale_flyaways_tooltip"), "Stray single hairs. More of them show on hair that is moving."));
		slider(T(TKEY("scale_frizz"), "Frizz"), scales.frizz, T(TKEY("scale_frizz_tooltip"), "Wandering of generated strands, strongest at the tips."));
		slider(T(TKEY("scale_width"), "Strand Width"), scales.width, T(TKEY("scale_width_tooltip"), "Of generated strands."));
		slider(T(TKEY("scale_curl"), "Curl Size"), scales.curl, T(TKEY("scale_curl_tooltip"), "Of the waves and curls of generated strands."));
		ImGui::TreePop();
	}
	if (ImGui::TreeNodeEx(T(TKEY("automatic_motion"), "Motion"), ImGuiTreeNodeFlags_DefaultOpen)) {
		slider(T(TKEY("scale_stiffness"), "Stiffness"), scales.stiffness, T(TKEY("scale_stiffness_tooltip"), "How far hair stands out against gravity before it bends over. Lower is limper."));
		slider(T(TKEY("scale_hold"), "Hold"), scales.hold, T(TKEY("scale_hold_tooltip"), "How firmly hair on the head keeps its place. Tied hair stays put whatever this is."));
		slider(T(TKEY("scale_cohesion"), "Cohesion"), scales.cohesion, T(TKEY("scale_cohesion_tooltip"), "How much hair styled side by side moves as one. Lower lets strands part and swing on\ntheir own."));
		slider(T(TKEY("scale_damping"), "Damping"), scales.damping, T(TKEY("scale_damping_tooltip"), "How fast swinging dies out. Lower swings and bounces longer."));
		slider(T(TKEY("scale_inertia"), "Inertia"), scales.inertia, T(TKEY("scale_inertia_tooltip"), "How far hair lags behind the head."));
		slider(T(TKEY("scale_gravity"), "Gravity"), scales.gravity, T(TKEY("scale_gravity_tooltip"), "Pulls hair back into place faster."));
		slider(T(TKEY("scale_friction"), "Friction"), scales.friction, T(TKEY("scale_friction_tooltip"), "Against the head, the body and kept hair."));
		slider(T(TKEY("scale_air_drag"), "Air Drag"), scales.airDrag, T(TKEY("scale_air_drag_tooltip"), "How much hair streams behind at a run, and the wind's grip on it."));
		slider(T(TKEY("scale_wind"), "Wind Response"), scales.windResponse, T(TKEY("scale_wind_tooltip"), "How much the weather's wind moves it."));
		ImGui::TreePop();
	}
	if (ImGui::TreeNodeEx(T(TKEY("automatic_braids"), "Hanging Braids"))) {
		slider(T(TKEY("scale_braid_stiffness"), "Braid Stiffness"), scales.braidStiffness, T(TKEY("scale_braid_stiffness_tooltip"), "Of braids and ponytails that swing as ropes."));
		slider(T(TKEY("scale_braid_damping"), "Braid Damping"), scales.braidDamping, T(TKEY("scale_braid_damping_tooltip"), "How fast a braid's swinging dies out."));
		slider(T(TKEY("scale_braid_inertia"), "Braid Inertia"), scales.braidInertia, T(TKEY("scale_braid_inertia_tooltip"), "How far a braid lags behind the head."));
		ImGui::TreePop();
	}
	if (Util::Button(T(TKEY("automatic_reset"), "Reset Multipliers"))) {
		scales = {};
		changed = true;
	}
	ImGui::PopID();
	if (changed && renderer)
		renderer->InvalidateStyles();
}

void HairStrands::DrawPerformanceSettings()
{
	const char* qualityNames[] = { T(TKEY("quality_low"), "Low"), T(TKEY("quality_medium"), "Medium"), T(TKEY("quality_high"), "High"), T(TKEY("quality_ultra"), "Ultra") };
	for (int i = 0; i < 4; ++i) {
		if (i > 0)
			ImGui::SameLine();
		if (ImGui::Button(qualityNames[i])) {
			const auto& preset = kQualityPresets[i];
			settings.DensityScale = preset.density;
			settings.MaxActors = preset.actors;
			settings.MaxStrandsPerFrame = preset.strands;
			settings.MaxSubdivisions = preset.subdivisions;
			settings.LodEnd = preset.hairMetres * kUnitsPerMetre;
			settings.MinStrandFraction = preset.minFraction;
			settings.StrandDistance = preset.strandMetres * kUnitsPerMetre;
			settings.PhysicsDistance = preset.physicsMetres * kUnitsPerMetre;
			settings.LockPixels = preset.lockPixels;
			if (settings.PhysicsMode != kPhysicsOff)
				settings.PhysicsMode = preset.simplePhysics ? kPhysicsSimple : kPhysicsAdvanced;
			settings.LodStart = std::min(settings.LodStart, settings.LodEnd);
		}
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("quality_tooltip"), "Sets the options below, and how hair is simulated, to a quality level. High is the\ndefault. Low is for weak graphics cards: only the player's hair is drawn as strands."));
	}

	int maxActors = static_cast<int>(settings.MaxActors);
	if (ImGui::SliderInt(T(TKEY("max_actors"), "Characters"), &maxActors, 1, kMaxActorsLimit, "%d", ImGuiSliderFlags_AlwaysClamp))
		settings.MaxActors = static_cast<uint>(maxActors);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("max_actors_tooltip"), "Most characters whose hair is converted at once, nearest first (the player always\nfirst). The others' is left to the game."));
	}
	DistanceSlider(T(TKEY("strand_distance"), "Strand Distance"), settings.StrandDistance, kMaxLodDistance);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("strand_distance_tooltip"), "Distance up to which hair is drawn as strands. Past it the same hair is drawn as\ncards, which looks alike from there and costs less, and generated strands are down to\ntheir fewest. The player's hair stays strands."));
	}
	ImGui::SliderFloat(T(TKEY("lock_pixels"), "Finest Strand (Pixels)"), &settings.LockPixels, kMinLockPixels, kMaxLockPixels, "%.1f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("lock_pixels_tooltip"), "Hair is parted into locks about three times as wide where the finest would be\nnarrower on screen than this. Higher costs less: drawing the finest locks is most of\nwhat hair costs up close."));
	}
	DistanceSlider(T(TKEY("hair_distance"), "Hair Distance"), settings.LodEnd, kMaxLodDistance);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("hair_distance_tooltip"), "Distance past which hair is left to the game: its own cards, which do not move by\nthemselves."));
	}

	if (!ImGui::TreeNode(T(TKEY("designer_strands"), "Generated and Designer Strands")))
		return;
	ImGui::SliderFloat(T(TKEY("density_scale"), "Strand Density"), &settings.DensityScale, kMinDensityScale, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("density_scale_tooltip"), "Fraction of each hairstyle's strands drawn up close. Fewer strands are drawn wider,\nso the hair keeps its fullness."));
	}

	int budget = static_cast<int>(settings.MaxStrandsPerFrame);
	if (ImGui::SliderInt(T(TKEY("max_strands"), "Strand Budget"), &budget, kMinStrandBudget, kMaxStrandBudget, "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic))
		settings.MaxStrandsPerFrame = static_cast<uint>(budget);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("max_strands_tooltip"), "Most strands drawn in a frame, over all characters. Past it, farther characters\nget fewer (wider) strands."));
	}

	int subdivisions = static_cast<int>(settings.MaxSubdivisions);
	if (ImGui::SliderInt(T(TKEY("max_subdivisions"), "Curve Detail"), &subdivisions, 1, kMaxSubdivisionsLimit, "%d", ImGuiSliderFlags_AlwaysClamp))
		settings.MaxSubdivisions = static_cast<uint>(subdivisions);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("max_subdivisions_tooltip"), "Most render points between two strand control points. Curly and coily hair\nneeds more to keep its curls round up close."));
	}

	if (ImGui::TreeNode(T(TKEY("lod"), "Level of Detail"))) {
		DistanceSlider(T(TKEY("lod_start"), "Full Detail Distance"), settings.LodStart, kMaxLodDistance);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("lod_start_tooltip"), "Distance up to which hair is drawn with every strand."));
		}
		settings.LodStart = std::min(settings.LodStart, settings.LodEnd);
		ImGui::SliderFloat(T(TKEY("min_fraction"), "Far Strand Fraction"), &settings.MinStrandFraction, 0.01f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("min_fraction_tooltip"), "Fraction of the strands still drawn at the strand distance and past it."));
		}
		ImGui::SliderFloat(T(TKEY("min_pixel_width"), "Minimum Width (Pixels)"), &settings.MinPixelWidth, kMinPixelWidthLimit, kMaxPixelWidthLimit, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("min_pixel_width_tooltip"), "Strands are never drawn thinner than this; farther hair draws correspondingly\nfewer strands. Lower is sharper but flickers more without upscaling or TAA."));
		}
		ImGui::SliderFloat(T(TKEY("max_width_scale"), "Maximum Widening"), &settings.MaxWidthScale, 1.0f, kMaxWidthScaleLimit, "%.1fx", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("max_width_scale_tooltip"), "How much wider strands may be drawn to make up for the strands the level of\ndetail leaves out."));
		}
		ImGui::TreePop();
	}
	ImGui::TreePop();
}

void HairStrands::DrawPhysicsSettings()
{
	const char* physicsNames[] = { T(TKEY("physics_off"), "Disabled"), T(TKEY("physics_simple"), "Simple"), T(TKEY("physics_advanced"), "Advanced") };
	int physicsMode = static_cast<int>(std::min(settings.PhysicsMode, kPhysicsAdvanced));
	if (ImGui::SliderInt(T(TKEY("physics_enable"), "Simulate Strands"), &physicsMode, kPhysicsOff, kPhysicsAdvanced, physicsNames[physicsMode], ImGuiSliderFlags_AlwaysClamp))
		settings.PhysicsMode = static_cast<uint>(physicsMode);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("physics_enable_tooltip"), "Simulates the strands: they swing, stream and settle with gravity, inertia, wind and\ncollision with the head and body, and come back to the hairstyle's shape. Each\nhairstyle's motion is tuned in the hairstyle editor below.\nDisabled: the strands follow the hair's bones (and SMP physics) only.\nSimple: the body is capsules on the neck, spine, shoulders and upper arms. Cheaper,\nbut hair rests on a rough body shape and passes through armour, shields and weapons.\nAdvanced: the body is what the character wears, rebuilt every frame."));
	}
	auto _ = Util::DisableGuard(settings.PhysicsMode == kPhysicsOff);
	DistanceSlider(T(TKEY("physics_distance"), "Physics Distance"), settings.PhysicsDistance, kMaxPhysicsDistance);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("physics_distance_tooltip"), "Distance past which strands are no longer simulated.\nThe motion fades out over the last quarter."));
	}
	ImGui::SliderFloat(T(TKEY("physics_bones"), "Physics Bones"), &settings.PhysicsBones, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("physics_bones_tooltip"), "For hair a physics mod (SMP or CBPC) already moves with bones of its own: how much\nthose bones move the strands as well. 0: the strands move by their own physics alone,\nwhich is calmest. Hair without such bones is not affected."));
	}
	ImGui::SliderFloat(T(TKEY("wind_strength"), "Wind Strength"), &settings.WindStrength, 0.0f, kMaxWindStrength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("wind_strength_tooltip"), "How much the weather's wind moves hair outdoors."));
	}
	ImGui::Checkbox(T(TKEY("body_collision"), "Collision"), &settings.BodyCollision);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("body_collision_tooltip"), "Keeps strands out of the head (the character's own head mesh) and off the body. With\nAdvanced physics, that is everything the character wears: body, armour and clothes,\nand shields, weapons and quivers hanging on it. Long hair rests on them as they move."));
	}
	{
		ImGui::BeginDisabled(!settings.BodyCollision);
		ImGui::Checkbox(T(TKEY("card_collision"), "Collide with Braids and Ties"), &settings.CardCollision);
		ImGui::EndDisabled();
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("card_collision_tooltip"), "Keeps strands off the braids, ties and buns a hairstyle keeps as cards: loose hair\nrests on them instead of sinking through, and a swinging braid pushes it aside."));
		}
	}
}

void HairStrands::DrawCacheSettings()
{
	const auto tooltip = [](const char* a_text) {
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", a_text);
	};
	if (ImGui::Checkbox(T(TKEY("cache_enable"), "Keep Converted Hair on Disk"), &settings.Cache)) {
		if (settings.Cache)
			StartPreparation();
		else
			StopPreparation();
	}
	tooltip(T(TKEY("cache_enable_tooltip"), "Hair is converted once and loaded from the cache from then on, which takes a few\nhundredths of a second instead of up to a few seconds. One conversion serves every\ncharacter with that hairstyle. Changing a hairstyle's conversion makes a new one."));

	auto _ = Util::DisableGuard(!settings.Cache);
	int prepare = static_cast<int>(settings.Prepare);
	const char* prepareNames[] = { T(TKEY("prepare_nothing"), "Nothing"), T(TKEY("prepare_worn"), "Hair of the player and NPCs"), T(TKEY("prepare_all"), "All hairstyles and wigs") };
	if (ImGui::Combo(T(TKEY("prepare"), "Convert Ahead of Time"), &prepare, prepareNames, 3)) {
		settings.Prepare = static_cast<uint>(prepare);
		if (settings.Prepare != kPrepareNothing)
			StartPreparation();
		else
			StopPreparation();
	}
	tooltip(T(TKEY("prepare_tooltip"), "Converts hair in the background from the main menu on, so characters have their strands\nwhen you first meet them. Only hair that is new since last time is converted. The first run\ntakes some minutes: it uses half the processor in the main menu, and little of it in game.\nAll hairstyles and wigs: every hairstyle the character creator offers as well; with large\nhair mods this takes much longer and several GB."));

	int limit = static_cast<int>(settings.CacheLimit);
	if (ImGui::SliderInt(T(TKEY("cache_limit"), "Largest Size (MB)"), &limit, static_cast<int>(kMinCacheLimit), static_cast<int>(kMaxCacheLimit), "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic))
		settings.CacheLimit = static_cast<uint>(limit);
	tooltip(T(TKEY("cache_limit_tooltip"), "Past this, the hairstyles unused the longest are dropped, when the game starts."));

	WatchPreparation();
	const auto progress = preparation ? preparation->GetProgress() : Strands::Preparation::Progress{};
	if (progress.running) {
		const auto text = std::format("{} / {}", progress.done, progress.total);
		ImGui::ProgressBar(progress.total ? static_cast<float>(progress.done) / static_cast<float>(progress.total) : 0.0f, ImVec2(-1.0f, 0.0f), text.c_str());
	}
	if (preparation)
		ImGui::Text(T(TKEY("prepare_counts"), "Converted: %u, already there: %u, kept as cards: %u"), progress.converted, progress.known, progress.failed);

	if (const double now = ImGui::GetTime(); cacheMeasured < 0.0 || now - cacheMeasured > kCacheMeasureSeconds) {
		cacheUsage = cache.Measure();
		cacheMeasured = now;
	}
	ImGui::Text(T(TKEY("cache_usage"), "On disk: %u hairstyles, %.0f MB"), cacheUsage.entries, static_cast<double>(cacheUsage.bytes) / (1024.0 * 1024.0));

	{
		auto running = Util::DisableGuard(progress.running || !dataLoaded || settings.Prepare == kPrepareNothing);
		if (Util::Button(T(TKEY("prepare_now"), "Convert Now")))
			StartPreparation();
	}
	ImGui::SameLine();
	if (Util::Button(progress.running ? T(TKEY("prepare_stop"), "Stop") : T(TKEY("cache_clear"), "Clear Cache"))) {
		if (progress.running) {
			StopPreparation();
		} else {
			if (!preparation)
				preparation = std::make_unique<Strands::Preparation>(cache, Strands::AssetCache::DefaultDirectory());
			preparation->Forget();
			cache.Clear();
			cacheMeasured = -1.0;
		}
	}
}

void HairStrands::DrawStatistics()
{
	if (!renderer)
		return;
	const auto stats = renderer->GetStats();
	ImGui::Text(T(TKEY("stats_hair"), "Hair in view: %u, converted: %u, drawn: %u"), stats.trackedHair, stats.convertedHair, stats.drawnHair);
	ImGui::Text(T(TKEY("stats_strands"), "Strands drawn: %llu"), static_cast<unsigned long long>(stats.strandsDrawn));
	ImGui::Text(T(TKEY("stats_assets"), "Generated hairstyles: %u (%u generating), GPU memory: %.1f MB"), stats.assets, stats.pendingJobs, stats.gpuBytes / (1024.0 * 1024.0));
	ImGui::Text(T(TKEY("stats_physics"), "Simulated hair: %u, guide strands: %llu"), stats.simulatedHair, static_cast<unsigned long long>(stats.guidesSimulated));
	ImGui::Text(T(TKEY("stats_body"), "Body collision: %u characters, %u triangles, %u fields a frame"), stats.bodyActors, stats.bodyTriangles, stats.bodyFields);
	ImGui::Text(T(TKEY("stats_kept_cards"), "Braids and ties kept as cards: %llu triangles drawn, %u chains swinging"), static_cast<unsigned long long>(stats.cardTrianglesDrawn), stats.chainsSimulated);
	ImGui::Text(T(TKEY("stats_card_collision"), "Braid and tie collision: %u fields a frame"), stats.cardFields);
}

bool HairStrands::DrawStyleFields(Strands::StrandStyle& a_style, bool& o_regenerate)
{
	using namespace Strands;
	namespace L = StyleLimits;
	bool changed = false;
	// Generation fields rebuild the strands, so they apply when a slider is released.
	const auto generationEdited = [&]() {
		if (ImGui::IsItemDeactivatedAfterEdit()) {
			changed = true;
			o_regenerate = true;
		}
	};
	const auto tooltip = [](const char* a_text) {
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", a_text);
	};

	changed |= ImGui::Checkbox(T(TKEY("style_enabled"), "Convert This Hair"), &a_style.enabled);
	tooltip(T(TKEY("style_enabled_tooltip"), "Off keeps this hairstyle's cards even when automatic conversion is on."));

	if (EnumCombo(T(TKEY("style_look"), "Appearance##style"), a_style.look, { T(TKEY("style_look_auto"), "Auto (as suits the hair)"), T(TKEY("style_look_cards"), "Cards, moving"), T(TKEY("style_look_strands"), "Strands"), T(TKEY("style_look_generated"), "Generated strands") }))
		changed = o_regenerate = true;
	tooltip(T(TKEY("style_look_tooltip"), "How this hairstyle is drawn on characters set to Auto under Appearance; Save keeps the\nchoice. Auto: generated strands for tight curls (as painted on the cards, or with the\nhair type Curly or Coily), strands for the rest."));

	EnumCombo(T(TKEY("style_preset"), "Hair Type"), a_style.preset,
		{ T(TKEY("preset_auto"), "Auto (from the hair's name)"), T(TKEY("preset_straight"), "Straight"), T(TKEY("preset_wavy"), "Wavy"), T(TKEY("preset_curly"), "Curly"),
			T(TKEY("preset_coily"), "Coily (afro-textured)"), T(TKEY("preset_locs"), "Locs, braids and twists") });
	ImGui::SameLine();
	if (ImGui::Button(T(TKEY("style_apply_preset"), "Apply"))) {
		StrandStyle preset = MakePresetStyle(a_style.preset == HairPreset::Auto ? HairPreset::Straight : a_style.preset);
		preset.preset = a_style.preset;
		preset.enabled = a_style.enabled;
		preset.look = a_style.look;
		preset.flowAxis = a_style.flowAxis;
		preset.coverageThreshold = a_style.coverageThreshold;
		preset.excludeUV = a_style.excludeUV;
		preset.keepWoven = a_style.keepWoven;
		preset.keepFlat = a_style.keepFlat;
		preset.chainUV = a_style.chainUV;
		preset.simulate = a_style.simulate;
		a_style = preset;
		changed = true;
		o_regenerate = true;
	}
	tooltip(T(TKEY("style_preset_tooltip"), "Resets every strand shape and motion field below to the hair type's defaults."));

	if (ImGui::TreeNodeEx(T(TKEY("style_shape"), "Strand Shape"), ImGuiTreeNodeFlags_DefaultOpen)) {
		changed |= ImGui::SliderFloat(T(TKEY("style_root_width"), "Root Width"), &a_style.rootWidth, L::kMinWidth, L::kMaxWidth, "%.3f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
		tooltip(T(TKEY("style_root_width_tooltip"), "Width of a strand at its root, in units (about 1.4 cm). A drawn strand stands for a\nsmall lock of real hairs, so it is much wider than a single hair."));
		changed |= ImGui::SliderFloat(T(TKEY("style_tip_width"), "Tip Width"), &a_style.tipWidth, L::kMinWidth, L::kMaxWidth, "%.3f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
		tooltip(T(TKEY("style_tip_width_tooltip"), "Width of a strand at its tip."));
		changed |= ImGui::SliderFloat(T(TKEY("style_wave_amplitude"), "Wave Size"), &a_style.waveAmplitude, 0.0f, L::kMaxWaveAmplitude, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("style_wave_amplitude_tooltip"), "How far waves swing to either side, in units. Strands of one lock wave together."));
		changed |= ImGui::SliderFloat(T(TKEY("style_wave_length"), "Wave Length"), &a_style.waveLength, L::kMinPeriod, L::kMaxPeriod, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("style_wave_length_tooltip"), "Length of one wave along the strand, in units."));
		changed |= ImGui::SliderFloat(T(TKEY("style_curl_radius"), "Curl Radius"), &a_style.curlRadius, 0.0f, L::kMaxCurlRadius, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("style_curl_radius_tooltip"), "Radius of the curl or coil each strand winds around its path, in units. 0 is straight."));
		changed |= ImGui::SliderFloat(T(TKEY("style_curl_length"), "Curl Length"), &a_style.curlLength, L::kMinPeriod, L::kMaxPeriod, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("style_curl_length_tooltip"), "Length of one turn of the curl along the strand, in units. Short turns make tight coils."));
		changed |= ImGui::SliderFloat(T(TKEY("style_curl_start"), "Curl Start"), &a_style.curlStart, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("style_curl_start_tooltip"), "Fraction of the strand, from the root, over which curls grow to their full radius."));
		changed |= ImGui::SliderFloat(T(TKEY("style_frizz"), "Frizz"), &a_style.frizz, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("style_frizz_tooltip"), "Random wandering of strands, strongest at the tips, in units."));
		changed |= ImGui::SliderFloat(T(TKEY("style_flyaways"), "Flyaways"), &a_style.flyaways, 0.0f, 0.5f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("style_flyaways_tooltip"), "Fraction of strands that stray from the style."));
		changed |= ImGui::SliderFloat(T(TKEY("style_fullness"), "Fullness"), &a_style.fullness, 0.0f, L::kMaxFullness, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("scale_fullness_tooltip"), "How thick the hair is that shows between the strands of the Strands look, where they\npart. 0: gaps show what lies behind the hair."));
		changed |= ImGui::SliderFloat(T(TKEY("style_spread"), "Depth"), &a_style.spread, 0.0f, L::kMaxSpread, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		tooltip(T(TKEY("scale_spread_tooltip"), "How far strands leave the flat cards they are cut from: a little as styled, more as the\nhair moves. 0: they stay in the plane of their card."));
		ImGui::TreePop();
	}

	if (ImGui::TreeNodeEx(T(TKEY("style_motion"), "Motion"), ImGuiTreeNodeFlags_DefaultOpen)) {
		const auto slider = [&](const char* a_label, float& a_value, float a_max, const char* a_format, const char* a_tooltip) {
			changed |= ImGui::SliderFloat(a_label, &a_value, 0.0f, a_max, a_format, ImGuiSliderFlags_AlwaysClamp);
			tooltip(a_tooltip);
		};
		changed |= ImGui::Checkbox(T(TKEY("style_simulate"), "Simulate"), &a_style.simulate);
		tooltip(T(TKEY("style_simulate_tooltip"), "Off, this hairstyle's strands follow its bones only. Very short hair is never simulated."));
		slider(T(TKEY("style_stiffness"), "Stiffness"), a_style.stiffness, L::kMaxStiffness, "%.1f",
			T(TKEY("style_stiffness_tooltip"), "How long a piece of hair stands out against gravity before it bends over, in units.\nLow is limp and silky; high is springy or coarse."));
		slider(T(TKEY("style_hold"), "Hold"), a_style.hold, L::kMaxHold, "%.2f",
			T(TKEY("style_hold_tooltip"), "How firmly hair lying on the head keeps its place, against 1. Hair tied into a bun,\na braid or a ponytail stays there whatever this is."));
		slider(T(TKEY("style_damping"), "Damping"), a_style.damping, L::kMaxDamping, "%.1f",
			T(TKEY("style_damping_tooltip"), "How fast swinging dies out. Low values swing and bounce longer; high values settle\nquickly."));
		slider(T(TKEY("style_inertia"), "Inertia"), a_style.inertia, 1.0f, "%.2f",
			T(TKEY("style_inertia_tooltip"), "Share of the head's movement the hair lags behind. 0 carries it along with the head;\n1 lets it swing out on every turn and step as real hair does."));
		slider(T(TKEY("style_cohesion"), "Cohesion"), a_style.cohesion, 1.0f, "%.2f",
			T(TKEY("style_cohesion_tooltip"), "How much hair styled side by side moves as one lock. 0 lets every strand swing on\nits own."));
		slider(T(TKEY("style_gravity"), "Gravity"), a_style.gravity, L::kMaxGravity, "%.2f",
			T(TKEY("style_gravity_tooltip"), "Against Earth's. The hairstyle rests in its own shape whatever this is; more pulls it\nback faster and lets it bounce less."));
		slider(T(TKEY("style_friction"), "Friction"), a_style.friction, L::kMaxFriction, "%.2f",
			T(TKEY("style_friction_tooltip"), "Against the head, the body and kept hair. High values let hair rest on a shoulder;\n0 lets it slide off."));
		slider(T(TKEY("style_air_drag"), "Air Drag"), a_style.airDrag, L::kMaxAirDrag, "%.2f",
			T(TKEY("style_air_drag_tooltip"), "How much the air holds hair back: streaming behind at a run, and the wind's grip."));
		slider(T(TKEY("style_wind"), "Wind Response"), a_style.windResponse, L::kMaxWindResponse, "%.2f",
			T(TKEY("style_wind_tooltip"), "How much the weather's wind moves this hairstyle."));

		ImGui::SeparatorText(T(TKEY("style_chain_motion"), "Hanging Braids"));
		slider(T(TKEY("style_braid_stiffness"), "Braid Stiffness"), a_style.braidStiffness, L::kMaxStiffness, "%.1f",
			T(TKEY("style_braid_stiffness_tooltip"), "Braids and ponytails hanging free swing as ropes. How long a piece of one stands out\nagainst gravity before it bends over, in units."));
		slider(T(TKEY("style_braid_damping"), "Braid Damping"), a_style.braidDamping, L::kMaxDamping, "%.1f",
			T(TKEY("style_braid_damping_tooltip"), "How fast a braid's swinging dies out."));
		slider(T(TKEY("style_braid_inertia"), "Braid Inertia"), a_style.braidInertia, 1.0f, "%.2f",
			T(TKEY("style_braid_inertia_tooltip"), "Share of the head's movement a braid lags behind."));
		slider(T(TKEY("style_braid_gravity"), "Braid Gravity"), a_style.braidGravity, L::kMaxGravity, "%.2f",
			T(TKEY("style_braid_gravity_tooltip"), "Against Earth's. More brings a braid back faster."));
		ImGui::TreePop();
	}

	if (ImGui::TreeNodeEx(T(TKEY("style_generation"), "Conversion"), ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::TextDisabled("%s", T(TKEY("style_generation_note"), "These rebuild the strands when a slider is released."));
		ImGui::SliderFloat(T(TKEY("style_scalp_density"), "Scalp Density"), &a_style.scalpDensity, L::kMinScalpDensity, L::kMaxScalpDensity, "%.0f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
		generationEdited();
		tooltip(T(TKEY("style_scalp_density_tooltip"), "Strands per square unit of scalp. Hair on the scalp grows from guides made from the\ncards, rooted evenly wherever a guide is near; more strands cover the head better and\ncost more to draw and simulate (at most 40,000)."));
		ImGui::SliderFloat(T(TKEY("style_guide_spacing"), "Guide Spacing"), &a_style.guideSpacing, L::kMinGuideSpacing, L::kMaxGuideSpacing, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_guide_spacing_tooltip"), "Units between the guides made from the cards. Each strand takes its shape from the\nguides nearest it, then keeps to the cards (Fill Volume, Follow Cards), so a few\nguides do; closer guides give each lock and layer a guide of its own."));
		ImGui::SliderFloat(T(TKEY("style_guide_distance"), "Reach from Guides"), &a_style.maxGuideDistance, L::kMinGuideDistance, L::kMaxGuideDistance, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_guide_distance_tooltip"), "Hair grows only this far, in units, from a guide's root, thinning out over the last\nquarter. Lower keeps the hairline tighter; higher fills gaps between the cards."));
		ImGui::SliderFloat(T(TKEY("style_fill_volume"), "Fill Volume"), &a_style.fillVolume, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_fill_volume_tooltip"), "Hair near the scalp rises into the volume the cards show (up to the outermost card),\neach strand to a depth of its own: lift at a parting, the hair's thickness over the head.\n0 leaves it as the guides lie."));
		ImGui::SliderFloat(T(TKEY("style_follow_cards"), "Follow Cards"), &a_style.followCards, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_follow_cards_tooltip"), "How far strands are drawn onto the painted cards near them (within 2 units, less the\nfurther), so the hair keeps the cards' locks and shape. 0 leaves it as the guides lie."));
		ImGui::SliderFloat(T(TKEY("style_length_variation"), "Length Variation"), &a_style.lengthVariation, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_length_variation_tooltip"), "Strands end up to this share shorter than their guides, at random."));
		ImGui::SliderFloat(T(TKEY("style_density"), "Tail Density"), &a_style.density, L::kMinDensity, L::kMaxDensity, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_density_tooltip"), "Hair growing from a ponytail's tie or a braid's end: strands per unit of card width.\nWith roots over the whole surface (short hair), every strand."));
		ImGui::SliderFloat(T(TKEY("style_segment_length"), "Segment Length"), &a_style.segmentLength, L::kMinSegmentLength, L::kMaxSegmentLength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_segment_length_tooltip"), "Spacing of the points that follow the hair's bones and shape. Shorter follows\ntight bends better and costs more."));
		ImGui::SliderFloat(T(TKEY("style_length_scale"), "Length"), &a_style.lengthScale, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_length_scale_tooltip"), "Fraction of the card length the strands keep."));
		ImGui::SliderFloat(T(TKEY("style_coverage"), "Texture Coverage"), &a_style.coverageThreshold, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_coverage_tooltip"), "Strands only grow where the hair texture's alpha is at least this, so they end where\nthe painted hair ends and skip the transparent parts of the cards. Lower keeps\nfainter wisps; 0 ignores the texture and fills the whole cards."));
		ImGui::SliderFloat(T(TKEY("style_volume"), "Volume"), &a_style.volume, 0.0f, L::kMaxVolume, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_volume_tooltip"), "Hair growing from a ponytail's tie or a braid's end: how far strands lift off the cards\ntowards their tips, in units."));
		ImGui::SliderFloat(T(TKEY("style_layer_jitter"), "Layering"), &a_style.layerJitter, 0.0f, L::kMaxVolume, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_layer_jitter_tooltip"), "Hair growing from a ponytail's tie or a braid's end: random lift of whole strands off\nthe cards, in units, for depth."));
		ImGui::SliderFloat(T(TKEY("style_clump_strength"), "Clumping"), &a_style.clumpStrength, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_clump_strength_tooltip"), "How tightly neighbouring strands gather into locks towards their tips.\nHigh values also make curls spiral together as ringlets."));
		ImGui::SliderFloat(T(TKEY("style_clump_size"), "Clump Size"), &a_style.clumpSize, 0.1f, L::kMaxClumpSize, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_clump_size_tooltip"), "Units between the centres of the locks strands gather into. Also the width of card\neach line traced along the cards stands for (tails: their strands spread across it)."));
		ImGui::SliderFloat(T(TKEY("style_clump_twist"), "Twist"), &a_style.clumpTwist, -L::kMaxTwist, L::kMaxTwist, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_clump_twist_tooltip"), "Turns per unit that strands twist around their lock (twists, locs, braids)."));
		ImGui::SliderFloat(T(TKEY("style_sub_clump_strength"), "Sub-clumping"), &a_style.subClumpStrength, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_sub_clump_strength_tooltip"), "How tightly strands within a lock gather into smaller locks towards their tips."));
		ImGui::SliderFloat(T(TKEY("style_sub_clump_size"), "Sub-clump Size"), &a_style.subClumpSize, 0.1f, L::kMaxClumpSize, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_sub_clump_size_tooltip"), "Units between the centres of the smaller locks within a lock."));

		if (EnumCombo(T(TKEY("style_seeding"), "Strand Roots"), a_style.seeding, { T(TKEY("seeding_auto"), "Auto"), T(TKEY("seeding_roots"), "Scalp"), T(TKEY("seeding_area"), "Whole surface (short hair)") }))
			changed = o_regenerate = true;
		tooltip(T(TKEY("style_seeding_tooltip"), "Scalp: every strand grows from the scalp, or from a ponytail's tie or a braid's end.\nCards that start away from it (lower layers) continue the hair they lie on; pieces\nfar from any hair from the head stay cards.\nWhole surface: short strands scattered over the cards near the scalp, for buzz\ncuts and fuzz.\nAuto picks the surface when the traced strands come out very short."));
		ImGui::SliderFloat(T(TKEY("style_short_length"), "Short Hair Length"), &a_style.shortLength, 0.1f, L::kMaxShortLength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		generationEdited();
		tooltip(T(TKEY("style_short_length_tooltip"), "Strand length, in units, when roots cover the whole surface."));
		if (EnumCombo(T(TKEY("style_flow"), "Flow Direction"), a_style.flowAxis, { T(TKEY("flow_auto"), "Auto"), "V", "-V", "U", "-U" }))
			changed = o_regenerate = true;
		tooltip(T(TKEY("style_flow_tooltip"), "Which texture direction runs from root to tip. Auto follows the hair's flow map\n(the one Hair Specular uses) where it has one, elsewhere the way the strands are\npainted in each part of the texture, turned to run away from the head.\nChange it if strands grow across the cards or from the tips."));

		int seed = static_cast<int>(a_style.seed);
		if (ImGui::InputInt(T(TKEY("style_seed"), "Random Seed"), &seed))
			a_style.seed = static_cast<uint32_t>(std::max(seed, 0));
		generationEdited();
		tooltip(T(TKEY("style_seed_tooltip"), "Another seed gives another, equally likely, placement of the strands."));

		if (ImGui::Checkbox(T(TKEY("style_keep_woven"), "Keep Braids and Ties as Cards"), &a_style.keepWoven))
			changed = o_regenerate = true;
		tooltip(T(TKEY("style_keep_woven_tooltip"), "Finds the parts that are not loose hair and keeps their cards: braids and twists, a\nponytail's tie and the hair pulled tight into it, buns. Braids hanging free swing on\nchains of their own; hair below a tie or a braid's end grows strands from there.\nOff, everything becomes strands."));
		{
			auto _ = Util::DisableGuard(!a_style.keepWoven || a_style.look != HairLook::Generated);
			if (ImGui::Checkbox(T(TKEY("style_keep_flat"), "Keep Flat Hair as Cards"), &a_style.keepFlat))
				changed = o_regenerate = true;
			tooltip(T(TKEY("style_keep_flat_tooltip"), "With generated strands, also keeps the cards of hair lying flat on the head: cornrows,\nslicked back hair, the short hair along the forehead. Only what hangs loose becomes\nstrands. Auto always does this."));
		}

		// UV rectangle lists: triangles kept as cards, and triangles kept as cards on a chain.
		const auto rectangles = [&](const char* a_id, const char* a_label, const char* a_tooltip, std::vector<UVRect>& io_rects) {
			ImGui::PushID(a_id);
			ImGui::TextUnformatted(a_label);
			tooltip(a_tooltip);
			for (size_t i = 0; i < io_rects.size(); ++i) {
				ImGui::PushID(static_cast<int>(i));
				auto& rect = io_rects[i];
				float values[4] = { rect.minU, rect.minV, rect.maxU, rect.maxV };
				if (ImGui::DragFloat4("##rect", values, 0.005f, -2.0f, 3.0f, "%.3f"))
					rect = { values[0], values[1], values[2], values[3] };
				generationEdited();
				ImGui::SameLine();
				if (ImGui::Button(T(TKEY("style_exclude_remove"), "Remove"))) {
					io_rects.erase(io_rects.begin() + i);
					changed = o_regenerate = true;
					ImGui::PopID();
					break;
				}
				ImGui::PopID();
			}
			if (io_rects.size() < L::kMaxExcludeRects && ImGui::Button(T(TKEY("style_exclude_add"), "Add Rectangle"))) {
				io_rects.push_back({ 0.0f, 0.0f, 0.1f, 0.1f });
				changed = o_regenerate = true;
			}
			ImGui::PopID();
		};
		rectangles("exclude", T(TKEY("style_exclude"), "Keep as cards (UV rectangles):"),
			T(TKEY("style_exclude_tooltip"), "Triangles whose texture coordinates fall inside a rectangle keep their cards and\nget no strands: scalp caps, hairlines, ribbons, beads. Values: min U, min V, max U, max V."), a_style.excludeUV);
		rectangles("chain", T(TKEY("style_chain_uv"), "Keep as swinging cards (UV rectangles):"),
			T(TKEY("style_chain_uv_tooltip"), "Triangles whose texture coordinates fall inside a rectangle keep their cards and\nswing on a chain, as a braid hanging free does: for a braid, tail or charm the\nconversion did not find. Values: min U, min V, max U, max V."), a_style.chainUV);
		ImGui::TreePop();
	}

	if (changed)
		Sanitize(a_style);
	return changed;
}

void HairStrands::DrawEditor()
{
	if (!renderer)
		return;

	ImGui::TextWrapped("%s", T(TKEY("editor_help"), "Pick a hairstyle in view to tune how it converts. Changes show at once on every character wearing it; Save writes them to the style files, where they replace automatic conversion for that hairstyle."));
	if (ImGui::Button(T(TKEY("reload_styles"), "Reload Style Files"))) {
		library.Reload();
		editorKey.reset();
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(T(TKEY("reload_styles_tooltip"), "Style files are read from:\n%s"), Strands::StyleLibrary::GetDirectory().string().c_str());
	}
	ImGui::SameLine();
	ImGui::TextDisabled(T(TKEY("style_entries"), "%u authored styles"), static_cast<uint>(library.GetEntryCount()));

	const auto hair = renderer->GetInstances();
	if (hair.empty()) {
		ImGui::TextDisabled("%s", T(TKEY("editor_no_hair"), "No hair in view."));
		return;
	}

	const Strands::InstanceView* selected = nullptr;
	if (editorKey) {
		for (const auto& view : hair) {
			if (view.key == *editorKey)
				selected = &view;
		}
		// After Revert or Delete, pick up the style the hair resolves to now.
		if (editorReload && selected && !selected->edited) {
			editorStyle = selected->style;
			editorReload = false;
		}
	}
	if (ImGui::BeginTable("##HairStrandsHair", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
		ImGui::TableSetupColumn(T(TKEY("column_hair"), "Hair"));
		ImGui::TableSetupColumn(T(TKEY("column_style"), "Style"));
		ImGui::TableSetupColumn(T(TKEY("column_status"), "Status"));
		ImGui::TableSetupColumn(T(TKEY("column_strands"), "Strands"));
		ImGui::TableHeadersRow();
		for (const auto& view : hair) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			const bool isSelected = editorKey && *editorKey == view.key;
			std::string label = HairName(view.key);
			if (view.isPlayer)
				label += std::format(" ({})", T(TKEY("player"), "player"));
			label += "##" + view.key.ToString();
			if (ImGui::Selectable(label.c_str(), isSelected, ImGuiSelectableFlags_SpanAllColumns)) {
				editorKey = view.key;
				editorStyle = renderer->GetStyleOverride(view.key).value_or(view.style);
				editorReload = false;
				selected = &view;
			}
			ImGui::TableNextColumn();
			if (view.edited)
				ImGui::TextUnformatted(T(TKEY("style_source_edited"), "Edited (unsaved)"));
			else if (view.authored)
				ImGui::TextUnformatted(view.source.c_str());
			else
				ImGui::TextUnformatted(T(TKEY("style_source_auto"), "Automatic"));
			ImGui::TableNextColumn();
			using Status = Strands::InstanceView::Status;
			switch (view.status) {
			case Status::Cards:
				ImGui::TextUnformatted(view.disabledByStyle ? T(TKEY("status_disabled"), "Cards (style off)") : T(TKEY("status_cards"), "Cards"));
				break;
			case Status::Waiting:
			case Status::Generating:
				ImGui::TextUnformatted(T(TKEY("status_generating"), "Generating"));
				break;
			case Status::Ready:
				ImGui::TextUnformatted(!view.drawn ? T(TKEY("status_ready"), "Ready (not drawn)") : !view.carried ? T(TKEY("status_generated"), "Generated strands") :
																								view.locks        ? T(TKEY("status_drawn"), "Strands") :
																													T(TKEY("status_carried"), "Moving cards"));
				break;
			case Status::Failed:
				ImGui::TextUnformatted(T(TKEY("status_failed"), "Failed"));
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::Text("%s", view.error.c_str());
				break;
			}
			ImGui::TableNextColumn();
			if (view.strands && view.carried)
				ImGui::Text("%u x %u", view.strands, view.pointsPerStrand);
			else if (view.strands)
				ImGui::Text("%u / %u x %u", view.activeStrands, view.strands, view.pointsPerStrand);
		}
		ImGui::EndTable();
	}

	if (!editorKey)
		return;

	ImGui::SeparatorText(HairName(*editorKey).c_str());
	ImGui::TextDisabled("%s", editorKey->ToString().c_str());
	if (!selected)
		ImGui::TextDisabled("%s", T(TKEY("editor_not_in_view"), "This hairstyle is not in view; edits apply when it is."));

	bool regenerate = false;
	if (DrawStyleFields(editorStyle, regenerate))
		renderer->SetStyleOverride(*editorKey, editorStyle);

	ImGui::Spacing();
	if (ImGui::Button(T(TKEY("style_save"), "Save"))) {
		if (library.SaveUserStyle(*editorKey, editorStyle))
			renderer->SetStyleOverride(*editorKey, std::nullopt);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(T(TKEY("style_save_tooltip"), "Writes this style for this exact hairstyle to\n%s"), Strands::StyleLibrary::GetUserFile().string().c_str());
	}
	ImGui::SameLine();
	if (ImGui::Button(T(TKEY("style_revert"), "Revert"))) {
		renderer->SetStyleOverride(*editorKey, std::nullopt);
		editorReload = true;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("style_revert_tooltip"), "Discards unsaved changes."));
	}
	ImGui::SameLine();
	if (ImGui::Button(T(TKEY("style_delete"), "Delete Saved Style"))) {
		library.RemoveUserStyle(*editorKey);
		renderer->SetStyleOverride(*editorKey, std::nullopt);
		editorReload = true;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("style_delete_tooltip"), "Removes this hairstyle's entry from the in-game editor's style file. Styles\nshipped in other style files are not touched."));
	}
}

void HairStrands::SaveSettings(json& o_json)
{
	o_json = settings;
}

void HairStrands::LoadSettings(json& o_json)
{
	settings = o_json;
	// Before 0-14-0, physics was an on/off "Physics" switch; on was today's Advanced.
	if (o_json.is_object() && !o_json.contains("PhysicsMode") && o_json.contains("Physics") && o_json["Physics"].is_boolean())
		settings.PhysicsMode = o_json["Physics"].get<bool>() ? kPhysicsAdvanced : kPhysicsOff;
	settings.PhysicsMode = std::min(settings.PhysicsMode, kPhysicsAdvanced);
	// Before 0-22-0 strands could be kept to the player.
	if (o_json.is_object() && !o_json.contains("OtherLook") && o_json.value("PlayerOnly", false))
		settings.FollowerLook = settings.OtherLook = static_cast<uint>(Strands::ActorLook::Game);
	for (uint* look : { &settings.PlayerLook, &settings.FollowerLook, &settings.OtherLook })
		*look = std::min(*look, static_cast<uint>(Strands::ActorLook::Count) - 1);
	settings.StrandDistance = std::clamp(settings.StrandDistance, 0.0f, kMaxLodDistance);
	settings.LockPixels = std::clamp(settings.LockPixels, kMinLockPixels, kMaxLockPixels);
	settings.MaxActors = std::clamp(settings.MaxActors, 1u, kMaxActorsLimit);
	settings.DensityScale = std::clamp(settings.DensityScale, kMinDensityScale, 1.0f);
	settings.LodEnd = std::clamp(settings.LodEnd, 0.0f, kMaxLodDistance);
	settings.LodStart = std::clamp(settings.LodStart, 0.0f, settings.LodEnd);
	settings.MinStrandFraction = std::clamp(settings.MinStrandFraction, 0.01f, 1.0f);
	settings.MinPixelWidth = std::clamp(settings.MinPixelWidth, kMinPixelWidthLimit, kMaxPixelWidthLimit);
	settings.MaxWidthScale = std::clamp(settings.MaxWidthScale, 1.0f, kMaxWidthScaleLimit);
	settings.MaxSubdivisions = std::clamp(settings.MaxSubdivisions, 1u, kMaxSubdivisionsLimit);
	settings.MaxStrandsPerFrame = std::clamp(settings.MaxStrandsPerFrame, kMinStrandBudget, kMaxStrandBudget);
	settings.PhysicsDistance = std::clamp(settings.PhysicsDistance, 0.0f, kMaxPhysicsDistance);
	settings.PhysicsBones = std::clamp(settings.PhysicsBones, 0.0f, 1.0f);
	settings.WindStrength = std::clamp(settings.WindStrength, 0.0f, kMaxWindStrength);
	// Before 0-24-0 one multiplier scaled the stray hairs.
	if (o_json.is_object() && !o_json.contains("AutoScales") && o_json.contains("FlyawayScale") && o_json["FlyawayScale"].is_number())
		settings.AutoScales.flyaways = settings.AutoScales.frizz = o_json["FlyawayScale"].get<float>();
	{
		auto& scales = settings.AutoScales;
		for (float* scale : { &scales.fullness, &scales.spread, &scales.flyaways, &scales.frizz, &scales.width, &scales.curl, &scales.stiffness, &scales.hold, &scales.cohesion, &scales.damping, &scales.inertia, &scales.gravity, &scales.friction, &scales.airDrag, &scales.windResponse, &scales.braidStiffness, &scales.braidDamping, &scales.braidInertia })
			*scale = std::clamp(*scale, 0.0f, kMaxAutoScale);
	}
	settings.Prepare = std::min(settings.Prepare, kPrepareAll);
	settings.CacheLimit = std::clamp(settings.CacheLimit, kMinCacheLimit, kMaxCacheLimit);
	if (renderer) {
		renderer->InvalidateStyles();
		if (!settings.Enable)
			renderer->Reset();
	}
}

void HairStrands::RestoreDefaultSettings()
{
	settings = {};
	if (renderer)
		renderer->InvalidateStyles();
}

#undef I18N_KEY_PREFIX
