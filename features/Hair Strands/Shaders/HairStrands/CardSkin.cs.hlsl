// Hair Strands: moves the cards a hair is drawn with, by their movers (CardMovers.h): places on them that
// the vertices about them go with (CardLighting.hlsl). Cards kept as they are (buns, hair pulled tight)
// go with the hair's bone palette. Hair carried by strands goes with those: each mover is its own
// target (the styled shape, skinned) moved as up to six simulated guides have moved and turned from
// their targets (the joints StrandSim.cs.hlsl leaves), taken where each guide passes it, less where it is held to the head more firmly than
// they are. At rest nothing has moved and the cards lie exactly as their artist left them.
//
// Only the guides collide in the simulation, so each mover is also kept out of the head, off the body
// and off the kept cards, never further than its own target lies. StrandSkin.cs.hlsl does so for strands,
// and shares what puts them off the body and the cards along each, so that it bends as one. A mover does not
// know the others of its lock: it asks what would put off the hair above and below it, along the guide it
// follows most. Last frame's result gives the motion vectors.

#include "HairStrands/CardField.hlsli"
#include "HairStrands/Skinning.hlsli"

StructuredBuffer<HairStrands::GuideJoint> Joints : register(t3);
StructuredBuffer<HairStrands::CardMover> Movers : register(t10);

RWStructuredBuffer<HairStrands::MovedCard> Moved : register(u0);

static const int SpreadTaps = 4;      // places above it, and below it, that a contact is shared with,
static const float SpreadStep = 0.5;  // so many of a guide's points apart
// Hair comes loose as the actor moves (Stirred), and by how far its spring is off it: from the first of these on and all
// the way at the second (units). It settles again slowly, wherever it then lies: at rest the cards are whole.
static const float2 LooseFrom = float2(0.05, 0.6);
static const float2 LooseRate = float2(14.0, 1.3);  // 1/s, coming loose and settling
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
// way that is; none is known under the head's opening.
float HeadHeight(float3 a_p, HairStrandsSkin::HeadFrame a_head, out float3 o_direction)
{
	const float3 q = mul(a_head.toSkin, a_p - a_head.origin) - HeadFieldCentre;
	o_direction = HairStrandsSkin::SafeNormalize(q, float3(0, 0, 1));
	return length(q) - HairStrandsSkin::HeadSurface(o_direction);
}

// How high a styled place lies over the head, or over where its surface would go on across the opening.
float StyledHeight(float3 a_target, HairStrandsSkin::HeadFrame a_head)
{
	const float3 q = mul(a_head.toSkin, a_target - a_head.origin) - HeadFieldCentre;
	return length(q) - HairStrandsSkin::StyledSurface(HairStrandsSkin::SafeNormalize(q, float3(0, 0, 1)));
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

// What puts hair at a_p, styled at a_target, off the body and the kept cards.
float3 Contact(float3 a_p, float3 a_target)
{
	float3 push = 0;
	if (Flags & HAIR_STRANDS_FLAG_BODY_FIELD)
		push = HairStrandsSkin::OffBody(a_p, HairStrandsSkin::BodyClearance(a_target));
	if (Flags & HAIR_STRANDS_FLAG_CARD_FIELD)
		push += HairStrandsCards::OffCards(a_p + push, a_target);
	return push;
}

float3x4 JointAt(uint a_guide, float a_along)
{
	const uint j = min((uint)a_along, GuidePoints - 2);
	const HairStrands::GuideJoint a = Joints[a_guide * GuidePoints + j];
	const HairStrands::GuideJoint b = Joints[a_guide * GuidePoints + j + 1];
	return lerp(float3x4(a.Rows[0], a.Rows[1], a.Rows[2]), float3x4(b.Rows[0], b.Rows[1], b.Rows[2]), saturate(a_along - j));
}

// Where a guide is styled (skin space).
float3 GuideAt(uint a_guide, float a_along)
{
	const uint j = min((uint)a_along, GuidePoints - 2);
	return lerp(RestPoints[a_guide * GuidePoints + j].Position, RestPoints[a_guide * GuidePoints + j + 1].Position, saturate(a_along - j));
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
		const float3 target = now, previousTarget = before;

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
			joint += weight * JointAt(guide, along);
			total += weight;
		}
		joint /= total;
		const float3 moved = HairStrandsSkin::Rotate(ExcessTurn, mul(joint, position));
		// Held more firmly than its guides, it moves that much less.
		float share = ((mover.Follow[1] >> 16) & 0xFF) / 255.0 * SimWeight, height = 0.0;
		if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) {
			height = StyledHeight(target, HairStrandsSkin::LoadHeadFrame(0));
			share *= lerp(ScalpShare, 1.0, smoothstep(0.0, ScalpFree, height));
		}
		{
			const float3 at = moved * share;
			swinging = at;
			if (id < HistoryPoints) {
				// Last frame's, so it goes with what of the head's turn is too fast to lag behind, as the hair does.
				swinging = HairStrandsSkin::Rotate(ExcessTurn, Moved[id].Swing);
				swingVelocity = HairStrandsSkin::Rotate(ExcessTurn, Moved[id].SwingVelocity);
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
			parted = max(Stirred, smoothstep(LooseFrom.x, LooseFrom.y, far));
			if (id < HistoryPoints) {
				const float was = Moved[id].Parted;
				parted = lerp(was, parted, 1.0 - exp(-FrameTime * (parted > was ? LooseRate.x : LooseRate.y)));
			}
		}
		now = target + moved * share;
		before = previousTarget + moved * share;
		if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) {
			now = PressOnHead(now, height, HairStrandsSkin::LoadHeadFrame(0));
			if (id >= HistoryPoints)
				before = PressOnHead(before, height, HairStrandsSkin::LoadHeadFrame(BoneCount * 3));
		}
		[branch] if (Flags & (HAIR_STRANDS_FLAG_BODY_FIELD | HAIR_STRANDS_FLAG_CARD_FIELD))
		{
			float3 push = Contact(now, target);
			float weights = 1.0;
			const uint guide = mover.Guides[0] & 0xFFFF;
			const float along = (mover.Along[0] & 0xFFFF) / 2048.0;
			const float3 here = GuideAt(guide, along);
			const float3 off = now - target;
			const float3 moveHere = mul(JointAt(guide, along), position);
			[loop] for (int k = -SpreadTaps; k <= SpreadTaps; ++k)
			{
				const float there = along + k * SpreadStep;
				if (k == 0 || there < 1.0 || there > GuidePoints - 1.0)
					continue;
				const float3 away = GuideAt(guide, there) - here;
				const float4 beside = float4(mover.Position + away, 1.0);
				const float3 besideTarget = target + mul((float3x3)current, away);
				const float3 besideMove = off + HairStrandsSkin::Rotate(ExcessTurn, mul(JointAt(guide, there), beside) - moveHere) * share;
				const float far = length(away) / (2.0 * HairStrandsSkin::ContactSpread);
				const float weight = exp(-far * far);
				push += weight * Contact(besideTarget + besideMove, besideTarget);
				weights += weight;
			}
			push /= weights;
			now += push;
			before += push;
		}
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
