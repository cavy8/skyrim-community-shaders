// Hair Strands: moves the cards a hair is drawn with, by their movers (CardMovers.h): places on them that
// the vertices about them go with (CardLighting.hlsl). Cards kept as they are (buns, hair pulled tight)
// go with the hair's bone palette. Hair carried by strands goes with those: each mover is its own
// target (the styled shape, skinned) moved as up to six simulated guides have moved and turned from
// their targets (the joints StrandSim.cs.hlsl leaves), taken where each guide passes it, less where it is held to the head more firmly than
// they are. At rest nothing has moved and the cards lie exactly as their artist left them.
//
// Only the guides collide in the simulation, so each mover is also kept out of the head, off the body
// and off the kept cards, never further than its own target lies. StrandSkin.cs.hlsl does so for strands;
// cards, which lie on one another, must also stay in that order wherever they are pressed. Last frame's
// result gives the motion vectors.

#include "HairStrands/CardField.hlsli"
#include "HairStrands/Skinning.hlsli"

StructuredBuffer<HairStrands::GuideJoint> Joints : register(t3);
StructuredBuffer<HairStrands::CardMover> Movers : register(t10);

RWStructuredBuffer<HairStrands::MovedCard> Moved : register(u0);

// Of the distance a card is kept off the body, what is left of it however hard it is pressed there.
static const float PressedClearance = 0.4;
// And how near it a card comes at all (units): between two vertices a card is flat and what is worn is
// round, and the surface that is known of it lies a little under the one drawn.
static const float BodyFloor = 0.4;
static const uint BodySteps = 3;  // it is pushed there in
// How near the head (skin units) a card styled in the body is left there, and how little it has moved then (units).
static const float TuckedHeight = 5.0;
static const float TuckedMove = 0.5;
// Hair comes loose as the actor moves (Stirred), and by how far its spring is off it: from the first of these on and all
// the way at the second (units). It settles again slowly.
static const float2 LooseFrom = float2(0.05, 0.6);
static const float2 LooseRate = float2(14.0, 1.3);  // 1/s, coming loose and settling
// Hair that lies elsewhere than styled, as on a shoulder, stays this loose.
static const float LooseMoved = 0.25;
static const float2 MovedFrom = float2(0.5, 6.0);  // units
// The spring that trails the hair: how fast it swings (radians/s, slowest and fastest lock), how soon it is still (of critical),
// and how far off the hair it gets (units).
static const float2 TrailRate = float2(7.0, 13.0);
static const float TrailDamping = 0.35;
static const float TrailMost = 5.0;
static const uint TrailSteps = 4;
// Of its height over the head, what a card keeps however hard it is pressed there: most of the first
// HeadClose (skin units), as the scalp drawn lies a little off the surface that is known of it, and
// less of the rest, but some: cards that lie on one another there must go on doing so.
static const float HeadClose = 1.5;
static const float HeadLeft = 0.75;
static const float HeadLeftAbove = 0.3;
// Hair lying on the scalp is held there by the hair over it and by its own roots: it goes with its guides
// by this much, and all the way with them this far over the head (skin units).
static const float ScalpShare = 0.35;
static const float ScalpFree = 3.5;

// How high a camera-relative point lies over the head's surface (skin units, negative inside), and which
// way that is.
float HeadHeight(float3 a_p, HairStrandsSkin::HeadFrame a_head, out float3 o_direction)
{
	const float3 q = mul(a_head.toSkin, a_p - a_head.origin) - HeadFieldCentre;
	o_direction = HairStrandsSkin::SafeNormalize(q, float3(0, 0, 1));
	return length(q) - HairStrandsSkin::HeadSurface(o_direction);
}

// Off the head: a card pushed towards it goes ever less far the lower it is styled, and
// never through a card styled below it. One styled in it (tucked under the scalp) stays that deep.
float3 PressOnHead(float3 a_p, float a_styled, HairStrandsSkin::HeadFrame a_head)
{
	float3 direction;
	const float height = HeadHeight(a_p, a_head, direction), styled = a_styled;
	if (height >= styled)
		return a_p;
	const float least = min(styled, HeadClose) * HeadLeft + max(styled - HeadClose, 0.0) * HeadLeftAbove;
	const float kept = styled > 1e-3 ? lerp(least, styled, exp((height - styled) / (styled - least))) : styled;
	return a_p + mul(a_head.fromSkin, direction * (kept - height));
}

// a_styled: how high over the head its target lies (HeadHeight).
float3 KeepOut(float3 a_p, float3 a_target, float a_styled, bool a_previous)
{
	const uint base = a_previous ? BoneCount * 3 : 0;
	// Last frame's position goes against last frame's surface: this frame's, taken back by its move.
	const float3 toHere = a_previous ? PreviousToCurrent : 0;
	if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD)
		a_p = PressOnHead(a_p, a_styled, HairStrandsSkin::LoadHeadFrame(base));
	if (Flags & HAIR_STRANDS_FLAG_BODY_FIELD) {
		// Cards over one another are pressed together where they meet the body, never through one another:
		// the deeper one lies, the nearer the body it is kept. A card is only placed, not thrown, so it is
		// believed to be in the body deeper than a strand is (HairStrandsSkin::BodyBelief).
		const float3 ahead = a_p + toHere + (a_previous ? HairStrandsSkin::BodyMove(a_p + toHere, 0.0) : (float3)0);
		float targetDistance, distance;
		if (!HairStrandsSkin::BodyDistance(a_target + toHere, targetDistance))
			targetDistance = BodyMaxClearance;
		const float styled = clamp(targetDistance, BodyMinClearance, BodyMaxClearance);
		const float clearance = length(float2(styled, BodyFloor));
		if (HairStrandsSkin::BodyDistance(ahead, distance) && distance < clearance) {
			const float pressed = lerp(length(float2(styled * PressedClearance, BodyFloor)), clearance, exp((distance - clearance) / clearance));
			// A card tucked into the jaw or the neck stays there till its strands take it elsewhere; what lies
			// under clothes further down was styled without them.
			const float tucked = 1.0 - smoothstep(0.5 * TuckedHeight, TuckedHeight, a_styled);
			const float kept = lerp(pressed, min(targetDistance, pressed), tucked * (1.0 - smoothstep(TuckedMove, 4.0 * TuckedMove, length(a_p - a_target))));
			const float belief = smoothstep(-3.0 * BodyTrust, -1.8 * BodyTrust, distance);
			// Over a fold or a ridge the way out turns on the way: gone again from where the last step led.
			float3 off = 0;
			[loop] for (uint k = 0; k < BodySteps && distance < kept; ++k)
			{
				off += HairStrandsSkin::BodyNormal(ahead + off, distance, 1.0) * (kept - distance);
				if (!HairStrandsSkin::BodyDistance(ahead + off, distance))
					break;
			}
			a_p += off * belief;
		}
	}
	if (Flags & HAIR_STRANDS_FLAG_CARD_FIELD) {
		float targetDistance;
		float3 targetNormal, targetMove;
		const float3 target = a_target + toHere;
		const bool nearTarget = HairStrandsCards::SampleCards(target, targetDistance, targetNormal, targetMove);
		// Cards lie on one another as they were laid: no further off than that.
		const float clearance = nearTarget ? min(targetDistance, CardMaxClearance) : CardMaxClearance;
		float cardDistance;
		float3 cardNormal, cardMove;
		float3 here = a_p + toHere;
		if (HairStrandsCards::SampleCards(here, cardDistance, cardNormal, cardMove)) {
			if (nearTarget && targetDistance >= CardMinClearance && HairStrandsCards::CrossedCard(target, targetDistance, targetNormal, here, cardNormal))
				here += targetNormal * (cardDistance + clearance);
			else if (cardDistance < clearance)
				here += cardNormal * (clearance - cardDistance);
		}
		a_p = here - toHere;
	}
	return a_p;
}

// The transform that turns as a_turn does and takes a_from to a_to.
float3x4 Affine(float3x3 a_turn, float3 a_from, float3 a_to)
{
	const float3 origin = a_to - mul(a_turn, a_from);
	return float3x4(float4(a_turn[0], origin.x), float4(a_turn[1], origin.y), float4(a_turn[2], origin.z));
}

[numthreads(64, 1, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const uint id = FirstPoint + dispatchID.x;
	if (id >= PointCount)
		return;
	const HairStrands::CardMover mover = Movers[id];

	// As the strands' rest points have it: three weights, the fourth bone the rest, and the hold.
	HairStrands::RestPoint rest = (HairStrands::RestPoint)0;
	rest.Position = mover.Position;
	rest.Bones01 = mover.Bones01;
	rest.Bones23 = mover.Bones23;
	rest.Weights = (mover.Weights & 0xFFFFFF) | (mover.Follow[1] & 0xFF000000);

	float3x4 current, previous;
	HairStrandsSkin::Skin(rest, current, previous);
	const float4 position = float4(mover.Position, 1.0);
	float3 now = mul(current, position);
	float3 before = mul(previous, position);
	float3x3 turn = (float3x3)current, previousTurn = (float3x3)previous;
	float parted = 0.0;
	float3 trail = 0, swinging = 0, swingVelocity = 0;

	if ((mover.Follow[0] & 0xFF) != 0 && SimWeight > 0.0) {
		float3x4 targetCurrent, targetPrevious;
		HairStrandsSkin::TargetSkin(rest, current, previous, targetCurrent, targetPrevious);
		const float3 target = lerp(now, mul(targetCurrent, position), SimWeight);
		const float3 previousTarget = lerp(before, mul(targetPrevious, position), SimWeight);
		turn = lerp(turn, (float3x3)targetCurrent, SimWeight);
		previousTurn = lerp(previousTurn, (float3x3)targetPrevious, SimWeight);

		// The guides' points are the bones it hangs on (GuideJoint).
		float3x4 joint = 0;
		float total = 0;
		[loop] for (uint k = 0; k < 6; ++k)
		{
			const float weight = (mover.Follow[k / 4] >> (8 * (k % 4))) & 0xFF;
			if (weight <= 0.0)
				break;
			const uint guide = (mover.Guides[k / 2] >> (16 * (k % 2))) & 0xFFFF;
			const float along = ((mover.Along[k / 2] >> (16 * (k % 2))) & 0xFFFF) / 2048.0;
			const uint j = min((uint)along, GuidePoints - 2);
			const HairStrands::GuideJoint a = Joints[guide * GuidePoints + j];
			const HairStrands::GuideJoint b = Joints[guide * GuidePoints + j + 1];
			const float w = saturate(along - j);
			joint += weight * lerp(float3x4(a.Rows[0], a.Rows[1], a.Rows[2]), float3x4(b.Rows[0], b.Rows[1], b.Rows[2]), w);
			total += weight;
		}
		joint /= total;
		const float3 moved = HairStrandsSkin::Rotate(ExcessTurn, mul(joint, position));
		// Held more firmly than its guides, it moves that much less.
		float share = ((mover.Follow[1] >> 16) & 0xFF) / 255.0 * SimWeight, height = TuckedHeight;
		if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) {
			float3 unused;
			height = HeadHeight(target, HairStrandsSkin::LoadHeadFrame(0), unused);
			share *= lerp(ScalpShare, 1.0, smoothstep(0.0, ScalpFree, height));
		}
		{
			const float3 at = moved * share;
			swinging = at;
			if (id < HistoryPoints) {
				swinging = Moved[id].Swing;
				swingVelocity = Moved[id].SwingVelocity;
				const float rate = lerp(TrailRate.x, TrailRate.y, frac(mover.Clump * 0.6180340)), step = min(FrameTime, 0.1) / TrailSteps;
				[loop] for (uint s = 0; s < TrailSteps; ++s)
				{
					swingVelocity += step * (rate * rate * (at - swinging) - 2.0 * TrailDamping * rate * swingVelocity);
					swinging += step * swingVelocity;
				}
			}
			trail = swinging - at;
			const float far = length(trail);
			if (far > TrailMost) {
				trail *= TrailMost / far;
				swinging = at + trail;
			}
			parted = max(max(Stirred, smoothstep(LooseFrom.x, LooseFrom.y, far)), LooseMoved * smoothstep(MovedFrom.x, MovedFrom.y, length(at)));
			if (id < HistoryPoints) {
				const float was = Moved[id].Parted;
				parted = lerp(was, parted, 1.0 - exp(-FrameTime * (parted > was ? LooseRate.x : LooseRate.y)));
			}
		}
		now = KeepOut(target + moved * share, target, height, false);
		[branch] if (id >= HistoryPoints)
			before = KeepOut(previousTarget + moved * share, previousTarget, height, true);
		// What its guides' turn adds to where a direction of it points.
		float3x3 swing = transpose((float3x3)joint) * share;
		[unroll] for (uint axis = 0; axis < 3; ++axis)
			swing[axis] = HairStrandsSkin::Rotate(ExcessTurn, swing[axis]);
		turn += transpose(swing);
		previousTurn += transpose(swing);
	}

	const float3x4 there = id < HistoryPoints ? float3x4(Moved[id].Rows[0], Moved[id].Rows[1], Moved[id].Rows[2]) : Affine(previousTurn, mover.Position, before);
	const float3x4 here = Affine(turn, mover.Position, now);
	HairStrands::MovedCard result;
	[unroll] for (uint row = 0; row < 3; ++row)
	{
		result.Rows[row] = here[row];
		result.PreviousRows[row] = there[row];
	}
	result.PreviousParted = id < HistoryPoints ? Moved[id].Parted : parted;
	result.Parted = parted;
	result.PreviousTrail = id < HistoryPoints ? Moved[id].Trail : trail;
	result.Trail = trail;
	result.Swing = swinging;
	result.SwingVelocity = swingVelocity;
	Moved[id] = result;
}
