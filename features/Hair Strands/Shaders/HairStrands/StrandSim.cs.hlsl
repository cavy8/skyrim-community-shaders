// Hair Strands: simulates the guide strands, one thread per guide and one step of StepTime per
// dispatch. Strands follow up to three of them in StrandSkin.cs.hlsl, cards up to six in CardSkin.cs.hlsl.
// A guide is the sweep of a strand, a few points along it (CardsToStrands::GuideSampling): its waves are
// left to what follows it.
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
//    once (a pentadiagonal system of 3x3 blocks): any stiffness is stable, and acts the same
//    whatever the number of points. The forces are exactly the slope of an energy, so a strand
//    left alone always comes to rest;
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
RWStructuredBuffer<HairStrands::GuideJoint> Joints : register(u1);

// CardsToStrands::GuideSampling::kMaxPoints.
#define MAX_POINTS 16

namespace HairStrandsSim
{
	// Mirrors the constants of Motion.cpp.
	static const uint Substeps = 2;
	static const uint StretchIterations = 2;
	static const float EarthGravity = 686.0;      // units/s^2
	static const float PinnedHold = 0.99;         // hair held at least this firmly does not leave its place
	static const float HoldRate = 9.0;            // 1/s: the pull's frequency at a hold of a half
	static const float HoldDamping = 1.4;         // of the pull: twice the damping ratio
	static const float StretchCompliance = 1e-4;  // of the tensions' system, relative
	static const float MaxSet = 0.35;             // 1/unit: the most a strand's own set bends it against gravity
	static const float MaxCrease = 0.5;           // how stiff a sharp styled bend can be: what a substep can follow, relative to the points' inertia
	static const float MinBend = 1.0 / 32.0;      // and of a gentler one than this (squared, a point): more would drown in rounding
	static const float Facing = 0.5;              // a segment nearer than this to the opposite of its styled direction (1 + their cosine) loses its bend
	static const float MaxAcceleration = 2000.0;  // units/s^2: the most of the head's that hair feels, approached smoothly
	static const float MaxSpeed = 3000.0;         // units/s, relative to the root
	static const float AlongDrag = 0.3;           // the air's drag along a strand, relative to across it
	static const float CohesionPull = 400.0;      // 1/s^2, at full cohesion
	static const float CohesionDrag = 25.0;       // 1/s
	static const float ContactSlack = 0.05;       // how much longer contacts may draw a segment
	static const float ClimbSpeed = 10.0;         // units/s: how fast a point found in the body comes out of it
	static const float StillSpeed = 6.0;          // units/s, relative to its place: a strand slower than this
	static const float StillSteps = 24.0;         // for this long,
	static const float OutOfPlace = 1.5;          // and this far from its place (units), and more for a tilted head, is stuck: it goes back
	static const float ReturnRate = 5.0;          // 1/s
	static const float ReturnSteps = 15.0;        // from a standstill over this many, and stays till something moves it,
	static const float Leaning = 8.0;             // or the head tilts its tip this far (units) from where it would hang:
	static const float Spent = 10000.0;           // then it hangs, and does not go back again until the head moves
	static const uint CrossingSamples = 3;        // places a segment is tried at for a surface it leads through
	static const float CrossingSlack = 0.4;       // units: how much further off the surface than the step between them two such places may read
	static const float CrossingTurn = -0.3;       // the cosine between the normals either side of a surface: below this
	static const uint LayPushes = 4;              // how often a point laid over the body is put out of it, at most
	static const float SunkDepth = 0.7;           // of BodyTrust: a point this much deeper in the body than it is styled is sunk
	static const float LiftedPlace = 0.4;         // units: hair this near its styled place lies as it is styled, whatever of it is in the body
	static const float SunkSteps = 60.0;          // for this long: its strand goes back to its styled place (LayOut),
	static const float SunkAtFirst = 4.0;         // and hair kept out of the body after no longer than this just after a restart: what is worn may come a few frames late
	static const uint CheckEvery = 4;             // steps between a guide's looks for whether it lies stuck or sunk, a thread group at a time
	static const float StillWind = 40.0;          // units/s: in more wind than this, its own or from running, none is stuck
	static const float Stirred = 0.8;             // units/s: the change of the root's speed in a step that sets hair going,
	static const float Swung = 0.08;              // and units: of a styled place about the root
	static const float WindPeriod = 200.0;        // seconds (SimClock::kWindPeriod steps)

	// What sets one lock apart from another (HairStrandsGrid::LockOf), and what hair does where it is pressed too hard.
	static const float LooseBond = 0.08;                       // how much of both pulls it towards all hair about it, whichever lock that is of, at its end (Parting)
	static const float4 OwnWays = float4(1.2, 0.5, 0.5, 0.8);  // how far a lock's air drag, inertia, stiffness and damping are its own, as powers of two either way
	static const float Flutter = 0.6;                          // the eddies a lock meets, of the air's speed past it
	static const float FlutterLag = 0.7;                       // radians a point: they run down it
	static const float2 YieldBend = float2(0.6, 1.1);          // bent this much sharper than styled (cosine) hair starts to give up what it lies on, and has: it clips, not folds

	// The rod: one guide's points, relative to where its root was at the start of the step.
	static float3 X[MAX_POINTS];         // position
	static float3 V[MAX_POINTS];         // velocity
	static float3 Old[MAX_POINTS];       // position at the start of the substep
	static float3 From[MAX_POINTS];      // the targets at the start of the step,
	static float3 To[MAX_POINTS];        // and at its end
	static float4 Edge[MAX_POINTS];      // the styled segment from the point to the next: its direction, its length
	static float4 Mass[MAX_POINTS];      // mass, what the tensions see of its inverse (0 if pinned), the pull to the target (1/s^2), the damping relative to it (1/s)
	static float Bend[MAX_POINTS];       // the bending stiffness at the point, 0 at the ends
	static float3x3 Styled[MAX_POINTS];  // how the point's bones turn it from how it was styled: the head's turn, or on the back the spine's
	static float4 Support[MAX_POINTS];   // what the head holds the styled shape up with (an acceleration), and the styled tension of the segment to the next point
	static float3 Set[MAX_POINTS];       // the moment the strand's own set holds it up with
	static float3 Pull[MAX_POINTS];      // the neighbours', an acceleration
	static float4 Ways;                  // of its lock: what its air drag, inertia, stiffness and damping are multiplied by
	static float4 Eddies;                // and how the air about it swirls: three phases, and turns in WindPeriod,
	static float3x3 EddyFrame;           // along the head's axes, so that hair moves alike whichever way the head faces
	static float Yield[MAX_POINTS];      // how much of its contact with the body each point keeps
	static float3 Rhs[MAX_POINTS];
	static float3x3 One[MAX_POINTS];      // SolveBends: what ties the point to the next, over its own inverse diagonal,
	static float3x3 Two[MAX_POINTS];      // and to the one after
	static float4 Along[MAX_POINTS];      // the segment's direction now, and its tension's correction
	static float3 Jump[MAX_POINTS];       // how far the carried turn of the head put the point at the start of the step, and how far off the frame's way it began
	static float3 BodyMoves[MAX_POINTS];  // how far the body near the point moves over the frame,
	static float3 CardMoves[MAX_POINTS];  // and the cards the hair keeps
	static float4 Card[MAX_POINTS];       // the way off the card near the point, and how far off it is (negative: none near)

	int RodPoints()
	{
		return min(GuidePoints, MAX_POINTS);
	}

	// The way that was up when the point was styled, as its bones turn it. Hair that lies on the back while
	// the head tilts hangs as it was styled to.
	float3 Up(uint a_i)
	{
		return HairStrandsSkin::SafeNormalize(float3(Styled[a_i][0].z, Styled[a_i][1].z, Styled[a_i][2].z), float3(0, 0, 1));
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
		if (Bend[a_j] == 0.0)
			return 0.0;
		const float before = 1.0 / Edge[a_j - 1].w, after = 1.0 / Edge[a_j].w;
		return a_i + 1 == a_j ? before : (a_i == a_j ? -(before + after) : after);
	}

	// For drawing: carries a strand's frame on from one segment to the next: the least turn that takes where the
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
		const float swell = sin(26.0 * turn) * sin(10.0 * turn + 1.0);
		const float gust = sin(0.05 * s - 46.0 * turn + 0.03 * z) + 0.5 * sin(0.11 * s - 98.0 * turn + 0.07 * side);
		const float sway = sin(0.06 * side + 0.04 * s - 38.0 * turn) + 0.5 * sin(0.1 * z - 82.0 * turn);
		const float lift = sin(0.07 * s - 62.0 * turn + 2.0);
		return along * (speed * (0.8 + 0.25 * swell + 0.12 * gust)) + across * (speed * 0.1 * sway) + float3(0, 0, speed * 0.05 * lift);
	}

	// What the guides of one layer styled round a point pull it with: to where they are off their places, and
	// to how fast.
	float3 LayerPull(float3 p, uint a_layer, float3 a_offset, float3 a_previousOffset)
	{
		float mass = 0, own = 0;
		float3 meanOffset = 0, meanVelocity = 0;
		[loop] for (uint corner = 0; corner < HairStrandsGrid::Corners; ++corner)
		{
			float weight;
			const uint address = HairStrandsGrid::Address(p, corner, weight) + a_layer * HairStrandsGrid::LayerCells;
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

	// Its own lock holds together; to the rest of the hair it is bound at its roots and only loosely at its end.
	float3 Neighbours(float3 a_rest, float a_along, uint a_layer, float3 a_offset, float3 a_previousOffset)
	{
		const float3 p = HairStrandsGrid::Coordinates(a_rest);
		if (!HairStrandsGrid::Inside(p))
			return 0;
		return LayerPull(p, a_layer, a_offset, a_previousOffset) + lerp(1.0, LooseBond, HairStrandsSkin::Parting(a_along)) * LayerPull(p, HairStrandsGrid::LockLayers, a_offset, a_previousOffset);
	}

	// How the air past point a_i of a lock swirls, of its speed.
	float3 Eddy(uint a_i)
	{
		const float turn = 6.28318530718 / WindPeriod * WindTime * Eddies.w - FlutterLag * a_i;
		return mul(EddyFrame, Flutter * sin(turn + Eddies.xyz));
	}

	// What the set at point a_j, turning with the segment before it, presses that segment's end with
	// in the styled shape (and its start with the opposite).
	float3 SetReaction(int a_j)
	{
		if (a_j < 1 || a_j + 1 >= RodPoints())
			return 0;
		return cross(cross(Edge[a_j].xyz - Edge[a_j - 1].xyz, Set[a_j]), Edge[a_j - 1].xyz) / Edge[a_j - 1].w;
	}

	// Point a_i's share of holding the styled shape up, a_segment being the one it hangs by, towards
	// a_away's other end; io_below is the pull of what hangs from it. See Prepare.
	void Hang(uint a_i, uint a_segment, float3 a_away, float a_mostSet, inout float3 io_below)
	{
		float3 load = io_below - Up(a_i) * (Gravity * Mass[a_i].x);
		if (a_mostSet > 0.0) {
			load -= Set[a_i] * BendRow(a_i, a_i);
			if (int(a_i) + 1 < RodPoints())
				load -= Set[a_i + 1] * BendRow(a_i + 1, a_i);
			load += SetReaction(a_i) - SetReaction(a_i + 1);
		}
		const float tension = max(dot(a_away, load), 0.0);
		Support[a_segment].w = tension;
		io_below = a_away * tension;
		load -= io_below;
		if (a_mostSet > 0.0) {
			const float row = BendRow(a_i - 1, a_i);
			if (row > 0.0) {
				Set[a_i - 1] = LimitLength((load - a_away * dot(load, a_away)) / row, a_mostSet * Bend[a_i - 1] * Mass[a_i - 1].x);
				load -= Set[a_i - 1] * row;
			}
		}
		Support[a_i].xyz = -load / Mass[a_i].x;
	}

	// The parts that stay the same over the step. Mass[].x holds the points' holds on entry.
	void Prepare(float a_h, float a_stiffness)
	{
		int i;
		const int n = RodPoints();
		[loop] for (i = 0; i < n; ++i)
		{
			const float3 edge = i + 1 < n ? To[min(i + 1, n - 1)] - To[i] : float3(0, 0, -1);
			Edge[i] = float4(HairStrandsSkin::SafeNormalize(edge, i > 0 ? Edge[max(i - 1, 0)].xyz : float3(0, 0, -1)), i + 1 < n ? max(length(edge), 1e-3) : 0.0);
		}
		const float standsOut = Stiffness * a_stiffness * Ways.z;
		const float bending = EarthGravity * standsOut * standsOut * standsOut;
		// A bend between short segments, and a crease above all, is stiffer than a substep can follow as
		// the strand turns: it would shake, or drown in rounding. It is as stiff as one can. What that
		// leaves out matters to a short hair, which stands on the head as a cantilever: it goes into the
		// pull to its place, as firm as the cantilever is at its tip.
		float whole = 0.0;
		[loop] for (i = 0; i + 1 < n; ++i)
			whole += Edge[i].w;
		float leftOut[MAX_POINTS];
		[loop] for (i = 0; i < n; ++i)
		{
			const float before = i > 0 ? Edge[max(i - 1, 0)].w : 0.0;
			const float mass = 0.5 * (before + Edge[i].w);
			float stiffness = 0.0, missing = 0.0;
			if (i > 0 && i + 1 < n) {
				const float shortest = min(before, Edge[i].w) / a_h;
				const float3 crease = Edge[i].xyz - Edge[max(i - 1, 0)].xyz;
				stiffness = min(bending / mass, MaxCrease * mass * shortest * shortest / max(dot(crease, crease), MinBend));
				missing = max(bending - stiffness * mass, 0.0);
			} else if (i > 0)
				missing = leftOut[max(i - 1, 0)];
			leftOut[i] = missing;
			Bend[i] = stiffness;
			const float hold = Mass[i].x;
			const float held = min(hold, PinnedHold);
			const float goal = HoldRate * HoldRate * HoldScale * held / (1.0 - held) + 8.0 * missing / (whole * whole * whole * whole);
			const float drag = Damping * Ways.w + HoldDamping * sqrt(goal);
			Mass[i] = float4(mass, hold >= PinnedHold ? 0.0 : 1.0 / (mass * (1.0 + a_h * drag + a_h * a_h * goal)), goal, drag);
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
					if (dot(To[k] - To[lowest], Up(k)) < 0.0)
						lowest = k;
				}
				below = 0;
				[loop] for (k = lowest + 1; k < last; ++k)
					Hang(k, k, -Edge[k].xyz, 0.0, below);
				below = 0;
			}
			if (last == n || i <= lowest)
				Hang(i, i - 1, Edge[i - 1].xyz, last == n ? MaxSet : 0.0, below);
		}
	}

	float3x3 Scale(float a_s)
	{
		return float3x3(a_s, 0, 0, 0, a_s, 0, 0, 0, a_s);
	}

	// a_a times a_b's transpose.
	float3x3 Outer(float3 a_a, float3 a_b)
	{
		return float3x3(a_a.x * a_b, a_a.y * a_b, a_a.z * a_b);
	}

	// Of a symmetric positive definite matrix.
	float3x3 InverseSymmetric(float3x3 a_m)
	{
		const float3 a = cross(a_m[1], a_m[2]), b = cross(a_m[2], a_m[0]), c = cross(a_m[0], a_m[1]);
		return float3x3(a, b, c) * (1.0 / dot(a_m[0], a));
	}

	// Inertia, damping and the pull at point a_i, over a substep of a_h.
	float3x3 OwnRow(int a_i, float a_h)
	{
		const int i = min(a_i, MAX_POINTS - 1);
		const float4 mass = Mass[i];
		return Scale(a_i >= RodPoints() || Pinned(i) ? 1.0 : mass.x * (1.0 / (a_h * a_h) + mass.w / a_h + mass.z));
	}

	// Bending, damping and the pull of the styled place, implicitly and all points at once: moves X,
	// where inertia and the other forces took the points, by what they do over a substep of a_h from
	// Old. Rhs is what damping and the pull do there. Every slope is taken at Old, which leaves a
	// strand at rest exactly there.
	//
	// The bend wanted at a point is the styled one, turned as the segment before it is turned from its
	// styled direction (the least turn that does it). Its energy is |error|^2 / 2k summed over the
	// points, error being how far the moment there is off the one wanted, and the force is exactly its
	// slope: turning the segment turns the wanted bend, so a bend out of line with the wanted one
	// presses back on the segment. Left out, that press would be work from nowhere, and a strand
	// knocked out of its shape could whirl for ever. So could one with a segment right opposite its
	// styled direction, where the least turn may be about any axis and jumps from one to another: the
	// bend wanted fades to none on the way there.
	//
	// Each bend ties three points, so the system (inertia, damping, the pull, and the bends' J^T J / k)
	// is symmetric with 3x3 blocks two either side of the diagonal. It is built and eliminated in one
	// pass from the root and solved in one back.
	void SolveBends(float a_h)
	{
		int i;
		const int n = RodPoints();
		// Of the rows not yet eliminated, from row i: their diagonal, and what ties i + 1 to i + 2; and
		// the last two rows' own ties.
		float3x3 diagonal0 = OwnRow(0, a_h), diagonal1 = OwnRow(1, a_h), diagonal2 = OwnRow(2, a_h);
		float3x3 next0 = 0, next1 = 0, lastOne = 0, lastTwo = 0, beforeTwo = 0;
		[loop] for (i = 0; i < n; ++i)
		{
			float3x3 skip = 0;  // what ties i to i + 2
			if (i + 2 < n && !(Pinned(i) && Pinned(i + 1) && Pinned(i + 2))) {
				const float k = Bend[i + 1];
				const float4 edge = Edge[i];
				const float before = 1.0 / edge.w, after = 1.0 / Edge[i + 1].w;
				const float3 first = X[i + 1] - X[i], second = X[i + 2] - X[i + 1], begun = Old[i + 1] - Old[i];
				const float now = max(length(begun), 0.5 * edge.w);
				const float3 t = HairStrandsSkin::SafeNormalize(begun, edge.xyz);
				const float facing = 1.0 + dot(edge.xyz, t), part = min(facing / Facing, 1.0);
				const float share = part * part * (3.0 - 2.0 * part), shareSlope = 6.0 * part * (1.0 - part) / Facing;
				const float3 turned = HairStrandsSkin::Rotate(HairStrandsSkin::ShortestArc(edge.xyz, t), (Edge[i + 1].xyz - edge.xyz) * k - Set[i + 1]);
				const float3 wanted = turned * share;
				// How the wanted bend turns with the end of the segment before it.
				const float3 twist = cross(edge.xyz, t) / max(facing, 1e-4);
				const float3x3 turn = (Scale(dot(t, wanted)) - Outer(t, wanted) - Outer(cross(t, wanted), twist) + Outer(turned, (edge.xyz - t * (facing - 1.0)) * shareSlope)) * (1.0 / now);
				const float3 error = (second * after - first * before) * k - wanted - mul(turn, first - begun);
				const float3x3 slope0 = Scale(k * before) + turn, slope1 = Scale(-k * (before + after)) - turn;
				const bool free0 = !Pinned(i), free1 = !Pinned(i + 1), free2 = !Pinned(i + 2);
				if (free0) {
					const float3x3 row = transpose(slope0) * (1.0 / k);
					Rhs[i] -= mul(row, error);
					diagonal0 += mul(row, slope0);
					if (free1)
						next0 += mul(row, slope1);
					if (free2)
						skip = row * (k * after);
				}
				if (free1) {
					const float3x3 row = transpose(slope1) * (1.0 / k);
					Rhs[i + 1] -= mul(row, error);
					diagonal1 += mul(row, slope1);
					if (free2)
						next1 += row * (k * after);
				}
				if (free2) {
					Rhs[i + 2] -= error * after;
					diagonal2 += Scale(k * after * after);
				}
			}
			float3 right = Rhs[i];
			if (i >= 1) {
				const float3x3 back = transpose(lastOne);
				diagonal0 -= mul(back, One[max(i - 1, 0)]);
				next0 -= mul(back, Two[max(i - 1, 0)]);
				right -= mul(back, Rhs[max(i - 1, 0)]);
			}
			if (i >= 2) {
				const float3x3 back = transpose(beforeTwo);
				diagonal0 -= mul(back, Two[max(i - 2, 0)]);
				right -= mul(back, Rhs[max(i - 2, 0)]);
			}
			const float3x3 inverted = InverseSymmetric(diagonal0);
			One[i] = mul(inverted, next0);
			Two[i] = mul(inverted, skip);
			Rhs[i] = mul(inverted, right);
			lastOne = next0;
			beforeTwo = lastTwo;
			lastTwo = skip;
			diagonal0 = diagonal1;
			diagonal1 = diagonal2;
			diagonal2 = OwnRow(i + 3, a_h);
			next0 = next1;
			next1 = 0;
		}
		[loop] for (i = n - 1; i >= 0; --i)
		{
			float3 solved = Rhs[i];
			if (i + 1 < n)
				solved -= mul(One[i], Rhs[i + 1]);
			if (i + 2 < n)
				solved -= mul(Two[i], Rhs[i + 2]);
			Rhs[i] = solved;
			if (!Pinned(i))
				X[i] += solved;
		}
	}

	// One substep of a_h seconds, but for contacts: a_end is its end, as a fraction of the step.
	void Substep(float a_h, float a_end)
	{
		int i;
		const int n = RodPoints();
		// Where inertia, gravity and the air take each point, and what is left to pull it back.
		float3 along = Edge[0].xyz;
		[loop] for (i = 0; i < n; ++i)
		{
			const float3 target = lerp(From[i], To[i], a_end);
			Old[i] = X[i];
			const float3 next = i + 1 < n ? HairStrandsSkin::SafeNormalize(X[min(i + 1, n - 1)] - X[i], Edge[i].xyz) : along;
			Rhs[i] = 0;
			if (Pinned(i)) {
				X[i] = target;
			} else {
				float3 air = Along[i].xyz - V[i];
				air += length(air) * Eddy(i);
				air -= along * (dot(air, along) * (1.0 - AlongDrag));
				const float3 taut = next * Support[i].w - along * Support[i - 1].w;
				const float3 acceleration = float3(0, 0, -Gravity) + Support[i].xyz + taut / Mass[i].x + air * (AirDrag * Ways.x) + Pull[i];
				const float3 move = V[i] * a_h + acceleration * (a_h * a_h);
				X[i] = Old[i] + move;
				Rhs[i] = (((To[i] - From[i]) / float(Substeps) - move) * (Mass[i].w / a_h) + (target - X[i]) * Mass[i].z) * Mass[i].x;
			}
			along = next;
		}
		SolveBends(a_h);
	}

	// Every segment to its length, or with a_slack only those longer by more than that share of it back
	// to so much: the tensions of the whole rod at once.
	void Tighten(float a_slack)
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
				float right = a_slack > 0.0 ? max(now - Edge[i].w * (1.0 + a_slack), 0.0) : now - Edge[i].w;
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

	// Hair hooked over a shoulder or a collar would hang there folded double. Where a contact has bent it that far it gives
	// way, and the hair goes through. What is kept out of the body (a_all) never does.
	void FindYield(bool a_all)
	{
		const int n = RodPoints();
		float bent[MAX_POINTS];
		int i;
		[loop] for (i = 0; i < n; ++i)
		{
			bent[i] = 0.0;
			if (i > 0 && i + 1 < n && !a_all) {
				const float3 before = HairStrandsSkin::SafeNormalize(X[i] - X[max(i - 1, 0)], Edge[max(i - 1, 0)].xyz), after = HairStrandsSkin::SafeNormalize(X[min(i + 1, n - 1)] - X[i], Edge[i].xyz);
				bent[i] = smoothstep(YieldBend.x, YieldBend.y, dot(Edge[max(i - 1, 0)].xyz, Edge[i].xyz) - dot(before, after));
			}
		}
		[loop] for (i = 0; i < n; ++i)
			Yield[i] = 1.0 - max(bent[i], max(bent[max(i - 1, 0)], bent[min(i + 1, n - 1)]));
	}

	// Where the frame starts from: a point of last frame taken along by what of the head's turn is too
	// fast for hair to lag behind, and by its move in what of a long frame is not simulated.
	float3 Excess(float3 a_p)
	{
		return ExcessTo + HairStrandsSkin::Rotate(ExcessTurn, a_p - ExcessFrom);
	}

	// A surface's move over the frame from there, given all of it: a_move, ending at a_end.
	float3 MoveAfterExcess(float3 a_end, float3 a_move)
	{
		return ExcessTurn.w < 1.0 || any(ExcessFrom != ExcessTo) ? a_end - Excess(a_end - a_move) : a_move;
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

	// Hair made for a physics mod is kept this share of a capsule's radius off its axis, wherever it is styled.
	static const float KeptOutDepth = 0.5;

	// Out of the capsules, but no further out than the styled place lies. a_f is how far through the
	// frame the substep ends, a_shift where the surface is to the point (Jump).
	void CollideCapsules(uint a_i, inout float3 io_p, float3 a_target, float a_f, float3 a_shift, inout Contact io_contact)
	{
		[loop] for (uint c = 0; c < ColliderCount; ++c)
		{
			const float3 moveA = Colliders[c * 2].xyz - PreviousColliders[c * 2].xyz, moveB = Colliders[c * 2 + 1].xyz - PreviousColliders[c * 2 + 1].xyz;
			const float3 a = PreviousColliders[c * 2].xyz + moveA * a_f + a_shift, b = PreviousColliders[c * 2 + 1].xyz + moveB * a_f + a_shift;
			const float radius = Colliders[c * 2].w;
			const float allowed = max(min(radius, distance(a_target, ClosestOnSegment(a_target, a, b))), (Flags & HAIR_STRANDS_FLAG_KEPT_OUT) ? KeptOutDepth * radius : 0.0);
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
	// to go after it. What took it into the body this substep is undone; what it lay in it already, it
	// climbs out of at ClimbSpeed. The field jumps where a thin or an open part has its nearest side
	// change, and a point put out of such a depth at once would be thrown.
	void CollideBody(uint a_i, inout float3 io_p, float3 a_start, float a_clearance, float a_f, float a_left, inout Contact io_contact)
	{
		const float3 ahead = BodyMoves[a_i] * (1.0 - a_f) - Jump[a_i] * a_left;
		float distance;
		if (!HairStrandsSkin::BodyDistance(io_p + ahead, distance) || distance >= a_clearance)
			return;
		const float belief = HairStrandsSkin::BodyBelief(distance);
		float3 normal = HairStrandsSkin::BodyNormal(io_p + ahead, distance);
		if (belief <= 0.0 || !any(normal != 0))
			return;
		const float3 surfaceMove = (MoveAfterExcess(io_p + ahead, HairStrandsSkin::BodyMoveTo(io_p + ahead)) * StepFraction - Jump[a_i]) / Substeps;
		const float3 start = a_start + surfaceMove;
		const float climb = ClimbSpeed * StepTime / Substeps;
		float push = belief * min(a_clearance - distance, max(dot(start - io_p, normal), 0.0) + climb);
		if (distance < 0.0) {
			// Into a thin part from the other side: back where it began, on the side it came from.
			float startDistance;
			if (HairStrandsSkin::BodyDistance(start + ahead, startDistance)) {
				const float3 startNormal = HairStrandsSkin::BodyNormal(start + ahead, startDistance);
				if (dot(startNormal, normal) < 0.0) {
					io_p = start;
					normal = startNormal;
					push = clamp(a_clearance - startDistance, 0.0, climb);
				}
			}
		}
		io_p += normal * push;
		io_contact.Depth = max(push, 1e-6);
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

	// Whether the capsules leave the place of a point styled at a_target (this frame's) free.
	bool OpenPlace(float3 a_target)
	{
		bool open = true;
		[loop] for (uint c = 0; c < ColliderCount; ++c)
			open = open && distance(a_target, ClosestOnSegment(a_target, Colliders[c * 2].xyz, Colliders[c * 2 + 1].xyz)) > 0.95 * Colliders[c * 2].w;
		return open;
	}

	// Whether the straight way from a_from to a_to leads through a surface of the body: up to it, and
	// away from it again on its other side. A garment is a shell, and what is styled inside it lies
	// off the surface as surely as what hangs over it: only the way there tells them apart. o_normal
	// is the surface's on the side the way comes from.
	bool ThroughBody(float3 a_from, float3 a_to, out float3 o_normal)
	{
		const float3 step = (a_to - a_from) / CrossingSamples;
		const float reach = length(step);
		float lastDistance = 0.0;
		float3 last = 0;
		o_normal = 0;
		bool through = false;
		[loop] for (uint k = 0; k <= CrossingSamples && !through; ++k)
		{
			const float3 p = a_from + step * k;
			float distance;
			float3 normal = 0;
			if (HairStrandsSkin::BodyDistance(p, distance) && abs(distance) < reach + CrossingSlack)
				normal = HairStrandsSkin::BodyNormal(p, distance);
			through = dot(last, step) < 0.0 && dot(normal, step) > 0.0 && dot(last, normal) < CrossingTurn && lastDistance + distance < reach + CrossingSlack;
			if (through)
				o_normal = last;
			last = normal;
			lastDistance = distance;
		}
		return through;
	}

	static float Clearance[MAX_POINTS];  // how far off the body each point is kept (HairStrandsSkin::BodyClearance)
	static float3 Laid[MAX_POINTS];

	// a_p, put the shortest way out of the body and a_clearance off it.
	float3 OutOfBody(float3 a_p, float a_clearance)
	{
		float distance;
		[loop] for (uint k = 0; k < LayPushes && HairStrandsSkin::BodyDistance(a_p, distance) && distance < a_clearance; ++k)
			a_p += HairStrandsSkin::BodyNormal(a_p, distance) * (a_clearance - distance);
		return a_p;
	}

	// The strand laid out (Laid) as it is styled at a_target; one kept out of the body, over it and not through
	// it. What is styled in the body goes the shortest way out of it. What leads there through the gap
	// between a neck and a collar comes out over the collar with it: from the tip back, no segment may
	// lead through a surface. The points it is held by stay in their places.
	void LayOut(float3 a_target[MAX_POINTS], float a_hold[MAX_POINTS], bool a_keptOut)
	{
		const int n = RodPoints();
		int i;
		[loop] for (i = 0; i < MAX_POINTS; ++i)
			Laid[i] = a_target[i];
		[branch] if (a_keptOut)
		{
			[loop] for (i = 2; i < n; ++i)
			{
				if (a_hold[i] < PinnedHold)
					Laid[i] = OutOfBody(a_target[i], Clearance[i]);
			}
			[loop] for (i = n - 2; i >= 2; --i)
			{
				float3 normal;
				float distance;
				if (a_hold[i] < PinnedHold && ThroughBody(Laid[i + 1], Laid[i], normal) && HairStrandsSkin::BodyDistance(Laid[i], distance))
					Laid[i] += normal * (abs(distance) + Clearance[i]);
			}
			// Each segment as long as it is styled.
			[loop] for (i = 2; i < n; ++i)
			{
				if (a_hold[i] < PinnedHold) {
					const float3 styled = a_target[i] - a_target[i - 1];
					const float3 p = Laid[i - 1] + HairStrandsSkin::SafeNormalize(Laid[i] - Laid[i - 1], styled) * length(styled);
					Laid[i] = OutOfBody(p, Clearance[i]);
				}
			}
		}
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
		const uint base = a_guide * GuidePoints;

		// The step ends f of the way through the frame.
		const float f = saturate(FirstStep + float(Step) * StepFraction);
		const bool first = Step == 0;

		float3 target[MAX_POINTS];              // skinned rest positions this frame
		float3 stepTarget[MAX_POINTS];          // and at the end of the step
		float3 stepOffset[MAX_POINTS];          // position - target, at the end of the last step
		float3 previousStepOffset[MAX_POINTS];  // and of the step before
		int i;

		float3 rootMove = 0;  // the root's, over the frame

		bool reset = !first && Guides[base].Restarted != 0;
		float stillSteps = Guides[base].StillSteps;
		float sunkSteps = Guides[base].SunkSteps;
		[loop] for (i = 0; i < n; ++i)
		{
			const HairStrands::RestPoint rest = RestPoints[base + i];
			float3x4 current, previousFrame;
			HairStrandsSkin::Skin(rest, current, previousFrame);
			Styled[i] = (float3x3)current;
			const float4 restPosition = float4(rest.Position, 1.0);
			target[i] = mul(current, restPosition);
			const float3 previousTarget = Excess(mul(previousFrame, restPosition) + PreviousToCurrent);
			stepTarget[i] = lerp(previousTarget, target[i], f);
			if (i == 0)
				rootMove = target[i] - previousTarget;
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
				reset = (Flags & HAIR_STRANDS_FLAG_RESET) != 0 || a_guide < HistoryPoints || !(distance(target[0], old.Position) <= TeleportDistance);
			X[i] = old.Position;
			V[i] = reset ? (float3)0 : old.Velocity;
			stepOffset[i] = old.StepOffset;
			previousStepOffset[i] = old.PreviousStepOffset;
		}
		float hold[MAX_POINTS];
		[loop] for (i = 0; i < n; ++i)
			hold[i] = Mass[i].x;
		if (Flags & HAIR_STRANDS_FLAG_BODY_FIELD) {
			[loop] for (i = 0; i < n; ++i)
				Clearance[i] = HairStrandsSkin::BodyClearance(target[i]);
		}
		const bool keptOut = (Flags & HAIR_STRANDS_FLAG_KEPT_OUT) != 0 && (Flags & HAIR_STRANDS_FLAG_BODY_FIELD) != 0;
		[branch] if (reset && first)
		{
			LayOut(target, hold, keptOut);
			[loop] for (i = 0; i < n; ++i)
			{
				X[i] = Laid[i];
				stepOffset[i] = previousStepOffset[i] = Laid[i] - target[i];
			}
		}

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
			// A step that began before the frame did began on the way the head took then, not on this frame's: by
			// how far that lay off it, for the head and all that moves with it.
			const float3 late = X[0] - stepOffset[0] - (target[0] - rootMove * (1.0 - (f - StepFraction)));
			headStart[0].w += late.x;
			headStart[1].w += late.y;
			headStart[2].w += late.z;
			const float3 centre = mul(headStart, float4(HeadFieldCentre, 1.0));
			headStart = MovePose(headStart, CarriedTurn, centre, centre);

			// A guide come to rest out of its styled place (thrown over the head, or on the wrong side of
			// the neck) goes back to it and stays, touching nothing. The head moving sets it free. A
			// place a capsule has moved into is none to go to, nor one in the body for hair kept out of it. (StrandSimulator::Return.)
			float share = 0.0;
			{
				const float3 fromRoot = X[0] - stepOffset[0];
				const float3 rootSpeed = (stepTarget[0] - fromRoot) / StepTime;
				const float3 air = Wind - rootSpeed;
				bool stirred = distance(rootSpeed, V[0]) > Stirred;
				bool still = true, open = dot(air, air) < StillWind * StillWind;
				float beyond = 0.0, leans = 0.0;  // how far the tilt of what carries it lets it hang from its place
				[loop] for (i = 2; i < n; ++i)
				{
					stirred = stirred || distance(stepTarget[i] - stepTarget[0], X[i] - stepOffset[i] - fromRoot) > Swung;
					still = still && distance(stepOffset[i], previousStepOffset[i]) < StillSpeed * StepTime;
					leans += distance(stepTarget[i], stepTarget[i - 1]) * distance(Up(i), float3(0, 0, 1));
					beyond = max(beyond, length(stepOffset[i]) - leans);
				}
				const bool leaning = leans > Leaning, returning = stillSteps >= StillSteps && stillSteps != Spent;
				const bool stuck = still && !leaning && beyond > OutOfPlace, looks = (StepIndex + Step + a_guide / 32) % CheckEvery == 0;
				float3 normal;
				// Whether its place is free is only worth knowing of a strand that would go there.
				[branch] if (open && !stirred && (returning || (looks && stuck)))
				{
					[loop] for (i = 2; i < n && open; ++i)
					{
						float depth;
						open = hold[i] >= PinnedHold || (OpenPlace(target[i]) && !(keptOut && ((HairStrandsSkin::BodyDistance(target[i], depth) && depth <= 0.0) || ThroughBody(target[i - 1], target[i], normal))));
					}
				}
				bool sunk = false;
				[branch] if (collideBody && looks && sunkSteps < SunkSteps)
				{
					[loop] for (i = 2; i < n && !sunk; ++i)
					{
						float depth;
						sunk = hold[i] < PinnedHold && (keptOut || length(stepOffset[i]) > LiftedPlace) && ((HairStrandsSkin::BodyDistance(X[i], depth) && depth < min(Clearance[i], 0.0) - SunkDepth * BodyTrust) || (ThroughBody(X[i - 1], X[i], normal) && (keptOut || !ThroughBody(target[i - 1], target[i], normal))));
					}
				}
				if (stirred)
					stillSteps = 0.0;
				else if (stillSteps < StillSteps)
					stillSteps = open && stuck ? stillSteps + (looks ? float(CheckEvery) : 0.0) : 0.0;
				else if (stillSteps != Spent)
					stillSteps = open && !leaning ? min(stillSteps + 1.0, StillSteps + ReturnSteps) : Spent;
				if (stillSteps >= StillSteps && stillSteps != Spent)
					share = ReturnRate * StepTime * (stillSteps - StillSteps + 1.0) / (ReturnSteps + 1.0);
				// A strand that something moved into, or that was flung through a thin part, lies in the body
				// deeper than it is pushed out of. It goes back to where it is laid out (LayOut), and not again till something moves
				// it: a strand that sinks once more in an actor at rest would go up and down for ever.
				if (sunkSteps == Spent)
					sunkSteps = stirred ? 0.0 : Spent;
				else if (sunkSteps >= SunkSteps)
					sunkSteps += 1.0;
				else if (looks)
					sunkSteps = sunk ? min(sunkSteps + CheckEvery, SunkSteps) : max(sunkSteps - CheckEvery, 0.0);
				if (sunkSteps >= SunkSteps + ReturnSteps)
					sunkSteps = Spent;
				else if (sunkSteps >= SunkSteps)
					share = 1.0 / (SunkSteps + ReturnSteps - sunkSteps);
				LayOut(stepTarget, hold, keptOut && sunkSteps >= SunkSteps && sunkSteps < Spent);
			}

			const HairStrandsGrid::Lock lock = HairStrandsGrid::LockOf(base);
			Ways = exp2(OwnWays * lock.Own);
			Eddies = float4(lock.Own.yzw * 3.14159265, floor(300.0 + 100.0 * lock.Own.x));
			EddyFrame = (float3x3)headEnd;
			[loop] for (i = 0; i < n; ++i)
			{
				const float3 from = X[i] - stepOffset[i];
				const float3 turned = TurnAbout(centre, X[i]);
				From[i] = TurnAbout(centre, from);
				To[i] = stepTarget[i];
				Jump[i] = turned - X[i] + late;
				Pull[i] = cohere && i >= 2 ? Neighbours(RestPoints[base + i].Position, i / float(n - 1), lock.Layer, stepOffset[i], previousStepOffset[i]) : (float3)0;
				BodyMoves[i] = 0;
				CardMoves[i] = 0;
				Card[i] = float4(0, 0, 0, -1);
				if (collideBody) {
					const float3 before = BeforeExcess(X[i] - late);
					const float3 bodyMove = HairStrandsSkin::BodyMove(before, f - StepFraction);
					BodyMoves[i] = MoveAfterExcess(before + bodyMove * (1.0 - (f - StepFraction)), bodyMove);
				}
				if (collideCards) {
					float distance;
					float3 normal, move;
					CardMoves[i] = HairStrandsCards::SampleCards(X[i] - late, distance, normal, move) ? MoveAfterExcess(X[i] - late, move) : (stepTarget[i] - from) / max(StepFraction, 1e-4);
					if (HairStrandsCards::SampleCards(X[i] - late + CardMoves[i] * (1.0 - (f - StepFraction)), distance, normal, move))
						Card[i] = float4(normal, distance);
				}
				X[i] = turned;
			}
			const float inertia = min(Inertia * Ways.y, 1.0);
			const float3 before = V[0];
			const float3 rootVelocity = (To[0] - From[0]) / StepTime;
			const float3 change = rootVelocity - before;
			const float3 carried = change - change * (inertia / (1.0 + length(change) * inertia / (MaxAcceleration * StepTime)));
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
			Prepare(h, Strands[a_guide].Stiffness);
			// The wind where each point is styled, the same all step.
			[loop] for (i = 0; i < n; ++i)
				Along[i] = float4(WindAt(RestPoints[base + i].Position), 0.0);

			HairStrandsSkin::HeadFrame head = HairStrandsSkin::MakeHeadFrame(headStart);
			[loop] for (uint substep = 0; substep < Substeps && share <= 0.0; ++substep)
			{
				const float end = float(substep + 1) / Substeps;
				const float left = 1.0 - end;
				const float at = f - left * StepFraction;  // the substep's end, through the frame
				Substep(h, end);
				Tighten(0.0);

				const HairStrandsSkin::HeadFrame headBefore = head;
				head = HairStrandsSkin::MakeHeadFrame(lerp(headStart, headEnd, end));
				bool touching = false;
				FindYield((Flags & HAIR_STRANDS_FLAG_KEPT_OUT) != 0);
				[loop] for (i = 0; i < n; ++i)
				{
					Contact contact = (Contact)0;
					float kept = 1.0;
					float3 put = X[i];
					const float3 styled = lerp(From[i], To[i], end) + origin;
					if (!Pinned(i)) {
						float3 p = X[i] + origin;
						CollideCapsules(i, p, styled, at, Jump[i] * left, contact);
						if (collideBody)
							CollideBody(i, p, Old[i] + origin, Clearance[i], at, left, contact);
						kept = Yield[i];
						p = lerp(X[i] + origin, p, kept);
						contact.Depth *= kept;
						const float depthInBody = contact.Depth;
						if (collideCards)
							CollideCards(i, p, Old[i] + origin, target[i], at, left, contact);
						kept = contact.Depth != depthInBody ? 1.0 : kept;
						if (collideHead) {
							const float3 pushed = HairStrandsSkin::CollideHead(p, styled, head);
							const float depth = distance(pushed, p);
							if (depth > 0.0) {
								contact.Depth = depth;
								contact.Normal = (pushed - p) / depth;
								contact.SurfaceMove = pushed - (headBefore.origin + mul(headBefore.fromSkin, mul(head.toSkin, pushed - head.origin)));
								p = pushed;
								kept = 1.0;
							}
						}
						put = p - origin;
					}
					// A contact takes the point's motion into the surface from it, and friction, as much as
					// that loads it, from its slide along. Being put back on the surface is no motion: it
					// gives the strand no speed. Friction takes hold of hair sliding off, not of hair on its way
					// back to where it is styled: a lock would lie by itself wherever a turn of the head left it.
					float3 moved = X[i] - Old[i];
					if (contact.Depth > 0.0) {
						touching = true;
						const float3 relative = moved - contact.SurfaceMove;
						const float inward = max(-dot(relative, contact.Normal), 0.0);
						const float3 slide = relative - contact.Normal * dot(relative, contact.Normal);
						const float3 home = styled - origin - put;
						const float3 back = HairStrandsSkin::SafeNormalize(home - contact.Normal * dot(home, contact.Normal), 0);
						const float3 off = slide - back * max(dot(slide, back), 0.0);
						const float3 rubbed = off * min(Friction * inward / max(length(off), 1e-7), 1.0);
						moved += (contact.Normal * inward - rubbed) * kept;
						X[i] = put - rubbed * kept;
					}
					V[i] = moved / h;
				}
				// A strand hooked on something gives way to its length, before it is drawn out like elastic
				// and let go. What resting on it stretches is the next substep's to put right: two corrections
				// at odds here would keep the strand creeping.
				if (touching)
					Tighten(ContactSlack);
			}

			[loop] for (i = 0; i < n && share > 0.0; ++i)
			{
				X[i] = To[i] + lerp(stepOffset[i], Laid[i] - stepTarget[i], share);
				V[i] = rootVelocity;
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
			result.StillSteps = reset ? 0.0 : stillSteps;
			result.SunkSteps = reset ? (keptOut ? SunkSteps - SunkAtFirst : 0.0) : sunkSteps;
			result.Pad2 = 0;
			result.Pad3 = 0;
			Guides[base + i] = result;
			Joints[base + i] = HairStrandsSkin::MakeJoint(result, RestPoints[base + i].Position, Styled[i]);
		}
	}
}

[numthreads(32, 1, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const uint guide = FirstPoint + dispatchID.x;
	if (guide < GuideCount)
		HairStrandsSim::Simulate(guide);
}
