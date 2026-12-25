// Checks CardsToStrands::StrandSimulator (Motion.h), the reference for the game's strand
// simulation, against what a real lock of hair does. Builds on any platform with a C++20 compiler:
//
//   g++ -std=c++20 -O2 -I src/Features/HairStrands/CardsToStrands
//       tools/hair_cards_to_strands/motion_check.cpp
//       src/Features/HairStrands/CardsToStrands/Motion.cpp -o build/motion_check
//   (one command)
//
// Checked: a styled shape at rest does not move, whatever it is; a limp lock swings with a hanging
// chain's period; a stiff one stands out by as much as its stiffness says; the motion does not
// depend on the frame rate or on the number of points; segments keep their length in every motion;
// a lock held at both ends keeps both and swings only between them; held hair keeps its place by
// as much as it is held; hair comes to rest after the head stops, leans back as the actor runs and
// is not thrown by snap turns or stairs; it stays out of the head; waves and coils, on their own or
// lying on a shoulder, come to rest however hard they were shaken. Exit code 1 on failure.

#include "Motion.h"

#include <cstdio>
#include <numbers>
#include <utility>

using namespace CardsToStrands;

namespace
{
	constexpr float kPi = std::numbers::pi_v<float>;
	const Vec3 kSkull(0.0f, 0.0f, 120.0f);
	const Vec3 kNeck(0.0f, -1.0f, 112.0f);
	int failures = 0;

	void Expect(const char* a_name, float a_value, float a_low, float a_high)
	{
		const bool ok = a_value >= a_low && a_value <= a_high;
		std::printf("%s  %-58s %9.4f  (%g to %g)\n", ok ? "ok  " : "FAIL", a_name, a_value, a_low, a_high);
		failures += !ok;
	}

	struct Move
	{
		Vec3 move;
		float yaw = 0.0f;
		float pitch = 0.0f;
	};
	using Path = std::function<Move(float)>;

	// The head's pose: a turn about the neck (yaw about Z after pitch about X), then a move.
	Affine Pose(const Move& a_move)
	{
		const float cy = std::cos(a_move.yaw), sy = std::sin(a_move.yaw), cp = std::cos(a_move.pitch), sp = std::sin(a_move.pitch);
		Affine affine;
		affine.rows = { { { cy, -sy * cp, sy * sp, 0.0f }, { sy, cy * cp, -cy * sp, 0.0f }, { 0.0f, sp, cp, 0.0f } } };
		const Vec3 translate = kNeck - affine.ApplyLinear(kNeck) + a_move.move;
		for (int r = 0; r < 3; ++r)
			affine.rows[r][3] = translate[r];
		return affine;
	}

	/** a_t of the way from one transform to the other, as skinning blends its bones. */
	Affine Blend(const Affine& a_from, const Affine& a_to, float a_t)
	{
		Affine blend;
		for (int r = 0; r < 3; ++r)
			for (int k = 0; k < 4; ++k)
				blend.rows[r][k] = a_from.rows[r][k] + (a_to.rows[r][k] - a_from.rows[r][k]) * a_t;
		return blend;
	}

	/** Guides of one shape, simulated along a path of the head. */
	struct Lock
	{
		std::vector<Vec3> rest;
		std::vector<float> hold;
		uint32_t points = 0;
		bool sampled = true;  // simulated as converted hair is: with its guides' points (GuideSampling), not its own
		StrandMotion motion;
		HeadShape head;
		Vec3 wind;
		bool spine = false;         // skinned to the head down to the neck, and from the shoulders on to a spine that moves with it but does not turn
		std::vector<Capsule> body;  // styled with the head in the bind pose, and carried as the path's move carries it

		StrandSimulator sim;
		SimClock clock;
		std::vector<Vec3> targets, previous, ups;
		Affine pose;
		Vec3 bodyMove;
		float time = 0.0f;
		float stretch = 0.0f;  // the worst so far

		void Start(const Path& a_path)
		{
			hold.resize(rest.size(), 0.0f);
			if (std::exchange(sampled, false))
				Sample();
			pose = Pose(a_path(0.0f));
			Skin(pose, a_path(0.0f).move, targets);
			sim.Reset(rest, hold, points, targets.data());
			clock.Reset();
			time = stretch = 0.0f;
			bodyMove = a_path(0.0f).move;
		}
		void Sample()
		{
			float longest = 0.0f;
			for (size_t base = 0; base < rest.size(); base += points) {
				float length = 0.0f;
				for (uint32_t i = 1; i < points; ++i)
					length += (rest[base + i] - rest[base + i - 1]).Length();
				longest = std::max(longest, length);
			}
			const uint32_t guidePoints = GuideSampling::Points(longest);
			std::vector<Vec3> guides(rest.size() / points * guidePoints);
			std::vector<float> holds(guides.size());
			for (size_t g = 0; g < rest.size() / points; ++g)
				GuideSampling::Sample(&rest[g * points], &hold[g * points], points, guidePoints, &guides[g * guidePoints], &holds[g * guidePoints]);
			rest = std::move(guides);
			hold = std::move(holds);
			points = guidePoints;
		}
		void Skin(const Affine& a_pose, const Vec3& a_move, std::vector<Vec3>& o_points)
		{
			o_points.resize(rest.size());
			ups.resize(rest.size());
			const Affine still = Pose({ a_move });
			for (size_t i = 0; i < rest.size(); ++i) {
				const float t = spine ? std::clamp((rest[i].z - 104.0f) / 14.0f, 0.0f, 1.0f) : 1.0f;
				const Affine skin = Blend(still, a_pose, t * t * (3.0f - 2.0f * t));
				o_points[i] = skin.Apply(rest[i]);
				ups[i] = skin.ApplyLinear(Vec3(0.0f, 0.0f, 1.0f)).Normalized();
			}
		}
		void Frame(const Path& a_path, float a_dt)
		{
			time += a_dt;
			previous = targets;
			StrandSimulator::Pose now;
			now.previousHead = pose;
			now.head = pose = Pose(a_path(time));
			Skin(pose, a_path(time).move, targets);
			now.targets = targets.data();
			now.ups = ups.data();
			now.previousTargets = previous.data();
			now.headShape = head.surface ? &head : nullptr;
			std::vector<Capsule> before, after;
			for (const auto& c : body) {
				before.push_back({ c.a + bodyMove, c.b + bodyMove, c.radius });
				after.push_back({ c.a + a_path(time).move, c.b + a_path(time).move, c.radius });
			}
			bodyMove = a_path(time).move;
			now.capsules = after.data();
			now.previousCapsules = before.data();
			now.capsuleCount = static_cast<uint32_t>(after.size());
			now.wind = wind;
			sim.Frame(now, clock.Advance(a_dt), motion);
			for (uint32_t g = 0; g < sim.GuideCount(); ++g) {
				const Vec3* p = sim.Positions(g);
				for (uint32_t i = 0; i + 1 < points; ++i) {
					const size_t at = static_cast<size_t>(g) * points + i;
					stretch = std::max(stretch, std::abs((p[i + 1] - p[i]).Length() / (rest[at + 1] - rest[at]).Length() - 1.0f));
				}
			}
		}
		void Run(const Path& a_path, float a_seconds, float a_dt = 1.0f / 60.0f)
		{
			for (int i = 0, n = static_cast<int>(std::lround(a_seconds / a_dt)); i < n; ++i)
				Frame(a_path, a_dt);
		}
		Vec3 Drawn(uint32_t a_guide, uint32_t a_point) const
		{
			std::vector<Vec3> p(points);
			sim.Drawn(a_guide, p.data());
			return p[a_point];
		}
		/** How far the tip drawn lies from where it is styled. */
		Vec3 Tip() const { return Drawn(0, points - 1) - targets[points - 1]; }
		/** How far the furthest point drawn lies from where it is styled. */
		float Offset() const
		{
			float worst = 0.0f;
			std::vector<Vec3> p(points);
			for (uint32_t g = 0; g < sim.GuideCount(); ++g) {
				sim.Drawn(g, p.data());
				for (uint32_t i = 0; i < points; ++i)
					worst = std::max(worst, (p[i] - targets[static_cast<size_t>(g) * points + i]).Length());
			}
			return worst;
		}
	};

	template <class F>
	Lock Make(uint32_t a_points, F&& a_shape)
	{
		Lock lock;
		lock.points = a_points;
		for (uint32_t i = 0; i < a_points; ++i)
			lock.rest.push_back(a_shape(static_cast<float>(i) / static_cast<float>(a_points - 1)));
		lock.motion.cohesion = 0.0f;
		return lock;
	}
	Lock Hanging(float a_length, uint32_t a_points)
	{
		return Make(a_points, [&](float t) { return Vec3(0.0f, -9.0f, 118.0f - a_length * t); });
	}
	/** Off the back of the head, over it and down, in waves. */
	Vec3 Wavy(float t)
	{
		const float s = 32.0f * t;
		const float a = std::min(s / 7.5f, 1.6f);
		const float down = std::max(s - 12.0f, 0.0f);
		return Vec3(1.2f * std::sin(0.9f * s) * std::min(t * 4.0f, 1.0f), -7.5f * std::sin(a) - 0.2f - 0.1f * down, 120.0f + 7.5f * std::cos(a) - down);
	}

	const Path kStill = [](float) { return Move{}; };

	// Seconds between the tip's crossings of a_centre, twice: the period of its swing.
	float Period(Lock& io_lock, const Path& a_path, float a_centre, float a_seconds)
	{
		std::vector<float> crossings;
		float last = io_lock.Drawn(0, io_lock.points - 1).x - a_centre;
		for (int i = 0; i < static_cast<int>(a_seconds * 120.0f); ++i) {
			io_lock.Frame(a_path, 1.0f / 120.0f);
			const float x = io_lock.Drawn(0, io_lock.points - 1).x - a_centre;
			if (x * last < 0.0f)
				crossings.push_back(io_lock.time);
			last = x;
		}
		return crossings.size() < 3 ? 0.0f : 2.0f * (crossings.back() - crossings.front()) / static_cast<float>(crossings.size() - 1);
	}
}

int main()
{
	{
		// Styled shapes stay as styled: hanging, wavy, standing up, lying forward.
		Lock locks[] = { Hanging(30.0f, 24), Make(32, Wavy), Make(16, [](float t) { return Vec3(0.0f, 2.0f * t, 128.0f + 9.0f * t); }),
			Make(20, [](float t) { return Vec3(3.0f * std::sin(9.0f * t), 7.0f + 4.0f * t, 126.0f + 3.0f * std::cos(9.0f * t) - 8.0f * t); }) };
		const char* names[] = { "rest, hanging: moves", "rest, wavy: moves", "rest, standing up: moves", "rest, curled forward: moves" };
		for (int k = 0; k < 4; ++k) {
			locks[k].Start(kStill);
			locks[k].Run(kStill, 5.0f);
			Expect(names[k], locks[k].Offset(), 0.0f, 0.03f);
		}
	}
	{
		// Long hair skinned to the spine from the shoulders on stays on the back while the head looks round and
		// down, and swings no less than other hair does when the whole body moves.
		const Path look = [](float t) { const float s = std::min(t, 1.0f); return Move{ {}, 0.96f * s, 0.35f * s }; };
		Lock lock = Hanging(34.0f, 24);
		lock.spine = true;
		lock.Start(look);
		lock.Run(look, 6.0f);
		Expect("rest, on the back of a turned head: moves", lock.Offset(), 0.0f, 1.0f);
		const Path step = [](float t) { return Move{ Vec3(0.0f, 6.0f * std::sin(4.0f * std::min(t, 2.0f)), 0.0f) }; };
		float swing[2]{};
		for (int k = 0; k < 2; ++k) {
			Lock other = Hanging(34.0f, 24);
			other.spine = k == 1;
			other.Start(step);
			for (int i = 0; i < 120; ++i) {
				other.Frame(step, 1.0f / 60.0f);
				swing[k] = std::max(swing[k], other.Tip().Length());
			}
		}
		Expect("skinned to the spine: swings, against the head's", swing[1] / swing[0], 0.95f, 1.05f);
	}
	{
		// A limp hanging chain swings with a period of 2 pi / (1.2024 sqrt(g / L)): the first root of J0, over two.
		Lock lock = Hanging(30.0f, 30);
		lock.motion.stiffness = 0.5f;
		lock.motion.damping = lock.motion.airDrag = 0.0f;
		lock.motion.inertia = 1.0f;
		const Path nudge = [](float t) { return Move{ Vec3(2.0f - 2.0f * std::cos(kPi * std::min(t, 1.0f)), 0.0f, 0.0f) }; };
		lock.Start(nudge);
		const float period = Period(lock, nudge, 4.0f, 8.0f);
		const float real = 2.0f * kPi / (1.2024f * std::sqrt(StrandMotion::kGravity / 30.0f));
		Expect("a limp lock's swing: period, relative to a real one", period / real, 0.93f, 1.07f);
		Expect("a limp lock's swing: stretch", lock.stretch, 0.0f, 0.01f);
	}
	{
		// A head tipped over by a quarter turn lays a short lock out level: it droops as a cantilever of
		// its stiffness, q L^4 / (8 B) at the tip for small droops, plus nothing for being styled upright.
		for (const uint32_t points : { 6u, 10u, 16u }) {
			Lock lock = Make(points, [](float t) { return Vec3(0.0f, 0.0f, 128.0f + 4.0f * t); });
			lock.sampled = false;
			lock.motion.stiffness = 6.0f;
			lock.motion.gravity = 1.0f;
			const Path tip = [](float t) { return Move{ {}, 0.0f, 0.5f * kPi * std::min(t, 1.0f) }; };
			lock.Start(tip);
			lock.Run(tip, 6.0f);
			const float droop = lock.targets[points - 1].z - lock.Drawn(0, points - 1).z;
			char name[96];
			std::snprintf(name, sizeof(name), "a short stiff lock laid level, %u points: droop", points);
			// The support its style gives it (its own weight, up along it) is turned level with it and pushes along it.
			// A lock's own stiffness (kOwnWays) is up to the square root of two more or less than the 0.10 to 0.19 of an even one.
			Expect(name, droop, 0.07f, 0.27f);
		}
	}
	{
		// The same motion at 30, 60, 144 and uneven frames per second.
		const Path walk = [](float t) { return Move{ Vec3(0.0f, 100.0f * t, 1.5f * std::sin(11.0f * t)), 0.5f * std::sin(3.0f * t), 0.2f * std::sin(5.0f * t) }; };
		std::vector<Vec3> tips;
		for (int k = 0; k < 4; ++k) {
			Lock lock = Make(32, Wavy);
			lock.Start(walk);
			if (k < 3) {
				lock.Run(walk, 4.0f, k == 0 ? 1.0f / 60.0f : (k == 1 ? 1.0f / 30.0f : 1.0f / 144.0f));
			} else {
				while (lock.time < 4.0f - 1e-4f)
					lock.Frame(walk, std::min(4.0f - lock.time, 0.008f + 0.02f * std::abs(std::sin(40.0f * lock.time))));
			}
			tips.push_back(lock.Tip());
			if (k == 0)
				Expect("walking: stretch", lock.stretch, 0.0f, 0.01f);
		}
		Expect("30 fps against 60: tip apart", (tips[1] - tips[0]).Length(), 0.0f, 1.2f);
		Expect("144 fps against 60: tip apart", (tips[2] - tips[0]).Length(), 0.0f, 1.2f);
		Expect("uneven frames against 60: tip apart", (tips[3] - tips[0]).Length(), 0.0f, 1.2f);
	}
	{
		// The same lock with few points and many.
		const Path sway = [](float t) { return Move{ Vec3(4.0f * std::sin(4.0f * t), 0.0f, 0.0f), 0.0f, 0.0f }; };
		std::vector<Vec3> tips;
		for (const uint32_t points : { 8u, 16u }) {
			Lock lock = Hanging(26.0f, points);
			lock.sampled = false;
			lock.Start(sway);
			lock.Run(sway, 3.0f);
			tips.push_back(lock.Drawn(0, points - 1));
		}
		Expect("8 points against 16: tip apart", (tips[1] - tips[0]).Length(), 0.0f, 1.0f);
	}
	{
		// Held at both ends: a loop hanging from the temple to a tie at the back.
		Lock lock = Make(24, [](float t) { return Vec3(7.0f * std::cos(kPi * 0.5f * t), -8.0f * std::sin(kPi * 0.5f * t), 122.0f - 6.0f * std::sin(kPi * t)); });
		lock.hold.assign(24, 0.0f);
		lock.hold[22] = lock.hold[23] = 1.0f;
		const Path shake = [](float t) { return Move{ Vec3(0.0f, 0.0f, 3.0f * std::sin(9.0f * t) * (t < 3.0f)), 0.8f * std::sin(6.0f * t) * (t < 3.0f), 0.4f * std::sin(5.0f * t) * (t < 3.0f) }; };
		lock.Start(shake);
		float tip = 0.0f, middle = 0.0f;
		for (int i = 0; i < 180; ++i) {
			lock.Frame(shake, 1.0f / 60.0f);
			tip = std::max(tip, lock.Tip().Length());
			middle = std::max(middle, (lock.Drawn(0, lock.points / 2) - lock.targets[lock.points / 2]).Length());
		}
		Expect("held at both ends: tip leaves its place", tip, 0.0f, 0.001f);
		Expect("held at both ends: middle swings", middle, 0.3f, 6.0f);
		Expect("held at both ends: stretch", lock.stretch, 0.0f, 0.02f);
		lock.Run(shake, 4.0f);
		Expect("held at both ends: comes back to its style", lock.Offset(), 0.0f, 0.05f);
	}
	{
		// More firmly held hair moves less.
		const Path shake = [](float t) { return Move{ {}, 0.8f * std::sin(6.0f * t), 0.0f }; };
		float moved[3]{};
		for (int k = 0; k < 3; ++k) {
			Lock lock = Hanging(12.0f, 14);
			lock.hold.assign(14, k == 0 ? 0.0f : (k == 1 ? 0.6f : 0.95f));
			lock.Start(shake);
			for (int i = 0; i < 180; ++i) {
				lock.Frame(shake, 1.0f / 60.0f);
				moved[k] = std::max(moved[k], lock.Offset());
			}
		}
		Expect("held by 0.6: motion against loose", moved[1] / moved[0], 0.1f, 0.75f);
		Expect("held by 0.95: motion against loose", moved[2] / moved[0], 0.0f, 0.2f);
	}
	{
		// Running: leans back steadily, and settles once stopped.
		Lock lock = Hanging(28.0f, 24);
		const Path run = [](float t) { return Move{ Vec3(0.0f, 370.0f * std::min(t, 4.0f), 0.0f) }; };
		lock.Start(run);
		lock.Run(run, 3.9f);
		const Vec3 lean = lock.Tip() * -1.0f;
		Expect("running: the tip trails", lean.y, 3.0f, 16.0f);
		lock.Run(run, 6.0f);
		Expect("stopped: back at rest", lock.Offset(), 0.0f, 0.1f);
		const Vec3 before = lock.Drawn(0, lock.points - 1);
		lock.Frame(run, 1.0f / 60.0f);
		Expect("stopped: still moving, units a second", (lock.Drawn(0, lock.points - 1) - before).Length() * 60.0f, 0.0f, 0.3f);
	}
	{
		// Snap turns, stairs and fast motion: nothing flies, stretches or goes through the head.
		struct Case
		{
			const char* name;
			Path path;
			float swing;
		};
		const Case cases[] = {
			{ "snap turns: furthest from its style", [](float t) { return Move{ {}, static_cast<int>(t / 1.5f) % 2 ? kPi : 0.0f }; }, 14.0f },
			{ "stairs: furthest from its style", [](float t) { return Move{ Vec3(0.0f, 150.0f * t, 9.0f * std::floor(t * 4.0f)) }; }, 22.0f },
			{ "head shake: furthest from its style", [](float t) { return Move{ {}, 0.8f * std::sin(6.0f * t), 0.3f * std::sin(4.0f * t) }; }, 34.0f },
			{ "sprint: furthest from its style", [](float t) { return Move{ Vec3(0.0f, 500.0f * t, 3.0f * std::sin(19.0f * t)), 0.15f * std::sin(9.5f * t), 0.1f * std::sin(19.0f * t) }; }, 32.0f },
		};
		for (const auto& c : cases) {
			Lock lock = Make(32, Wavy);
			lock.head = { kSkull, [](const Vec3&) { return 7.4f; } };
			lock.Start(c.path);
			float swing = 0.0f, inside = 0.0f;
			for (int i = 0; i < 360; ++i) {
				lock.Frame(c.path, 1.0f / 60.0f);
				swing = std::max(swing, lock.Offset());
				const Vec3 skull = lock.pose.Apply(kSkull);
				for (uint32_t k = 0; k < lock.points; ++k)
					inside = std::max(inside, 7.4f - (lock.Drawn(0, k) - skull).Length());
			}
			Expect(c.name, swing, 0.2f, c.swing);
			Expect("  inside the head", inside, -100.0f, 0.45f);  // an even lock: 0.35, but one its own drag and inertia (kOwnWays) throw harder meets it harder
			Expect("  stretch", lock.stretch, 0.0f, 0.0505f);     // what a contact may draw it, kContactSlack
		}
	}
	{
		// Put aside in one frame: the hair goes with the head and the shoulders and does not meet them where
		// they never were, whether or not the simulation's steps end with the frames.
		for (const float rate : { 60.0f, 50.0f, 144.0f }) {
			Lock lock;
			lock.points = 24;
			for (int k = 0; k < 48; ++k) {
				const float side = 2.0f * kPi * static_cast<float>(k) / 48.0f;
				for (uint32_t i = 0; i < lock.points; ++i)
					lock.rest.push_back(Vec3(8.4f * std::sin(side), -8.4f * std::cos(side), 121.0f - 18.0f * static_cast<float>(i) / static_cast<float>(lock.points - 1)));
			}
			lock.head = { kSkull, [](const Vec3&) { return 7.4f; } };
			lock.body = { { Vec3(0.0f, 0.0f, 100.0f), Vec3(0.0f, 0.0f, 114.0f), 5.0f }, { Vec3(-16.0f, 0.0f, 100.0f), Vec3(16.0f, 0.0f, 100.0f), 4.0f } };
			float worst = 0.0f;
			for (int j = 0; j < 8; ++j) {
				const Path aside = [&](float t) { return Move{ Vec3(t > 1.0f + 0.004f * static_cast<float>(j) ? 30.0f : 0.0f, 0.0f, 0.0f) }; };
				lock.Start(aside);
				for (int i = 0; i < static_cast<int>(2.0f * rate); ++i) {
					lock.Frame(aside, 1.0f / rate);
					worst = std::max(worst, lock.Offset());
				}
			}
			std::printf("put aside in a frame, %.0f a second\n", rate);
			Expect("  furthest from its style", worst, 0.2f, 14.0f);  // an even lock: 10; its own drag and inertia (kOwnWays) add to that
		}
	}
	{
		// Waves and coils of every tightness, shaken hard and then held still: whatever shape they are
		// knocked into, they must run down, alone and in contact.
		const Path shaken = [](float t) {
			const float share = std::clamp((2.0f - t) / 0.3f, 0.0f, 1.0f);
			return Move{ {}, 1.0f * std::sin(9.0f * t) * share, 0.6f * std::sin(6.1f * t) * share };
		};
		for (const bool shoulder : { false, true }) {
			Lock lock;
			lock.points = 32;
			lock.motion.cohesion = 0.0f;
			for (int k = 0; k < 96; ++k) {
				const float side = 0.03f * static_cast<float>(k - 48), radius = 0.2f + 0.25f * static_cast<float>(k % 8), turns = 1.0f + static_cast<float>(k / 8 % 6), length = 14.0f + 7.0f * static_cast<float>(k / 48);
				for (uint32_t i = 0; i < lock.points; ++i) {
					const float t = static_cast<float>(i) / static_cast<float>(lock.points - 1), wide = radius * std::min(4.0f * t, 1.0f), a = 2.0f * kPi * turns * t;
					lock.rest.push_back(Vec3(8.8f * std::sin(side) + wide * std::cos(a), -8.8f * std::cos(side) + wide * std::sin(a), 118.0f - length * t));
				}
			}
			if (shoulder)
				lock.body = { { Vec3(-20.0f, -8.0f, 101.0f), Vec3(20.0f, -8.0f, 101.0f), 4.0f } };
			lock.Start(shaken);
			lock.Run(shaken, 8.0f);
			int moving = 0;
			float fastest = 0.0f;
			std::vector<Vec3> before(lock.sim.Positions(0), lock.sim.Positions(0) + lock.rest.size());
			lock.Run(shaken, 1.0f);
			for (uint32_t g = 0; g < lock.sim.GuideCount(); ++g) {
				float moved = 0.0f;
				for (uint32_t i = 0; i < lock.points; ++i)
					moved = std::max(moved, (lock.sim.Positions(g)[i] - before[g * lock.points + i]).Length());
				moving += moved > 0.1f;
				fastest = std::max(fastest, moved);
			}
			std::printf("96 waves and coils, 6 s after a hard shake%s\n", shoulder ? ", on a shoulder" : "");
			Expect("  still moving", static_cast<float>(moving), 0.0f, 0.0f);
			Expect("  furthest one moves in a second", fastest, 0.0f, 0.1f);
		}
	}
	{
		// Hair blown against a shoulder lies on it, carried along as the actor walks, and slides
		// off it as the head turns.
		const Path walk = [](float t) { return Move{ Vec3(0.0f, 100.0f * t, 0.0f) }; };
		const Path look = [](float t) { return Move{ {}, 0.9f * std::sin(3.0f * t) }; };
		for (const auto& [name, path] : { std::pair{ "walking", walk }, std::pair{ "looking round", look } }) {
			Lock lock = Hanging(28.0f, 24);
			lock.body = { { Vec3(-20.0f, -13.0f, 100.0f), Vec3(20.0f, -13.0f, 100.0f), 3.5f } };
			lock.wind = { 0.0f, -300.0f, 0.0f };
			lock.motion.gravity = 1.0f;
			lock.Start(path);
			lock.Run(path, 3.0f);
			float inside = 0.0f, shake = 0.0f, resting = 0.0f;
			Vec3 last = lock.Tip();
			for (int i = 0; i < 180; ++i) {
				lock.Frame(path, 1.0f / 60.0f);
				float nearest = 100.0f;
				for (uint32_t k = 2; k < lock.points; ++k) {
					const Vec3 d = lock.sim.Positions(0)[k] - (lock.body[0].a + lock.bodyMove);
					nearest = std::min(nearest, std::hypot(d.y, d.z) - 3.5f);
				}
				inside = std::max(inside, -nearest);
				resting += nearest < 0.05f ? 1.0f / 180.0f : 0.0f;
				const Vec3 now = lock.Tip();
				shake = std::max(shake, (now - last).Length());
				last = now;
			}
			std::printf("%s against a shoulder\n", name);
			Expect("  inside the shoulder", inside, 0.0f, 0.05f);
			Expect("  share of the time on it", resting, 0.5f, 1.01f);
			Expect("  furthest the tip moves in a frame", shake, 0.0f, 1.5f);
			Expect("  stretch", lock.stretch, 0.0f, 0.0505f);  // what a contact may draw it, kContactSlack
		}
	}
	{
		// Neighbours move together: two locks side by side, one stiff and one limp.
		const Path shake = [](float t) { return Move{ {}, 0.7f * std::sin(5.0f * t), 0.0f }; };
		float apart[2]{};
		for (int k = 0; k < 2; ++k) {
			Lock lock = Hanging(28.0f, 24);
			for (int i = 0; i < 24; ++i)
				lock.rest.push_back(Vec3(0.6f, -9.3f, 118.0f - 18.0f * i / 23.0f));
			lock.motion.cohesion = k ? 0.7f : 0.0f;
			lock.Start(shake);
			for (int i = 0; i < 240; ++i) {
				lock.Frame(shake, 1.0f / 60.0f);
				// The second lock's tip against the first at the same height.
				const uint32_t beside = static_cast<uint32_t>(std::lround(GuideSampling::Index(18.0f / 28.0f, lock.points)));
				const Vec3 a = lock.Drawn(0, beside) - lock.targets[beside], b = lock.Drawn(1, lock.points - 1) - lock.targets[2 * lock.points - 1];
				apart[k] = std::max(apart[k], (a - b).Length());
			}
		}
		Expect("cohesion: neighbours part, against without", apart[1] / apart[0], 0.0f, 0.6f);
	}
	{
		// Curls tighter than a guide's points can follow: guided down their middle, not from one side to the other. A
		// ring keeps its points apart.
		const auto sharpest = [](bool a_ring) {
			std::array<Vec3, 32> strand;
			std::array<float, 32> hold{};
			for (int i = 0; i < 32; ++i) {
				const float t = static_cast<float>(i) / 31.0f, turn = t * (a_ring ? 1.0f : 7.0f) * 2.0f * kPi;
				strand[i] = Vec3(2.0f * std::cos(turn), 2.0f * std::sin(turn), a_ring ? 0.0f : -30.0f * t);
			}
			std::array<Vec3, GuideSampling::kMaxPoints> points;
			std::array<float, GuideSampling::kMaxPoints> holds;
			const uint32_t n = a_ring ? GuideSampling::kMinPoints : GuideSampling::kMaxPoints;
			GuideSampling::Sample(strand.data(), hold.data(), 32, n, points.data(), holds.data());
			float turn = 0.0f, shortest = 1e9f;
			for (uint32_t k = 3; k + 1 < n; ++k) {
				const Vec3 a = points[k] - points[k - 1], b = points[k + 1] - points[k];
				turn = std::max(turn, std::acos(std::clamp(a.Normalized().Dot(b.Normalized()), -1.0f, 1.0f)) * 180.0f / kPi);
				shortest = std::min({ shortest, a.Length(), b.Length() });
			}
			return a_ring ? shortest : turn;
		};
		Expect("tight curls: a guide's sharpest turn, degrees", sharpest(false), 0.0f, 50.0f);
		Expect("a ring: a guide's shortest segment", sharpest(true), 0.2f, 100.0f);
	}
	{
		// Styled in the neck, across the rim of the head's opening, and deep in the head: it lies as styled.
		float moved = 0.0f;
		for (int c = 0; c < 2; ++c) {
			Lock lock;
			lock.points = 24;
			for (int i = 0; i < 24; ++i) {
				const float t = static_cast<float>(i) / 23.0f;
				lock.rest.push_back(kSkull + (c ? Vec3(-4.0f + 8.0f * t, 1.0f, 2.0f) : Vec3(0.0f, -5.5f + 1.5f * t, 2.0f - 9.0f * t)));
			}
			lock.head = { kSkull, [](const Vec3& a_d) { return a_d.z < -0.5f ? 0.0f : 7.4f; } };
			const Path still = [](float) { return Move{}; };
			lock.Start(still);
			for (int i = 0; i < 60; ++i) {
				lock.Frame(still, 1.0f / 60.0f);
				moved = std::max(moved, lock.Offset());
			}
		}
		Expect("styled in the head and under its opening: leaves its place", moved, 0.0f, 0.1f);
	}
	{
		// A quarter turn on the spot, out of a turn the other way from one frame to the next, at few and uneven frames
		// a second and with a frame of 200 ms in it: hair may lag, but swings no further than at a steady 60.
		const Path turn = [](float t) { return Move{ Vec3(60.0f * std::clamp(t - 0.5f, 0.0f, 0.36f), 0.0f, 0.0f), t < 0.5f ? 0.5f * kPi : std::min((t - 0.5f) * 4.36f, 0.5f * kPi) }; };
		const Path run = [](float t) { return Move{ Vec3(0.0f, 300.0f * std::max(t - 0.5f, 0.0f), 0.0f) }; };
		const auto furthest = [&](const Path& a_path, float a_fps, float a_hitchAt) {
			Lock lock = Hanging(30.0f, 24);
			lock.Start(a_path);
			float worst = 0.0f;
			while (lock.time < 2.5f) {
				const float dt = 1.0f / a_fps;
				lock.Frame(a_path, lock.time <= a_hitchAt && lock.time + dt > a_hitchAt ? 0.2f : dt);
				worst = std::max(worst, lock.Offset());
			}
			return worst;
		};
		const float steady = furthest(turn, 60.0f, 9.0f);
		float worst = 0.0f;
		for (const float fps : { 7.0f, 11.0f, 14.0f, 19.0f, 23.0f, 28.0f, 30.0f, 36.0f, 41.0f, 53.0f })
			worst = std::max(worst, furthest(turn, fps, 9.0f));
		Expect("a turn at 7 to 53 fps: swing against 60", worst / steady, 0.0f, 1.25f);
		worst = 0.0f;
		for (const float at : { 0.45f, 0.55f, 0.65f, 0.75f })
			for (const float fps : { 60.0f, 30.0f })
				worst = std::max(worst, furthest(turn, fps, at));
		Expect("a frame of 200 ms in the turn: swing against none", worst / steady, 0.0f, 1.1f);
		Expect("a frame of 200 ms in a run: swing against none", furthest(run, 60.0f, 1.5f) / furthest(run, 60.0f, 9.0f), 0.0f, 1.1f);
	}
	std::printf("%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
