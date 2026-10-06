// Checks CardsToStrands::StrandSimulator, the CPU port of the game's guide strand simulation
// (StrandSim.cs.hlsl, followers as StrandSkin.cs.hlsl), against the shader's NumPy port: it replays
// the head poses and frame times the port recorded for each lock and head motion (still, turn,
// sprint, bow, walk; 30 to 144 fps, uneven frames; wind; an ellipsoid head field) and compares the
// guide as drawn, its simulated points and a follower beside it, frame by frame. Builds on any
// platform with a C++20 compiler:
//
//   python tools/hair_strands_sim_check.py --reference build/sim_reference.bin
//   g++ -std=c++20 -O2 -I src/Features/HairStrands/CardsToStrands
//       tools/hair_cards_to_strands/sim_check.cpp
//       src/Features/HairStrands/CardsToStrands/CardsToStrands.cpp -o build/sim_check
//   (one command)
//   build/sim_check build/sim_reference.bin
//
// The port runs in double precision and the C++ in single, as the shader does, so they part by
// rounding; a case passes while every point stays within kTolerance of the port's. It also prints
// how far each lock's tip lies from where it was styled at the end: with the head still, how far
// a style sags in game. Exit code 1 on failure.

#include "CardsToStrands.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace CardsToStrands;

namespace
{
	constexpr float kTolerance = 0.1f;  // units

	class Reader
	{
	public:
		explicit Reader(const char* a_path) :
			file(a_path, std::ios::binary) {}

		bool Good() const { return file.good(); }
		uint32_t U32()
		{
			uint32_t value = 0;
			file.read(reinterpret_cast<char*>(&value), sizeof(value));
			return value;
		}
		float F32()
		{
			float value = 0.0f;
			file.read(reinterpret_cast<char*>(&value), sizeof(value));
			return value;
		}
		Vec3 V3()
		{
			const float x = F32(), y = F32();
			return { x, y, F32() };
		}
		std::vector<Vec3> Points(uint32_t a_count)
		{
			std::vector<Vec3> points(a_count);
			for (auto& p : points)
				p = V3();
			return points;
		}
		Affine Pose()
		{
			Affine affine;
			for (auto& row : affine.rows)
				for (float& value : row)
					value = F32();
			return affine;
		}
		std::string Text(uint32_t a_length)
		{
			std::string text(a_length, '\0');
			file.read(text.data(), a_length);
			return text;
		}

	private:
		std::ifstream file;
	};

	/** The port's HeadField: an ellipsoid (centre + offset, axes) seen from centre. */
	struct Ellipsoid
	{
		Vec3 axes;
		Vec3 offset;

		float Surface(const Vec3& a_d) const
		{
			const Vec3 o = -offset;
			const auto sq = [](float v) { return v * v; };
			const float a = sq(a_d.x / axes.x) + sq(a_d.y / axes.y) + sq(a_d.z / axes.z);
			const float b = 2.0f * (a_d.x * o.x / sq(axes.x) + a_d.y * o.y / sq(axes.y) + a_d.z * o.z / sq(axes.z));
			const float c = sq(o.x / axes.x) + sq(o.y / axes.y) + sq(o.z / axes.z) - 1.0f;
			return (-b + std::sqrt(b * b - 4.0f * a * c)) / (2.0f * a);
		}
	};

	float Worst(const std::vector<Vec3>& a_a, const std::vector<Vec3>& a_b)
	{
		float worst = 0.0f;
		for (size_t i = 0; i < a_a.size(); ++i)
			worst = std::max(worst, (a_a[i] - a_b[i]).Length());
		return worst;
	}
}

int main(int argc, char** argv)
{
	if (argc != 2) {
		std::fprintf(stderr, "usage: sim_check <reference.bin>  (python tools/hair_strands_sim_check.py --reference <file> writes it)\n");
		return 2;
	}
	Reader in(argv[1]);
	const std::string magic = in.Text(8);
	if (!in.Good() || magic != "HSIMREF1") {
		std::fprintf(stderr, "%s is not a reference file\n", argv[1]);
		return 2;
	}
	const uint32_t cases = in.U32();
	int failures = 0;
	for (uint32_t c = 0; c < cases && in.Good(); ++c) {
		const std::string name = in.Text(in.U32());
		StrandMotion motion;
		motion.vspCoeff = in.F32();
		motion.vspAccelThreshold = in.F32();
		motion.localStiffness = in.F32();
		motion.localIterations = static_cast<uint32_t>(in.F32());
		motion.globalStiffness = in.F32();
		motion.globalRange = in.F32();
		motion.lengthIterations = static_cast<uint32_t>(in.F32());
		motion.damping = in.F32();
		motion.gravity = in.F32();
		motion.tipSeparation = in.F32();
		motion.clampPositionDelta = in.F32();
		motion.windResponse = in.F32();
		const float windSpeed = in.F32();
		HeadShape headShape;
		Ellipsoid ellipsoid;
		const bool haveHead = in.U32() != 0;
		if (haveHead) {
			headShape.centre = in.V3();
			ellipsoid.axes = in.V3();
			ellipsoid.offset = in.V3();
			headShape.surface = [ellipsoid](const Vec3& a_d) { return ellipsoid.Surface(a_d); };
		}
		const uint32_t n = in.U32();
		const std::vector<Vec3> rest = in.Points(n);
		const bool haveFollower = in.U32() != 0;
		const std::vector<Vec3> followerRest = haveFollower ? in.Points(n) : std::vector<Vec3>{};
		Affine previous = in.Pose();
		const uint32_t frames = in.U32();

		StrandSimulator simulator;
		SimClock clock;
		simulator.Reset(rest, n, previous);
		clock.Advance(0.0f);
		float worstDrawn = 0.0f, worstSimulated = 0.0f, worstFollower = 0.0f, worstTip = 0.0f;
		std::vector<Vec3> drawn(n), followed(n), expectedDrawn, expectedSimulated, expectedFollower;
		Vec3 tipOff, expectedTipOff;
		for (uint32_t f = 0; f < frames && in.Good(); ++f) {
			const float dt = in.F32();
			const Affine head = in.Pose();
			expectedDrawn = in.Points(n);
			expectedSimulated = in.Points(n);
			if (haveFollower)
				expectedFollower = in.Points(n);

			simulator.Frame(head, previous, clock.Advance(dt, windSpeed), motion, haveHead ? &headShape : nullptr);
			simulator.Drawn(0, drawn.data());
			const std::vector<Vec3> simulated(simulator.Positions(0), simulator.Positions(0) + n);
			worstDrawn = std::max(worstDrawn, Worst(drawn, expectedDrawn));
			worstSimulated = std::max(worstSimulated, Worst(simulated, expectedSimulated));
			worstTip = std::max(worstTip, (drawn[n - 1] - expectedDrawn[n - 1]).Length());
			if (haveFollower) {
				simulator.Follow(followerRest.data(), 0, head, motion, haveHead ? &headShape : nullptr, followed.data());
				worstFollower = std::max(worstFollower, Worst(followed, expectedFollower));
			}
			tipOff = drawn[n - 1] - head.Apply(rest[n - 1]);
			expectedTipOff = expectedDrawn[n - 1] - head.Apply(rest[n - 1]);
			previous = head;
		}
		const float worst = std::max({ worstDrawn, worstSimulated, worstFollower });
		const bool ok = in.Good() && worst <= kTolerance;
		failures += ok ? 0 : 1;
		std::printf("%s  %s: drawn %.4f, simulated %.4f%s from the port at worst (tip %.4f); tip ends %.2f from its style, %.2f below (port %.2f)\n",
			ok ? "PASS" : "FAIL", name.c_str(), worstDrawn, worstSimulated,
			haveFollower ? (std::string(", follower ") + std::to_string(worstFollower)).c_str() : "", worstTip,
			tipOff.Length(), -tipOff.z, expectedTipOff.Length());
	}
	if (!in.Good()) {
		std::fprintf(stderr, "the reference file ended early\n");
		return 2;
	}
	std::printf("\n%s\n", failures ? (std::to_string(failures) + " failed").c_str() : "all passed");
	return failures ? 1 : 0;
}
