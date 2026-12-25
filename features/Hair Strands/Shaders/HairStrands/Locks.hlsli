#ifndef __HAIR_STRANDS_LOCKS_HLSLI__
#define __HAIR_STRANDS_LOCKS_HLSLI__

// Single hairs on the cards of a hair drawn as strands (HAIR_LOCKS). A card texture has a few hundred
// texels across a lock's worth of hair; up close its hairs are a blur. Each vertex says how far across
// and how far along the hair it lies (CutLocks), and the hairs are drawn from that: three widths of them,
// each wandering lighter and darker, higher and lower along its length, and each gone before it is too fine
// for a pixel. Their mean is the texture as it is, so the hair keeps its colour from near to far.
//
// Lighting.hlsl and CardDepth.hlsl both shape the alpha with this: they must agree on it.

namespace HairStrandsLocks
{
	static const float3 HairWidth = float3(0.13, 0.05, 0.02);  // units
	static const float3 HairLength = float3(3.5, 2.5, 1.8);    // over which one changes, units
	static const float3 HairShare = float3(0.45, 0.35, 0.3);
	static const float ShadeRange = 0.4;      // how much lighter or darker one is
	static const float LockShadeRange = 0.1;  // and a whole lock
	static const float SlopeRange = 0.4;      // how far one leans across the hair
	static const float LiftRange = 0.14;      // and out of line along it
	static const float EdgeRange = 0.45;      // how far the texture's soft edges are parted into hairs
	static const float WispWidth = 0.12;      // units: of the wisps a card goes in as it gives way, wider where that is finer than WispPixels
	static const float WispLength = 14.0;     // units over which one changes
	static const float WispPixels = 2.0;
	static const float WispEdge = 4.0;

	struct Hairs
	{
		float Shade;  // of the colour
		float Slope;  // of the surface, across
		float Lift;   // of the fibre, off the surface
		float Edge;   // -1 to 1: hair or gap, where the texture is neither
		float Cover;  // scales the texture's alpha, from 1 up
		float Kept;   // what is left here of a card giving way to its strands
	};

	float Random(int2 a_cell)
	{
		uint h = (uint)a_cell.x * 0x9E3779B9u ^ (uint)a_cell.y * 0x85EBCA6Bu;
		h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
		h = (h ^ (h >> 12)) * 0x297A2D39u;
		return ((h ^ (h >> 15)) & 0xFFFF) / 32767.5 - 1.0;
	}

	// One hair's height at a place along it.
	float Along(int a_hair, float a_run, int a_kind)
	{
		const float run = a_run + (Random(int2(a_hair, a_kind + 7919)) + 1.0) * 32.0;
		const float j = floor(run);
		const float f = run - j;
		return lerp(Random(int2(a_hair * 4 + a_kind, (int)j)), Random(int2(a_hair * 4 + a_kind, (int)j + 1)), f * f * (3.0 - 2.0 * f));
	}

	// Height (x) and slope (y) of the hairs of one width.
	float2 OfWidth(float a_across, float a_run, int a_kind)
	{
		const float i = floor(a_across);
		const float f = a_across - i;
		const float a = Along((int)i, a_run, a_kind);
		const float b = Along((int)i + 1, a_run, a_kind);
		return float2(lerp(a, b, f * f * (3.0 - 2.0 * f)), (b - a) * 6.0 * f * (1.0 - f) * 0.67);
	}

	// What is left at a place of a card of which a_share is left. It goes wisp by wisp, each along the hair, so that what is
	// still there looks like hair whatever the share: scaling the alpha instead would leave the texture's fullest texels,
	// a scatter of blocks. The wisps are wide enough to be seen, so the share stays what it is from near to far.
	float Kept(float2 a_place, float a_pixel, float a_share)
	{
		float kept = 1.0;
		[branch] if (a_share < 1.0)
		{
			const float octave = max(log2(max(a_pixel, 1e-6) * WispPixels / WispWidth), 0.0);
			const int k = (int)octave;
			const float2 place = a_place / float2(WispWidth * exp2(k), WispLength);
			const float wisp = lerp(OfWidth(place.x, place.y, 11 + k).x, OfWidth(place.x * 0.5, place.y, 12 + k).x, octave - k);
			const float gone = 1.0 - 2.0 * a_share;
			kept = saturate((wisp - 1.15 * gone * lerp(0.55, 1.0, gone * gone)) * WispEdge + 0.5);
		}
		return kept;
	}

	// a_place: units across and along the hair. a_look: the lock's seed, 0 where no hairs are drawn; what its alpha
	// is scaled by, or below 1 how much of the card is left; and what its colour is scaled by.
	Hairs Draw(float2 a_place, float3 a_look)
	{
		const float seed = a_look.x;
		Hairs hairs = { a_look.z, 0.0, 0.0, 0.0, max(a_look.y, 1.0), 1.0 };
		// How many of each width go in a pixel.
		const float pixel = length(float2(ddx(a_place.x), ddy(a_place.x)));
		hairs.Kept = Kept(a_place, pixel, a_look.y);
		[branch] if (seed > 0.0)
		{
			float2 sum = 0.0;
			[unroll] for (int k = 0; k < 3; ++k)
			{
				const float shown = HairShare[k] * (1.0 - smoothstep(0.25, 0.7, pixel / HairWidth[k]));
				if (shown > 0.0)
					sum += shown * OfWidth(a_place.x / HairWidth[k], a_place.y / HairLength[k], k);
			}
			hairs.Shade *= 1.0 + ShadeRange * sum.x + LockShadeRange * (seed - 0.5);
			hairs.Slope = SlopeRange * sum.y;
			hairs.Lift = LiftRange * sum.x;
			hairs.Edge = sum.x;
		}
		return hairs;
	}

	// The texture's alpha with its soft edges parted into hairs. Where it is full or empty it stays so.
	float Coverage(float a_alpha, Hairs a_hairs)
	{
		a_alpha = saturate(a_alpha * a_hairs.Cover);
		return saturate(a_alpha + EdgeRange * a_hairs.Edge * 4.0 * a_alpha * (1.0 - a_alpha)) * a_hairs.Kept;
	}
}

#endif  // __HAIR_STRANDS_LOCKS_HLSLI__
