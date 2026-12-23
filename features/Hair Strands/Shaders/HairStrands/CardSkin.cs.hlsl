// Hair Strands: moves the cards a hair is drawn with. Cards kept as they are (buns, hair pulled tight)
// go with the hair's bone palette. Hair carried by strands goes with those: each vertex is its own
// target (the styled shape, skinned) moved as up to six simulated guides have moved and turned from
// their targets, taken where each guide passes it, less where it is held to the head more firmly than
// they are. At rest nothing has moved and the cards lie exactly as their artist left them.
//
// Only the guides collide in the simulation, so each vertex is also kept out of the head, off the body
// and off the kept cards, never further than its own target lies. StrandSkin.cs.hlsl does so for strands;
// cards, which lie on one another, must also stay in that order wherever they are pressed. Last frame's
// result gives the motion vectors.

#include "HairStrands/CardField.hlsli"
#include "HairStrands/Skinning.hlsli"

StructuredBuffer<HairStrands::GuidePoint> Guides : register(t3);
StructuredBuffer<HairStrands::CardVertex> CardVertices : register(t10);

RWStructuredBuffer<HairStrands::SkinnedCard> Skinned : register(u0);

// Of the distance a card is kept off the body, what is left of it however hard it is pressed there.
static const float PressedClearance = 0.4;
// And how near it a card comes at all (units): between two vertices a card is flat and what is worn is
// round, and the surface that is known of it lies a little under the one drawn.
static const float BodyFloor = 0.4;
static const uint BodySteps = 3;  // it is pushed there in
// How near the head (skin units) a card styled in the body is left there, and how little it has moved then (units).
static const float TuckedHeight = 5.0;
static const float TuckedMove = 0.5;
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
float3 PressOnHead(float3 a_p, float3 a_target, HairStrandsSkin::HeadFrame a_head)
{
	float3 direction, unused;
	const float height = HeadHeight(a_p, a_head, direction);
	const float styled = HeadHeight(a_target, a_head, unused);
	if (height >= styled)
		return a_p;
	const float least = min(styled, HeadClose) * HeadLeft + max(styled - HeadClose, 0.0) * HeadLeftAbove;
	const float kept = styled > 1e-3 ? lerp(least, styled, exp((height - styled) / (styled - least))) : styled;
	return a_p + mul(a_head.fromSkin, direction * (kept - height));
}

float3 KeepOut(float3 a_p, float3 a_target, bool a_previous)
{
	const uint base = a_previous ? BoneCount * 3 : 0;
	// Last frame's position goes against last frame's surface: this frame's, taken back by its move.
	const float3 toHere = a_previous ? PreviousToCurrent : 0;
	if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD)
		a_p = PressOnHead(a_p, a_target, HairStrandsSkin::LoadHeadFrame(base));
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
			float3 unused;
			const float tucked = (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) ? 1.0 - smoothstep(0.5 * TuckedHeight, TuckedHeight, HeadHeight(a_target, HairStrandsSkin::LoadHeadFrame(base), unused)) : 0.0;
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

[numthreads(64, 1, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const uint id = FirstPoint + dispatchID.x;
	if (id >= PointCount)
		return;
	const HairStrands::CardVertex vertex = CardVertices[id];

	// As the strands' rest points have it: three weights, the fourth bone the rest, and the hold.
	HairStrands::RestPoint rest = (HairStrands::RestPoint)0;
	rest.Position = vertex.Position;
	rest.Bones01 = vertex.Bones01;
	rest.Bones23 = vertex.Bones23;
	rest.Weights = (vertex.Weights & 0xFFFFFF) | (vertex.Follow[1] & 0xFF000000);

	float3x4 current, previous;
	HairStrandsSkin::Skin(rest, current, previous);
	const float4 position = float4(vertex.Position, 1.0);
	float3 now = mul(current, position);
	float3 before = mul(previous, position);
	float3x3 turn = (float3x3)current;
	float4 rotation = float4(0, 0, 0, 1);

	if ((vertex.Follow[0] & 0xFF) != 0 && SimWeight > 0.0) {
		float3x4 targetCurrent, targetPrevious;
		HairStrandsSkin::TargetSkin(rest, current, previous, targetCurrent, targetPrevious);
		const float3 target = lerp(now, mul(targetCurrent, position), SimWeight);
		const float3 previousTarget = lerp(before, mul(targetPrevious, position), SimWeight);
		turn = lerp(turn, (float3x3)targetCurrent, SimWeight);

		float3 moved = 0, movedBefore = 0;
		float total = 0;
		float4 turned = 0;
		[loop] for (uint k = 0; k < 6; ++k)
		{
			const float weight = (vertex.Follow[k / 4] >> (8 * (k % 4))) & 0xFF;
			if (weight <= 0.0)
				break;
			const uint guide = (vertex.Guides[k / 2] >> (16 * (k % 2))) & 0xFFFF;
			const float along = ((vertex.Along[k / 2] >> (16 * (k % 2))) & 0xFFFF) / 2048.0;
			const uint j = min((uint)along, PointsPerStrand - 2);
			const float w = saturate(along - j);
			const HairStrands::GuidePoint a = Guides[guide * PointsPerStrand + j];
			const HairStrands::GuidePoint b = Guides[guide * PointsPerStrand + j + 1];
			const float4 q = normalize(lerp(a.Rotation, dot(a.Rotation, b.Rotation) < 0.0 ? -b.Rotation : b.Rotation, w));
			// Where it lies off the guide turns with the guide, so a braid or a wide lock keeps its shape.
			const float3 arm = mul((float3x3)targetCurrent, vertex.Position - lerp(RestPoints[guide * PointsPerStrand + j].Position, RestPoints[guide * PointsPerStrand + j + 1].Position, w));
			const float3 swung = HairStrandsSkin::Rotate(q, arm) - arm;
			total += weight;
			moved += (lerp(a.Offset, b.Offset, w) + swung) * weight;
			movedBefore += (lerp(a.PreviousOffset, b.PreviousOffset, w) + swung) * weight;
			turned += (dot(q, turned) < 0.0 ? -q : q) * weight;
		}
		moved /= total;
		movedBefore /= total;
		// Held more firmly than its guides, it moves that much less.
		float share = ((vertex.Follow[1] >> 16) & 0xFF) / 255.0 * SimWeight;
		if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) {
			float3 unused;
			share *= lerp(ScalpShare, 1.0, smoothstep(0.0, ScalpFree, HeadHeight(target, HairStrandsSkin::LoadHeadFrame(0), unused)));
		}
		now = KeepOut(target + moved * share, target, false);
		before = KeepOut(previousTarget + movedBefore * share, previousTarget, true);
		if (dot(turned, turned) > 1e-6) {
			turned = normalize(turned);
			rotation = normalize(lerp(float4(0, 0, 0, 1), turned.w < 0.0 ? -turned : turned, share));
		}
	}

	HairStrands::SkinnedCard result;
	result.Position = now;
	result.PreviousPosition = id < HistoryPoints ? Skinned[id].Position : before;
	const float3 normal = HairStrandsSkin::SafeNormalize(mul(turn, vertex.Normal), float3(0, 0, 1));
	const float3 tangent = HairStrandsSkin::SafeNormalize(mul(turn, vertex.Tangent), float3(1, 0, 0));
	const float3 bitangent = HairStrandsSkin::SafeNormalize(mul(turn, vertex.Bitangent), float3(0, 1, 0));
	result.Normal = HairStrands::PackDirection(HairStrandsSkin::Rotate(rotation, normal));
	result.Tangent = HairStrands::PackDirection(HairStrandsSkin::Rotate(rotation, tangent));
	result.Bitangent = HairStrands::PackDirection(HairStrandsSkin::Rotate(rotation, bitangent));
	Skinned[id] = result;
}
