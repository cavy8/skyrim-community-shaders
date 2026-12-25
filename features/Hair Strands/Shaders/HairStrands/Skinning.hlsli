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
#define HAIR_STRANDS_FLAG_KEPT_OUT 256    // hair made for a physics mod, which would keep it out of the body: so is it here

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
	float Inertia;    // 0 to 1: share of the head's accelerations hair lags behind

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

	uint ColliderCount;
	uint HistoryPoints;  // previously drawn prefix with valid skinned positions and normals; simulating, guides before this one start over
	float FrameTime;     // seconds since the last frame, 0 while paused
	float Stirred;       // 0 to 1: how far the actor's own movement has set its hair loose

	float3 HeadFieldCentre;  // skin space: where the head field's directions start
	float BodyMinClearance;  // units: how near the body hair is pressed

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
};

// The strands' points where strands are skinned; the guides', GuidePoints each, everywhere else.
StructuredBuffer<HairStrands::RestPoint> RestPoints : register(t0);
// BoneCount 3x4 skin-to-world rows (translation relative to this frame's camera),
// then BoneCount rows for the previous frame (relative to the previous frame's camera). The
// skin instance's bones come first, then the joints of any chains (hanging braids).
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
	// They take it to its styled place, the simulation's target: long hair that its artist weighted to the
	// spine keeps lying on the back while the head turns. The bones a physics mod adds go with the head
	// (StrandRenderer::Skin), so what they do is not simulated twice.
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

	// The fractional guide point a_fraction of the way along a guide (CardsToStrands::GuideSampling::Index).
	static const float GuideRoot = 1.0 / 24.0;
	float GuideIndex(float a_fraction)
	{
		const float t = saturate(a_fraction);
		return t < GuideRoot ? t / GuideRoot : 1.0 + (t - GuideRoot) / (1.0 - GuideRoot) * (GuidePoints - 2);
	}

	// How loose hair is a_along its length: dense near its roots, it is one with the hair about it there, and parts
	// from it towards its end.
	float Parting(float a_along)
	{
		return smoothstep(0.3, 0.8, a_along);
	}

	// How much a strand still follows, a_along its length, a guide that has moved a_apart from the one it follows most.
	static const float2 Bond = float2(5.0, 1.2);  // units: half as much, at its root and its end
	float Together(float3 a_apart, float a_along)
	{
		const float bond = lerp(Bond.x, Bond.y, Parting(a_along));
		const float off = dot(a_apart, a_apart) / (bond * bond);
		return 1.0 / (1.0 + off * off);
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

	// a_rest: the guide point's place (skin space); a_styled: how its bones turn it (skin space to camera-relative).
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

	// The head's surface along a direction hair is styled in. Under the head's opening, where the neck is, it goes on
	// as it is at the opening's rim, found by turning the direction up: hair styled across the rim lies at the same
	// depth on either side of it, rather than in the head on one and far off it on the other.
	static const uint RimSteps = 5;
	static const float RimStep = 0.3;
	static const float2 RimShare = float2(0.25, 0.75);  // of the crown's distance: a surface nearer than the first is the opening's, further than the second the head's
	float StyledSurface(float3 a_direction)
	{
		const float crown = HeadSurface(float3(0, 0, 1));
		float surface = 0.0, open = 1.0;
		[loop] for (uint k = 0; k < RimSteps && open > 0.0; ++k)
		{
			const float here = HeadSurface(SafeNormalize(a_direction + float3(0, 0, RimStep * k), float3(0, 0, 1)));
			const float closed = smoothstep(RimShare.x * crown, RimShare.y * crown, here);
			surface += open * closed * here;
			open *= 1.0 - closed;
		}
		return surface + open * crown;
	}

	// Pushes a camera-relative point out of the head along the direction from the field's centre, to no
	// less depth than its styled place a_target has.
	float3 CollideHead(float3 a_p, float3 a_target, HeadFrame a_head)
	{
		const float3 q = mul(a_head.toSkin, a_p - a_head.origin) - HeadFieldCentre;
		const float distance = length(q);
		const float3 direction = SafeNormalize(q, float3(0, 0, 1));
		const float surface = HeadSurface(direction);
		if (distance >= surface)
			return a_p;
		const float3 styled = mul(a_head.toSkin, a_target - a_head.origin) - HeadFieldCentre;
		const float allowed = surface - max(StyledSurface(SafeNormalize(styled, float3(0, 0, 1))) - length(styled), 0.0);
		if (distance >= allowed)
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

	// How far the surface near camera-relative point a_p, where it ends the frame, has moved over it.
	float3 BodyMoveTo(float3 a_p)
	{
		// The root's move is that of what starts at a point: its turn and scale undone, from where this started.
		const float3x3 turn = float3x3(BodyRootMove[0].xyz + float3(1, 0, 0), BodyRootMove[1].xyz + float3(0, 1, 0), BodyRootMove[2].xyz + float3(0, 0, 1));
		const float3 root = a_p - mul(a_p - float3(BodyRootMove[0].w, BodyRootMove[1].w, BodyRootMove[2].w), turn) / dot(turn[0], turn[0]);
		const float3 cell = BodyCell(a_p);
		if (!(Flags & HAIR_STRANDS_FLAG_BODY_MOVES) || any(cell < 0.5) || any(cell > BodyGridSize - 0.5))
			return root;
		const float4 motion = BodyMotion.SampleLevel(BodySampler, cell * BodyMotionTexel, 0);
		return motion.w > MinBodyWeight ? motion.xyz / motion.w : root;
	}

	// Hair that lies a little in what it touches is left there: put out of it point by point, it would
	// take on every seam and strap it passes over. A contact starts gently over this much (units), and
	// what is left of it is shared along the hair (ContactSpread): something narrow sinks into the
	// hair, something broad or deep lifts the hair over it in one bend.
	static const float ContactEase = 0.6;
	static const float ContactSpread = 2.2;  // units along the hair

	// How far a point a_depth beyond where it is kept is put back: all the way from ContactEase on.
	float Ease(float a_depth)
	{
		return a_depth * smoothstep(0.0, ContactEase, a_depth);
	}

	// How far off the body hair whose target is a_target is kept: as far as it is styled, BodyMaxClearance at
	// most. Hair styled inside it (a shoulder, a strap, armour) stays as deep as that (negative): lifted
	// out point by point, its ends would stand off the shoulder in rags. But hair made for a physics mod is
	// styled without regard to the body, for the mod to lay it on: all of it is kept BodyMinClearance off at least.
	float BodyClearance(float3 a_target)
	{
		float distance;
		if (!BodyDistance(a_target, distance))
			return BodyMaxClearance;
		return min((Flags & HAIR_STRANDS_FLAG_KEPT_OUT) ? max(distance, BodyMinClearance) : distance, BodyMaxClearance);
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

	// Of the distance hair is kept off the body, what is left of it however hard it is pressed there.
	static const float PressedClearance = 0.4;
	static const uint BodySteps = 3;  // it is put back there in

	// What puts hair that follows its guides to a_p back off the body, a_clearance off it (BodyClearance). Hair
	// lying on hair is pressed together there, never through it: the deeper it lies, the nearer the body
	// it is kept, but no nearer than BodyMinClearance unless it is styled so. It is only placed, not
	// thrown, so it is believed to be in the body deeper than a guide is (BodyBelief). To be shared
	// along the hair (ContactSpread).
	float3 OffBody(float3 a_p, float a_clearance)
	{
		float distance;
		if (!BodyDistance(a_p, distance) || distance >= a_clearance)
			return 0;
		const float pressed = min(max(a_clearance * PressedClearance, BodyMinClearance), a_clearance);
		const float kept = a_clearance > 0.0 ? lerp(pressed, a_clearance, exp((distance - a_clearance) / a_clearance)) : a_clearance;
		const float off = distance + Ease(kept - distance);
		const float belief = smoothstep(-3.0 * BodyTrust, -1.8 * BodyTrust, distance);
		// Over a fold or a ridge the way out turns on the way: gone again from where the last step led.
		float3 push = 0;
		[loop] for (uint k = 0; k < BodySteps && distance < off; ++k)
		{
			push += BodyNormal(a_p + push, distance, 1.0) * (off - distance);
			if (!BodyDistance(a_p + push, distance))
				break;
		}
		return push * belief;
	}
}

#endif  // __HAIR_STRANDS_SKINNING_HLSLI__
