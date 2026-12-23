#pragma once

#include "Feature.h"
#include "FeatureCategories.h"
#include "Features/HairStrands/AssetCache.h"
#include "Features/HairStrands/Preparation.h"
#include "Features/HairStrands/StrandRenderer.h"
#include "Features/HairStrands/StrandStyle.h"

/**
 * @brief Converts hair card meshes into rendered hair strands.
 *
 * Strands are generated from each hair mesh's texture flow (automatically, or from an
 * authored style), skinned on the GPU with the hair's own bones, and drawn inside the
 * hair's lighting pass with a strand variant of the hair's own Lighting shader, in place of
 * the hair's cards; the cards remain the fallback past the strand distance and budget.
 * See docs/development/hair-strands.md.
 */
struct HairStrands : Feature
{
	struct Settings
	{
		bool Enable = true;
		bool AutoConvert = true;
		// Strands::ActorLook of each Strands::ActorGroup's hair.
		uint PlayerLook = 4;
		uint FollowerLook = 4;
		uint OtherLook = 4;
		float StrandDistance = 1050.0f;  // units, as all distances: past this, hair that is not the player's is drawn as cards
		float LockPixels = 1.5f;         // the finest locks are given up for wider ones where they would be narrower than this
		uint MaxActors = 16;
		float DensityScale = 1.0f;
		float LodStart = 140.0f;
		float LodEnd = 2800.0f;
		float MinStrandFraction = 0.15f;
		float MinPixelWidth = 0.8f;
		float MaxWidthScale = 4.0f;
		uint MaxSubdivisions = 4;
		uint MaxStrandsPerFrame = 200000;
		uint PhysicsMode = 2;  // 0 off, 1 simple (bone capsules for the body), 2 advanced (what the character wears)
		float PhysicsDistance = 1750.0f;
		float PhysicsBones = 0.0f;  // how much the bones a physics mod gives hair move it
		float WindStrength = 1.0f;
		bool BodyCollision = true;
		bool CardCollision = true;
		bool Cache = true;
		uint Prepare = 1;                 // ahead of time: 0 nothing, 1 the hair characters have, 2 all hair
		uint CacheLimit = 4096;           // MB on disk
		Strands::StyleScales AutoScales;  // of hair converted without a style of its own
	};

	virtual inline std::string GetName() override { return "Hair Strands"; }
	virtual std::string GetDisplayName() override { return T("feature.hair_strands.name", "Hair Strands"); }
	virtual inline std::string GetShortName() override { return "HairStrands"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kCharacters; }

	/** @brief Returns a description and list of key features for the UI summary. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.hair_strands.description", "Makes hair move: simulated strands carry each hairstyle's own cards, or are drawn in their place."),
			{ T("feature.hair_strands.key_feature_1", "Automatic conversion that keeps each hairstyle as its artist made it: loose hair swings, buns and ties hold, braids swing whole"),
				T("feature.hair_strands.key_feature_2", "Straight, wavy, curly, coily and locs presets, tuned per hairstyle"),
				T("feature.hair_strands.key_feature_3", "In-game hairstyle editor; authored styles can replace automatic conversion"),
				T("feature.hair_strands.key_feature_4", "Follows the hair's bones and physics, and uses every hair lighting feature"),
				T("feature.hair_strands.key_feature_6", "Strand physics that keeps each hairstyle's shape: gravity, inertia, wind and body collision, guided by SMP hair physics where present"),
				T("feature.hair_strands.key_feature_5", "Strands, moving cards or the game's own hair, chosen for the player, followers and everyone else, and by distance") } };
	}

	/** @brief Installs the Lighting and Utility shader SetupGeometry/RestoreGeometry hooks and loads the style files. */
	virtual void PostPostLoad() override;
	/** @brief Starts converting hair ahead of time, in the background. */
	virtual void DataLoaded() override;
	/** @brief Starts the frame: finishes generation jobs, evicts unused hair, assigns the budget. */
	virtual void Prepass() override;
	/** @brief Drops the compiled strand shaders so edited HLSL recompiles. */
	virtual void ClearShaderCache() override;

	/** @brief Draws the settings and the hairstyle editor. */
	virtual void DrawSettings() override;
	/** @brief Serializes Hair Strands settings. */
	virtual void SaveSettings(json& o_json) override;
	/** @brief Loads Hair Strands settings and clamps them to the UI ranges. */
	virtual void LoadSettings(json& o_json) override;
	/** @brief Restores default Hair Strands settings. */
	virtual void RestoreDefaultSettings() override;

	Settings settings;

private:
	struct Hooks
	{
		struct BSLightingShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSLightingShader_RestoreGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSUtilityShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSUtilityShader_RestoreGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSEffectShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSEffectShader_RestoreGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};
	};

	Strands::RenderSettings MakeRenderSettings() const;
	/** @brief Draws the multipliers of the styles made automatically. */
	void DrawAutomaticSettings();
	void DrawPerformanceSettings();
	void DrawPhysicsSettings();
	void DrawCacheSettings();
	void DrawStatistics();
	void DrawEditor();
	/** @brief Draws the style fields; returns true if a field changed, and whether it needs regeneration. */
	bool DrawStyleFields(Strands::StrandStyle& a_style, bool& o_regenerate);

	/**
	 * @brief Starts a preparation run over the hair Settings::Prepare asks for, once the game's data is loaded.
	 * With a run still going, tells it to stop and starts anew when it has (WatchPreparation).
	 */
	void StartPreparation();
	/** @brief Tells a run to end, and none to follow it. */
	void StopPreparation();
	/** @brief Reports a preparation run's start and end, and starts the one waiting for it to end. Once per frame. */
	void WatchPreparation();

	Strands::StyleLibrary library;
	Strands::AssetCache cache{ Strands::AssetCache::DefaultDirectory() };
	std::unique_ptr<Strands::StrandRenderer> renderer;
	std::unique_ptr<Strands::Preparation> preparation;  // after what it uses, so its workers end first
	bool dataLoaded = false;
	bool preparing = false;         // a run is being watched
	bool preparationShown = false;  // and the player was told of it
	bool preparationWaits = false;  // another is to start when it ends
	Strands::AssetCache::Usage cacheUsage;
	double cacheMeasured = -1.0;  // ImGui time of cacheUsage
	bool hooksInstalled = false;

	// Hairstyle editor.
	std::optional<Strands::HairKey> editorKey;
	Strands::StrandStyle editorStyle;
	bool editorReload = false;  // reload editorStyle once the hair re-resolves its style
};
