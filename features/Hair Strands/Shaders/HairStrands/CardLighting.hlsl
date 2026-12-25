// Hair Strands: the Lighting shader for the cards of a hair: all of them where strands carry them,
// else those kept beside its strands (braids, twists, ties, buns and the hair gathered into them).
// Drawn in place of the game's card draw, which is hidden whole.
//
// Compiled with the defines of the hair's own Lighting permutation, as StrandLighting.hlsl is, so
// its pixel shader is Lighting.hlsl's and shades the cards as the game does: the card texture, its
// alpha test, the normal map, its blending. CardSkin.cs.hlsl has worked out how the places on the cards
// that the vertices go with move; every pass of the hair reads the same, so the passes' depths agree.
//
// With HAIR_LOCKS the cards are cut into locks and strands are laid on them (CutLocks). Both are drawn here: where the hair
// has moved the strands come off the card and the card thins out. Lighting.hlsl draws single hairs on them (Locks.hlsli)
// where the vertices say they lie, and lights them along the painted hair.

#if defined(VSHADER)
#	undef VSHADER
#	define HAIR_CARDS_VSHADER
#endif

#define HAIR_CARDS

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
	float3 EyeDelta;       // skinning camera to this pass's camera
	float LeastHalfWidth;  // of a strand, per unit of distance
	float3 PreviousEyeDelta;
	uint DrawStrands;  // 1: strands are drawn (t2), 0: cards
	// The material's UV offset (xy) and scale (zw): the depth prepass's Utility shader binds
	// another b1, without the Lighting shader's TexcoordOffset.
	float4 CardTexcoordOffset;
	float Spread;     // how far strands leave their card
	float HalfWidth;  // of a strand, units
	float Flyaways;   // the share of them that stray
	float Gather;     // how far cards give way to their strands where the hair has moved; 1: altogether
	float Styled;     // how much of their width strands have where it has not
	uint Grown;       // 1: the strands grow under the cards (StrandLighting.hlsl), and cards give way where those are
	uint Forward;     // 1: the hair's cards are blended, and so lit forward
};

StructuredBuffer<HairStrands::CardVertex> CardVertices : register(t0);
StructuredBuffer<HairStrands::MovedCard> Movers : register(t1);
StructuredBuffer<HairStrands::StrandNode> StrandNodes : register(t2);

// What is drawn at a vertex.
struct Corner
{
	precise float3 Position;  // camera-relative
	float3 PreviousPosition;
	float3 Normal;
	float3 Tangent;
	float3 Bitangent;
	float2 UV;
	float2 Place;  // units across and along the hair
	float2 Way;    // the way the hair runs, along tangent and bitangent
	float3 Look;   // HairStrandsLocks::Draw
	uint Color;
	float3 ModelPosition;
};

// How two movers, or two pairs of them, move what lies between.
struct Motion
{
	precise float4 Rows[3];
	float4 PreviousRows[3];
	precise float Parted;
	float PreviousParted;
	precise float3 Trail;
	float3 PreviousTrail;

	float3 Apply(float3 a_p) { return float3(dot(Rows[0], float4(a_p, 1.0)), dot(Rows[1], float4(a_p, 1.0)), dot(Rows[2], float4(a_p, 1.0))); }
	float3 ApplyPrevious(float3 a_p) { return float3(dot(PreviousRows[0], float4(a_p, 1.0)), dot(PreviousRows[1], float4(a_p, 1.0)), dot(PreviousRows[2], float4(a_p, 1.0))); }
	float3 Turn(float3 a_d) { return float3(dot(Rows[0].xyz, a_d), dot(Rows[1].xyz, a_d), dot(Rows[2].xyz, a_d)); }
	float3 TurnPrevious(float3 a_d) { return float3(dot(PreviousRows[0].xyz, a_d), dot(PreviousRows[1].xyz, a_d), dot(PreviousRows[2].xyz, a_d)); }
};

Motion Mixed(HairStrands::MovedCard a_a, HairStrands::MovedCard a_b, float a_share)
{
	Motion motion;
	[unroll] for (uint k = 0; k < 3; ++k)
	{
		motion.Rows[k] = lerp(a_a.Rows[k], a_b.Rows[k], a_share);
		motion.PreviousRows[k] = lerp(a_a.PreviousRows[k], a_b.PreviousRows[k], a_share);
	}
	motion.Parted = lerp(a_a.Parted, a_b.Parted, a_share);
	motion.PreviousParted = lerp(a_a.PreviousParted, a_b.PreviousParted, a_share);
	motion.Trail = lerp(a_a.Trail, a_b.Trail, a_share);
	motion.PreviousTrail = lerp(a_a.PreviousTrail, a_b.PreviousTrail, a_share);
	return motion;
}

#	if defined(HAIR_LOCKS)

// Strands. As styled they lie on their card, a few deep, where the hair they stand for is painted, and read its
// texture there: they are the card again, with an edge to it. Where the hair has moved they gather into round locks
// that wander and fray, each going a little its own way after the lock, and the card under them thins out: there are
// only strands there, however the hair is thrown about.
static const float2 Gathered = float2(0.55, 0.9);  // how far a lock's strands go from flat to round, at its root and at its tip
static const float LockRadius = 0.45;              // units
static const float WispRadius = 0.2;               // of each of the wisps a lock is made of, WispWidth of it apiece
static const float WispWidth = 0.3;
static const float TipRadius = 0.35;                       // the share of both that is left at the tip
static const float LayerDepth = 0.12;                      // units: how far off the card the furthest strands lie as styled
static const float3 WanderSize = float3(0.35, 0.2, 0.05);  // units: how far a lock, a wisp and a strand stray from their line,
static const float3 WanderRate = float3(0.2, 0.35, 0.6);   // turning so much a unit
static const float StraySize = 0.6;                        // and a flyaway
static const float OwnTrail = 0.15;                        // how differently the strands of a wisp trail
static const float2 TrailTaken = float2(-0.1, 0.7);        // how much of the trail a strand takes, least and most
static const float TipLength = 0.25;                       // the share of a strand over which it thins to its point
static const float StrandCover = 1.7;                      // a strand is hair: the texture's gaps are parted finer
static const float DeepShade = 0.3;                        // how much darker the innermost strands of a lock are
static const float Roundness = 0.6;                        // how far a lock's strands are lit as the round thing it is
static const float StrandsGrown = 0.05;                    // how far parted hair is when its strands have their width, where they lie unseen as styled
static const float FreeRamp = 4.0;                         // units from the roots over which strands come to leave their card, as HairLocks.cpp has it
static const float StyledLift = 0.3;                       // the share of its depth a painted curl has as styled
static const float2 CardGone = float2(0.05, 0.45);         // how far parted hair is when its card starts to go, and when it has

float Hash(float a_seed, float a_k) { return frac(a_seed * (0.6180340 + 0.1031 * a_k) + 0.7548777 * a_k); }

// Where across (x) and off (y) its card a strand lies, from where it is painted. a_seeds: of the strand, its wisp and its
// lock. a_parted: how far the hair has come loose.
precise float2 Aside(float3 a_seeds, float a_off, float a_run, float a_along, float a_parted, out float2 o_round)
{
	const float4 turns = 6.2831853 * float4(Hash(a_seeds.x, 1.0), Hash(a_seeds.y, 1.0), Hash(a_seeds.x, 3.0), Hash(a_seeds.y, 3.0));
	precise const float2 disc = sqrt(Hash(a_seeds.x, 2.0)) * float2(cos(turns.x), sin(turns.x));
	precise const float angle = turns.y + 0.12 * a_run * (Hash(a_seeds.z, 2.0) - 0.5);
	const float narrow = lerp(1.0, TipRadius, a_along * a_along);
	o_round = (LockRadius - WispRadius) / LockRadius * float2(cos(angle), sin(angle)) + WispRadius / LockRadius * disc;
	const float lockTurn = 6.2831853 * Hash(a_seeds.z, 5.0);
	precise float2 wander = WanderSize.x * sin(WanderRate.x * float2(1.1, 0.9) * a_run + lockTurn * float2(1.0, 1.7));
	// What strays within a lock draws together where the lock does, or its tip would be a tassel.
	wander += WanderSize.y * narrow * sin(WanderRate.y * float2(1.1, 0.8) * a_run + turns.w * float2(1.0, 2.3));
	wander += (Hash(a_seeds.x, 7.0) < Flyaways ? StraySize : WanderSize.z * narrow) * sin(WanderRate.z * float2(1.2, 0.9) * a_run + turns.z * float2(1.0, 1.9));
	precise const float2 styled = float2(0.0, LayerDepth * disc.y);
	precise const float2 loose = float2(-a_off * lerp(Gathered.x, Gathered.y, a_along), 0.0) + LockRadius * narrow * o_round + wander;
	return lerp(styled, loose * Spread, a_parted);
}

Corner StrandCorner(uint a_vertex)
{
	const HairStrands::StrandNode node = StrandNodes[a_vertex >> 1];
	const float hand = (a_vertex & 1) ? 1.0 : -1.0;
	const float lean = ((node.Off >> 16) & 0xFF) / 255.0;
	Motion motion = Mixed(Movers[node.Movers.x], Movers[node.Movers.y], (node.Shares & 0xFFFF) / 65535.0);
	{
		const Motion beside = Mixed(Movers[node.Movers.z], Movers[node.Movers.w], (node.Shares >> 16) / 65535.0);
		[unroll] for (uint k = 0; k < 3; ++k)
		{
			motion.Rows[k] = lerp(motion.Rows[k], beside.Rows[k], lean);
			motion.PreviousRows[k] = lerp(motion.PreviousRows[k], beside.PreviousRows[k], lean);
		}
		motion.Parted = lerp(motion.Parted, beside.Parted, lean);
		motion.PreviousParted = lerp(motion.PreviousParted, beside.PreviousParted, lean);
		motion.Trail = lerp(motion.Trail, beside.Trail, lean);
		motion.PreviousTrail = lerp(motion.PreviousTrail, beside.PreviousTrail, lean);
	}
	const float seed = (node.Strand & 0xFFFF) + 1.0, clump = (node.Hair >> 16) & 0xFF;
	const float along = (node.Strand >> 16) / 65535.0, run = (node.Place >> 16) / 256.0;
	const float free = (node.Hair >> 24) / 255.0, off = ((int)(node.Off << 16) >> 16) / 32767.0 * 4.0;
	const float3 seeds = float3(seed, clump * 7.0 + floor(off / WispWidth + 0.5) + 40.0, clump);

	const float3 normal = HairStrands::UnpackDirection(node.Normal), tangent = HairStrands::UnpackDirection(node.Tangent), bitangent = HairStrands::UnpackDirection(node.Bitangent);
	const float2 hair = float2((int)(node.Hair << 24) >> 24, (int)(node.Hair << 16) >> 24);
	precise const float3 flow = normalize(tangent * hair.x + bitangent * hair.y + 1e-5);
	precise const float3 across = normalize(cross(normal, flow)) * ((node.Off & (1u << 24)) ? -1.0 : 1.0);
	// As it winds along the curl painted there.
	precise float2 turn;
	sincos(((int)(node.Curl << 16) >> 16) / 32767.0 * 1.5707963, turn.x, turn.y);
	precise const float3 way = flow * turn.y + across * turn.x, flat = across * turn.y - flow * turn.x;
	const float lift = ((int)node.Curl >> 16) / 32767.0 * Spread;

	Corner corner = (Corner)0;
	float2 roundness, unused;
	precise const float parted = motion.Parted * free;
	precise const float2 aside = Aside(seeds, off, run, along, parted, roundness) + float2(0.0, lift * lerp(StyledLift, 1.0, parted));
	const float2 previousAside = Aside(seeds, off, run, along, motion.PreviousParted * free, unused) + float2(0.0, lift * lerp(StyledLift, 1.0, motion.PreviousParted * free));
	const float taken = lerp(TrailTaken.x, TrailTaken.y, saturate(Hash(seeds.y, 8.0) + OwnTrail * (Hash(seed, 8.0) - 0.5))) * free * Spread;
	precise float3 position = motion.Apply(node.Position + across * aside.x + normal * aside.y) + motion.Trail * taken + EyeDelta;
	float3 previousPosition = motion.ApplyPrevious(node.Position + across * previousAside.x + normal * previousAside.y) + motion.PreviousTrail * taken + PreviousEyeDelta;

	// Square to the view, more so the further it has left its card; no thinner than a pixel.
	// The same side of it is always to the same side of the view, or it would be culled; what is turned is which side
	// of the texture that is.
	precise const float3 flatSide = normalize(motion.Turn(flat));
	precise float3 side = cross(motion.Turn(way), position);
	side *= rsqrt(max(dot(side, side), 1e-8));
	const float turned = dot(side, flatSide) < 0.0 ? -1.0 : 1.0;
	side = normalize(lerp(flatSide * turned, side, lerp(0.5, 1.0, parted)));
	const float tip = saturate((1.0 - along) / TipLength);
	precise const float grown = max(Styled, smoothstep(0.0, StrandsGrown, parted));
	precise const float thick = grown * sqrt(tip) * (0.7 + 0.6 * Hash(seed, 9.0));
	precise const float halfWidth = max(HalfWidth * thick, LeastHalfWidth * length(position) * step(0.02, tip) * grown);
	const float3 edge = side * (halfWidth * hand);
	corner.Position = position + edge;
	corner.PreviousPosition = previousPosition + edge;

	const float reach = HalfWidth * thick * hand * turned;
	corner.UV = float2(node.U, node.V) + reach * float2(f16tof32(node.AcrossUV), f16tof32(node.AcrossUV >> 16));
	corner.Place = float2((node.Place & 0xFFFF) / 1024.0 - 1.0 + reach, run);
	corner.Way = float2(dot(way, tangent), dot(way, bitangent));
	corner.Color = node.Color;
	corner.ModelPosition = node.Position;
	corner.Normal = motion.Turn(normal);
	corner.Normal = normalize(normalize(corner.Normal) + Roundness * parted * (roundness.x * flatSide + min(roundness.y, 0.0) * normalize(corner.Normal)));
	// Seen from behind it is lit as the back of a card is, turning over where it is seen edge on.
	corner.Normal = normalize(corner.Normal - 2.0 * max(dot(corner.Normal, normalize(position)), 0.0) * normalize(position));
	corner.Tangent = motion.Turn(tangent);
	corner.Bitangent = motion.Turn(bitangent);
	corner.Look = float3(max(clump, 1.0) / 255.0, StrandCover, 1.0 + DeepShade * parted * (0.5 * roundness.y - 0.35));
	return corner;
}

#	endif

Corner CardCorner(uint a_vertex)
{
	const HairStrands::CardVertex vertex = CardVertices[a_vertex];
	const Motion motion = Mixed(Movers[vertex.Mover], Movers[vertex.NextMover], vertex.Share / 65535.0);
	Corner corner;
	corner.Position = motion.Apply(vertex.Position) + EyeDelta;
	corner.PreviousPosition = motion.ApplyPrevious(vertex.Position) + PreviousEyeDelta;
	corner.Normal = motion.Turn(HairStrands::UnpackDirection(vertex.Normal));
	corner.Tangent = motion.Turn(HairStrands::UnpackDirection(vertex.Tangent));
	corner.Bitangent = motion.Turn(HairStrands::UnpackDirection(vertex.Bitangent));
	corner.UV = float2(vertex.U, vertex.V);
	corner.Place = float2((vertex.Place & 0xFFFF) / 1024.0 - 1.0, (vertex.Place >> 16) / 256.0);
	corner.Way = float2((int)(vertex.Hair << 24) >> 24, (int)(vertex.Hair << 16) >> 24) / 127.0;
	corner.Color = vertex.Color;
	corner.ModelPosition = vertex.Position;
	corner.Look = float3(((vertex.Hair >> 16) & 0xFF) / 255.0, 1.0, 1.0);
#	if defined(HAIR_LOCKS)
	if (vertex.Hair & (1u << 24))
		corner.Look.y = 1.0 - Gather * (Grown ? (vertex.Hair >> 25) / 127.0 : 1.0) * smoothstep(CardGone.x, CardGone.y, motion.Parted * smoothstep(0.0, FreeRamp, corner.Place.y));
#	endif
	return corner;
}

VS_OUTPUT main(uint vertexID : SV_VertexID)
{
	VS_OUTPUT vsout = (VS_OUTPUT)0;
#	if defined(HAIR_LOCKS)
	Corner corner;
	[branch] if (DrawStrands)
		corner = StrandCorner(vertexID);
	else corner = CardCorner(vertexID);
#	else
	const Corner corner = CardCorner(vertexID);
#	endif

	// Exact, so that every permutation puts a vertex at the same depth.
	precise const float4 worldPosition = float4(corner.Position, 1.0);
	precise const float4 viewPos = mul(ViewProj, worldPosition);
	vsout.Position = viewPos;
#	if defined(HAIR_LOCKS)
	// Triangles of a card that has given way to its strands altogether would be shaded only to be discarded.
	vsout.HairLeft = corner.Look.y - 1e-3;
#	endif
	vsout.TexCoord0.xy = corner.UV * CardTexcoordOffset.zw + CardTexcoordOffset.xy;

#	if defined(SKINNED) || !defined(MODELSPACENORMALS)
	// As Lighting.hlsl's skinned vertex shader: the TBN rows turned with the vertex, as columns.
	const float3 normal = normalize(corner.Normal);
	const float3 tangent = normalize(corner.Tangent);
	const float3 bitangent = normalize(corner.Bitangent);
	vsout.TBN0.xyz = float3(tangent.x, bitangent.x, normal.x);
	vsout.TBN1.xyz = float3(tangent.y, bitangent.y, normal.y);
	vsout.TBN2.xyz = float3(tangent.z, bitangent.z, normal.z);
#	endif

#	if defined(HAIR_LOCKS)
	vsout.HairPlace.xy = corner.Place;
	vsout.HairPlace.zw = corner.Way;
	vsout.HairSeed = corner.Look;
	vsout.HairForward = Forward;
#	endif

	vsout.WorldPosition = worldPosition;
	vsout.PreviousWorldPosition = float4(corner.PreviousPosition, 1.0);
#	if defined(VC)
	vsout.Color = float4(corner.Color & 0xFF, (corner.Color >> 8) & 0xFF, (corner.Color >> 16) & 0xFF, corner.Color >> 24) / 255.0;
#	else
	// The mesh may have colours its material does not use.
	vsout.Color = 1.0.xxxx;
#	endif
	vsout.CardAlpha = vsout.Color.w;

	const bool reverseProjection = FrameBuffer::IsReverseProjection(Proj);
	float fogColorParam = min(FogParam.w,
		exp2(FogParam.z * log2(saturate(length(FrameBuffer::ToStandardClip(viewPos, reverseProjection)) * FogParam.y - FogParam.x))));
	vsout.FogParam.xyz = lerp(ColorManagement::SRGBToWorking(FogNearColor.xyz), ColorManagement::SRGBToWorking(FogFarColor.xyz), fogColorParam);
	vsout.FogParam.w = fogColorParam;

	vsout.ModelPosition = corner.ModelPosition;

	return vsout;
}

#endif  // HAIR_CARDS_VSHADER
