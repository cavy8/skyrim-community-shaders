#pragma once

#include <array>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AssetCache.h"
#include "BodySdf.h"
#include "CardField.h"
#include "StrandGenerator.h"
#include "StrandStyle.h"

namespace Strands
{
	/** @brief Mirrors SkinnedPoint in HairStrands/Common.hlsli. */
	struct SkinnedPoint
	{
		float3 position;
		float previousNormalX;
		float3 previousPosition;
		float previousNormalY;
		float3 normal;
		float previousNormalZ;
	};
	static_assert(sizeof(SkinnedPoint) == 48);

	/** @brief Mirrors MovedCard in HairStrands/Common.hlsli. */
	struct MovedCard
	{
		float4 rows[3];
		float4 previousRows[3];
		float parted;
		float previousParted;
		float3 trail;
		float3 previousTrail;
		float3 swing;
		float3 swingVelocity;
	};
	static_assert(sizeof(MovedCard) == 152);

	/** @brief Mirrors cbuffer StrandDraw (b7) in HairStrands/StrandLighting.hlsl. */
	struct alignas(16) StrandDrawCB
	{
		uint32_t pointsPerStrand;
		uint32_t subdivisions;
		float widthScale;
		float minWidthPerDistance;

		float3 eyeDelta;
		float rootWidth;

		float3 previousEyeDelta;
		float tipWidth;

		float waveAmplitude;
		float waveLength;
		float curlRadius;
		float curlLength;

		float curlStart;
		float frizz;
		float flyaways;
		float curlCoherence;

		float previousWidthScale;
		float previousMinWidthPerDistance;
		uint32_t curlAsPainted;
		float tucked;  // units: how far behind the hair's cards strands are drawn as they come loose

		uint32_t forward;  // 1: the hair's cards are blended, and so lit forward
		float3 pad;
	};
	STATIC_ASSERT_ALIGNAS_16(StrandDrawCB);
	static_assert(sizeof(StrandDrawCB) == 112);

	/** @brief Mirrors cbuffer CardDraw (b7) in HairStrands/CardLighting.hlsl. */
	struct alignas(16) CardDrawCB
	{
		float3 eyeDelta;       // skinning camera to this pass's camera
		float leastHalfWidth;  // of a strand, per unit of distance
		float3 previousEyeDelta;
		uint32_t strands;       // 1: strands are drawn (CardStrandPoint), 0: cards
		float4 texcoordOffset;  // the material's UV offset (xy) and scale (zw)
		float spread;           // how far strands leave their card
		float halfWidth;        // of a strand, units
		float flyaways;         // the share of them that stray
		float gather;           // how far cards give way to their strands where the hair has moved; 1: altogether
		float styled;           // how much of their width strands have where it has not
		uint32_t grown;         // 1: to strands that grow under them, only where those do
		uint32_t forward;       // 1: the hair's cards are blended, and so lit forward
		float pad;
	};
	STATIC_ASSERT_ALIGNAS_16(CardDrawCB);
	static_assert(sizeof(CardDrawCB) == 80);

	/** @brief Mirrors GuidePoint in HairStrands/Common.hlsli: one simulated guide point (GPU only). */
	struct GuidePoint
	{
		float4 rotation;
		float3 position;
		float hold;
		float3 velocity;
		float restarted;
		float3 stepOffset;
		float pad0;
		float3 previousStepOffset;
		float pad1;
		float3 offset;
		float pad2;
		float3 previousOffset;
		float pad3;
	};
	static_assert(sizeof(GuidePoint) == 112);

	/** @brief Mirrors GuideJoint in HairStrands/Common.hlsli: what a simulated guide point does to the cards (GPU only). */
	struct GuideJoint
	{
		float4 rows[3];
	};
	static_assert(sizeof(GuideJoint) == 48);

	inline constexpr uint32_t kMaxColliders = 8;

	/** @brief Mirrors cbuffer SkinCB (b0) in HairStrands/Skinning.hlsli, shared by both strand compute shaders. */
	struct alignas(16) SkinCB
	{
		enum Flags : uint32_t
		{
			kFollow = 1,       // strands follow their simulated guides
			kReset = 2,        // guides restart from their targets
			kCollide = 4,      // guides keep out of the colliders
			kHeadField = 8,    // every strand keeps out of the head field (t4)
			kBodyField = 16,   // every strand keeps off the body's distance field (t5, t6)
			kCardField = 32,   // every strand keeps off the kept cards' field (b1, t7, t8)
			kGrid = 64,        // guide interaction grid (t9)
			kBodyMoves = 128,  // t5 holds the body's own moves over this frame
			kKeptOut = 256     // hair made for a physics mod: kept out of the body even where it is styled in it
		};

		uint32_t pointCount;
		uint32_t boneCount;
		uint32_t pointsPerStrand;
		uint32_t guideCount;

		uint32_t headBone;
		uint32_t flags;
		float simWeight;
		float inertia;

		float3 eyeShift;
		uint32_t step;

		float3 previousToCurrent;
		uint32_t steps;

		float firstStep;
		float stepFraction;
		float displayAlpha;
		float stepTime;

		// CardsToStrands::StrandMotion.
		float teleportDistance;
		float gravity;  // units/s^2
		float stiffness;
		float holdScale;

		float damping;
		float airDrag;
		float cohesion;
		float friction;

		// CardsToStrands::HeadTurn, camera-relative.
		float4 carriedTurn;
		float4 excessTurn;
		float3 excessFrom;
		uint32_t firstPoint;  // of the card movers moved; the first guide simulated
		float3 excessTo;
		uint32_t stepIndex;  // of the frame's first step (CardsToStrands::SimFrame::index)

		float3 wind;  // units/s
		float windTime;

		uint32_t colliderCount;
		uint32_t historyPoints;  // guides before this one start over
		float frameTime;         // seconds since the last frame, 0 while paused
		float stirred;           // 0 to 1: how far the actor's own movement has set its hair loose

		float3 headFieldCentre;  // skin space
		float bodyMinClearance;  // units

		float4 colliders[kMaxColliders * 2];
		float4 previousColliders[kMaxColliders * 2];  // last frame's, taken along by the turn's excess
		// The body's distance field (BodySdf.h), where the actor is this frame.
		float4 bodyToGrid[3];  // camera-relative position to grid cells
		float3 bodyGridSize;
		float bodyMaxClearance;  // units
		float3 bodyTexel;
		float bodyTrust;         // units
		float4 bodyRootMove[3];  // a camera-relative point's move with the actor's root over the frame

		uint32_t guidePoints;  // points a guide is simulated with
		float3 bodyMotionTexel;
	};
	STATIC_ASSERT_ALIGNAS_16(SkinCB);
	static_assert(sizeof(SkinCB) == 224 + kMaxColliders * 64 + 144);

	/** @brief Whose hair it is: each has a look of its own. */
	enum class ActorGroup : uint32_t
	{
		Player,
		Follower,
		Other,
		Count
	};

	/** @brief How the hair of a group is drawn. */
	enum class ActorLook : uint32_t
	{
		Game,       // as the game has it: not converted
		Cards,      // its cards, moved by simulated strands
		Strands,    // the same cut into locks (CutLocks), over strands grown under them (GrowStrands)
		Generated,  // ribbons generated along the cards, in place of them (HairLook::Generated)
		Auto,       // each hair as its style has it, else as suits it (HairLook)
		Count
	};

	/** @brief Global options the renderer reads every frame (owned by the HairStrands feature). */
	struct RenderSettings
	{
		bool autoConvert = true;
		std::array<ActorLook, static_cast<size_t>(ActorGroup::Count)> look{ ActorLook::Auto, ActorLook::Auto, ActorLook::Auto };
		float strandDistance = 1050.0f;  // past this others' hair is drawn as cards, and generated strands are thinned out
		float lockPixels = 1.5f;         // strands narrower than this on screen are drawn wider, and fewer of them
		bool useCache = true;            // look conversions up in the asset cache, and add new ones
		StyleScales scales;              // of hair without a style of its own
		uint32_t maxActors = 16;
		float densityScale = 1.0f;
		float lodStart = 140.0f;
		float lodEnd = 2800.0f;
		float minStrandFraction = 0.15f;
		float minPixelWidth = 0.8f;
		float maxWidthScale = 4.0f;
		uint32_t maxSubdivisions = 4;
		uint32_t maxStrandsPerFrame = 200000;

		bool physics = true;
		float physicsDistance = 1750.0f;  // simulation fades out over the last quarter of this
		float physicsBones = 0.0f;        // how much the bones a physics mod gives hair move it: else they go with the head
		float windStrength = 1.0f;
		bool collision = true;
		bool simpleCollision = false;  // simple physics: the body is bone capsules, no collision mesh is built
		bool cardCollision = true;     // strands keep off the cards the hair keeps (braids, ties, buns)
	};

	/** @brief What the editor and statistics show for one tracked hair. */
	struct InstanceView
	{
		HairKey key;
		StrandStyle style;
		bool converted = false;
		bool authored = false;
		bool edited = false;  // an unsaved editor override is applied
		bool isPlayer = false;
		bool disabledByStyle = false;
		std::string source;  // the style file, empty when converted automatically
		enum class Status
		{
			Cards,  // not converted
			Waiting,
			Generating,
			Ready,
			Failed
		} status = Status::Cards;
		std::string error;  // why generation failed (log text, not translated)
		uint32_t strands = 0;
		uint32_t pointsPerStrand = 0;
		uint32_t activeStrands = 0;
		uint32_t subdivisions = 0;
		bool drawn = false;    // converted hair is drawn in place of the game's
		bool carried = false;  // its cards, carried by the strands...
		bool locks = false;    // ...and cut into locks
		bool grown = false;    // ...with strands grown under them
		float distance = 0.0f;
	};

	struct RenderStats
	{
		uint32_t trackedHair = 0;
		uint32_t convertedHair = 0;
		uint32_t drawnHair = 0;
		uint32_t assets = 0;
		uint32_t pendingJobs = 0;
		uint64_t strandsDrawn = 0;
		uint64_t gpuBytes = 0;
		uint32_t simulatedHair = 0;
		uint64_t guidesSimulated = 0;
		uint32_t bodyActors = 0;          // characters with a collision mesh
		uint32_t bodyTriangles = 0;       // in their collision meshes
		uint32_t bodyFields = 0;          // distance fields built
		uint32_t cardFields = 0;          // kept-card fields built
		uint64_t cardTrianglesDrawn = 0;  // kept as cards (braids, ties, gathered hair), drawn in place of the hidden cards
		uint32_t chainsSimulated = 0;     // hanging braids swinging on chains
	};

	/**
	 * Owns everything the strands need at runtime: the hair it has seen, the generated
	 * assets (shared by every actor wearing the same hair and style), the per-actor skinned
	 * buffers, the strand Lighting shader variants and the draw injection.
	 *
	 * Game objects are only ever read inside the Lighting and Utility shaders' SetupGeometry
	 * and RestoreGeometry for the pass being drawn, when they are guaranteed alive; everything
	 * cached between frames is keyed by pointer but never dereferenced outside those calls.
	 */
	class StrandRenderer
	{
	public:
		StrandRenderer(StyleLibrary& a_library, const AssetCache& a_cache);
		~StrandRenderer();

		/** @brief Once per frame before the world renders: job completion, eviction, budget. */
		void BeginFrame(const RenderSettings& a_settings);

		/** @brief After the game's BSLightingShader::SetupGeometry: skins strands, hides the cards they replace. */
		void OnSetupGeometry(RE::BSRenderPass* a_pass);
		/** @brief Before the game's BSLightingShader::RestoreGeometry: draws the pass's strands. */
		void OnRestoreGeometry(RE::BSRenderPass* a_pass);
		/**
		 * @brief After the game's BSUtilityShader::SetupGeometry: skins the strands and hides the
		 * cards they replace; passes that write depth (the depth prepass) get the strands' depth,
		 * so the shadow mask and other screen-space passes see the strands. Shadow maps keep the cards.
		 */
		void OnUtilitySetupGeometry(RE::BSRenderPass* a_pass);
		/**
		 * @brief After the game's BSEffectShader::SetupGeometry: hides effect shaders drawn over
		 * hair that draws strands (magic effect membranes, overlays such as dirt and blood). They
		 * follow the cards' geometry, which the strands replace.
		 */
		void OnEffectSetupGeometry(RE::BSRenderPass* a_pass);

		/** @brief Drops every compiled shader so edited HLSL is recompiled. */
		void ClearShaders();
		/** @brief Re-resolves every hair's style (style files reloaded or settings changed). */
		void InvalidateStyles();
		/** @brief Frees all GPU and CPU state (feature turned off). */
		void Reset();

		std::vector<InstanceView> GetInstances() const;
		RenderStats GetStats() const { return stats; }

		/** @brief Applies an unsaved style to every actor wearing this hair (nullopt clears it). */
		void SetStyleOverride(const HairKey& a_key, std::optional<StrandStyle> a_style);
		std::optional<StrandStyle> GetStyleOverride(const HairKey& a_key) const;

	private:
		struct Asset;
		struct Instance;
		struct ShaderVariant;

		/** @brief One compute shader, compiled on first request. */
		struct ComputeShader
		{
			winrt::com_ptr<ID3D11ComputeShader> shader;
			bool requested = false;
			bool failed = false;
			uint32_t generation = 0;  // bumped by ClearShaders, so a stale compile is dropped
		};

		Instance* FindOrCreateInstance(RE::BSRenderPass* a_pass, RE::BSGeometry* a_geometry);
		void Classify(Instance& a_instance, RE::BSRenderPass* a_pass, RE::BSGeometry* a_geometry);
		void ResolveStyle(Instance& a_instance);
		std::shared_ptr<Asset> RequestAsset(Instance& a_instance, RE::BSRenderPass* a_pass, RE::BSGeometry* a_geometry);
		/** @brief a_layer's twin (same actor, same mesh counts) if it drew strands this frame or the last, and its geometry (compare only). */
		std::pair<RE::BSGeometry*, Instance*> FindStrandTwin(const Instance& a_layer) const;
		/** @brief True if a_layer's twin (same actor, same mesh counts) drew strands this frame or the last. */
		bool TwinDrawsStrands(const Instance& a_layer) const;
		/**
		 * @brief True if a_layer draws its twin's strands in its own passes: an alpha-tested layer
		 * under blended hair. Blended hair is drawn forward, after the deferred passes, and has no
		 * depth prepass; its alpha-tested layer has both, as alpha-tested hair does.
		 */
		static bool DrawsTwin(const Instance& a_layer, const Instance& a_twin);
		/**
		 * @brief Draws a hair whose cards the strands carry in the pass being set up, in place of the pass's own
		 * draw: every pass of such hair draws it, with that pass's state. False if its shaders are not ready;
		 * the pass then draws the game's cards.
		 */
		bool SetupCarried(RE::BSRenderPass* a_pass, Instance& a_hair, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin, bool a_depthOnly, Instance* a_shape = nullptr, const HairOrnament* a_ornament = nullptr);
		/** @brief SetupCarried for a_shape if it is worn on a hair and goes with it (WearOrnament); false if it draws as the game has it. */
		bool SetupOrnament(RE::BSRenderPass* a_pass, Instance& a_shape, RE::BSGeometry* a_geometry, bool a_depthOnly);
		/** @brief True if a_instance drew strands this frame or the last and still has them (its asset is then set). */
		static bool DrawsStrands(const Instance& a_instance);
		/** @brief The shape that converts a_hosted's hair (the first of its group, same actor, same mesh counts), if seen. */
		Instance* FindGroupHost(const Instance& a_hosted) const;
		/** @brief True while the hair a layer or a hosted shape goes with is being drawn too. */
		bool HasMainHair(const Instance& a_instance) const;
		/** @brief True if a_hosted's host drew strands this frame or the last. */
		bool HostDrawsStrands(const Instance& a_hosted) const;
		void HideCards(RE::BSRenderPass* a_pass);
		/** @brief The viewport the hidden cards would have used, for the strands drawn in their place. */
		bool GetCardViewport(D3D11_VIEWPORT& o_viewport);
		bool EnsureInstanceBuffers(Instance& a_instance);
		/** @brief The strand shaders for a lighting permutation, compiling them on first request; null until ready. */
		ShaderVariant* GetVariant(uint32_t a_pixelDescriptor);
		/** @brief The strand shaders for a lighting permutation if already compiled, without requesting them. */
		ShaderVariant* FindVariant(uint32_t a_pixelDescriptor);
		/**
		 * @brief The shaders that draw the cards a hair keeps (CardLighting.hlsl) in a lighting
		 * permutation, compiling them on first request; null until ready. a_locks: drawn as strands (HAIR_LOCKS).
		 */
		ShaderVariant* GetCardVariant(uint32_t a_pixelDescriptor, bool a_locks);
		/** @brief The kept cards' depth prepass pixel shader (CardDepth.hlsl), compiling it on first request; null until ready. */
		ID3D11PixelShader* GetCardDepthShader(bool a_locks);
		/** @brief Whether a card variant is compiled, without requesting it. */
		bool HasCardVariant(uint32_t a_pixelDescriptor, bool a_locks);
		/**
		 * @brief Gives hair whose new look is ready that look. In the first of a rendered frame's hair passes, so that
		 * all of them draw the same (BeginFrame runs between the depth prepass and the rest).
		 */
		void TakeNewLooks();
		/**
		 * @brief Decides, once a rendered frame, whether a hair is drawn as strands cut from its cards (its locks) or not:
		 * by whose it is, its style and its distance, and only once the shaders for it are there.
		 */
		void SettleLook(Instance& a_instance);
		/** @brief True if the guides of a_instance are simulated this frame, given their shader. */
		bool Simulates(const Instance& a_instance) const;
		/**
		 * @brief Steps the chains a hair's hanging braids swing on, on the strands' clock, and
		 * appends their joints to this frame's palette rows as bones after the skin instance's.
		 * @param io_palette This frame's skin-to-world rows (absolute translations), a_bones bones.
		 * @return The palette's bone count with the chains.
		 */
		uint32_t SimulateChains(Instance& a_instance, std::vector<float4>& io_palette, uint32_t a_bones, const float3& a_eye);
		/**
		 * @brief Draws a hair's cards (Asset::cardVertices) with the pass's state; a_depthOnly: their alpha-tested depth only.
		 * With a_shape and a_ornament, that shape worn on the hair, in place of the hair's own cards. a_descriptor: the lighting
		 * permutation of a pass other than the one the hair's strands are drawn in.
		 */
		void DrawCards(Instance& a_instance, const D3D11_VIEWPORT* a_viewport, bool a_depthOnly, Instance* a_shape = nullptr, const HairOrnament* a_ornament = nullptr, std::optional<uint32_t> a_descriptor = {});
		/** @brief The shader once compiled (null until then); requests the compile on first call. a_failure is logged if it fails. */
		winrt::com_ptr<ID3D11ComputeShader> EnsureComputeShader(ComputeShader& a_slot, const wchar_t* a_path, const char* a_entry, const char* a_failure);
		bool EnsureSkinShader();
		/** @brief LOD and skinning, once per rendered frame; true if the hair draws strands this frame. */
		bool PrepareStrands(Instance& a_instance, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin);
		bool UpdateLod(Instance& a_instance, RE::BSGeometry* a_geometry);
		bool Skin(Instance& a_instance, RE::NiSkinInstance* a_skin);

		/**
		 * @brief Queues this frame's simulation (Instance::queued) and fills its part of o_cb, as this frame's
		 * draw has it: following the simulation of the frame before, if there was one.
		 * @param a_palette This frame's skin-to-world rows, absolute translations.
		 * @return false if the hair is not simulated this frame (plain skinning).
		 */
		bool QueueSimulation(Instance& a_instance, const std::vector<float4>& a_palette, const float3& a_eye, const float3& a_previousEye, SkinCB& o_cb);
		/**
		 * @brief Simulates the hair drawn last frame, all of it together: first the distance fields it
		 * collides with, then a step of every hair at a time. A hair's draw hooks alone can tell what it
		 * needs, and come one after the other between the game's draws; simulated there, each would wait
		 * for the last.
		 */
		void RunSimulations();
		bool EnsureGuideGrid(Instance& a_instance);
		static void SetBody(SkinCB& o_cb, const BodyFieldView& a_body);
		/**
		 * @brief Builds a_instance's head field from its actor's head mesh (the Face head part),
		 * once per asset. Leaves it empty, and the head sphere in use, if the actor has no
		 * readable head mesh skinned to the hair's head bone.
		 * @param a_skin The skin instance of the hair being drawn (its head bone's bind pose).
		 */
		void BuildHeadField(Instance& a_instance, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin);
		/**
		 * @brief Keeps a_instance's actor's collision mesh in step with what it wears (BodyCollision::Update).
		 * Until one is built, the bone capsules stand in.
		 */
		void UpdateBody(Instance& a_instance, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin);
		/** @brief BodySdf.cs.hlsl's kernels once compiled (null members until then). */
		BodySdfPrograms GetBodyPrograms();
		/**
		 * @brief Takes this frame's capsules for a_instance's hair, world space, keeping last frame's:
		 * the head sphere first (without a head field), then, when the hair hangs from a humanoid
		 * head, neck, torso and arm capsules.
		 */
		void GatherColliders(Instance& a_instance, RE::NiSkinInstance* a_skin, const std::vector<float4>& a_palette, uint32_t a_bones) const;
		/** @brief Draws the strands with the bound pass state; a_depthOnly draws depth alone, and only if the pass writes depth. */
		void Draw(Instance& a_instance, ShaderVariant* a_variant, const D3D11_VIEWPORT* a_viewport, bool a_depthOnly);
		ID3D11RasterizerState* GetNoCullState(ID3D11RasterizerState* a_current);
		/** @brief The pass's depth state with writes on and an equal test widened to less/greater-equal. */
		ID3D11DepthStencilState* GetStrandDepthState(ID3D11DepthStencilState* a_current);
		/** @brief The pass's depth state with an equal test widened to less/greater-equal, writes as the pass has them. */
		ID3D11DepthStencilState* GetCardDepthState(ID3D11DepthStencilState* a_current, bool a_known);
		void RestoreHiddenViewport();

		StyleLibrary& library;
		const AssetCache& cache;
		RenderSettings settings;
		uint32_t frame = 0;
		uint32_t libraryGeneration = 0;

		std::unordered_map<RE::BSGeometry*, std::unique_ptr<Instance>> instances;
		// Discovery can visit each sibling from every shape on a shared atlas.
		// Cache only for this frame, never retaining the geometry itself.
		std::unordered_map<RE::BSGeometry*, uint64_t> shapeSignatures;
		/** The hair a shape is worn on, by the shape's geometry (compared, never read). */
		struct OrnamentHost
		{
			RE::BSGeometry* hair = nullptr;
			const RE::NiSkinInstance* skinInstance = nullptr;  // the shape's, to tell another at the same address
			uint32_t vertexCount = 0;
			uint32_t id = 0;  // HairOrnament::id
		};
		std::unordered_map<RE::BSGeometry*, OrnamentHost> ornamentHosts;
		std::unordered_map<std::string, std::shared_ptr<Asset>> assets;
		std::unordered_map<std::string, StrandStyle> overrides;  // by HairKey::ToString()
		std::vector<std::shared_ptr<Asset>> jobQueue;            // waiting for a free worker

		std::mutex variantMutex;
		std::unordered_map<uint32_t, std::shared_ptr<ShaderVariant>> variants;
		std::array<std::unordered_map<uint32_t, std::shared_ptr<ShaderVariant>>, 2> cardVariants;  // [1]: with HAIR_LOCKS
		std::array<std::shared_ptr<ShaderVariant>, 2> cardDepth;                                   // pixel shader only

		std::mutex computeShaderMutex;
		ComputeShader skinShader;
		ComputeShader cardSkinShader;
		ComputeShader simShader;
		ComputeShader gridShader;
		bool gridAllocationFailed = false;
		ComputeShader bodySkinShader;  // BodySdf.cs.hlsl's kernels
		ComputeShader bodySplatShader;
		ComputeShader bodyFinalizeShader;
		ComputeShader sheetFinalizeShader;

		std::unique_ptr<BodyCollision> bodyCollision;
		FieldBuilder fieldBuilder;
		uint32_t cardFieldsBuilt = 0;

		// Simulation clock, advanced once per frame: fixed steps shared by all hair, none while paused.
		CardsToStrands::SimClock simClock;
		CardsToStrands::SimFrame simFrame;
		float3 wind;  // the weather's, units/s, before a style's response
		uint32_t nextAssetSerial = 0;

		std::unique_ptr<ConstantBuffer> drawCB;
		std::unique_ptr<ConstantBuffer> skinCB;
		std::unique_ptr<ConstantBuffer> cardFieldCB;
		std::unique_ptr<ConstantBuffer> cardCB;
		std::unordered_map<ID3D11RasterizerState*, winrt::com_ptr<ID3D11RasterizerState>> noCullStates;
		std::unordered_map<ID3D11DepthStencilState*, winrt::com_ptr<ID3D11DepthStencilState>> strandDepthStates;
		std::array<std::unordered_map<ID3D11DepthStencilState*, winrt::com_ptr<ID3D11DepthStencilState>>, 2> cardDepthStates;  // [1]: GetCardDepthState(a_known)

		// The pass between OnSetupGeometry and OnRestoreGeometry.
		RE::BSRenderPass* currentPass = nullptr;
		Instance* currentInstance = nullptr;
		const HairOrnament* currentOrnament = nullptr;  // the part of currentInstance's asset worn as currentShape, if that is drawn
		std::optional<uint32_t> currentCardsOnly;       // only the cards currentInstance keeps beside its strands, in this lighting permutation
		Instance* currentShape = nullptr;
		ShaderVariant* currentVariant = nullptr;
		bool currentDepthOnly = false;        // a Utility pass: the strands' depth, if it writes depth
		uint32_t newLooksFrame = UINT32_MAX;  // RenderFrame() of the last TakeNewLooks
		bool cardsHidden = false;
		REX::W32::D3D11_VIEWPORT savedViewport{};
		bool loggedViewportMiss = false;
		std::unordered_set<uint32_t> loggedDepthPasses;  // Utility descriptors that drew strand depth

		RenderStats stats;
		uint64_t strandsThisFrame = 0;
		uint32_t drawnThisFrame = 0;
		uint32_t simulatedThisFrame = 0;
		uint64_t guidesThisFrame = 0;
		uint64_t cardTrianglesThisFrame = 0;
		uint32_t chainsThisFrame = 0;
	};
}
