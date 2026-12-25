#pragma once

#include <array>
#include <memory>
#include <vector>

#include "CardsToStrands/CardsToStrands.h"
#include "DistanceField.h"
#include "StrandGenerator.h"

namespace Strands
{
	/** @brief Mirrors cbuffer CardFieldCB (b1) in HairStrands/CardField.hlsli. */
	struct alignas(16) CardFieldCB
	{
		float4 toGrid[3];    // camera-relative position to grid cells (cell centres at +0.5)
		float3 gridSize;     // cells per axis
		float minClearance;  // units: the least a point is kept off the cards (where its target lies closer)
		float maxClearance;  // units: how far off the cards a point is kept (less where its target lies closer)
		float trust;         // units: how far from the cards the field reaches
		float cellSize;      // units
		uint32_t moves;      // the cards' own moves are known: the field is of this frame
		float4 rootMove[3];  // the move over the frame, with the head, of what ends it at a camera-relative point
	};
	STATIC_ASSERT_ALIGNAS_16(CardFieldCB);
	static_assert(sizeof(CardFieldCB) == 128);

	/** @brief A hair's card field where its head is now, as the strand shaders read it (b1, t7, t8). */
	struct CardFieldView
	{
		CardFieldCB constants{};
		ID3D11ShaderResourceView* motion = nullptr;
		ID3D11ShaderResourceView* surface = nullptr;
	};

	/**
	 * The cards a hair keeps (braids, ties, buns, the hair gathered into them) as a collision mesh
	 * for its strands, in the GPU buffers BodySdf.cs.hlsl builds a field from. Built once per asset.
	 */
	struct CardCollisionMesh
	{
		std::unique_ptr<Buffer> vertices;   // CollisionVertex, the cards' own palette bones
		std::unique_ptr<Buffer> triangles;  // uint4: three vertices, inside band 0 (a card is a sheet)
		uint32_t vertexCount = 0;
		uint32_t triangleCount = 0;
		// Skin-space box round the vertices on no chain joint, which ride the head; empty (low > high)
		// when every kept card hangs on a chain.
		float3 staticLow;
		float3 staticHigh;
		// Per chain: the furthest any of its vertices lies from its joints, in skin units.
		std::vector<float> chainReach;

		uint64_t GpuBytes() const { return static_cast<uint64_t>(vertexCount) * sizeof(CollisionVertex) + static_cast<uint64_t>(triangleCount) * 16; }
	};

	/**
	 * @brief The collision mesh of a hair's kept cards, or null if it keeps none. Throws if the GPU
	 * buffers cannot be created.
	 */
	std::unique_ptr<CardCollisionMesh> BuildCardCollisionMesh(const std::vector<CardVertex>& a_vertices, const std::vector<uint32_t>& a_indices, const std::vector<CardsToStrands::ChainCurve>& a_chains);

	/** @brief A hair's kept cards in one frame. */
	struct CardFieldRequest
	{
		const CardCollisionMesh* mesh = nullptr;
		// The hair's palette (StrandRenderer's paletteData): bones x 3 rows this frame, relative to this
		// frame's camera, then bones x 3 last frame's, relative to last frame's camera.
		const std::vector<float4>* palette = nullptr;
		uint32_t bones = 0;
		uint32_t headBone = 0;
		float3 previousToCurrent;  // last frame's camera - this frame's camera
		// The joints of each chain at its last step, camera-relative (CardsToStrands::ChainSimulator).
		std::vector<const std::vector<CardsToStrands::Vec3>*> chainJoints;
		float3 reachCentre;  // camera-relative: the field is not needed further than reach from it
		float reach = 0.0f;
	};

	/**
	 * Strand collision with the cards one hair keeps, skinned with the hair's own palette (so braids
	 * on chains are where they swing to) and splatted into a narrow-band distance field round them, in
	 * the head's axes, by the body field's kernels (BodySdf.cs.hlsl). Cards are sheets: the field
	 * is the distance either side of them, with no inside. The strand simulation and the followers read
	 * it (CardField.hlsli). With chains it is built every frame; without, what the cards move on the head
	 * is next to nothing, and it goes with the head for some frames before it is built again.
	 */
	class CardField
	{
	public:
		/** @brief Hands the field to a_builder if it is due, and says whether it was. */
		bool Build(const CardFieldRequest& a_request, FieldBuilder& a_builder);
		/** @brief The field where the head is in a_request. False if there is none (nothing within reach). */
		bool View(const CardFieldRequest& a_request, CardFieldView& o_view) const;
		uint64_t GpuBytes() const { return field.GpuBytes(8); }

	private:
		DistanceField field;
		const CardCollisionMesh* of = nullptr;  // compared only
		uint32_t age = 0;
	};
}
