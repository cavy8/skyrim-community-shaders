#ifndef __HAIR_STRANDS_SKINNING_HLSLI__
#define __HAIR_STRANDS_SKINNING_HLSLI__

// Shared by the strand compute shaders: StrandSim.cs.hlsl (guide simulation) and
// StrandSkin.cs.hlsl (skinning, and following the guides).

#include "HairStrands/Common.hlsli"

#define HAIR_STRANDS_MAX_COLLIDERS 8
// Texels per side of the head field's octahedral map (kHeadFieldSize).
#define HAIR_STRANDS_HEAD_FIELD_SIZE 64
#define HAIR_STRANDS_FLAG_FOLLOW 1        // strands follow their simulated guides
#define HAIR_STRANDS_FLAG_RESET 2         // guides restart from their targets
#define HAIR_STRANDS_FLAG_COLLIDE 4       // guides keep out of the colliders
#define HAIR_STRANDS_FLAG_HEAD_FIELD 8    // every strand keeps out of the head field (t4)
#define HAIR_STRANDS_FLAG_BODY_FIELD 16   // every strand keeps off the body's distance field (t5, t6)
#define HAIR_STRANDS_FLAG_CARD_FIELD 32   // every strand keeps off the kept cards' field (CardField.hlsli)
#define HAIR_STRANDS_FLAG_GRID 64         // guides styled side by side pull each other along (t9)
#define HAIR_STRANDS_FLAG_BODY_MOVES 128  // t5 holds the body's own moves over this frame: its field was built for it

// Mirrors Strands::SkinCB (StrandRenderer.h).
cbuffer SkinCB : register(b0)
{
	uint PointCount;  // points skinned (the drawn strands)
	uint BoneCount;
	uint PointsPerStrand;
	uint GuideCount;

	uint HeadBone;  // skin-instance bone the head is
	uint Flags;
	float SimWeight;  // 0: skinning only, 1: fully simulated
	float Guidance;   // 0: targets ride the head rigidly, 1: every bone (SMP) moves them

	float3 EyeShift;  // camera of the stored simulation state - this frame's camera
	uint Step;        // which of the frame's steps a dispatch simulates

	float3 PreviousToCurrent;  // the previous frame's camera - this frame's camera
	uint Steps;                // simulation steps ending in this frame (0 while paused)

	float FirstStep;     // fraction of the frame at which the first step ends
	float StepFraction;  // fraction of the frame one step lasts
	float DisplayAlpha;  // time since the last step, in steps: how far to draw towards it
	float StepTime;      // seconds per step

	// What the hair is made of (CardsToStrands::StrandMotion).
	float TeleportDistance;  // a root jumping further than this in a frame restarts its strand
	float Gravity;           // units/s^2, down
	float Stiffness;         // units: how long a piece stands out against gravity before it bends over
	float HoldScale;         // scales the pull of held hair to its place

	float Damping;   // 1/s, relative to the head
	float AirDrag;   // 1/s, relative to the air
	float Cohesion;  // 0 to 1: how much hair styled side by side moves as one
	float Friction;  // against the head, the body and kept hair

	// How the head's turn over the frame reaches the hair (CardsToStrands::HeadTurn).
	float4 CarriedTurn;  // the part of a step's turn that hair does not lag behind
	float4 ExcessTurn;   // what of the frame's turn is too fast for hair to lag behind at all,
	float3 ExcessFrom;   // about this camera-relative point of last frame,
	uint FirstPoint;     // CardSkin.cs.hlsl: the first of the card vertices skinned; simulating, the first guide
	float3 ExcessTo;     // which goes here
	uint StepIndex;      // of the frame's first step, counting from the clock's start

	float3 Wind;     // units/s
	float WindTime;  // seconds, wrapped: the gusts' phase

	float Inertia;  // 0 to 1: share of the head's accelerations hair lags behind
	uint ColliderCount;
	uint ChainBoneBase;  // palette bones from here on are the joints of chains (hanging braids)
	uint HistoryPoints;  // previously drawn prefix with valid skinned positions and normals; simulating, guides before this one start over

	float3 HeadFieldCentre;  // skin space: where the head field's directions start
	float BodyMinClearance;  // units: the least a point is kept off the body (where its target lies closer)

	// Capsules, camera-relative: (end A, radius), (end B, unused). A sphere has A = B.
	float4 Colliders[HAIR_STRANDS_MAX_COLLIDERS * 2];
	float4 PreviousColliders[HAIR_STRANDS_MAX_COLLIDERS * 2];  // last frame's, relative to this frame's camera, after the turn's excess

	// The body's distance field (BodySdf.cs.hlsl), where the actor is this frame: camera-relative position to grid
	// cells (cell centres at +0.5).
	float4 BodyToGrid[3];
	float3 BodyGridSize;     // cells per axis
	float BodyMaxClearance;  // units: how far off the body a point is kept (less where its target lies closer)
	float3 BodyTexel;        // 1 / t6's cells per axis
	float BodyTrust;         // units: a point this deep in the body is not believed to be in it
	// A camera-relative point's move with the actor's root over the frame (last frame's root pose to
	// this frame's); 0 without last frame's.
	float4 BodyRootMove[3];

	uint GuidePoints;        // points a guide is simulated with (CardsToStrands::GuideSampling)
	float3 BodyMotionTexel;  // 1 / t5's cells per axis

	float FrameTime;  // seconds since the last frame, 0 while paused
	float Stirred;    // 0 to 1: how far the actor's own movement has set its hair loose
	float2 SkinPad;
};

// The strands' points where strands are skinned; the guides', GuidePoints each, everywhere else.
StructuredBuffer<HairStrands::RestPoint> RestPoints : register(t0);
// BoneCount 3x4 skin-to-world rows (translation relative to this frame's camera),
// then BoneCount rows for the previous frame (relative to the previous frame's camera). The
// skin instance's bones come first, then the joints of any chains (from ChainBoneBase).
StructuredBuffer<float4> Palette : register(t1);
StructuredBuffer<HairStrands::StrandInfo> Strands : register(t2);
// The actor's head mesh, rigid on the head bone: per direction from HeadFieldCentre (an
// octahedral map, HAIR_STRANDS_HEAD_FIELD_SIZE texels a side), the distance in skin units to
// its outermost surface; 0 where the head has none (the neck opening).
StructuredBuffer<float> HeadField : register(t4);
// The body's distance field, built from what the actor wears (BodySdf.cs.hlsl) in the actor's own axes, this
// frame or some frames ago: per cell (the surface's move over the frame x W, W) and (signed distance in units x W, W).
// W is 1 where the field has a value and 0 elsewhere, so filtered values divided by the filtered W
// are averages of the cells that have one.
Texture3D<float4> BodyMotion : register(t5);
Texture3D<float2> BodySurface : register(t6);
SamplerState BodySampler : register(s0);  // linear, clamped

namespace HairStrandsSkin
{
	// A point is never pushed deeper than its target already lies inside a collider, and never
	// left deeper than this fraction of the collider's radius: the styled shape never collides.
	static const float MinColliderDepth = 0.5;

	float3x3 Inverse(float3x3 a_m)
	{
		const float3 c0 = cross(a_m[1], a_m[2]);
		const float3 c1 = cross(a_m[2], a_m[0]);
		const float3 c2 = cross(a_m[0], a_m[1]);
		const float det = dot(a_m[0], c0);
		if (abs(det) < 1e-12)
			return float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
		return transpose(float3x3(c0, c1, c2)) / det;
	}
	float3x4 LoadBone(uint a_bone, uint a_base)
	{
		uint row = a_base + a_bone * 3;
		return float3x4(Palette[row], Palette[row + 1], Palette[row + 2]);
	}

	float4 SkinWeights(HairStrands::RestPoint a_rest)
	{
		const float3 weights = float3(a_rest.Weights & 0xFF, (a_rest.Weights >> 8) & 0xFF, (a_rest.Weights >> 16) & 0xFF) / 255.0;
		return float4(weights, saturate(1.0 - weights.x - weights.y - weights.z));
	}

	// How firmly a point keeps its styled place on the head: 0 swings freely, 1 does not move.
	float Hold(HairStrands::RestPoint a_rest)
	{
		return (a_rest.Weights >> 24) / 255.0;
	}

	// Skin-to-camera-relative transforms of a point, this frame and last, as the game skins the cards.
	void Skin(HairStrands::RestPoint a_rest, out float3x4 o_current, out float3x4 o_previous)
	{
		uint4 bones = uint4(a_rest.Bones01 & 0xFFFF, a_rest.Bones01 >> 16, a_rest.Bones23 & 0xFFFF, a_rest.Bones23 >> 16);
		bones = min(bones, (BoneCount - 1).xxxx);
		const float4 weights = SkinWeights(a_rest);

		o_current = 0;
		o_previous = 0;
		[unroll] for (uint i = 0; i < 4; ++i)
		{
			o_current += LoadBone(bones[i], 0) * weights[i];
			o_previous += LoadBone(bones[i], BoneCount * 3) * weights[i];
		}
	}

	// The simulation's target: the styled shape carried by the head alone, moved towards the
	// full skinning (SMP and any other bones) by Guidance. Hair skinned to the head only gets
	// its full skinning either way. Hair growing from a hanging braid rides on its chain: by its
	// weight on chain joints, the target is the full skinning whatever Guidance is. So does held
	// hair, by its hold: an end tied into a bun or a braid goes where the cards it lies on go.
	void TargetSkin(HairStrands::RestPoint a_rest, float3x4 a_current, float3x4 a_previous, out float3x4 o_current, out float3x4 o_previous)
	{
		const uint4 bones = uint4(a_rest.Bones01 & 0xFFFF, a_rest.Bones01 >> 16, a_rest.Bones23 & 0xFFFF, a_rest.Bones23 >> 16);
		const float chain = dot(SkinWeights(a_rest), bones >= ChainBoneBase.xxxx ? 1.0 : 0.0);
		const float follow = lerp(Guidance, 1.0, max(saturate(chain), Hold(a_rest)));
		o_current = lerp(LoadBone(HeadBone, 0), a_current, follow);
		o_previous = lerp(LoadBone(HeadBone, BoneCount * 3), a_previous, follow);
	}

	// The fractional guide point a_fraction of the way along a guide (CardsToStrands::GuideSampling::Index).
	static const float GuideRoot = 1.0 / 24.0;
	float GuideIndex(float a_fraction)
	{
		const float t = saturate(a_fraction);
		return t < GuideRoot ? t / GuideRoot : 1.0 + (t - GuideRoot) / (1.0 - GuideRoot) * (GuidePoints - 2);
	}

	float3 Rotate(float4 a_q, float3 a_v)
	{
		return a_v + 2.0 * cross(a_q.xyz, cross(a_q.xyz, a_v) + a_q.w * a_v);
	}

	// The shortest rotation taking unit vector a_from to unit vector a_to.
	float4 ShortestArc(float3 a_from, float3 a_to)
	{
		const float d = dot(a_from, a_to);
		if (d < -0.9999) {
			const float3 axis = abs(a_from.x) < 0.9 ? cross(a_from, float3(1, 0, 0)) : cross(a_from, float3(0, 1, 0));
			return float4(normalize(axis), 0.0);
		}
		return normalize(float4(cross(a_from, a_to), 1.0 + d));
	}

	float3 SafeNormalize(float3 a_v, float3 a_fallback)
	{
		const float lengthSquared = dot(a_v, a_v);
		return lengthSquared > 1e-12 ? a_v * rsqrt(lengthSquared) : a_fallback;
	}

	// a_rest: the guide point's place (skin space); a_styled: the head's axes (skin space to camera-relative).
	HairStrands::GuideJoint MakeJoint(HairStrands::GuidePoint a_point, float3 a_rest, float3x3 a_styled)
	{
		// The columns are what the guide's turn does to each of the head's axes.
		const float3 x = float3(a_styled[0].x, a_styled[1].x, a_styled[2].x), y = float3(a_styled[0].y, a_styled[1].y, a_styled[2].y), z = float3(a_styled[0].z, a_styled[1].z, a_styled[2].z);
		const float3 turnedX = Rotate(a_point.Rotation, x) - x, turnedY = Rotate(a_point.Rotation, y) - y, turnedZ = Rotate(a_point.Rotation, z) - z;
		const float3 move = a_point.Offset - (turnedX * a_rest.x + turnedY * a_rest.y + turnedZ * a_rest.z);
		HairStrands::GuideJoint joint;
		joint.Rows[0] = float4(turnedX.x, turnedY.x, turnedZ.x, move.x);
		joint.Rows[1] = float4(turnedX.y, turnedY.y, turnedZ.y, move.y);
		joint.Rows[2] = float4(turnedX.z, turnedY.z, turnedZ.z, move.z);
		return joint;
	}

	// Root-to-tip strain limiter. For a contact outside the reachable ball, project onto
	// its intersection with the local contact plane. If the plane is unreachable, keep
	// the smallest extension that clears it. The two pinned points never move.
	static const float MaxStretch = 1.015;
	float3 LimitEdge(float3 a_p, float3 a_parent, float a_radius, float3 a_correction)
	{
		const float3 d = a_p - a_parent;
		if (dot(d, d) <= a_radius * a_radius)
			return a_p;
		float3 limited = d * (a_radius / max(length(d), 1e-7));
		if (dot(a_correction, a_correction) > 1e-12) {
			const float3 normal = a_correction * rsqrt(max(dot(a_correction, a_correction), 1e-12));
			const float depth = dot(normal, d);
			if (depth >= a_radius)
				return a_parent + normal * depth;
			if (dot(normal, limited) < depth) {
				const float3 tangent = d - normal * depth;
				limited = normal * depth + tangent * (sqrt(max(a_radius * a_radius - depth * depth, 0.0)) / max(length(tangent), 1e-7));
			}
		}
		return a_parent + limited;
	}

	// Octahedral map of a unit direction to [0, 1]^2 (StrandRenderer's OctahedralUV).
	float2 HeadFieldUV(float3 a_direction)
	{
		const float3 d = a_direction / max(abs(a_direction.x) + abs(a_direction.y) + abs(a_direction.z), 1e-8);
		float2 p = d.xy;
		if (d.z < 0.0)
			p = (1.0 - abs(d.yx)) * float2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
		return p * 0.5 + 0.5;
	}

	// Distance from HeadFieldCentre to the head's surface along a unit direction (skin units).
	float HeadSurface(float3 a_direction)
	{
		const int size = HAIR_STRANDS_HEAD_FIELD_SIZE;
		const float2 texel = HeadFieldUV(a_direction) * size - 0.5;
		const float2 base = floor(texel);
		const float2 f = texel - base;
		const int2 a = clamp(int2(base), 0, size - 1);
		const int2 b = clamp(int2(base) + 1, 0, size - 1);
		const float top = lerp(HeadField[a.y * size + a.x], HeadField[a.y * size + b.x], f.x);
		const float bottom = lerp(HeadField[b.y * size + a.x], HeadField[b.y * size + b.x], f.x);
		return lerp(top, bottom, f.y);
	}

	// The head bone's frame, which the head field is rigid in: skin space to camera-relative and back.
	struct HeadFrame
	{
		float3x3 fromSkin;
		float3x3 toSkin;
		float3 origin;
	};

	HeadFrame MakeHeadFrame(float3x4 a_head)
	{
		HeadFrame frame;
		frame.fromSkin = (float3x3)a_head;
		frame.toSkin = Inverse(frame.fromSkin);
		frame.origin = float3(a_head[0].w, a_head[1].w, a_head[2].w);
		return frame;
	}

	HeadFrame LoadHeadFrame(uint a_base)
	{
		return MakeHeadFrame(LoadBone(HeadBone, a_base));
	}

	// How far a camera-relative point lies inside the head (skin units, 0 outside).
	float HeadDepth(float3 a_p, HeadFrame a_head)
	{
		const float3 q = mul(a_head.toSkin, a_p - a_head.origin) - HeadFieldCentre;
		const float distance = length(q);
		return distance > 1e-6 ? max(HeadSurface(q / distance) - distance, 0.0) : 0.0;
	}

	// Pushes a camera-relative point out of the head along the direction from the field's centre,
	// to no less depth than a_targetDepth (its target's, from HeadDepth).
	float3 CollideHead(float3 a_p, float a_targetDepth, HeadFrame a_head)
	{
		const float3 q = mul(a_head.toSkin, a_p - a_head.origin) - HeadFieldCentre;
		const float distance = length(q);
		const float3 direction = SafeNormalize(q, float3(0, 0, 1));
		const float surface = HeadSurface(direction);
		const float allowed = max(surface - a_targetDepth, surface * MinColliderDepth);
		if (!(surface > 0.0) || distance >= allowed)
			return a_p;
		return a_head.origin + mul(a_head.fromSkin, HeadFieldCentre + direction * allowed);
	}

	// Filtered weight a body field sample needs: less is mostly cells the field does not reach.
	static const float MinBodyWeight = 0.25;

	// A camera-relative point's grid cell in the body's distance field.
	float3 BodyCell(float3 a_p)
	{
		return mul(float3x4(BodyToGrid[0], BodyToGrid[1], BodyToGrid[2]), float4(a_p, 1.0));
	}

	// How far camera-relative point a_p lies off the body (units, negative inside). False where the
	// field has no value.
	bool BodyDistance(float3 a_p, out float o_distance)
	{
		o_distance = 0;
		const float3 cell = BodyCell(a_p);
		if (any(cell < 0.5) || any(cell > BodyGridSize - 0.5))
			return false;
		const float2 surface = BodySurface.SampleLevel(BodySampler, cell * BodyTexel, 0);
		if (!(surface.y > MinBodyWeight))
			return false;
		o_distance = surface.x / surface.y;
		return true;
	}

	// The way off the body at camera-relative point a_p, a_distance off it (BodyDistance): the slope
	// of that very distance (0 where it has none). Hair pushed any other way, along a normal of the
	// mesh say, could gain by going round in a loop what it does not lose anywhere on it, and never
	// come to rest. a_spread: how far about the point it is taken (cells); wide, it is smoother.
	float3 BodyNormal(float3 a_p, float a_distance, float a_spread = 0.25)
	{
		const float3 cell = BodyCell(a_p);
		float3 slope = 0;
		[unroll] for (uint k = 0; k < 4; ++k)
		{
			// The corners of a tetrahedron about the point.
			const float3 corner = float3(k == 0 || k == 3 ? 1 : -1, k == 1 || k == 3 ? 1 : -1, k == 2 || k == 3 ? 1 : -1);
			const float2 surface = BodySurface.SampleLevel(BodySampler, (cell + corner * a_spread) * BodyTexel, 0);
			if (surface.y > MinBodyWeight)
				slope += corner * (surface.x / surface.y - a_distance);
		}
		// The grid's axes are the actor's, scaled evenly.
		return SafeNormalize(mul(slope, float3x3(BodyToGrid[0].xyz, BodyToGrid[1].xyz, BodyToGrid[2].xyz)), 0);
	}

	// How far the surface near camera-relative point a_p, as it is a_f of the way through the frame,
	// moves over the whole frame. The actor's root carries the point first (all of a run or a turn);
	// the surface's own move over the frame is read where that puts it at the frame's end, where the
	// field is. At a_p itself the field may not reach: the body there is the rest of the frame's
	// move on.
	float3 BodyMove(float3 a_p, float a_f)
	{
		const float3 root = mul(float3x4(BodyRootMove[0], BodyRootMove[1], BodyRootMove[2]), float4(a_p, 1.0));
		if (!(Flags & HAIR_STRANDS_FLAG_BODY_MOVES))
			return root;
		const float3 cell = BodyCell(a_p + root * (1.0 - a_f));
		if (any(cell < 0.5) || any(cell > BodyGridSize - 0.5))
			return root;
		const float4 motion = BodyMotion.SampleLevel(BodySampler, cell * BodyMotionTexel, 0);
		return motion.w > MinBodyWeight ? motion.xyz / motion.w : root;
	}

	// How far off the body a point whose target is a_target is kept: as far as its target lies (its
	// styled shape rests where it is styled) but no less than BodyMinClearance and no more than
	// BodyMaxClearance (a target inside the body or what it wears rests BodyMinClearance outside it).
	float BodyClearance(float3 a_target)
	{
		float distance;
		return BodyDistance(a_target, distance) ? clamp(distance, BodyMinClearance, BodyMaxClearance) : BodyMaxClearance;
	}

	// How far a point is believed to lie a_distance off the body, 0 to 1. Deep inside, the field is
	// wrong (past a thin part, beyond the reach of its near side, over an open neck) more often than
	// the point is that deep, and pushing it out would throw it through the part. Belief fades with
	// the depth, to nothing at BodyTrust: a point where it stopped at once would be pushed out and
	// let go by turns.
	float BodyBelief(float a_distance)
	{
		return smoothstep(-BodyTrust, -0.4 * BodyTrust, a_distance);
	}

	// Keeps camera-relative point io_p a_clearance off the body (BodyClearance) as far as it is
	// believed to be nearer: back along BodyNormal. The field is this frame's; a_ahead is the
	// surface's move from the point's time to the frame's end (from BodyMove).
	void CollideBody(inout float3 io_p, float3 a_ahead, float a_clearance)
	{
		float distance;
		if (BodyDistance(io_p + a_ahead, distance) && distance < a_clearance)
			io_p += BodyNormal(io_p + a_ahead, distance) * ((a_clearance - distance) * BodyBelief(distance));
	}
}

#endif  // __HAIR_STRANDS_SKINNING_HLSLI__
