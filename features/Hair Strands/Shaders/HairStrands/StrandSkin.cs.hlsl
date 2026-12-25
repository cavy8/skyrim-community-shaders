// Hair Strands: skins strand control points with the hair's bone palette, and makes them
// follow their simulated guide strands. With simulation enabled each thread walks one strand
// from root to tip so every child sees its corrected parent. Plain skinning remains parallel
// across points. Only strands kept by the LOD are dispatched.
//
// A strand point is its own target (the styled shape, skinned) moved by the drawn offsets of up to
// three guides from their targets, each at the same distance from the root, less where it is held
// to the head or to kept hair more firmly than they are. Following several, neighbouring strands
// part smoothly where one guide's hair meets the next's. Where those guides have gone apart it stays with the one it follows
// most (HairStrandsSkin::Together): between two locks it would be drawn across the gap. Reuse last frame's skinned result for
// motion, reconstructing only points without history from the previous palette and guide offsets.
// The simulation runs on what a frame left it with, before the next is drawn: what it gives is last frame's, and
// goes with what of the head's turn is too fast for hair to lag behind (ExcessTurn).
// The guide's rotation turns only the normal: turning the offset from the guide with it would make
// the offset a lever, and a strand beside a short guide, or longer than it, would swing and stretch
// by the offset times every bend of the guide.
//
// Only guides collide in the simulation. A strand nearer the scalp than its guide can be
// carried into the head by the guide's offset, so each strand point is also kept out of the
// head field (never deeper than its own target lies), and off the body's distance field as far as
// its own target lies (but for the two points at the root, pinned in the simulation too), and off
// the cards the hair keeps in the same way. What puts its points off either is shared along it
// (HairStrandsSkin::ContactSpread), so that it bends round what it meets as one. A strand point found
// on the other side of a card from its target, near it, is put back on its target's side: it has no
// history to tell how it got there, and a strand styled over a bun belongs over it.
//
// CardsToStrands::StrandSimulator::Follow is a CPU port of the follow and the head field: keep it in step.

#include "HairStrands/CardField.hlsli"
#include "HairStrands/Skinning.hlsli"

StructuredBuffer<HairStrands::GuidePoint> Guides : register(t3);

RWStructuredBuffer<HairStrands::SkinnedPoint> Skinned : register(u0);

// A strand has come loose while the actor moves (Stirred), where it swings, by how fast it moves off its styled place or
// back to it (from the first of these on, all the way at the second), and for a while after. Both sooner and longer than the
// cards over it (CardSkin.cs.hlsl). Hair that lies still is not loose, however far from its styled place, as its cards are
// whole there and cover it.
static const float2 LooseSpeed = float2(0.3, 3.0);  // units/s
static const float2 LooseRate = float2(20.0, 1.0);  // 1/s, coming loose and settling

// A push that turns a piece of a strand further than the first of these (cosine) is not made, one that turns it less than the second whole.
static const float2 FoldTurn = float2(0.3, 0.75);

#define MAX_POINTS 32  // CardsToStrands::Limits::kMaxPointsPerStrand

// Of each point, to share its contacts along the strand:
static float4 Push[MAX_POINTS];  // what puts it off the body and the kept cards, and how much of the last point's it takes over; then how much of that it keeps
static float Swung[MAX_POINTS];  // how far it moved against its target since last frame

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
	const uint count = simulate ? min(PointsPerStrand, MAX_POINTS) : 1;
	const uint base = dispatchID.x * (simulate ? PointsPerStrand : 1);
	if (base >= PointCount)
		return;

	const HairStrands::StrandInfo strand = Strands[simulate ? dispatchID.x : 0];
	const uint guides[3] = { strand.Guide, strand.NearGuides & 0xFFFF, strand.NearGuides >> 16 };
	const float2 nearWeights = float2(strand.NearWeights & 0xFFFF, strand.NearWeights >> 16) / 65535.0;
	const float3 weights = float3(1.0 - nearWeights.x - nearWeights.y, nearWeights);
	const float guideLengths[3] = { max(Strands[guides[0]].Length, 1e-4), max(Strands[guides[1]].Length, 1e-4), max(Strands[guides[2]].Length, 1e-4) };

	float3 parent = 0, parentPrevious = 0, parentTarget = 0, parentPreviousTarget = 0;
	uint i;
	[loop] for (i = 0; i < count; ++i)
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

		const float3 target = result.Position;
		const float3 previousTarget = result.PreviousPosition;
		float3 nextParent = target;
		float3 nextParentPrevious = previousTarget;
		float3 push = 0;
		float swung = 0.0;
		if (i >= 2 && SimWeight > 0.0) {
			const float own = float(rest.Binding & 0xffff) / 65535.0 * strand.Length;
			float3 moved = 0, movedPrevious = 0;
			float free = 0;
			float4 rotation = 0;
			float2 total = 0;
			float3 most = 0, mostPrevious = 0;
			[loop] for (uint k = 0; k < 3; ++k)
			{
				if (weights[k] <= 0.0)
					continue;
				const float along = HairStrandsSkin::GuideIndex(own / guideLengths[k]);
				const uint j = min((uint)along, GuidePoints - 2);
				const float w = along - j;
				const HairStrands::GuidePoint a = Guides[guides[k] * GuidePoints + j];
				const HairStrands::GuidePoint b = Guides[guides[k] * GuidePoints + j + 1];
				const float3 offset = lerp(a.Offset, b.Offset, w), previousOffset = lerp(a.PreviousOffset, b.PreviousOffset, w);
				if (k == 0) {
					most = offset;
					mostPrevious = previousOffset;
				}
				const float2 weight = weights[k] * float2(HairStrandsSkin::Together(offset - most, own / guideLengths[0]), HairStrandsSkin::Together(previousOffset - mostPrevious, own / guideLengths[0]));
				total += weight;
				moved += offset * weight.x;
				movedPrevious += previousOffset * weight.y;
				free += (1.0 - lerp(a.Hold, b.Hold, w)) * weight.x;
				const float4 turn = normalize(lerp(a.Rotation, dot(a.Rotation, b.Rotation) < 0.0 ? -b.Rotation : b.Rotation, w));
				rotation += (dot(turn, rotation) < 0.0 ? -turn : turn) * weight.x;
			}
			total = max(total, 1e-6);
			moved /= total.x;
			movedPrevious /= total.y;
			free /= total.x;
			rotation = dot(rotation, rotation) > 1e-6 ? normalize(rotation) : float4(0, 0, 0, 1);
			swung = distance(moved, movedPrevious);
			moved = HairStrandsSkin::Rotate(ExcessTurn, moved);
			rotation.xyz = HairStrandsSkin::Rotate(ExcessTurn, rotation.xyz);

			// Held more firmly than its guides, it moves that much less.
			const float share = saturate((1.0 - HairStrandsSkin::Hold(rest)) / max(free, 0.02));
			float3 followed = target + moved * share;
			float3 followedPrevious = previousTarget + movedPrevious * share;
			// Fade before contact, and use the same constraint for both motion-vector endpoints.
			const float reach = HairStrandsSkin::MaxStretch * distance(target, parentTarget);
			const float previousReach = HairStrandsSkin::MaxStretch * distance(previousTarget, parentPreviousTarget);
			const bool field = (Flags & (HAIR_STRANDS_FLAG_BODY_FIELD | HAIR_STRANDS_FLAG_CARD_FIELD)) != 0;
			followed = lerp(target, followed, SimWeight);
			followedPrevious = lerp(previousTarget, followedPrevious, SimWeight);
			followed = FollowEdge(followed, parent, target, parentTarget, reach);
			if (!history)
				followedPrevious = FollowEdge(followedPrevious, parentPrevious, previousTarget, parentPreviousTarget, previousReach);
			const float3 predicted = followed;
			const float3 predictedPrevious = followedPrevious;
			if (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) {
				const HairStrandsSkin::HeadFrame head = HairStrandsSkin::LoadHeadFrame(0);
				const HairStrandsSkin::HeadFrame previousHead = HairStrandsSkin::LoadHeadFrame(BoneCount * 3);
				followed = HairStrandsSkin::CollideHead(followed, target, head);
				if (!history)
					followedPrevious = HairStrandsSkin::CollideHead(followedPrevious, previousTarget, previousHead);
			}
			if (Flags & HAIR_STRANDS_FLAG_BODY_FIELD)
				push = HairStrandsSkin::OffBody(followed, HairStrandsSkin::BodyClearance(target));
			if (Flags & HAIR_STRANDS_FLAG_CARD_FIELD)
				push += HairStrandsCards::OffCards(followed + push, target);

			result.Position = field ? followed : HairStrandsSkin::LimitEdge(followed, parent, reach, followed - predicted);
			result.PreviousPosition = field ? followedPrevious : HairStrandsSkin::LimitEdge(followedPrevious, parentPrevious, previousReach, followedPrevious - predictedPrevious);
			nextParent = field ? predicted : result.Position;
			nextParentPrevious = field ? predictedPrevious : result.PreviousPosition;
			result.Normal = HairStrandsSkin::SafeNormalize(lerp(result.Normal, HairStrandsSkin::Rotate(rotation, result.Normal), SimWeight), result.Normal);
		}
		Push[i] = float4(push, exp(-distance(target, i > 0 ? parentTarget : target) / HairStrandsSkin::ContactSpread));
		Swung[i] = swung;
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

	const bool touching = simulate && SimWeight > 0.0;
	[loop] for (i = 1; i < count && touching; ++i)
		Push[i] = float4(lerp(Push[i].xyz, Push[i - 1].xyz, Push[i].w), Push[i].w);
	[loop] for (i = count - 1; i > 0 && touching; --i)
		Push[i - 1] = float4(lerp(Push[i - 1].xyz, Push[i].xyz, Push[i].w), Push[i - 1].w);
	// Where that would fold the strand it is let into what it touches instead.
	float folded = 1.0;
	[loop] for (i = 1; i <= count && touching; ++i)
	{
		float kept = 1.0;
		if (i < count) {
			const float3 edge = Skinned[base + i].Position - Skinned[base + i - 1].Position;
			kept = smoothstep(FoldTurn.x, FoldTurn.y, dot(HairStrandsSkin::SafeNormalize(edge, 0), HairStrandsSkin::SafeNormalize(edge + Push[i].xyz - Push[i - 1].xyz, 0)));
		}
		Push[i - 1].w = min(folded, kept);
		folded = kept;
	}

	[loop] for (i = 0; i < count; ++i)
	{
		const uint id = base + i;
		const bool history = id < HistoryPoints;
		HairStrands::SkinnedPoint result = Skinned[id];
		float loose = SimWeight > 0.0 ? Stirred : 0.0;  // its held roots, too, or the scalp would show where the cards give way
		if (i >= 2 && touching) {
			result.Position += Push[i].xyz * Push[i].w;
			// Both ends of its motion vector: what it touches hardly moves against it in a frame.
			if (!history)
				result.PreviousPosition += Push[i].xyz * Push[i].w;
			const float swinging = smoothstep(LooseSpeed.x, LooseSpeed.y, Swung[i] / max(FrameTime, 1e-4));
			loose = max(Stirred, swinging);
		}
		if (history) {
			const float was = saturate(length(float3(result.PreviousNormalX, result.PreviousNormalY, result.PreviousNormalZ)) - 1.0);
			loose = lerp(was, loose, 1.0 - exp(-FrameTime * (loose > was ? LooseRate.x : LooseRate.y)));
		}
		result.Normal *= 1.0 + loose;
		Skinned[id] = result;
	}
}
