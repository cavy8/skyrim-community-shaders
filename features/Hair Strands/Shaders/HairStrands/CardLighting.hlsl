// Hair Strands: the Lighting shader for the cards of a hair: all of them where strands carry them,
// else those kept beside its strands (braids, twists, ties, buns and the hair gathered into them).
// Drawn in place of the game's card draw, which is hidden whole.
//
// Compiled with the defines of the hair's own Lighting permutation, as StrandLighting.hlsl is, so
// its pixel shader is Lighting.hlsl's and shades the cards as the game does: the card texture, its
// alpha test, the normal map, its blending. CardSkin.cs.hlsl has worked out how the places on the cards
// that the vertices go with move; every pass of the hair reads the same, so the passes' depths agree.
//
// With HAIR_LOCKS the cards are cut into locks (CutLocks) and drawn as strands: Lighting.hlsl draws single
// hairs on them (Locks.hlsli) where the vertices say they lie, and lights them along the painted hair.

#if defined(VSHADER)
#	undef VSHADER
#	define HAIR_CARDS_VSHADER
#endif

#if defined(HAIR_LOCKS)
#	include "HairStrands/Locks.hlsli"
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
	float3 EyeDelta;   // skinning camera to this pass's camera
	float StrayPixel;  // half the least width a single hair is drawn with, per unit of distance
	float3 PreviousEyeDelta;
	float CardPad1;
	// The material's UV offset (xy) and scale (zw): the depth prepass's Utility shader binds
	// another b1, without the Lighting shader's TexcoordOffset.
	float4 CardTexcoordOffset;
	float RestSpread;  // how much of its depth (CardVertex::ShareDepth) hair has that lies as styled
	float FullSpread;  // and hair that has moved far from there
	float UnderDepth;  // units: how far under the locks this is drawn, to fill where they part; 0: these are the locks
	float RestStrays;  // the share of the single hairs drawn that is seen on hair that lies as styled
	float Cover;       // scales the texture's alpha
	float Shade;       // and its colour
	float2 CardPad2;
};

StructuredBuffer<HairStrands::CardVertex> CardVertices : register(t0);
StructuredBuffer<HairStrands::MovedCard> Movers : register(t1);

// Half the width of a single hair at its root (units).
static const float StrayHalfWidth = 0.012;
// Some are wisps of several hairs: this share of them, and up to this much wider.
static const float WispShare = 0.45;
static const float WispWidth = 6.0;
// They are hair themselves: what is painted where they left the card only says where they end.
static const float StrayCover = 3.0;

VS_OUTPUT main(uint vertexID : SV_VertexID)
{
	VS_OUTPUT vsout = (VS_OUTPUT)0;
	const HairStrands::CardVertex vertex = CardVertices[vertexID];

	const HairStrands::MovedCard mover = Movers[vertex.Mover], nextMover = Movers[vertex.NextMover];

	// Exact, so that every permutation puts a vertex at the same depth.
	precise const float share = (vertex.ShareDepth & 0xFFFF) / 65535.0;
	precise const float4 row0 = lerp(mover.Rows[0], nextMover.Rows[0], share);
	precise const float4 row1 = lerp(mover.Rows[1], nextMover.Rows[1], share);
	precise const float4 row2 = lerp(mover.Rows[2], nextMover.Rows[2], share);
	precise float4 rest = float4(vertex.Position, 1.0);
	precise float4 previousRest = rest;
#	if defined(HAIR_LOCKS)
	// Locks leave the plane of their card, a little as styled and more the further they have moved; what fills
	// in under them keeps under them.
	precise const float parted = lerp(mover.Parted, nextMover.Parted, share);
	{
		precise const float3 outward = HairStrands::UnpackDirection(vertex.Outward);
		precise const float depth = ((int)vertex.ShareDepth >> 16) / 32767.0 * 2.0;
		precise const float under = UnderDepth * (0.35 + 0.65 * parted);
		rest.xyz += outward * (depth * lerp(RestSpread, FullSpread, parted) - under);
		const float previousParted = lerp(mover.PreviousParted, nextMover.PreviousParted, share);
		previousRest.xyz += outward * (depth * lerp(RestSpread, FullSpread, previousParted) - UnderDepth * (0.35 + 0.65 * previousParted));
	}
#	endif
	precise float3 position = float3(dot(row0, rest), dot(row1, rest), dot(row2, rest)) + EyeDelta;
	float3 previousPosition = PreviousEyeDelta + float3(dot(lerp(mover.PreviousRows[0], nextMover.PreviousRows[0], share), previousRest),
													 dot(lerp(mover.PreviousRows[1], nextMover.PreviousRows[1], share), previousRest), dot(lerp(mover.PreviousRows[2], nextMover.PreviousRows[2], share), previousRest));
	precise const float3x3 turn = float3x3(row0.xyz, row1.xyz, row2.xyz);
#	if defined(HAIR_LOCKS)
	// A single hair is a line: it is given its width here, square to the view. No thinner than a pixel. Some
	// are seen only on hair that has moved.
	float hairAside = 0.0;
	if (vertex.Hair & (2u << 24)) {
		const float along = (vertex.Place >> 16) / 256.0;
		precise const float wisp = 1.0 + (WispWidth - 1.0) * saturate((frac((vertex.Place & 0xFFFF) * 0.6180340) - (1.0 - WispShare)) / WispShare);
		precise const float3 across = cross(mul(turn, HairStrands::UnpackDirection(vertex.Bitangent)), position);
		precise const float halfWidth = max(StrayHalfWidth * wisp * (1.0 - along * along), StrayPixel * length(position));
		precise const float seen = saturate((lerp(RestStrays, 1.0, parted) * 1.1 - (vertex.Place & 0xFFFF) / 65535.0) * 10.0);
		precise const float3 aside = across * (((vertex.Hair & (4u << 24)) ? halfWidth : -halfWidth) * seen * rsqrt(max(dot(across, across), 1e-6)));
		hairAside = (vertex.Hair & (4u << 24)) ? halfWidth : -halfWidth;
		position += aside;
		previousPosition += aside;
	}
#	endif
	precise const float4 worldPosition = float4(position, 1.0);
	precise const float4 viewPos = mul(ViewProj, worldPosition);
	vsout.Position = viewPos;
	vsout.TexCoord0.xy = float2(vertex.U, vertex.V) * CardTexcoordOffset.zw + CardTexcoordOffset.xy;

#	if defined(SKINNED) || !defined(MODELSPACENORMALS)
	// As Lighting.hlsl's skinned vertex shader: the TBN rows turned with the vertex, as columns.
	const float3 normal = normalize(mul(turn, HairStrands::UnpackDirection(vertex.Normal)));
	const float3 tangent = normalize(mul(turn, HairStrands::UnpackDirection(vertex.Tangent)));
	const float3 bitangent = normalize(mul(turn, HairStrands::UnpackDirection(vertex.Bitangent)));
	vsout.TBN0.xyz = float3(tangent.x, bitangent.x, normal.x);
	vsout.TBN1.xyz = float3(tangent.y, bitangent.y, normal.y);
	vsout.TBN2.xyz = float3(tangent.z, bitangent.z, normal.z);
#	endif

#	if defined(HAIR_LOCKS)
	vsout.HairPlace.xy = float2((vertex.Place & 0xFFFF) / 1024.0 - 1.0 + hairAside, (vertex.Place >> 16) / 256.0);
	vsout.HairPlace.zw = float2((int)(vertex.Hair << 24) >> 24, (int)(vertex.Hair << 16) >> 24) / 127.0;
	vsout.HairSeed = float3(((vertex.Hair >> 16) & 0xFF) / 255.0, (vertex.Hair & (2u << 24)) ? StrayCover : Cover, Shade);
	// Only hair that parts wants filling in: a triangle with a corner that is no number is not drawn.
	if (UnderDepth > 0.0 && !(vertex.Hair & (1u << 24)))
		vsout.Position = asfloat(0x7FC00000u);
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
