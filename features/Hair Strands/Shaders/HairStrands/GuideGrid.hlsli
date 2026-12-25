#ifndef __HAIR_STRANDS_GUIDE_GRID_HLSLI__
#define __HAIR_STRANDS_GUIDE_GRID_HLSLI__

#include "HairStrands/Skinning.hlsli"

// Hair styled side by side moves as one lock, and each lock goes its own way. The grid holds what the guides
// styled in each part of the hair are doing: how far they are from their places on the head, and how fast that
// changes. It has a layer for all of them, and four among which the locks are shared out: a guide hardly ever
// finds another lock than its own near it in its lock's layer.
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
	static const uint LockLayers = 4;  // and after them the one of all hair
	static const uint LayerCells = 16 * 16 * 24;
	static const float CellSize = 3.0;  // units: a little more than the guides' points lie apart
	static const float Scale = 4096.0;
	static const float OffsetScale = Scale / 32.0;   // of an offset in units, up to MaxOffset
	static const float VelocityScale = Scale / 2.0;  // of a step's change of it, up to MaxVelocity
	static const float MaxOffset = 128.0;
	static const float MaxVelocity = 8.0;

	// A lock is the guides nearest to one of these places, one strewn in each block of the styled hair this large (units).
	static const float3 LockSize = float3(3.5, 3.5, 12.0);

	struct Lock
	{
		uint Layer;
		float4 Own;  // what is its own about it, -1 to 1 each
	};

	uint Mix(uint a_x)
	{
		a_x ^= a_x >> 16;
		a_x *= 0x85EBCA6Bu;
		a_x ^= a_x >> 13;
		a_x *= 0xC2B2AE35u;
		return a_x ^ (a_x >> 16);
	}

	// Of the guide that starts at rest point a_base. What counts is where it lies past its middle: hair parts there, not at its roots.
	Lock LockOf(uint a_base)
	{
		const float3 p = (RestPoints[a_base + GuidePoints * 5 / 8].Position - HeadFieldCentre) / LockSize;
		const int3 at = int3(floor(p));
		float nearest = 1e9;
		uint lock = 0;
		[loop] for (int k = 0; k < 27; ++k)
		{
			const int3 block = at + int3(k % 3, (k / 3) % 3, k / 9) - 1;
			const uint seed = Mix(uint(block.x) * 73856093u ^ uint(block.y) * 19349663u ^ uint(block.z) * 83492791u);
			const float3 away = float3(block) + float3((seed.xxx >> uint3(0, 8, 16)) & 0xFF) / 255.0 - p;
			const float off = dot(away, away);
			if (off < nearest) {
				nearest = off;
				lock = seed;
			}
		}
		Lock result;
		result.Layer = lock >> 30;
		result.Own = float4((Mix(lock + 1).xxxx >> uint4(0, 8, 16, 24)) & 0xFF) / 127.5 - 1.0;
		return result;
	}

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
