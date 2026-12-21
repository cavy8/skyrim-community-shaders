// Hair Strands: skins strand control points with the hair's bone palette, and makes them
// follow their simulated guide strands. With simulation enabled each thread walks one strand
// from root to tip so every child sees its corrected parent. Plain skinning remains parallel
// across points. Only strands kept by the LOD are dispatched.
//
// A strand point follows its guide at the same distance from the root, as TressFX's follow hairs
// do (UpdateFollowHairVertices): it sits off the guide's drawn position by its own rest offset
// from the guide, turned with the skinning. That is the point's own target moved by the guide's
// drawn offset from the guide's target. TressFX's tip separation widens the rest offset towards
// the tip. Reuse last frame's skinned result for motion, reconstructing only points without
// history from the previous palette and guide offsets. The guide's rotation turns only the normal: turning the
// offset from the guide with it would make the offset a lever, and a strand beside a short
// guide, or longer than it, would swing and stretch by the offset times every bend of the guide.
//
// Only guides collide in the simulation. A strand nearer the scalp than its guide can be
// carried into the head by the guide's offset, so each strand point is also kept out of the
// head field (never deeper than its own target lies), as TressFX's signed distance field
// collision treats every point of every strand, and off the body's distance field as far as its
// own target lies (but for the two points at the root, pinned in the simulation too), and off
// the cards the hair keeps in the same way. A strand point found on the other side of a card from
// its target, near it, is put back on its target's side: it has no history to tell how it got
// there, and a strand styled over a bun belongs over it.
//
// CardsToStrands::StrandSimulator::Follow is a CPU port of the follow and the head field: keep it in step.

#include "HairStrands/CardField.hlsli"
#include "HairStrands/Skinning.hlsli"

StructuredBuffer<HairStrands::GuidePoint> Guides : register(t3);

RWStructuredBuffer<HairStrands::SkinnedPoint> Skinned : register(u0);

// A radial clamp can amplify the guide offset at a bend. In that case blend from
// the parent's displacement to the guide's, solving |rest + f * change| = reach.
float3 FollowEdge(float3 p, float3 parent, float3 target, float3 parentTarget, float reach)
{
	const float3 limited = HairStrandsSkin::LimitEdge(p, parent, reach, 0);
	if (distance(limited, target) <= max(distance(p, target), distance(parent, parentTarget)))
		return limited;
	const float3 rest = target - parentTarget;
	const float3 change = p - parent - rest;
	const float a = dot(change, change);
	const float b = dot(change, rest);
	const float c = dot(rest, rest) - reach * reach;
	const float f = saturate((sqrt(max(b * b - a * c, 0.0)) - b) / max(a, 1e-12));
	return parent + rest + f * change;
}

[numthreads(64, 1, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const bool simulate = (Flags & HAIR_STRANDS_FLAG_FOLLOW) != 0;
	const uint count = simulate ? PointsPerStrand : 1;
	const uint base = dispatchID.x * count;
	if (base >= PointCount)
		return;

	float3 parent = 0, parentPrevious = 0, parentTarget = 0, parentPreviousTarget = 0;
	[loop] for (uint i = 0; i < count; ++i)
	{
		const uint id = base + i;
		const bool history = id < HistoryPoints;
		const HairStrands::RestPoint rest = RestPoints[id];
		float3x4 current, previous;
		HairStrandsSkin::Skin(rest, current, previous);

		const float4 position = float4(rest.Position, 1.0);
		HairStrands::SkinnedPoint result;
		result.Position = mul(current, position);
		result.PreviousPosition = mul(previous, position);
		result.Normal = HairStrandsSkin::SafeNormalize(mul((float3x3)current, rest.Normal), float3(0, 0, 1));
		float3 previousNormal = HairStrandsSkin::SafeNormalize(mul((float3x3)previous, rest.Normal), result.Normal);

		float3 target = result.Position;
		float3 previousTarget = result.PreviousPosition;
		float3 nextParent = target;
		float3 nextParentPrevious = previousTarget;
		if (i >= 2 && SimWeight > 0.0) {
			float3x4 targetCurrent, targetPrevious;
			HairStrandsSkin::TargetSkin(rest, current, previous, targetCurrent, targetPrevious);
			target = lerp(result.Position, mul(targetCurrent, position), SimWeight);
			previousTarget = lerp(result.PreviousPosition, mul(targetPrevious, position), SimWeight);
			const float3 normal = HairStrandsSkin::SafeNormalize(mul((float3x3)targetCurrent, rest.Normal), result.Normal);

			const uint guide = Strands[dispatchID.x].Guide;
			const float along = float(rest.Binding >> 16) / 2048.0;
			const uint j = min((uint)along, PointsPerStrand - 2);
			const float w = along - j;
			const HairStrands::GuidePoint a = Guides[guide * PointsPerStrand + j];
			const HairStrands::GuidePoint b = Guides[guide * PointsPerStrand + j + 1];

			float3 followed = target + lerp(a.Offset, b.Offset, w);
			float3 followedPrevious = previousTarget + lerp(a.PreviousOffset, b.PreviousOffset, w);
			if (TipSeparation > 0.0) {
				// TressFX's factor, TipSeparation x vertex / vertex count, on the rest offset from the
				// guide's target at the same distance from the root.
				float3x4 guideCurrent, guidePrevious, guideTargetCurrent, guideTargetPrevious;
				const HairStrands::RestPoint restA = RestPoints[guide * PointsPerStrand + j];
				const HairStrands::RestPoint restB = RestPoints[guide * PointsPerStrand + j + 1];
				HairStrandsSkin::Skin(restA, guideCurrent, guidePrevious);
				HairStrandsSkin::TargetSkin(restA, guideCurrent, guidePrevious, guideTargetCurrent, guideTargetPrevious);
				float3 guideTarget = mul(guideTargetCurrent, float4(restA.Position, 1.0));
				float3 guidePreviousTarget = mul(guideTargetPrevious, float4(restA.Position, 1.0));
				HairStrandsSkin::Skin(restB, guideCurrent, guidePrevious);
				HairStrandsSkin::TargetSkin(restB, guideCurrent, guidePrevious, guideTargetCurrent, guideTargetPrevious);
				guideTarget = lerp(guideTarget, mul(guideTargetCurrent, float4(restB.Position, 1.0)), w);
				guidePreviousTarget = lerp(guidePreviousTarget, mul(guideTargetPrevious, float4(restB.Position, 1.0)), w);
				const float separation = TipSeparation * (float(rest.Binding & 0xffff) / 65535.0) * (PointsPerStrand - 1) / PointsPerStrand;
				followed += separation * (target - guideTarget);
				followedPrevious += separation * (previousTarget - guidePreviousTarget);
			}
			// Fade before contact, and use the same constraint for both motion-vector endpoints.
			const float reach = HairStrandsSkin::MaxStretch * distance(target, parentTarget);
			const float previousReach = HairStrandsSkin::MaxStretch * distance(previousTarget, parentPreviousTarget);
			const bool field = (Flags & (HAIR_STRANDS_FLAG_BODY_FIELD | HAIR_STRANDS_FLAG_CARD_FIELD)) != 0;
			followed = lerp(target, followed, SimWeight);
			followedPrevious = lerp(previousTarget, followedPrevious, SimWeight);
			// Guides have already been projected. Do not drag them across a thin field
			// a second time when drawing. Followers need their own length constraint.
			if (dispatchID.x != guide) {
				followed = FollowEdge(followed, parent, target, parentTarget, reach);
				if (!history)
					followedPrevious = FollowEdge(followedPrevious, parentPrevious, previousTarget, parentPreviousTarget, previousReach);
			}
			const float3 predicted = followed;
			const float3 predictedPrevious = followedPrevious;
			if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) {
				const HairStrandsSkin::HeadFrame head = HairStrandsSkin::LoadHeadFrame(0);
				const HairStrandsSkin::HeadFrame previousHead = HairStrandsSkin::LoadHeadFrame(BoneCount * 3);
				followed = HairStrandsSkin::CollideHead(followed, HairStrandsSkin::HeadDepth(target, head), head);
				if (!history)
					followedPrevious = HairStrandsSkin::CollideHead(followedPrevious, HairStrandsSkin::HeadDepth(previousTarget, previousHead), previousHead);
			}
			if (Flags & HAIR_STRANDS_FLAG_BODY_FIELD) {
				// Last frame's position goes against last frame's surface: this frame's, taken back by its
				// move over the frame.
				const float2 limits = HairStrandsSkin::BodyLimits(target);
				float surfaceDistance;
				float3 normal, move;
				HairStrandsSkin::CollideBody(followed, (float3)0, limits, surfaceDistance, normal, move);
				if (!history) {
					float3 previousHere = followedPrevious + PreviousToCurrent;
					HairStrandsSkin::CollideBody(previousHere, HairStrandsSkin::BodyAhead(previousHere, 0.0), limits, surfaceDistance, normal, move);
					followedPrevious = previousHere - PreviousToCurrent;
				}
			}
			if (Flags & HAIR_STRANDS_FLAG_CARD_FIELD) {
				float targetDistance;
				float3 targetNormal, targetMove;
				const bool nearTarget = HairStrandsCards::SampleCards(target, targetDistance, targetNormal, targetMove);
				const float clearance = nearTarget ? clamp(targetDistance, CardMinClearance, CardMaxClearance) : CardMaxClearance;
				float cardDistance;
				float3 cardNormal, cardMove;
				if (HairStrandsCards::SampleCards(followed, cardDistance, cardNormal, cardMove)) {
					// A target lying on the card itself has no side to keep to.
					if (nearTarget && targetDistance >= CardMinClearance && HairStrandsCards::CrossedCard(target, targetDistance, targetNormal, followed, cardNormal))
						followed += targetNormal * (cardDistance + clearance);
					else if (cardDistance < clearance)
						followed += cardNormal * (clearance - cardDistance);
				}
				// Last frame's position against last frame's cards: this frame's, taken back by their move.
				if (!history) {
					float3 previousHere = followedPrevious + PreviousToCurrent;
					HairStrandsCards::CollideCards(previousHere, HairStrandsCards::CardsAhead(previousHere, 0.0), clearance, cardDistance, cardNormal, cardMove);
					followedPrevious = previousHere - PreviousToCurrent;
				}
			}
			const float4 rotation = normalize(lerp(a.Rotation, dot(a.Rotation, b.Rotation) < 0.0 ? -b.Rotation : b.Rotation, w));

			result.Position = field ? followed : HairStrandsSkin::LimitEdge(followed, parent, reach, followed - predicted);
			result.PreviousPosition = field ? followedPrevious : HairStrandsSkin::LimitEdge(followedPrevious, parentPrevious, previousReach, followedPrevious - predictedPrevious);
			nextParent = field ? predicted : result.Position;
			nextParentPrevious = field ? predictedPrevious : result.PreviousPosition;
			result.Normal = HairStrandsSkin::SafeNormalize(lerp(result.Normal, HairStrandsSkin::Rotate(rotation, normal), SimWeight), result.Normal);
		}
		parent = nextParent;
		parentPrevious = nextParentPrevious;
		parentTarget = target;
		parentPreviousTarget = previousTarget;
		// Each thread owns its element. Read the previous draw before replacing it.
		if (history) {
			result.PreviousPosition = Skinned[id].Position;
			previousNormal = Skinned[id].Normal;
		}
		result.PreviousNormalX = previousNormal.x;
		result.PreviousNormalY = previousNormal.y;
		result.PreviousNormalZ = previousNormal.z;
		Skinned[id] = result;
	}
}
