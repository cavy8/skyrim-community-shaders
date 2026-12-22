// Hair Strands: skins strand control points with the hair's bone palette, and makes them
// follow their simulated guide strands. With simulation enabled each thread walks one strand
// from root to tip so every child sees its corrected parent. Plain skinning remains parallel
// across points. Only strands kept by the LOD are dispatched.
//
// A strand point is its own target (the styled shape, skinned) moved by the drawn offsets of up to
// three guides from their targets, each at the same distance from the root, less where it is held
// to the head or to kept hair more firmly than they are. Following several, neighbouring strands
// part smoothly where one guide's hair meets the next's. Reuse last frame's skinned result for
// motion, reconstructing only points without history from the previous palette and guide offsets.
// The guide's rotation turns only the normal: turning the offset from the guide with it would make
// the offset a lever, and a strand beside a short guide, or longer than it, would swing and stretch
// by the offset times every bend of the guide.
//
// Only guides collide in the simulation. A strand nearer the scalp than its guide can be
// carried into the head by the guide's offset, so each strand point is also kept out of the
// head field (never deeper than its own target lies), and off the body's distance field as far as
// its own target lies (but for the two points at the root, pinned in the simulation too), and off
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

	const HairStrands::StrandInfo strand = Strands[simulate ? dispatchID.x : 0];
	const uint guides[3] = { strand.Guide, strand.NearGuides & 0xFFFF, strand.NearGuides >> 16 };
	const float2 nearWeights = float2(strand.NearWeights & 0xFFFF, strand.NearWeights >> 16) / 65535.0;
	const float3 weights = float3(1.0 - nearWeights.x - nearWeights.y, nearWeights);
	const float guideLengths[3] = { 1.0, max(Strands[guides[1]].Length, 1e-4), max(Strands[guides[2]].Length, 1e-4) };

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

			const float own = float(rest.Binding & 0xffff) / 65535.0 * strand.Length;
			float3 moved = 0, movedPrevious = 0;
			float loose = 0;
			float4 rotation = 0;
			[loop] for (uint k = 0; k < 3; ++k)
			{
				if (weights[k] <= 0.0)
					continue;
				// The first guide's place was found point by point; the others', by their length alone.
				const float along = k == 0 ? float(rest.Binding >> 16) / 2048.0 : min(own / guideLengths[k], 1.0) * (PointsPerStrand - 1);
				const uint j = min((uint)along, PointsPerStrand - 2);
				const float w = along - j;
				const HairStrands::GuidePoint a = Guides[guides[k] * PointsPerStrand + j];
				const HairStrands::GuidePoint b = Guides[guides[k] * PointsPerStrand + j + 1];
				moved += lerp(a.Offset, b.Offset, w) * weights[k];
				movedPrevious += lerp(a.PreviousOffset, b.PreviousOffset, w) * weights[k];
				loose += (1.0 - lerp(a.Hold, b.Hold, w)) * weights[k];
				const float4 turn = normalize(lerp(a.Rotation, dot(a.Rotation, b.Rotation) < 0.0 ? -b.Rotation : b.Rotation, w));
				rotation += (dot(turn, rotation) < 0.0 ? -turn : turn) * weights[k];
			}
			rotation = dot(rotation, rotation) > 1e-6 ? normalize(rotation) : float4(0, 0, 0, 1);

			// Held more firmly than its guides, it moves that much less.
			const float share = dispatchID.x < GuideCount ? 1.0 : saturate((1.0 - HairStrandsSkin::Hold(rest)) / max(loose, 0.02));
			float3 followed = target + moved * share;
			float3 followedPrevious = previousTarget + movedPrevious * share;
			// Fade before contact, and use the same constraint for both motion-vector endpoints.
			const float reach = HairStrandsSkin::MaxStretch * distance(target, parentTarget);
			const float previousReach = HairStrandsSkin::MaxStretch * distance(previousTarget, parentPreviousTarget);
			const bool field = (Flags & (HAIR_STRANDS_FLAG_BODY_FIELD | HAIR_STRANDS_FLAG_CARD_FIELD)) != 0;
			followed = lerp(target, followed, SimWeight);
			followedPrevious = lerp(previousTarget, followedPrevious, SimWeight);
			// Guides have already been projected. Do not drag them across a thin field
			// a second time when drawing. Followers need their own length constraint.
			if (dispatchID.x >= GuideCount) {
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
					HairStrandsSkin::CollideBody(previousHere, HairStrandsSkin::BodyMove(previousHere, 0.0), limits, surfaceDistance, normal, move);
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
					HairStrandsCards::CollideCards(previousHere, HairStrandsCards::CardsMove(previousHere, 0), clearance, cardDistance, cardNormal, cardMove);
					followedPrevious = previousHere - PreviousToCurrent;
				}
			}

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
