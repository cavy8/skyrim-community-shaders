#pragma once

#include <array>
#include <future>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "DistanceField.h"
#include "MeshExtract.h"

namespace Strands
{
	// --- The bone capsules: the fallback while an actor has no collision mesh ---

	inline constexpr uint32_t kBodySlots = 8;

	/** @brief The bone capsules, by the bone each rides. */
	enum class BodySlot : uint32_t
	{
		Neck,          // neck -> head
		Chest,         // spine 2 -> neck
		Back,          // spine 1 -> spine 2
		Waist,         // spine -> spine 1
		LeftShoulder,  // clavicle -> upper arm
		RightShoulder,
		LeftArm,  // upper arm -> forearm
		RightArm
	};

	/**
	 * The skeleton nodes the bone capsules run between, found from a humanoid head bone. Only valid
	 * inside the hair's draw hooks, like every game object here.
	 */
	struct BodySkeleton
	{
		std::array<RE::NiAVObject*, kBodySlots> start{};  // the bone each capsule rides
		std::array<RE::NiAVObject*, kBodySlots> end{};    // the joint its segment runs to

		bool Has(BodySlot a_slot) const { return start[static_cast<uint32_t>(a_slot)] && end[static_cast<uint32_t>(a_slot)]; }
	};

	/** @brief The capsules' bones from the hair's head bone: its neck, spine, clavicles and arms. */
	BodySkeleton FindBodySkeleton(RE::NiAVObject* a_head);

	// --- The body's distance field (BodySdf.cs.hlsl) ---

	/** @brief An actor's distance field where the actor is now, as the strand shaders read it (SkinCB, t5, t6, s0). */
	struct BodyFieldView
	{
		std::array<float4, 3> toGrid{};              // camera-relative position to grid cells
		float3 size;                                 // cells per axis
		float3 texel;                                // 1 / the field textures' cells per axis
		float trust = 0.0f;                          // units: how much deeper than its target (or the surface) a point is believed to be
		std::array<float4, 3> rootMove{};            // a camera-relative point's move with the actor's root over the frame (0: none)
		ID3D11ShaderResourceView* motion = nullptr;  // null: the field is of some frames ago, the body has moved with its root since
		float3 motionTexel;                          // 1 / its cells per axis
		ID3D11ShaderResourceView* surface = nullptr;
		ID3D11SamplerState* sampler = nullptr;
	};

	struct BodyCollisionStats
	{
		uint32_t actors = 0;       // with a collision mesh
		uint32_t triangles = 0;    // in their collision meshes
		uint32_t fieldsBuilt = 0;  // distance fields built last frame
		uint32_t pendingBuilds = 0;
		uint64_t gpuBytes = 0;
	};

	/**
	 * Hair collision with everything an actor visibly wears: its body, armour and clothes (skinned
	 * meshes), and what hangs on it (shields, weapons, quivers: rigid meshes), all but its head,
	 * which the head field covers.
	 *
	 * When what an actor wears changes, its meshes are copied on the render thread and turned into
	 * one decimated collision mesh on a worker: vertices merged about kClusterSize apart, sheets of
	 * cloth made one-sided and facing away from the body, long triangles split, and each triangle
	 * given how far behind it the mesh is solid. The mesh is skinned on the GPU with its sources'
	 * bones and splatted into a narrow-band signed distance field round the hair's reach, in the
	 * actor's own axes (BodySdf.cs.hlsl), which the strand simulation and the followers sample
	 * (Skinning.hlsli). The player's is built every frame it moves in; the others' take turns, the nearest
	 * and those longest without first, each going along with its actor's root in between.
	 *
	 * Game objects are only read inside Update, called from a hair's draw hooks; everything kept
	 * between frames is keyed by pointer but never dereferenced outside it.
	 */
	class BodyCollision
	{
	public:
		BodyCollision();
		~BodyCollision();

		/** @brief Once per frame before the world renders: statistics, actors gone, whose field is built next. */
		void BeginFrame();

		/**
		 * @brief Keeps the actor's collision mesh in step with what it wears and takes its pose this
		 * frame. Render thread, inside a hair's draw hooks; once per actor per frame (later calls in
		 * the frame return at once).
		 * @param a_head The hair's head bone: rigid meshes under it, and skinned triangles wholly on
		 * it (or bones under it), are the head field's.
		 * @param a_face The actor's head mesh (for its neck), or null.
		 * @param a_log  Log builds at info (the player) rather than debug.
		 */
		void Update(RE::Actor* a_actor, RE::NiAVObject* a_head, RE::BSGeometry* a_face, bool a_log);

		/** @brief True if this frame's Update reads all the actor wears, and so wants its head mesh (a_face). */
		bool Reads(RE::FormID a_actor) const;

		/** @brief True if the actor has a collision mesh: the bone capsules are not needed. */
		bool HasMesh(RE::FormID a_actor) const;

		/** @brief True if the actor has a field for View. */
		bool HasField(RE::FormID a_actor) const;

		/**
		 * @brief Asks for the actor's distance field round a hair's reach, in the next Build.
		 * @param a_centre Camera-relative centre of the hair's reach.
		 * @param a_reach  How far from it the hair reaches, in units.
		 * @param a_distance From the camera.
		 */
		void Request(RE::FormID a_actor, const float3& a_eye, const float3& a_centre, float a_reach, float a_distance, bool a_isPlayer);

		/** @brief Hands the fields to be built for the last frame's poses to a_builder. */
		void Build(FieldBuilder& a_builder);

		/** @brief The actor's field where the actor stands since its last Update. False if it has none. */
		bool View(RE::FormID a_actor, const float3& a_eye, BodyFieldView& o_view);

		/** @brief Frees every collision mesh and field (feature off). */
		void Reset();

		BodyCollisionStats GetStats() const { return stats; }

	private:
		struct ActorBody;
		struct LiveSource;

		/** @brief Takes a finished build into the actor's collision mesh (GPU buffers). */
		void TakeBuild(ActorBody& a_body);
		/** @brief Copies this frame's sources for a build (render thread). */
		void StartBuild(ActorBody& a_body, const std::vector<LiveSource>& a_sources, RE::NiAVObject* a_root, RE::NiAVObject* a_head, uint64_t a_signature);
		/** @brief Starts the build's worker once every copy is on the CPU. */
		void PollBuild(ActorBody& a_body);

		std::unordered_map<RE::FormID, std::unique_ptr<ActorBody>> actors;

		winrt::com_ptr<ID3D11SamplerState> sampler;
		BodyCollisionStats stats;
		uint32_t fieldsThisFrame = 0;
	};
}
