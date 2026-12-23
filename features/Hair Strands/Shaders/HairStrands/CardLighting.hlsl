// Hair Strands: the Lighting shader for the cards of a hair: all of them where strands carry them,
// else those kept beside its strands (braids, twists, ties, buns and the hair gathered into them).
// Drawn in place of the game's card draw, which is hidden whole.
//
// Compiled with the defines of the hair's own Lighting permutation, as StrandLighting.hlsl is, so
// its pixel shader is Lighting.hlsl's and shades the cards as the game does: the card texture, its
// alpha test, the normal map, its blending. CardSkin.cs.hlsl has moved the vertices; every pass of
// the hair reads the same ones, so the passes' depths agree.

#if defined(VSHADER)
#	undef VSHADER
#	define HAIR_CARDS_VSHADER
#endif

#include "Lighting.hlsl"

#if defined(HAIR_CARDS_VSHADER)

#	include "HairStrands/Common.hlsli"

// The game's Lighting VS constants, still bound for the hair's pass.
cbuffer CardPerTechnique : register(b0)
{
	float4 HighDetailRange : packoffset(c0);
	float4 FogParam : packoffset(c1);
	float4 FogNearColor : packoffset(c2);
	float4 FogFarColor : packoffset(c3);
};

cbuffer CardPerFrame : register(b12)
{
	row_major float3x3 ScreenProj : packoffset(c0);
	row_major float4x4 Proj : packoffset(c4);
	row_major float4x4 ViewProj : packoffset(c8);
};

// Mirrors HairStrands::CardDrawCB (StrandRenderer.h).
cbuffer CardDraw : register(b7)
{
	float3 EyeDelta;  // skinning camera to this pass's camera
	float CardPad0;
	float3 PreviousEyeDelta;
	float CardPad1;
	// The material's UV offset (xy) and scale (zw): the depth prepass's Utility shader binds
	// another b1, without the Lighting shader's TexcoordOffset.
	float4 CardTexcoordOffset;
};

StructuredBuffer<HairStrands::CardVertex> CardVertices : register(t0);
StructuredBuffer<HairStrands::SkinnedCard> SkinnedCards : register(t1);

VS_OUTPUT main(uint vertexID : SV_VertexID)
{
	VS_OUTPUT vsout = (VS_OUTPUT)0;
	const HairStrands::CardVertex vertex = CardVertices[vertexID];

	const HairStrands::SkinnedCard skinned = SkinnedCards[vertexID];

	// Exact, so that every permutation puts a vertex at the same depth.
	precise const float3 position = skinned.Position + EyeDelta;
	const float3 previousPosition = skinned.PreviousPosition + PreviousEyeDelta;
	precise const float4 worldPosition = float4(position, 1.0);
	precise const float4 viewPos = mul(ViewProj, worldPosition);
	vsout.Position = viewPos;
	vsout.TexCoord0.xy = float2(vertex.U, vertex.V) * CardTexcoordOffset.zw + CardTexcoordOffset.xy;

#	if defined(SKINNED) || !defined(MODELSPACENORMALS)
	// As Lighting.hlsl's skinned vertex shader: the TBN rows turned with the vertex, as columns.
	const float3 normal = HairStrands::UnpackDirection(skinned.Normal);
	const float3 tangent = HairStrands::UnpackDirection(skinned.Tangent);
	const float3 bitangent = HairStrands::UnpackDirection(skinned.Bitangent);
	vsout.TBN0.xyz = float3(tangent.x, bitangent.x, normal.x);
	vsout.TBN1.xyz = float3(tangent.y, bitangent.y, normal.y);
	vsout.TBN2.xyz = float3(tangent.z, bitangent.z, normal.z);
#	endif

	vsout.WorldPosition = worldPosition;
	vsout.PreviousWorldPosition = float4(previousPosition, 1.0);
#	if defined(VC)
	vsout.Color = float4(vertex.Color & 0xFF, (vertex.Color >> 8) & 0xFF, (vertex.Color >> 16) & 0xFF, vertex.Color >> 24) / 255.0;
#	else
	// The mesh may have colours its material does not use.
	vsout.Color = 1.0.xxxx;
#	endif

	const bool reverseProjection = FrameBuffer::IsReverseProjection(Proj);
	float fogColorParam = min(FogParam.w,
		exp2(FogParam.z * log2(saturate(length(FrameBuffer::ToStandardClip(viewPos, reverseProjection)) * FogParam.y - FogParam.x))));
	vsout.FogParam.xyz = lerp(ColorManagement::SRGBToWorking(FogNearColor.xyz), ColorManagement::SRGBToWorking(FogFarColor.xyz), fogColorParam);
	vsout.FogParam.w = fogColorParam;

	vsout.ModelPosition = vertex.Position;

	return vsout;
}

#endif  // HAIR_CARDS_VSHADER
