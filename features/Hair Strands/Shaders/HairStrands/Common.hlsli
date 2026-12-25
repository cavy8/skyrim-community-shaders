#ifndef __HAIR_STRANDS_COMMON_HLSLI__
#define __HAIR_STRANDS_COMMON_HLSLI__

// Buffer layouts shared by the strand compute shaders and the strand and card vertex shaders.
// Mirror Strands::RestPoint / StrandInfo (StrandAsset.h), DrawnCardVertex / CardMover (CardMovers.h) and
// Strands::SkinnedPoint / GuidePoint (StrandRenderer.h).
namespace HairStrands
{
	struct RestPoint
	{
		float3 Position;  // bind pose, skin space
		float U;
		float3 Normal;
		float V;
		uint Bones01;  // skin-instance bone indices, 16 bits each
		uint Bones23;
		uint Weights;  // three unorm8 weights (the fourth bone has the rest), then the unorm8 hold
		uint Binding;  // how far along its strand it lies (arc fraction, unorm16)
	};

	// A vertex of the cards drawn. It goes with one mover, or two along the hair.
	struct CardVertex
	{
		float3 Position;  // bind pose, skin space
		uint Normal;      // PackDirection
		uint Tangent;     // the first row of Lighting.hlsl's TBN
		uint Bitangent;   // the second row
		float U;
		float V;
		uint Color;  // RGBA8
		uint Hair;   // the way the hair on it runs along Tangent and Bitangent (snorm8 each), then the unorm8 of its lock (0: no single hairs are drawn on it), then 1 where it is loose, then seven bits of how thickly strands grow about it
		uint Place;  // where it lies on the hair, units: across (6.10 bits, from -1) and along (8.8 bits)
		uint Mover;
		uint NextMover;
		uint Share;  // of NextMover (unorm16)
	};

	// A point of a strand laid on a card, along the hair painted there. Its two sides are drawn from the one point.
	struct StrandNode
	{
		float3 Position;  // on the card, bind pose, skin space
		uint Normal;      // PackDirection; faces off the head
		uint Tangent;     // the rows of the card's TBN
		uint Bitangent;
		float U;
		float V;
		uint AcrossUV;  // how the texture runs across the hair, per unit (two halves)
		uint Color;     // RGBA8
		uint4 Movers;   // two of its lock, and two of the lock it leans to
		uint Shares;    // of each pair's second (unorm16)
		uint Place;     // CardVertex::Place
		uint Hair;      // CardVertex::Hair, but last the unorm8 of how far it may leave the card
		uint Strand;    // its seed (16 bits), and how far along it this is (unorm16)
		uint Off;       // units across from the middle of its lock (snorm16 of 4), how much it leans to the other (unorm8), 1 where across is against normal x flow
		uint Curl;      // how far the curl painted there turns it from the way of the hair, towards across (snorm16 of pi / 2), and lifts it off its card (snorm16, units)
	};

	// A place on the cards drawn whose motion is worked out for the vertices about it: on kept cards (braids,
	// ties, the hair gathered into them), which go with their bones, or on hair carried by strands.
	struct CardMover
	{
		float3 Position;  // bind pose, skin space
		uint Bones01;     // palette bones, 16 bits each: skin-instance bones, then chain joints
		uint Bones23;
		uint Weights;    // four unorm8 weights
		uint Guides[3];  // the six simulated strands that carry it, 16 bits each
		uint Along[3];   // where along each it is, in points, 5.11 bits each
		uint Follow[2];  // how much of each, six unorm8 (0: it goes with its bones alone), then unorm8 how much of their motion it takes, and the unorm8 hold
		uint Clump;      // of a lock: what tells it from those beside it
	};

	// What a mover does to the vertices that go with it (CardSkin.cs.hlsl): skin space to camera-relative, three rows.
	struct MovedCard
	{
		float4 Rows[3];
		float4 PreviousRows[3];  // last frame's, relative to its camera
		float Parted;            // 0 where the hair lies as styled, to 1 where it has moved far from that
		float PreviousParted;
		// A spring drawn after the hair here, that comes late and swings past it (units, camera-relative axes): how far
		// from it the spring is now, and was last frame,
		float3 Trail;
		float3 PreviousTrail;
		// where it is, from where the hair is styled, and how fast it goes.
		float3 Swing;
		float3 SwingVelocity;
	};

	// Unit vectors as two snorm16 on an octahedron unfolded to a square.
	uint PackDirection(float3 a_n)
	{
		float2 p = a_n.xy / max(abs(a_n.x) + abs(a_n.y) + abs(a_n.z), 1e-9);
		if (a_n.z < 0.0)
			p = (1.0 - abs(p.yx)) * (p >= 0.0 ? 1.0 : -1.0);
		const int2 q = (int2)round(clamp(p, -1.0, 1.0) * 32767.0);
		return (q.x & 0xFFFF) | (q.y << 16);
	}

	float3 UnpackDirection(uint a_packed)
	{
		const float2 p = float2((int)(a_packed << 16) >> 16, (int)a_packed >> 16) / 32767.0;
		float3 n = float3(p, 1.0 - abs(p.x) - abs(p.y));
		if (n.z < 0.0)
			n.xy = (1.0 - abs(n.yx)) * (n.xy >= 0.0 ? 1.0 : -1.0);
		return normalize(n);
	}

	// Hair that starts away from the scalp, as the upper layers of long hair do, would show a straight row of blunt ends. There each
	// strand starts at its own distance from the root, up to OpenStart units or OpenShare of its length, and comes to its width over
	// OpenTaper. StrandGenerator.cpp counts on the same (StartsAt).
	static const float OpenStart = 6.0;
	static const float OpenShare = 0.4;
	static const float OpenTaper = 1.5;

	struct StrandInfo
	{
		float Length;
		float Random;
		uint Guide;  // the simulated strand this one follows most (itself for a guide)
		float ClumpRandom;
		float Width;       // relative: scales RootWidth and TipWidth (1 for converted hair); below 0: as much, but it starts in the open (OpenStart)
		uint Curl;         // how curly the cards are painted along it: four unorm8 from root to tip
		float CurlShift;   // added to the distance from the root its waves and curls are drawn from
		uint NearGuides;   // two more guides it follows, 16 bits each,
		uint NearWeights;  // and how much (unorm16 each); the first guide has the rest
		float Stiffness;   // scales the style's stiffness: a braid stands out further than loose hair
	};

	struct SkinnedPoint
	{
		float3 Position;  // camera-relative, this frame
		float PreviousNormalX;
		float3 PreviousPosition;  // relative to the previous frame's camera
		float PreviousNormalY;
		float3 Normal;  // 1 long where the hair lies as styled, to 2 where it has come loose
		float PreviousNormalZ;
	};

	// One simulated guide point. Positions are relative to the camera of the simulation that
	// wrote them; offsets are from the point's target (its skinned rest position) and so hold
	// for any camera.
	struct GuidePoint
	{
		float4 Rotation;            // transported frame from the target to the drawn curve
		float3 Position;            // at the last step
		float Hold;                 // the rest point's: 0 swings freely, 1 stays where it is styled
		float3 Velocity;            // units/s
		float Restarted;            // 1 if the strand restarted at its targets this frame
		float3 StepOffset;          // Position - target at the last step
		float StillSteps;           // of the strand: how long it has lain still out of its place, then how far on its way back it is (StrandSim.cs.hlsl)
		float3 PreviousStepOffset;  // the same at the step before
		float SunkSteps;            // of the strand: how long it has lain deep in the body, then how far it is drawn out over it
		float3 Offset;              // drawn this frame: the step offsets interpolated to the frame
		float Pad2;
		float3 PreviousOffset;  // drawn last frame (motion vectors)
		float Pad3;
	};

	// What a guide point does to the cards about it, as a bone: skin-space position to how far it moves a
	// vertex there from where that is styled (camera-relative axes), three rows. Where a vertex lies off
	// the guide turns with the guide, so a braid or a wide lock keeps its shape.
	struct GuideJoint
	{
		float4 Rows[3];
	};
}

#endif  // __HAIR_STRANDS_COMMON_HLSLI__
