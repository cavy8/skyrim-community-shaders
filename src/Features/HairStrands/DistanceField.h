#pragma once

#include <array>
#include <memory>
#include <vector>

#include "Buffer.h"

namespace Strands
{
	D3D11_BUFFER_DESC StructuredDesc(uint32_t a_stride, uint32_t a_count, D3D11_USAGE a_usage, UINT a_bind, UINT a_cpu);
	D3D11_SHADER_RESOURCE_VIEW_DESC BufferSRVDesc(uint32_t a_count);
	D3D11_UNORDERED_ACCESS_VIEW_DESC BufferUAVDesc(uint32_t a_count);

	/** @brief Mirrors CollisionVertex in HairStrands/BodySdf.cs.hlsl. */
	struct CollisionVertex
	{
		float3 position;   // its source's skin space (a rigid source's own space)
		uint32_t normal;   // octahedral, two snorm16 (PackCollisionNormal)
		uint32_t bones01;  // palette entries, 16 bits each
		uint32_t bones23;
		uint32_t weights;  // four unorm8
		uint32_t pad;
	};
	static_assert(sizeof(CollisionVertex) == 32);

	/** @brief Mirrors SkinnedCollisionVertex in HairStrands/BodySdf.cs.hlsl (GPU only). */
	struct SkinnedCollisionVertex
	{
		float3 position;  // grid cells, this frame
		float pad0;
		float3 previousPosition;  // grid cells: where it was last frame
		float pad1;
		float3 normal;  // grid axes
		float pad2;
	};
	static_assert(sizeof(SkinnedCollisionVertex) == 48);

	/** @brief Mirrors cbuffer BodySdfCB (b0) in HairStrands/BodySdf.cs.hlsl. */
	struct alignas(16) BodySdfCB
	{
		float4 worldToGrid[3];  // camera-relative position to grid cells
		float4 gridToWorld[3];  // grid cells to camera-relative: the grid's axes times the cell size

		uint32_t gridSize[3];
		uint32_t vertexCount;

		uint32_t triangleCount;
		uint32_t entryCount;
		float outsideBand;  // cells
		float insideScale;  // cells per step of a triangle's inside band byte

		float cellSize;   // units
		float maxMotion;  // units in a frame
		float insideCos;
		float maxExtent;  // cells

		float insideBandCos;
		float pad[3];
	};
	STATIC_ASSERT_ALIGNAS_16(BodySdfCB);
	static_assert(sizeof(BodySdfCB) == 160);

	/** @brief Octahedral unit vector as two snorm16 (HairStrandsBody::UnpackNormal). */
	uint32_t PackCollisionNormal(const float3& a_normal);

	/** @brief A 3D texture with a UAV (and an SRV if a_srv), as the distance fields use. Throws on failure. */
	std::unique_ptr<Texture3D> MakeVolume(const std::array<uint32_t, 3>& a_size, DXGI_FORMAT a_format, bool a_srv, const char* a_name);

	/** @brief BodySdf.cs.hlsl's entry points, compiled. */
	struct BodySdfPrograms
	{
		winrt::com_ptr<ID3D11ComputeShader> skin;
		winrt::com_ptr<ID3D11ComputeShader> splat;
		winrt::com_ptr<ID3D11ComputeShader> finalize;       // solid meshes: a signed distance
		winrt::com_ptr<ID3D11ComputeShader> finalizeSheet;  // sheets: a distance, and the way off them

		bool Ready() const { return skin && splat && finalize && finalizeSheet; }
	};

	/**
	 * What is kept of a distance field between the frames it is built in: the distances, in cells fixed on
	 * what the field is of, so it goes on serving as that moves and turns.
	 */
	struct DistanceField
	{
		std::unique_ptr<Texture3D> surface;
		std::array<uint32_t, 3> capacity{};  // cells of the texture
		// The grid it holds: start + size cells along the axes of what it is of, from its origin.
		float3 start;
		std::array<uint32_t, 3> size{};
		float cellSize = 0.0f;  // units, when that was a_scale large
		float scale = 1.0f;
		bool built = false;

		// How the surface moved over the frame the field was built for: only until the next fields are.
		ID3D11ShaderResourceView* motion = nullptr;
		float3 motionTexel;

		/** @brief Camera-relative positions to cells, for what it is of now lying at a_origin with a_axes (columns, units) and a_scale. */
		std::array<float4, 3> ToGrid(const std::array<float3, 3>& a_axes, const float3& a_origin, float a_scale) const;
		uint64_t GpuBytes(uint32_t a_texel) const { return static_cast<uint64_t>(capacity[0]) * capacity[1] * capacity[2] * a_texel; }
	};

	// C4324: the 16-byte-aligned BodySdfCB member intentionally pads this CPU-side work descriptor.
#pragma warning(push)
#pragma warning(disable: 4324)
	/** @brief A distance field to build: a collision mesh, its pose, and the field it goes into (its grid set). */
	struct FieldBuild
	{
		ID3D11ShaderResourceView* vertices = nullptr;   // CollisionVertex
		ID3D11ShaderResourceView* triangles = nullptr;  // uint4
		std::vector<float4> palette;                    // three rows an entry this frame, then last frame's, both relative to this frame's camera
		BodySdfCB constants{};
		bool sheet = false;
		DistanceField* field = nullptr;
	};
#pragma warning(pop)

	/**
	 * Builds distance fields on the GPU (BodySdf.cs.hlsl), all of a frame's together: each of the passes
	 * runs for all of them before the next does, so that the GPU works on them side by side and
	 * ten take little longer than one.
	 */
	class FieldBuilder
	{
	public:
		void Add(FieldBuild&& a_build) { builds.push_back(std::move(a_build)); }
		/** @brief Builds what was added. Binds compute state freely; the caller saves and restores it. */
		void Run(const BodySdfPrograms& a_programs);
		/** @brief The moves of the fields just built are no longer needed. */
		void Finish();
		void Reset();
		uint64_t GpuBytes() const;

	private:
		/** What only building needs, one for every field built in the same frame. */
		struct Scratch
		{
			std::unique_ptr<Buffer> palette;
			uint32_t paletteCapacity = 0;  // rows
			std::unique_ptr<Buffer> skinned;
			uint32_t skinnedCapacity = 0;
			std::unique_ptr<Texture3D> cells;
			std::unique_ptr<Texture3D> motion;
			std::array<uint32_t, 3> capacity{};
		};
		/** @brief Makes room for a_build in io_scratch and its field, and uploads its pose. False on failure. */
		bool Prepare(const FieldBuild& a_build, Scratch& io_scratch);

		std::vector<FieldBuild> builds;
		std::vector<Scratch> scratch;
		std::vector<DistanceField*> moving;  // whose motion is a scratch texture
		std::unique_ptr<ConstantBuffer> constants;
	};
}
