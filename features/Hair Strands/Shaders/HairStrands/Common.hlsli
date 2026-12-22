#ifndef __HAIR_STRANDS_COMMON_HLSLI__
#define __HAIR_STRANDS_COMMON_HLSLI__

// Buffer layouts shared by the strand compute shaders and the strand and card vertex shaders.
// Mirror Strands::RestPoint / StrandInfo / CardVertex (StrandGenerator.h) and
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
		uint Binding;  // own arc fraction (unorm16) | fractional guide index (5.11) << 16
	};

	// A vertex of the cards kept as cards (braids, ties, the hair gathered into them).
	struct CardVertex
	{
		float3 Position;  // bind pose, skin space
		float U;
		float3 Normal;
		float V;
		float3 Tangent;    // the first row of Lighting.hlsl's TBN
		uint Bones01;      // palette bones, 16 bits each: skin-instance bones, then chain joints
		float3 Bitangent;  // the second row
		uint Bones23;
		uint Weights;  // four unorm8 weights
		uint3 Pad;
	};

	struct StrandInfo
	{
		float Length;
		float Random;
		uint Guide;  // the simulated strand this one follows most (itself for a guide)
		float ClumpRandom;
		float Width;       // relative: scales RootWidth and TipWidth (1 for converted hair)
		uint Curl;         // how curly the cards are painted along it: four unorm8 from root to tip
		float CurlShift;   // added to the distance from the root its waves and curls are drawn from
		uint NearGuides;   // two more guides it follows, 16 bits each,
		uint NearWeights;  // and how much (unorm16 each); the first guide has the rest
	};

	struct SkinnedPoint
	{
		float3 Position;  // camera-relative, this frame
		float PreviousNormalX;
		float3 PreviousPosition;  // relative to the previous frame's camera
		float PreviousNormalY;
		float3 Normal;
		float PreviousNormalZ;
	};

	// One simulated guide point. Positions are relative to the camera of the simulation that
	// wrote them; offsets are from the point's target (its skinned rest position) and so hold
	// for any camera.
	struct GuidePoint
	{
		float4 Rotation;    // transported frame from the target to the drawn curve
		float3 Position;    // at the last step
		float Hold;         // the rest point's: 0 swings freely, 1 stays where it is styled
		float3 Velocity;    // units/s
		float Restarted;    // 1 if the strand restarted at its targets this frame
		float3 StepOffset;  // Position - target at the last step
		float Pad0;
		float3 PreviousStepOffset;  // the same at the step before
		float Pad1;
		float3 Offset;  // drawn this frame: the step offsets interpolated to the frame
		float Pad2;
		float3 PreviousOffset;  // drawn last frame (motion vectors)
		float Pad3;
	};
}

#endif  // __HAIR_STRANDS_COMMON_HLSLI__
