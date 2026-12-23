#ifndef __HAIR_STRANDS_GUIDE_GRID_HLSLI__
#define __HAIR_STRANDS_GUIDE_GRID_HLSLI__

#include "HairStrands/Skinning.hlsli"

// Hair styled side by side moves as one lock. The grid holds what the guides styled in each part of
// the hair are doing: how far they are from their places on the head, and how fast that changes.
// It lies over the styled shape (bind pose, round the skull), not over where the hair is now: hair
// that swings past other hair does not stick to it, and the grid never slides through the hair.
//
// Rebuilt every step. Scatter and gather with the same tetrahedral weights. Signed fixed point keeps
// accumulation order independent on SM5. Up to 4096 x 16 samples, each component at most 16384, fit in
// int32. CardsToStrands::StrandSimulator::Frame (Motion.cpp) sums the same whole numbers.
namespace HairStrandsGrid
{
	static const uint3 Size = uint3(16, 16, 24);
	static const uint Corners = 4;
	static const float CellSize = 3.0;  // units: a little more than the guides' points lie apart
	static const float Scale = 4096.0;
	static const float OffsetScale = Scale / 32.0;   // of an offset in units, up to MaxOffset
	static const float VelocityScale = Scale / 2.0;  // of a step's change of it, up to MaxVelocity
	static const float MaxOffset = 128.0;
	static const float MaxVelocity = 8.0;

	struct Cell
	{
		int Mass;
		int3 Offset;    // displacement from the animated target
		int3 Velocity;  // change in offset over the last fixed step
	};

	// The grid coordinates of a point styled at a_rest (bind pose, skin space).
	float3 Coordinates(float3 a_rest)
	{
		return (a_rest - HeadFieldCentre) / CellSize + float3(7.5, 7.5, 17.5);
	}

	bool Inside(float3 p)
	{
		return all(p >= 0.0) && all(p < float3(Size) - 1.0);
	}

	uint Address(float3 p, uint corner, out float weight)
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
		return (cell.z * Size.y + cell.y) * Size.x + cell.x;
	}
}

#endif
