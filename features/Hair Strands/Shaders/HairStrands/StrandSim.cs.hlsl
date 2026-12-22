// Hair Strands: simulates the guide strands, one thread per guide and one step of StepTime per
// dispatch. Every other strand follows up to three of them in StrandSkin.cs.hlsl.
//
// CardsToStrands::StrandSimulator (Motion.h, Motion.cpp) is the reference for this shader: the same
// method with the same constants, checked against what a lock of hair does in
// tools/hair_cards_to_strands/motion_check.cpp and against this shader in gpu_check.cpp there.
// Keep them in step. See docs/development/hair-strands.md, Motion.
//
// A guide is an inextensible elastic rod with the mass, stiffness and drag of a lock of hair. Each
// of a step's substeps:
//  - moves every point by its inertia, gravity, the air, its neighbours' pull and what holds its
//    styled shape up;
//  - solves bending, damping and the pull of its styled place implicitly, for the whole guide at
//    once (a pentadiagonal system, factored once a step): any stiffness is stable, and acts the
//    same whatever the number of points;
//  - puts every segment back to its length, solving the tensions of the whole guide at once (a
//    tridiagonal system), whichever of its points are held;
//  - puts points back out of the body, the cards the hair keeps and the head, with friction. A
//    contact stops hair but never throws it.
//
// The styled shape is at rest: what gravity would pull out of it is held up by the tension along the
// strand, by the strand's own set, which turns with it, and by the head and the hair round it.
//
// The body and the cards the hair keeps are distance fields of this frame's pose which also hold
// how the surface moved over the frame. A point is tested where the surface will have taken it by
// the frame's end. Each keeps a point as far off as its styled place lies (within limits), so a
// styled shape resting on a shoulder or a bun rests as styled.
//  - A point that went past the middle of a thin part (a shield, a plate) in one substep reads
//    inside it, from the far side's surface. If where it began the substep reads the other way, it
//    goes back there, on the side it came from, rather than out through the part.
//  - A card is a sheet with no inside: a point that went through one goes back to the side it came
//    from in the same way.

#include "HairStrands/CardField.hlsli"
#include "HairStrands/GuideGrid.hlsli"

StructuredBuffer<HairStrandsGrid::Cell> Grid : register(t9);
RWStructuredBuffer<HairStrands::GuidePoint> Guides : register(u0);

// CardsToStrands::Limits::kMaxPointsPerStrand.
#define MAX_POINTS 32

namespace HairStrandsSim
{
	// Mirrors the constants of Motion.cpp.
	static const uint Substeps = 8;
	static const uint StretchIterations = 2;
	static const float EarthGravity = 686.0;      // units/s^2
	static const float PinnedHold = 0.99;         // hair held at least this firmly does not leave its place
	static const float HoldRate = 9.0;            // 1/s: the pull's frequency at a hold of a half
	static const float HoldDamping = 1.4;         // of the pull: twice the damping ratio
	static const float StretchCompliance = 1e-4;  // of the tensions' system, relative
	static const float MaxSet = 0.35;             // 1/unit: the most a strand's own set bends it against gravity
	static const float MaxAcceleration = 2000.0;  // units/s^2: the most of the head's that hair feels, approached smoothly
	static const float MaxSpeed = 3000.0;         // units/s, relative to the root
	static const float AlongDrag = 0.3;           // the air's drag along a strand, relative to across it
	static const float CohesionPull = 400.0;      // 1/s^2, at full cohesion
	static const float CohesionDrag = 25.0;       // 1/s
	static const float WindPeriod = 200.0;        // seconds (SimClock::kWindPeriod steps)

	// The rod: one guide's points, relative to where its root was at the start of the step.
	static float3 X[MAX_POINTS];        // position
	static float3 V[MAX_POINTS];        // velocity
	static float3 Old[MAX_POINTS];      // position at the start of the substep
	static float3 From[MAX_POINTS];     // the targets at the start of the step,
	static float3 To[MAX_POINTS];       // and at its end
	static float4 Edge[MAX_POINTS];     // the styled segment from the point to the next: its direction, its length
	static float4 Mass[MAX_POINTS];     // mass, what the tensions see of its inverse (0 if pinned), the pull to the target (1/s^2), the damping relative to it (1/s)
	static float4 Factor[MAX_POINTS];   // the pentadiagonal system's factors d, l1, l2, and the bending stiffness at the point
	static float4 Support[MAX_POINTS];  // what the head holds the styled shape up with (an acceleration), and the styled tension of the segment to the next point
	static float3 Set[MAX_POINTS];      // the moment the strand's own set holds it up with
	static float3 Pull[MAX_POINTS];     // the neighbours', an acceleration
	static float4 Frame[MAX_POINTS];    // the strand's turn from its styled shape where it reaches the point
	static float3 Rhs[MAX_POINTS];
	static float4 Along[MAX_POINTS];      // the segment's direction now, and its tension's correction
	static float3 Jump[MAX_POINTS];       // how far the carried turn of the head put the point at the start of the step
	static float3 BodyMoves[MAX_POINTS];  // how far the body near the point moves over the frame,
	static float3 CardMoves[MAX_POINTS];  // and the cards the hair keeps
	static float4 Card[MAX_POINTS];       // the way off the card near the point, and how far off it is (negative: none near)

	int RodPoints()
	{
		return min(PointsPerStrand, MAX_POINTS);
	}

	bool Pinned(uint a_i)
	{
		return Mass[a_i].y == 0.0;
	}

	float3 LimitLength(float3 a_v, float a_max)
	{
		const float size = length(a_v);
		return size > a_max ? a_v * (a_max / size) : a_v;
	}

	// How the bend at point a_j (the change of unit tangent there) depends on point a_i.
	float BendRow(uint a_j, uint a_i)
	{
		if (Factor[a_j].w == 0.0)
			return 0.0;
		const float before = 1.0 / Edge[a_j - 1].w, after = 1.0 / Edge[a_j].w;
		return a_i + 1 == a_j ? before : (a_i == a_j ? -(before + after) : after);
	}

	// Carries a strand's frame on from one segment to the next: the least turn that takes where the
	// frame points the styled segment (unit) to where it points now (unit). It also gives back half
	// of the twist it has gathered against the direct turn, so a tight curl unwinds after a large swing.
	float4 Transport(float4 a_frame, float3 a_rest, float3 a_now)
	{
		const float4 swing = HairStrandsSkin::ShortestArc(HairStrandsSkin::Rotate(a_frame, a_rest), a_now);
		const float4 carried = float4(swing.w * a_frame.xyz + a_frame.w * swing.xyz + cross(swing.xyz, a_frame.xyz),
			swing.w * a_frame.w - dot(swing.xyz, a_frame.xyz));
		const float4 direct = HairStrandsSkin::ShortestArc(a_rest, a_now);
		return normalize(carried + (dot(carried, direct) < 0.0 ? -direct : direct));
	}

	// The air's velocity at a point styled at a_rest: the wind swelling and turning in gusts that
	// travel through the hair with it. Every frequency is a whole number of turns in WindPeriod.
	float3 WindAt(float3 a_rest)
	{
		const float speed = length(Wind);
		if (speed < 1e-3)
			return 0;
		const float3 along = Wind / speed;
		const float3 across = HairStrandsSkin::SafeNormalize(float3(-along.y, along.x, 0.0), float3(1, 0, 0));
		const float turn = 6.28318530718 / WindPeriod * WindTime;
		const float s = dot(a_rest, along), side = dot(a_rest, across), z = a_rest.z;
		const float swell = sin(66.0 * turn) * sin(26.0 * turn + 1.0);
		const float gust = sin(0.09 * s - 214.0 * turn + 0.05 * z) + 0.5 * sin(0.21 * s - 470.0 * turn + 0.13 * side);
		const float sway = sin(0.11 * side + 0.07 * s - 178.0 * turn) + 0.5 * sin(0.19 * z - 394.0 * turn);
		const float lift = sin(0.13 * s - 302.0 * turn + 2.0);
		return along * (speed * (0.75 + 0.25 * swell + 0.25 * gust)) + across * (speed * 0.25 * sway) + float3(0, 0, speed * 0.12 * lift);
	}

	// What the guides styled round a point pull it with: to where they are off their places, and
	// to how fast.
	float3 Neighbours(float3 a_rest, float3 a_offset, float3 a_previousOffset)
	{
		const float3 p = HairStrandsGrid::Coordinates(a_rest);
		if (!HairStrandsGrid::Inside(p))
			return 0;
		float mass = 0, own = 0;
		float3 meanOffset = 0, meanVelocity = 0;
		[loop] for (uint corner = 0; corner < HairStrandsGrid::Corners; ++corner)
		{
			float weight;
			const uint address = HairStrandsGrid::Address(p, corner, weight);
			const HairStrandsGrid::Cell cell = Grid[address];
			mass += cell.Mass * weight;
			own += weight * weight;
			meanOffset += cell.Offset * weight;
			meanVelocity += cell.Velocity * weight;
		}
		mass /= HairStrandsGrid::Scale;
		if (mass <= own)
			return 0;
		const float share = Cohesion * saturate((mass - own) / own);
		return (meanOffset / (HairStrandsGrid::OffsetScale * mass) - a_offset) * (CohesionPull * share) +
		       (meanVelocity / (HairStrandsGrid::VelocityScale * mass) - (a_offset - a_previousOffset)) * (CohesionDrag * share / StepTime);
	}

	// Point a_i's share of holding the styled shape up, a_segment being the one it hangs by, towards
	// a_away's other end; io_below is the pull of what hangs from it. See Prepare.
	void Hang(uint a_i, uint a_segment, float3 a_away, float a_mostSet, float3 a_up, inout float3 io_below)
	{
		float3 load = io_below - a_up * (Gravity * Mass[a_i].x);
		if (a_mostSet > 0.0) {
			load -= Set[a_i] * BendRow(a_i, a_i);
			if (int(a_i) + 1 < RodPoints())
				load -= Set[a_i + 1] * BendRow(a_i + 1, a_i);
		}
		const float tension = max(dot(a_away, load), 0.0);
		Support[a_segment].w = tension;
		io_below = a_away * tension;
		load -= io_below;
		if (a_mostSet > 0.0) {
			const float row = BendRow(a_i - 1, a_i);
			if (row > 0.0) {
				Set[a_i - 1] = LimitLength((load - a_away * dot(load, a_away)) / row, a_mostSet);
				load -= Set[a_i - 1] * row;
			}
		}
		Support[a_i].xyz = -load / Mass[a_i].x;
	}

	// The parts that stay the same over the step. Mass[].x holds the points' holds on entry; a_up is
	// the way that was up when the hair was styled, as the head is turned.
	void Prepare(float3 a_up, float a_h)
	{
		int i;
		const int n = RodPoints();
		[loop] for (i = 0; i < n; ++i)
		{
			const float3 edge = i + 1 < n ? To[min(i + 1, n - 1)] - To[i] : float3(0, 0, -1);
			Edge[i] = float4(HairStrandsSkin::SafeNormalize(edge, i > 0 ? Edge[max(i - 1, 0)].xyz : float3(0, 0, -1)), i + 1 < n ? max(length(edge), 1e-3) : 0.0);
		}
		const float bending = EarthGravity * Stiffness * Stiffness * Stiffness;
		[loop] for (i = 0; i < n; ++i)
		{
			const float before = i > 0 ? Edge[max(i - 1, 0)].w : 0.0;
			const float hold = Mass[i].x;
			const float held = min(hold, PinnedHold);
			const float mass = 0.5 * (before + Edge[i].w);
			const float goal = HoldRate * HoldRate * HoldScale * held / (1.0 - held);
			const float drag = Damping + HoldDamping * sqrt(goal);
			Mass[i] = float4(mass, hold >= PinnedHold ? 0.0 : 1.0 / (mass * (1.0 + a_h * drag + a_h * a_h * goal)), goal, drag);
			Factor[i] = float4(0, 0, 0, i > 0 && i + 1 < n ? bending / (0.5 * (before + Edge[i].w)) : 0.0);
			Support[i] = 0;
			Set[i] = 0;
		}

		// What holds the styled shape up. Its weight hangs from the fixed point before it, or between
		// two fixed points from the lowest point up to either, and each point takes, in turn, the
		// tension along the strand, the strand's own set (the moment that keeps a wave from being
		// pulled straight, as much of one as hair can have), and the head and the hair round it.
		int last = n;  // the end of the run of free points i is in
		int lowest = 0;
		float3 below = 0;
		[loop] for (i = n - 1; i >= 0; --i)
		{
			if (Pinned(i)) {
				below = 0;
				last = i;
				lowest = 0;
				continue;
			}
			if (i + 1 == last && last < n) {
				lowest = i;
				int k;
				[loop] for (k = i - 1; k >= 0; --k)
				{
					if (Pinned(k))
						break;
					if (dot(To[k] - To[lowest], a_up) < 0.0)
						lowest = k;
				}
				below = 0;
				[loop] for (k = lowest + 1; k < last; ++k)
					Hang(k, k, -Edge[k].xyz, 0.0, a_up, below);
				below = 0;
			}
			if (last == n || i <= lowest)
				Hang(i, i - 1, Edge[i - 1].xyz, last == n ? bending * MaxSet : 0.0, a_up, below);
		}

		// Factor the implicit system: inertia, damping, the pull and bending. L is unit lower
		// triangular with two bands; pinned points are rows of the identity.
		[loop] for (i = 0; i < n; ++i)
		{
			float a = 1.0, b = 0.0, c = 0.0;
			if (!Pinned(i)) {
				a = Mass[i].x * (1.0 / (a_h * a_h) + Mass[i].w / a_h + Mass[i].z);
				[loop] for (int j = max(i - 1, 0); j <= min(i + 1, n - 1); ++j)
				{
					const float s = BendRow(j, i);
					a += Factor[j].w * s * s;
				}
				if (i + 1 < n && !Pinned(i + 1))
					b = Factor[i].w * BendRow(i, i) * BendRow(i, i + 1) + Factor[i + 1].w * BendRow(i + 1, i) * BendRow(i + 1, i + 1);
				if (i + 2 < n && !Pinned(i + 2))
					c = Factor[i + 1].w * BendRow(i + 1, i) * BendRow(i + 1, i + 2);
			}
			const float3 f1 = i >= 1 ? Factor[max(i - 1, 0)].xyz : (float3)0;
			const float3 f2 = i >= 2 ? Factor[max(i - 2, 0)].xyz : (float3)0;
			const float d = a - f1.x * f1.y * f1.y - f2.x * f2.z * f2.z;
			Factor[i].xyz = float3(d, (b - f1.x * f1.y * f1.z) / d, c / d);
		}
	}

	// One substep of a_h seconds, but for contacts: a_end is its end, as a fraction of the step.
	void Substep(float a_h, float a_end)
	{
		int i;
		const int n = RodPoints();
		// Where inertia, gravity and the air take each point, and what is left to pull it back.
		float4 frame = float4(0, 0, 0, 1);
		float3 along = Edge[0].xyz;
		[loop] for (i = 0; i < n; ++i)
		{
			const float3 target = lerp(From[i], To[i], a_end);
			Old[i] = X[i];
			const float3 next = i + 1 < n ? HairStrandsSkin::SafeNormalize(X[min(i + 1, n - 1)] - X[i], Edge[i].xyz) : along;
			if (i > 0)
				frame = Transport(frame, Edge[i - 1].xyz, along);
			Frame[i] = frame;
			Rhs[i] = 0;
			if (Pinned(i)) {
				X[i] = target;
			} else {
				float3 air = Along[i].xyz - V[i];
				air -= along * (dot(air, along) * (1.0 - AlongDrag));
				const float3 taut = next * Support[i].w - along * Support[i - 1].w;
				const float3 acceleration = float3(0, 0, -Gravity) + Support[i].xyz + taut / Mass[i].x + air * AirDrag + Pull[i];
				const float3 move = V[i] * a_h + acceleration * (a_h * a_h);
				X[i] = Old[i] + move;
				Rhs[i] = (((To[i] - From[i]) / float(Substeps) - move) * (Mass[i].w / a_h) + (target - X[i]) * Mass[i].z) * Mass[i].x;
			}
			along = next;
		}
		[loop] for (i = 1; i + 1 < n; ++i)
		{
			// The bend wanted: the styled one, turned as the strand is where it reaches the point.
			const float3 now = (X[i + 1] - X[i]) / Edge[i].w - (X[i] - X[i - 1]) / Edge[i - 1].w;
			const float3 error = now * Factor[i].w - HairStrandsSkin::Rotate(Frame[i], (Edge[i].xyz - Edge[i - 1].xyz) * Factor[i].w - Set[i]);
			const float before = 1.0 / Edge[i - 1].w, after = 1.0 / Edge[i].w;
			if (!Pinned(i - 1))
				Rhs[i - 1] -= error * before;
			if (!Pinned(i))
				Rhs[i] += error * (before + after);
			if (!Pinned(i + 1))
				Rhs[i + 1] -= error * after;
		}
		[loop] for (i = 1; i < n; ++i)
			Rhs[i] -= Rhs[i - 1] * Factor[i - 1].y + (i >= 2 ? Rhs[max(i - 2, 0)] * Factor[max(i - 2, 0)].z : (float3)0);
		[loop] for (i = n - 1; i >= 0; --i)
		{
			float3 solved = Rhs[i] / Factor[i].x;
			if (i + 1 < n)
				solved -= Rhs[i + 1] * Factor[i].y;
			if (i + 2 < n)
				solved -= Rhs[i + 2] * Factor[i].z;
			Rhs[i] = solved;
			if (!Pinned(i))
				X[i] += solved;
		}
	}

	// Every segment to its length: the tensions of the whole rod at once.
	void Tighten()
	{
		int i;
		const int n = RodPoints();
		float upper[MAX_POINTS];
		float4 direction[MAX_POINTS];  // of the segment, and its tension
		[loop] for (uint iteration = 0; iteration < StretchIterations; ++iteration)
		{
			float3 edge = X[1] - X[0];
			float now = length(edge);
			direction[0] = float4(now > 1e-6 ? edge / now : Edge[0].xyz, 0.0);
			float above = 0.0, tension = 0.0;
			[loop] for (i = 0; i + 1 < n; ++i)
			{
				float diagonal = (Mass[i].y + Mass[i + 1].y) * (1.0 + StretchCompliance) + 1e-9;
				float right = now - Edge[i].w;
				if (i > 0) {
					const float lower = -Mass[i].y * dot(direction[i - 1].xyz, direction[i].xyz);
					diagonal -= lower * above;
					right -= lower * tension;
				}
				above = 0.0;
				if (i + 2 < n) {
					edge = X[i + 2] - X[i + 1];
					now = length(edge);
					direction[i + 1] = float4(now > 1e-6 ? edge / now : Edge[i + 1].xyz, 0.0);
					above = -Mass[i + 1].y * dot(direction[i].xyz, direction[i + 1].xyz) / diagonal;
				}
				tension = right / diagonal;
				upper[i] = above;
				direction[i].w = tension;
			}
			[loop] for (i = n - 3; i >= 0; --i)
				direction[i]
					.w -= upper[i] * direction[i + 1].w;
			float3 before = 0;
			[loop] for (i = 0; i < n; ++i)
			{
				const float3 after = i + 1 < n ? direction[i].xyz * direction[i].w : (float3)0;
				X[i] += (after - before) * Mass[i].y;
				before = after;
			}
		}
	}

	// Where a point was put back on a surface: how far and which way, and the surface's own move over
	// the substep.
	struct Contact
	{
		float Depth;
		float3 Normal;
		float3 SurfaceMove;
	};

	// Where the frame starts from: a point of last frame taken along by what of the head's turn is too
	// fast for hair to lag behind.
	float3 Excess(float3 a_p)
	{
		return ExcessTo + HairStrandsSkin::Rotate(ExcessTurn, a_p - ExcessFrom);
	}

	// A surface's move over the frame from there, given all of it: a_move, ending at a_end.
	float3 MoveAfterExcess(float3 a_end, float3 a_move)
	{
		return ExcessTurn.w < 1.0 ? a_end - Excess(a_end - a_move) : a_move;
	}

	// The point of last frame that Excess takes to a_p.
	float3 BeforeExcess(float3 a_p)
	{
		return ExcessFrom + HairStrandsSkin::Rotate(float4(-ExcessTurn.xyz, ExcessTurn.w), a_p - ExcessTo);
	}

	float3 ClosestOnSegment(float3 a_p, float3 a_a, float3 a_b)
	{
		const float3 d = a_b - a_a;
		const float lengthSquared = dot(d, d);
		return lengthSquared > 1e-12 ? a_a + d * saturate(dot(a_p - a_a, d) / lengthSquared) : a_a;
	}

	// Out of the capsules, but no further out than the styled place lies and never nearer the axis
	// than half a radius. a_f is how far through the frame the substep ends, a_shift where the
	// surface is to the point (Jump).
	void CollideCapsules(uint a_i, inout float3 io_p, float3 a_target, float a_f, float3 a_shift, inout Contact io_contact)
	{
		[loop] for (uint c = 0; c < ColliderCount; ++c)
		{
			const float3 moveA = Colliders[c * 2].xyz - PreviousColliders[c * 2].xyz, moveB = Colliders[c * 2 + 1].xyz - PreviousColliders[c * 2 + 1].xyz;
			const float3 a = PreviousColliders[c * 2].xyz + moveA * a_f + a_shift, b = PreviousColliders[c * 2 + 1].xyz + moveB * a_f + a_shift;
			const float radius = Colliders[c * 2].w;
			const float allowed = max(min(radius, distance(a_target, ClosestOnSegment(a_target, a, b))), radius * HairStrandsSkin::MinColliderDepth);
			const float3 nearest = ClosestOnSegment(io_p, a, b);
			const float3 away = io_p - nearest;
			const float off = length(away);
			if (off >= allowed)
				continue;
			io_contact.Depth = allowed - off;
			io_contact.Normal = off > 1e-6 ? away / off : float3(0, 0, 1);
			io_contact.SurfaceMove = lerp(moveA, moveB, distance(nearest, a) / max(distance(b, a), 1e-6)) * (StepFraction / Substeps) - Jump[a_i] / Substeps;
			io_p += io_contact.Normal * io_contact.Depth;
		}
	}

	// Off the body. a_start is where the point began the substep, a_left the share of the step still
	// to go after it.
	void CollideBody(uint a_i, inout float3 io_p, float3 a_start, float2 a_limits, float a_f, float a_left, inout Contact io_contact)
	{
		const float3 ahead = BodyMoves[a_i] * (1.0 - a_f) - Jump[a_i] * a_left;
		float distance;
		float3 normal, move;
		const float3 end = io_p + ahead;
		if (!HairStrandsSkin::CollideBody(io_p, ahead, a_limits, distance, normal, move))
			return;
		move = MoveAfterExcess(end, move);
		const float3 surfaceMove = (move * StepFraction - Jump[a_i]) / Substeps;
		if (distance < 0.0) {
			// Into a thin part from the other side: back where it began, on the side it came from.
			const float3 start = a_start + surfaceMove;
			float startDistance;
			float3 startNormal, startMove;
			if (HairStrandsSkin::SampleBody(start + ahead, startDistance, startNormal, startMove) && dot(startNormal, normal) < 0.0) {
				io_p = start + startNormal * max(a_limits.x - startDistance, 0.0);
				normal = startNormal;
			}
		}
		io_contact.Depth = a_limits.x - distance;
		io_contact.Normal = normal;
		io_contact.SurfaceMove = surfaceMove;
	}

	// Off the cards the hair keeps. Card[a_i] is what the point read at the end of the last substep.
	void CollideCards(uint a_i, inout float3 io_p, float3 a_start, float3 a_target, float a_f, float a_left, inout Contact io_contact)
	{
		const float3 ahead = CardMoves[a_i] * (1.0 - a_f) - Jump[a_i] * a_left;
		const float4 started = Card[a_i];
		Card[a_i] = float4(0, 0, 0, -1);
		float distance;
		float3 normal, move;
		if (!HairStrandsCards::SampleCards(io_p + ahead, distance, normal, move))
			return;
		Card[a_i] = float4(normal, distance);
		move = MoveAfterExcess(io_p + ahead, move);
		const float3 surfaceMove = (move * StepFraction - Jump[a_i]) / Substeps;
		const float3 start = a_start + surfaceMove;
		const bool crossed = started.w >= 0.0 && HairStrandsCards::CrossedCard(start, started.w, started.xyz, io_p, normal);
		if (!crossed && distance >= CardMaxClearance)
			return;
		const float clearance = HairStrandsCards::CardClearance(a_target);
		if (!crossed && distance >= clearance)
			return;
		if (crossed) {
			io_p = start + started.xyz * max(clearance - started.w, 0.0);
			normal = started.xyz;
			distance = 0.0;
		} else
			io_p += normal * (clearance - distance);
		Card[a_i] = float4(normal, clearance);
		io_contact.Depth = clearance - distance;
		io_contact.Normal = normal;
		io_contact.SurfaceMove = surfaceMove;
	}

	// a_pose turned by a_turn about a_from, which goes to a_to.
	float3x4 MovePose(float3x4 a_pose, float4 a_turn, float3 a_from, float3 a_to)
	{
		const float3 x = HairStrandsSkin::Rotate(a_turn, float3(a_pose[0].x, a_pose[1].x, a_pose[2].x));
		const float3 y = HairStrandsSkin::Rotate(a_turn, float3(a_pose[0].y, a_pose[1].y, a_pose[2].y));
		const float3 z = HairStrandsSkin::Rotate(a_turn, float3(a_pose[0].z, a_pose[1].z, a_pose[2].z));
		const float3 w = a_to + HairStrandsSkin::Rotate(a_turn, float3(a_pose[0].w, a_pose[1].w, a_pose[2].w) - a_from);
		return float3x4(x.x, y.x, z.x, w.x, x.y, y.y, z.y, w.y, x.z, y.z, z.z, w.z);
	}

	// The head bone's pose a_f of the way from where the frame starts to this frame's, camera-relative.
	float3x4 HeadPose(float a_f)
	{
		float3x4 previous = HairStrandsSkin::LoadBone(HeadBone, BoneCount * 3);
		previous[0].w += PreviousToCurrent.x;
		previous[1].w += PreviousToCurrent.y;
		previous[2].w += PreviousToCurrent.z;
		return lerp(MovePose(previous, ExcessTurn, ExcessFrom, ExcessTo), HairStrandsSkin::LoadBone(HeadBone, 0), a_f);
	}

	float3 TurnAbout(float3 a_centre, float3 a_p)
	{
		return a_centre + HairStrandsSkin::Rotate(CarriedTurn, a_p - a_centre);
	}

	// One step of one guide, and where it is drawn this frame.
	void Simulate(uint a_guide)
	{
		const int n = RodPoints();
		const uint base = a_guide * PointsPerStrand;

		// The step ends f of the way through the frame.
		const float f = saturate(FirstStep + float(Step) * StepFraction);
		const bool first = Step == 0;

		float3 target[MAX_POINTS];              // skinned rest positions this frame
		float3 stepTarget[MAX_POINTS];          // and at the end of the step
		float3 stepOffset[MAX_POINTS];          // position - target, at the end of the last step
		float3 previousStepOffset[MAX_POINTS];  // and of the step before
		int i;

		bool reset = !first && Guides[base].Restarted != 0;
		[loop] for (i = 0; i < n; ++i)
		{
			const HairStrands::RestPoint rest = RestPoints[base + i];
			float3x4 current, previousFrame, targetCurrent, targetPrevious;
			HairStrandsSkin::Skin(rest, current, previousFrame);
			HairStrandsSkin::TargetSkin(rest, current, previousFrame, targetCurrent, targetPrevious);
			const float4 restPosition = float4(rest.Position, 1.0);
			target[i] = mul(i < 2 ? current : targetCurrent, restPosition);
			stepTarget[i] = lerp(Excess(mul(i < 2 ? previousFrame : targetPrevious, restPosition) + PreviousToCurrent), target[i], f);
			// The first two points lie on the scalp.
			Mass[i] = float4(i < 2 ? 1.0 : HairStrandsSkin::Hold(rest), 0, 0, 0);

			HairStrands::GuidePoint old = Guides[base + i];
			if (first) {
				old.Position = Excess(old.Position + EyeShift);
				old.Velocity = HairStrandsSkin::Rotate(ExcessTurn, old.Velocity);
				old.StepOffset = HairStrandsSkin::Rotate(ExcessTurn, old.StepOffset);
				old.PreviousStepOffset = HairStrandsSkin::Rotate(ExcessTurn, old.PreviousStepOffset);
			}
			if (i == 0 && first)
				reset = (Flags & HAIR_STRANDS_FLAG_RESET) != 0 || !(distance(target[0], old.Position) <= TeleportDistance);
			X[i] = reset ? target[i] : old.Position;
			V[i] = reset ? (float3)0 : old.Velocity;
			stepOffset[i] = reset ? (float3)0 : old.StepOffset;
			previousStepOffset[i] = reset ? (float3)0 : old.PreviousStepOffset;
		}
		float hold[MAX_POINTS];
		[loop] for (i = 0; i < n; ++i)
			hold[i] = Mass[i].x;

		if (!reset && Step < Steps) {
			const float h = StepTime / Substeps;
			const bool collideHead = (Flags & HAIR_STRANDS_FLAG_HEAD_FIELD) != 0;
			const bool collideBody = (Flags & HAIR_STRANDS_FLAG_BODY_FIELD) != 0;
			const bool collideCards = (Flags & HAIR_STRANDS_FLAG_CARD_FIELD) != 0;
			const bool cohere = (Flags & HAIR_STRANDS_FLAG_GRID) != 0 && Cohesion > 0.0;

			// The head's motion hair does not lag behind: a share of its turn (CarriedTurn) and of its
			// acceleration, and more of it the harder it is: a game's head starts, stops and bobs
			// harder than a real one. The head where it was when the last step ended: a step's length
			// back along the frame.
			const float3x4 headEnd = HeadPose(f);
			float3x4 headStart = HeadPose(f - StepFraction);
			const float3 centre = mul(headStart, float4(HeadFieldCentre, 1.0));
			headStart = MovePose(headStart, CarriedTurn, centre, centre);

			float2 bodyLimits[MAX_POINTS];  // how far off the body each point is kept, and the deepest it is believed to be
			[loop] for (i = 0; i < n; ++i)
			{
				const float3 from = X[i] - stepOffset[i];
				const float3 turned = TurnAbout(centre, X[i]);
				From[i] = TurnAbout(centre, from);
				To[i] = stepTarget[i];
				Jump[i] = turned - X[i];
				Pull[i] = cohere && i >= 2 ? Neighbours(RestPoints[base + i].Position, stepOffset[i], previousStepOffset[i]) : (float3)0;
				BodyMoves[i] = 0;
				CardMoves[i] = 0;
				Card[i] = float4(0, 0, 0, -1);
				bodyLimits[i] = 0;
				if (collideBody) {
					const float3 before = BeforeExcess(X[i]);
					const float3 bodyMove = HairStrandsSkin::BodyMove(before, f - StepFraction);
					BodyMoves[i] = MoveAfterExcess(before + bodyMove * (1.0 - (f - StepFraction)), bodyMove);
					bodyLimits[i] = HairStrandsSkin::BodyLimits(target[i]);
				}
				if (collideCards) {
					CardMoves[i] = HairStrandsCards::CardsMove(X[i], (stepTarget[i] - from) / max(StepFraction, 1e-4));
					float distance;
					float3 normal, move;
					if (HairStrandsCards::SampleCards(X[i] + CardMoves[i] * (1.0 - (f - StepFraction)), distance, normal, move))
						Card[i] = float4(normal, distance);
				}
				X[i] = turned;
			}
			const float3 before = V[0];
			const float3 rootVelocity = (To[0] - From[0]) / StepTime;
			const float3 change = rootVelocity - before;
			const float3 carried = change - change * (Inertia / (1.0 + length(change) * Inertia / (MaxAcceleration * StepTime)));
			// Everything from the root: far from the origin rounding stops slow swings.
			const float3 origin = From[0];
			[loop] for (i = 0; i < n; ++i)
			{
				From[i] -= origin;
				To[i] -= origin;
				X[i] -= origin;
				if (hold[i] < PinnedHold)
					V[i] = rootVelocity + LimitLength(HairStrandsSkin::Rotate(CarriedTurn, V[i] - before) + before + carried - rootVelocity, MaxSpeed);
			}
			const float3 up = HairStrandsSkin::SafeNormalize(mul((float3x3)HairStrandsSkin::LoadBone(HeadBone, 0), float3(0, 0, 1)), float3(0, 0, 1));
			Prepare(up, h);
			// The wind where each point is styled, the same all step.
			[loop] for (i = 0; i < n; ++i)
				Along[i] = float4(WindAt(RestPoints[base + i].Position), 0.0);

			HairStrandsSkin::HeadFrame head = HairStrandsSkin::MakeHeadFrame(headStart);
			[loop] for (uint substep = 0; substep < Substeps; ++substep)
			{
				const float end = float(substep + 1) / Substeps;
				const float left = 1.0 - end;
				const float at = f - left * StepFraction;  // the substep's end, through the frame
				Substep(h, end);
				Tighten();

				const HairStrandsSkin::HeadFrame headBefore = head;
				head = HairStrandsSkin::MakeHeadFrame(lerp(headStart, headEnd, end));
				[loop] for (i = 0; i < n; ++i)
				{
					Contact contact = (Contact)0;
					if (!Pinned(i)) {
						float3 p = X[i] + origin;
						const float3 styled = lerp(From[i], To[i], end) + origin;
						CollideCapsules(i, p, styled, at, Jump[i] * left, contact);
						if (collideBody)
							CollideBody(i, p, Old[i] + origin, bodyLimits[i], at, left, contact);
						if (collideCards)
							CollideCards(i, p, Old[i] + origin, target[i], at, left, contact);
						if (collideHead) {
							const float3 pushed = HairStrandsSkin::CollideHead(p, HairStrandsSkin::HeadDepth(styled, head), head);
							const float depth = distance(pushed, p);
							if (depth > 0.0) {
								contact.Depth = depth;
								contact.Normal = (pushed - p) / depth;
								contact.SurfaceMove = pushed - (headBefore.origin + mul(headBefore.fromSkin, mul(head.toSkin, pushed - head.origin)));
								p = pushed;
							}
						}
						if (contact.Depth > 0.0) {
							X[i] = p - origin;
							// Friction: the slide along the surface, less what the contact's load stops.
							float3 slide = X[i] - Old[i] - contact.SurfaceMove;
							slide -= contact.Normal * dot(slide, contact.Normal);
							X[i] -= slide * min(Friction * contact.Depth / max(length(slide), 1e-7), 1.0);
						}
					}
					const float outward = max(dot(V[i], contact.Normal), dot(contact.SurfaceMove, contact.Normal) / h);
					V[i] = (X[i] - Old[i]) / h;
					// A contact stops a point; being put back on the surface gives it no speed of its own.
					if (contact.Depth > 0.0)
						V[i] -= contact.Normal * max(dot(V[i], contact.Normal) - outward, 0.0);
				}
			}

			bool finite = true;
			[loop] for (i = 0; i < n; ++i)
				finite = finite && all(isfinite(X[i])) && all(isfinite(V[i]));
			reset = !finite;
			[loop] for (i = 0; i < n; ++i)
			{
				previousStepOffset[i] = finite ? stepOffset[i] : (float3)0;
				stepOffset[i] = finite ? X[i] - To[i] : (float3)0;
				X[i] = finite ? stepTarget[i] + stepOffset[i] : target[i];
				if (!finite)
					V[i] = 0;
			}
		}

		// Drawn: the offsets interpolated from the step before the last to the last, at the time this
		// frame is past the last step, and added to this frame's targets.
		float4 drawnFrame = float4(0, 0, 0, 1);
		float3 drawnTangent = float3(0, 0, -1), restTangent = drawnTangent;
		[loop] for (i = 0; i < n; ++i)
		{
			const int a = max(i - 1, 0);
			const int b = min(i + 1, n - 1);
			const float3 offsetA = lerp(previousStepOffset[a], stepOffset[a], DisplayAlpha);
			const float3 offsetB = lerp(previousStepOffset[b], stepOffset[b], DisplayAlpha);
			restTangent = HairStrandsSkin::SafeNormalize(target[b] - target[a], restTangent);
			drawnTangent = HairStrandsSkin::SafeNormalize(target[b] + offsetB - target[a] - offsetA, drawnTangent);
			drawnFrame = Transport(drawnFrame, restTangent, drawnTangent);

			// One whole-element write per point: fxc cannot map partial UAV writes under a branch (X4532).
			HairStrands::GuidePoint result;
			result.Rotation = drawnFrame;
			result.Position = X[i];
			result.Hold = hold[i];
			result.Velocity = V[i];
			result.Restarted = reset ? 1.0 : 0.0;
			result.StepOffset = stepOffset[i];
			result.PreviousStepOffset = previousStepOffset[i];
			result.Offset = lerp(previousStepOffset[i], stepOffset[i], DisplayAlpha);
			result.PreviousOffset = reset ? result.Offset : (first ? Guides[base + i].Offset : Guides[base + i].PreviousOffset);
			result.Pad0 = 0;
			result.Pad1 = 0;
			result.Pad2 = 0;
			result.Pad3 = 0;
			Guides[base + i] = result;
		}
	}
}

[numthreads(32, 1, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	if (dispatchID.x < GuideCount)
		HairStrandsSim::Simulate(dispatchID.x);
}
