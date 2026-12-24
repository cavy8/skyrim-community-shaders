#pragma once

#include <filesystem>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

/**
 * Hair strand styles: how a hair mesh is turned into strands and how those strands look.
 *
 * A style is resolved in three layers: the preset's defaults, then every field an authored
 * style entry sets explicitly, then (in-game editor only) unsaved edits. Fields are split
 * into generation fields, which rebuild the strand asset when they change, and render
 * fields, which the vertex shader applies every frame and so update instantly.
 */
namespace Strands
{
	/** @brief Hair texture presets. Auto picks one from the hair's names, else Straight. */
	enum class HairPreset : uint32_t
	{
		Auto,
		Straight,
		Wavy,
		Curly,
		Coily,  // tight type-4 coils: afro-textured hair
		Locs,   // rope-like clumps: locs, braids, twists
		Count
	};

	/** @brief What a hairstyle is drawn as on those it is left to (ActorLook::Auto). */
	enum class HairLook : uint32_t
	{
		Auto,       // Strands or Generated, whichever suits the hair (ChooseLook)
		Cards,      // the hair's own cards alone, moved by simulated strands
		Strands,    // the cards cut into locks, over strands of their own
		Generated,  // ribbons generated along the cards, in place of them; braids, ties and buns stay cards
		Count
	};

	/** @brief Where strands start. Auto uses Roots, and Area for very short hair. */
	enum class SeedMode : uint32_t
	{
		Auto,
		Roots,  // along the card edges the hair flows out of
		Area,   // scattered over the surface, each a short strand (buzz cuts, fuzz)
		Count
	};

	/** @brief Which texture direction runs from root to tip. Auto follows the flow map, else the way each atlas strip's strands are painted, oriented away from the head. */
	enum class FlowAxis : uint32_t
	{
		Auto,
		V,
		NegV,
		U,
		NegU,
		Count
	};

	/** @brief A UV rectangle of the hair texture: its triangles are left as cards, or hang on a chain. */
	struct UVRect
	{
		float minU = 0.0f;
		float minV = 0.0f;
		float maxU = 0.0f;
		float maxV = 0.0f;

		bool Contains(float u, float v) const { return u >= minU && u <= maxU && v >= minV && v <= maxV; }
		bool operator==(const UVRect&) const = default;
	};

	/** @brief Every authored parameter of a hairstyle. Units are Skyrim units (about 1.4 cm). */
	struct StrandStyle
	{
		bool enabled = true;
		HairPreset preset = HairPreset::Auto;

		// Generation: changing any of these rebuilds the strand asset.
		HairLook look = HairLook::Auto;
		SeedMode seeding = SeedMode::Auto;
		FlowAxis flowAxis = FlowAxis::Auto;
		float density = 20.0f;        // tied hair (a ponytail's tail): strands per unit of card width (Area: per square unit x 4)
		float segmentLength = 1.0f;   // control-point spacing
		float lengthScale = 1.0f;     // fraction of the traced length kept
		float volume = 0.15f;         // lift off the card surface towards the tip
		float layerJitter = 0.12f;    // random root offset along the normal, for depth
		float clumpStrength = 0.25f;  // pull towards the clump centre towards the tip
		float clumpSize = 1.5f;       // units between clump centres; also the card width each line traced along the cards stands for
		float clumpTwist = 0.0f;      // turns per unit around the clump centre (locs, twists)
		// Hair rooted on the scalp grows from guides made from the cards, as one field
		// (CardsToStrands::GroomSettings).
		float scalpDensity = 30.0f;      // strands per square unit of scalp, matching GroomSettings
		float guideSpacing = 2.0f;       // units between the guides made from the cards
		float maxGuideDistance = 2.0f;   // hair grows only this near a guide's root
		float fillVolume = 1.0f;         // 0 to 1: hair near the scalp lifted into the volume the cards show
		float followCards = 1.0f;        // 0 to 1: how far strands are drawn onto the painted cards near them
		float subClumpSize = 0.35f;      // units between sub-clump centres within a clump
		float subClumpStrength = 0.0f;   // pull towards the sub-clump centre towards the tip
		float lengthVariation = 0.15f;   // strands end up to this share short
		float shortLength = 1.2f;        // strand length when seeding by area
		float coverageThreshold = 0.3f;  // card texture alpha below this has no hair (0: ignore the texture)
		uint32_t seed = 1;
		std::vector<UVRect> excludeUV;  // triangles kept as cards (scalp caps, hairlines, ribbons, beads)
		// Hair that is not loose stays cards: braids, twists, ties, buns and the hair gathered into
		// them. Braids hanging free swing on chains of their own.
		bool keepWoven = true;
		bool keepFlat = false;        // generated strands: hair lying flat on the head (cornrows, slicked back) keeps its cards too; Auto always does
		std::vector<UVRect> chainUV;  // triangles kept as cards that hang on a chain
		// A .skhair file (the Skyrim Hair Designer's export), relative to Data: the hair is loaded
		// from it rather than converted, and the generation fields above are ignored. Hair the file
		// does not cover keeps its cards; a file that no longer fits the mesh is ignored (logged).
		// A hair with no style entry uses the .skhair beside its nif (hair.nif -> hair.skhair).
		std::string asset;

		// Render: the vertex shader applies these every frame.
		float rootWidth = 0.06f;
		float tipWidth = 0.015f;
		float waveAmplitude = 0.0f;
		float waveLength = 4.0f;
		float curlRadius = 0.0f;
		float curlLength = 1.5f;  // length of one curl turn
		float curlStart = 0.1f;   // fraction of the strand before curls reach full radius
		float frizz = 0.02f;
		float flyaways = 0.01f;  // fraction of strands that stray from the style
		// Cards cut into locks (CutLocks).
		float fullness = 1.0f;  // scales how many strands there are under the cards, and past 1 how thick they are; 0: none
		float spread = 1.0f;    // how far the cards give way to them as the hair moves; 0: not at all

		// Motion: CardsToStrands::StrandMotion, which the simulation reads every frame.
		bool simulate = true;
		float gravity = 1.0f;       // share of Earth's
		float stiffness = 4.0f;     // units: how long a piece stands out against gravity before it bends over
		float hold = 0.8f;          // how firmly hair on the head keeps its place
		float damping = 2.5f;       // 1/s: how fast motion relative to the head dies out
		float airDrag = 0.8f;       // 1/s: how fast it takes on the air's speed
		float cohesion = 0.3f;      // 0 to 1: how much hair styled side by side moves as one
		float friction = 0.5f;      // against the head, the body and kept hair
		float inertia = 0.75f;      // 0 to 1: share of the head's accelerations and turns it lags behind
		float windResponse = 1.0f;  // how much the weather's wind moves the hair

		// Motion of braids hanging on chains (CardsToStrands::ChainSettings), in the same units.
		float braidGravity = 1.0f;
		float braidStiffness = 9.0f;
		float braidDamping = 3.0f;
		float braidInertia = 0.5f;

		bool operator==(const StrandStyle&) const = default;

		/** @brief True if a change from this style to another requires regenerating the asset. */
		bool GenerationDiffers(const StrandStyle& a_other) const;
		/** @brief Hash of the generation fields and the asset file's name and write time (the part of the asset cache key a style owns). */
		uint64_t GenerationHash() const;
	};

	/** @brief Ranges every style is clamped to on load, shared with the editor's sliders. */
	namespace StyleLimits
	{
		inline constexpr float kMinDensity = 1.0f;
		inline constexpr float kMaxDensity = 60.0f;
		inline constexpr float kMinSegmentLength = 0.25f;
		inline constexpr float kMaxSegmentLength = 4.0f;
		inline constexpr float kMaxVolume = 3.0f;
		inline constexpr float kMaxClumpSize = 6.0f;
		inline constexpr float kMinScalpDensity = 4.0f;
		inline constexpr float kMaxScalpDensity = 200.0f;
		inline constexpr float kMinGuideSpacing = 0.5f;
		inline constexpr float kMaxGuideSpacing = 4.0f;
		inline constexpr float kMinGuideDistance = 0.5f;
		inline constexpr float kMaxGuideDistance = 6.0f;
		inline constexpr float kMaxTwist = 2.0f;
		inline constexpr float kMaxShortLength = 6.0f;
		inline constexpr float kMinWidth = 0.005f;
		inline constexpr float kMaxWidth = 0.5f;
		inline constexpr float kMaxWaveAmplitude = 2.0f;
		inline constexpr float kMinPeriod = 0.2f;
		inline constexpr float kMaxPeriod = 20.0f;
		inline constexpr float kMaxCurlRadius = 1.5f;
		inline constexpr float kMaxFullness = 2.0f;
		inline constexpr float kMaxSpread = 3.0f;
		inline constexpr float kMaxGravity = 2.0f;
		inline constexpr float kMaxStiffness = 40.0f;
		inline constexpr float kMaxHold = 10.0f;
		inline constexpr float kMaxDamping = 20.0f;
		inline constexpr float kMaxAirDrag = 5.0f;
		inline constexpr float kMaxFriction = 2.0f;
		inline constexpr float kMaxWindResponse = 3.0f;
		inline constexpr size_t kMaxExcludeRects = 32;
	}

	/** @brief Clamps every field to StyleLimits so a malformed style file cannot break generation. */
	void Sanitize(StrandStyle& a_style);

	/** @brief What the fields of the same names of every automatic style are multiplied by. None is a generation field, so a change shows at once. */
	struct StyleScales
	{
		float fullness = 1.0f;
		float spread = 1.0f;
		float flyaways = 1.0f;
		float frizz = 1.0f;
		float width = 1.0f;  // rootWidth and tipWidth
		float curl = 1.0f;   // waveAmplitude and curlRadius
		float stiffness = 1.0f;
		float hold = 1.0f;
		float cohesion = 1.0f;
		float damping = 1.0f;
		float inertia = 1.0f;
		float gravity = 1.0f;
		float friction = 1.0f;
		float airDrag = 1.0f;
		float windResponse = 1.0f;
		float braidStiffness = 1.0f;
		float braidDamping = 1.0f;
		float braidInertia = 1.0f;

		bool operator==(const StyleScales&) const = default;
	};

	/** @brief Multiplies a style by a_scales and clamps it to StyleLimits. */
	void ScaleStyle(StrandStyle& io_style, const StyleScales& a_scales);

	/** @brief Returns the defaults of a preset (Auto returns Straight's). */
	StrandStyle MakePresetStyle(HairPreset a_preset);

	/**
	 * @brief Gives a style the waves or curls its cards are painted with (CardsToStrands::PaintedCurl),
	 * and the motion of hair that wavy or curly, scaled as the style already is. Leaves every generation field as it is.
	 */
	void ApplyPaintedCurl(StrandStyle& io_style, float a_amplitude, float a_length, bool a_coiled, const StyleScales& a_scales);

	/** @brief Guesses a preset from the hair's editor ID, model path and shape name. */
	HairPreset GuessPreset(std::string_view a_headPart, std::string_view a_model, std::string_view a_shape);

	std::string_view PresetName(HairPreset a_preset);

	/** @brief True for the name of a mesh that is not seen: a physics proxy. */
	bool IsProxyName(std::string_view a_name);
	/** @brief True for the name of something worn on hair: a clip, a bead. */
	bool IsOrnamentName(std::string_view a_name);
	/** @brief True for the name of braids or locs: hair, but not loose strands. */
	bool IsWovenName(std::string_view a_name);

	/** @brief Writes every field of a style (the in-game editor saves fully resolved styles). */
	void StyleToJson(const StrandStyle& a_style, json& o_json);
	/**
	 * @brief Resolves a style entry: the preset's defaults, then every field the entry sets.
	 * @param a_json      The style entry.
	 * @param a_autoPreset Preset used when the entry's preset is Auto (or absent).
	 */
	StrandStyle StyleFromJson(const json& a_json, HairPreset a_autoPreset);

	/** @brief Identifies one hair shape: which head part, model and shape it comes from. */
	struct HairKey
	{
		std::string headPart;  // editor ID of the hair or facial-hair head part, empty for wigs
		std::string model;     // lowercase model path relative to Meshes, empty when unknown
		std::string shape;     // the geometry's node name
		uint32_t vertexCount = 0;
		uint32_t triangleCount = 0;

		bool operator==(const HairKey&) const = default;
		std::string ToString() const;
	};

	/** @brief One authored entry: which hair it applies to and its raw style JSON. */
	struct StyleEntry
	{
		std::string matchHeadPart;
		std::string matchModel;
		std::string matchShape;
		json style;
		std::string sourceFile;
		size_t order = 0;  // load order; later entries win ties

		/** @brief Number of match fields set, or -1 if the entry does not match a_key. */
		int Specificity(const HairKey& a_key) const;
	};

	/** @brief The style a hair resolves to, and where it comes from. */
	struct ResolvedStyle
	{
		StrandStyle style;
		bool authored = false;  // from a style entry or an asset file, not automatic
		std::string source;     // the style or asset file
	};

	/**
	 * Loads authored styles from Data/SKSE/Plugins/CommunityShaders/HairStrands/*.json and
	 * answers which style applies to a hair shape. Files load in name order and UserStyles.json
	 * (the in-game editor's file) last, so the editor's saves win ties.
	 *
	 * File format:
	 * @code
	 * { "version": 1, "styles": [
	 *     { "match": { "headPart": "HairFemaleNord01", "model": "...\\hair.nif", "shape": "Hair" },
	 *       "preset": "curly", "mode": "replace", "curlRadius": 0.3 } ] }
	 * @endcode
	 * Every match field is optional (case-insensitive, all given fields must match); the most
	 * specific matching entry wins. `"enabled": false` excludes a hair from conversion.
	 */
	class StyleLibrary
	{
	public:
		/** @brief Directory the style files are read from. */
		static std::filesystem::path GetDirectory();
		/** @brief The in-game editor's file. */
		static std::filesystem::path GetUserFile();

		/** @brief (Re)reads every style file. Malformed files and entries are skipped and logged. */
		void Reload();

		/** @brief The authored style entry for a hair shape, or nothing if none matches. */
		std::optional<StyleEntry> Find(const HairKey& a_key) const;

		/**
		 * @brief The style of a hair shape: its authored entry's, else the asset file beside its nif, else the
		 * automatic one (unscaled: see ScaleStyle).
		 */
		ResolvedStyle Resolve(const HairKey& a_key) const;

		/**
		 * @brief Saves a resolved style for exactly this hair (head part, model and shape) to
		 * UserStyles.json, replacing an existing entry with the same match, then reloads.
		 * @return false (with a logged error) if the file could not be written.
		 */
		bool SaveUserStyle(const HairKey& a_key, const StrandStyle& a_style);

		/** @brief Removes this hair's UserStyles.json entry, if any, then reloads. */
		bool RemoveUserStyle(const HairKey& a_key);

		/** @brief Incremented on every reload so cached resolutions can be invalidated. */
		uint32_t GetGeneration() const { return generation.load(); }

		size_t GetEntryCount() const;

	private:
		void LoadFile(const std::filesystem::path& a_path, std::vector<StyleEntry>& o_entries, size_t& io_order) const;

		mutable std::shared_mutex mutex;
		std::vector<StyleEntry> entries;
		std::atomic<uint32_t> generation{ 0 };
	};
}
