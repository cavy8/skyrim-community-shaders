#ifndef __HAIR_STRANDS_GUIDE_GRID_HLSLI__
#define __HAIR_STRANDS_GUIDE_GRID_HLSLI__

#include "HairStrands/Skinning.hlsli"

// One temporary grid per dispatch, reused across actors. Scatter and gather with
// the same trilinear kernel. Signed fixed point keeps accumulation order independent
// on SM5. Up to 4096 x 32 samples, each component at most 8192, fits in int32.
namespace HairStrandsGrid
{
	static const uint3 Size = uint3(32, 32, 48);
	static const float CellSize = 1.5;
	static const float Scale = 4096.0;

	struct Cell
	{
		int Mass;
		int3 Centre;    // position relative to the cell centre, in cells
		int3 Offset;    // displacement from the animated target
		int3 Velocity;  // change in offset over the last fixed step
	};

	float3 Coordinates(float3 position)
	{
		const float3 origin = mul(HairStrandsSkin::LoadBone(HeadBone, BoneCount * 3), float4(HeadFieldCentre, 1.0)) + PreviousToCurrent;
		return (position - origin) / CellSize + float3(15.5, 15.5, 35.5);
	}

	bool Inside(float3 p)
	{
		return all(p >= 0.0) && all(p < float3(Size) - 1.0);
	}

	uint Address(float3 p, uint corner, out float3 delta, out float weight)
	{
		const uint3 cell = uint3(p) + ((corner.xxx >> uint3(0, 1, 2)) & 1u);
		delta = p - float3(cell);
		const float3 w = 1.0 - abs(delta);
		weight = w.x * w.y * w.z;
		return (cell.z * Size.y + cell.y) * Size.x + cell.x;
	}
}

#endif
