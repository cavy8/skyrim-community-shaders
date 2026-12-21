#ifndef __HAIR_STRANDS_GUIDE_GRID_HLSLI__
#define __HAIR_STRANDS_GUIDE_GRID_HLSLI__

#include "HairStrands/Skinning.hlsli"

// One temporary grid per dispatch, reused across actors. Scatter and gather with
// the same tetrahedral weights. Signed fixed point keeps accumulation order independent
// on SM5. Up to 4096 x 32 samples, each component at most 8192, fits in int32.
namespace HairStrandsGrid
{
	static const uint3 Size = uint3(32, 32, 48);
	static const uint Corners = 4;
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
		// Sample at the time of the stored guides. A frame can start part way
		// through a step or contain several, so anchoring at the last render
		// pose makes the grid slide through the hair even at constant speed.
		const float4 centre = float4(HeadFieldCentre, 1.0);
		const float3 start = mul(HairStrandsSkin::LoadBone(HeadBone, BoneCount * 3), centre) + PreviousToCurrent;
		const float3 end = mul(HairStrandsSkin::LoadBone(HeadBone, 0), centre);
		const float f = FirstStep + (float(GridStep) - 1.0) * StepFraction;
		const float3 origin = lerp(start, end, f);
		return (position - origin) / CellSize + float3(15.5, 15.5, 35.5);
	}

	bool Inside(float3 p)
	{
		return all(p >= 0.0) && all(p < float3(Size) - 1.0);
	}

	uint Address(float3 p, uint corner, out float3 delta, out float weight)
	{
		// Split each cube into six tetrahedra along its main diagonal. Walk
		// from 000 to 111 in descending fractional coordinate order. Ties
		// prefer X, then Y, then Z. Their intervening weights vanish on the
		// shared face, so both tetrahedra interpolate the same value there.
		const float3 f = frac(p);
		const uint first = f.x >= max(f.y, f.z) ? 1u : (f.y >= f.z ? 2u : 4u);
		const uint last = f.z <= min(f.x, f.y) ? 4u : (f.y <= f.x ? 2u : 1u);
		const float hi = max(f.x, max(f.y, f.z));
		const float lo = min(f.x, min(f.y, f.z));
		const float mid = max(min(f.x, f.y), min(max(f.x, f.y), f.z));
		const uint mask = corner == 0 ? 0u : (corner == 1 ? first : (corner == 2 ? 7u ^ last : 7u));
		weight = corner == 0 ? 1.0 - hi : (corner == 1 ? hi - mid : (corner == 2 ? mid - lo : lo));
		const uint3 cell = uint3(p) + ((mask.xxx >> uint3(0, 1, 2)) & 1u);
		delta = p - float3(cell);
		return (cell.z * Size.y + cell.y) * Size.x + cell.x;
	}
}

#endif
