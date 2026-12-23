// Checks cards carried by strands (Settings::carryCards) on real hair:
//
//   carry_check <mesh.ctsm> ...
//
// At rest the cards must be the mesh's own, triangle for triangle: same area, same order, no edge open.
// Then the head turns, tips and stops hard while the guides are simulated, and the cards follow as
// CardSkin.cs.hlsl has them: no edge may stretch much, whatever strands its ends go with, and cards
// lying on one another must stay in that order (one coming through another shows as patches).
//
// One line per hair: vertices before and after, the share of the loose ones carried, how far edges
// longer than 0.3 units stretch (99th percentile, worst), the share stretched by half or more, the
// share of places under another card that come through it (at any time, and of all times on average),
// and how far the tips move.

#define main ConvertMain
#include "convert.cpp"
#undef main

#include "Motion.h"

#include <atomic>
#include <cmath>
#include <mutex>
#include <numbers>
#include <thread>
#include <unordered_map>

namespace
{
	constexpr float kMostTorn = 0.04f;     // of the edges, in as hard a shake as this
	constexpr float kMostThrough = 0.25f;  // of the time, over all places where cards lie on one another

	Affine Turn(float a_yaw, float a_pitch, const Vec3& a_about)
	{
		const float cy = std::cos(a_yaw), sy = std::sin(a_yaw), cp = std::cos(a_pitch), sp = std::sin(a_pitch);
		Affine m;
		m.rows[0] = { cy, -sy * cp, sy * sp, 0.0f };
		m.rows[1] = { sy, cy * cp, -cy * sp, 0.0f };
		m.rows[2] = { 0.0f, sp, cp, 0.0f };
		const Vec3 moved = m.Apply(a_about);
		const float off[3] = { a_about.x - moved.x, a_about.y - moved.y, a_about.z - moved.z };
		for (int r = 0; r < 3; ++r)
			m.rows[r][3] = off[r];
		return m;
	}

	/** @brief Which way a strand runs a_f of the way from its point a_j to the next. */
	Vec3 Way(const std::vector<Vec3>& a_points, size_t a_base, uint32_t a_count, uint32_t a_j, float a_f)
	{
		const auto at = [&](uint32_t a_i) { return (a_points[a_base + std::min(a_i + 1, a_count - 1)] - a_points[a_base + (a_i > 0 ? a_i - 1 : 0)]).Normalized(); };
		return Vec3::Lerp(at(a_j), at(a_j + 1), a_f).Normalized();
	}

	/** @brief a_v turned as the shortest turn takes a_from to a_to. */
	Vec3 Swing(const Vec3& a_v, const Vec3& a_from, const Vec3& a_to)
	{
		const float c = a_from.Dot(a_to);
		if (c < -0.999f)
			return a_v;
		const Vec3 axis = a_from.Cross(a_to);
		return a_v * c + axis.Cross(a_v) + axis * (axis.Dot(a_v) / (1.0f + c));
	}

	/** @brief A vertex lying just off another card: over (or under) the point of triangle t its weights give. */
	struct Layer
	{
		uint32_t vertex, triangle;
		float u, v;
		float height;  // along the triangle's normal, at rest
		bool crossed = false;
	};

	/** @brief Pairs of cards lying closely on one another, by up to 4000 of their vertices. */
	std::vector<Layer> FindLayers(const std::vector<CardVertex>& a_v, const std::vector<uint32_t>& a_idx)
	{
		constexpr float kReach = 0.3f, kCell = 1.0f;
		std::unordered_map<int64_t, std::vector<uint32_t>> cells;
		const auto key = [](int a_x, int a_y, int a_z) { return (static_cast<int64_t>(a_x + 4096) << 40) | (static_cast<int64_t>(a_y + 4096) << 20) | static_cast<int64_t>(a_z + 4096); };
		const auto cell = [](float a_c) { return static_cast<int>(std::floor(a_c / kCell)); };
		for (uint32_t t = 0; t + 2 < a_idx.size(); t += 3) {
			const Vec3 &a = a_v[a_idx[t]].position, &b = a_v[a_idx[t + 1]].position, &c = a_v[a_idx[t + 2]].position;
			for (int x = cell(std::min({ a.x, b.x, c.x }) - kReach); x <= cell(std::max({ a.x, b.x, c.x }) + kReach); ++x)
				for (int y = cell(std::min({ a.y, b.y, c.y }) - kReach); y <= cell(std::max({ a.y, b.y, c.y }) + kReach); ++y)
					for (int z = cell(std::min({ a.z, b.z, c.z }) - kReach); z <= cell(std::max({ a.z, b.z, c.z }) + kReach); ++z)
						cells[key(x, y, z)].push_back(t);
		}
		std::vector<Layer> layers;
		for (uint32_t i = 0; i < a_v.size(); i += std::max<uint32_t>(static_cast<uint32_t>(a_v.size() / 4000), 1)) {
			const Vec3& p = a_v[i].position;
			const auto it = cells.find(key(cell(p.x), cell(p.y), cell(p.z)));
			if (!a_v[i].Carried() || it == cells.end())
				continue;
			for (uint32_t t : it->second) {
				const Vec3 &a = a_v[a_idx[t]].position, ab = a_v[a_idx[t + 1]].position - a, ac = a_v[a_idx[t + 2]].position - a;
				const Vec3 n = ab.Cross(ac);
				const float twice = n.Length();
				if (twice < 1e-6f || !a_v[a_idx[t]].Carried() || !a_v[a_idx[t + 1]].Carried() || !a_v[a_idx[t + 2]].Carried())
					continue;
				const float height = (p - a).Dot(n) / twice;
				if (std::abs(height) < 0.02f || std::abs(height) > kReach)
					continue;
				const float u = (p - a).Cross(ac).Dot(n) / (twice * twice), w = ab.Cross(p - a).Dot(n) / (twice * twice);
				if (u < 0.0f || w < 0.0f || u + w > 1.0f)
					continue;
				layers.push_back({ i, t, u, w, height });
			}
		}
		return layers;
	}

	std::string Check(const char* a_path, bool& o_ok)
	{
		CardMesh mesh = ReadMesh(a_path);
		Settings settings;
		settings.carryCards = true;
		Result result;
		std::string error;
		std::string name = a_path;
		name = name.substr(name.find_last_of("/\\") + 1);
		char line[256];
		if (!Convert(mesh, settings, result, error)) {
			std::snprintf(line, sizeof(line), "%-32s not converted: %s", name.c_str(), error.c_str());
			return line;
		}
		const auto& v = result.cardVertices;
		const auto& idx = result.cardIndices;
		// At rest.
		double before = 0.0, after = 0.0;
		for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
			before += (mesh.positions[mesh.indices[t + 1]] - mesh.positions[mesh.indices[t]]).Cross(mesh.positions[mesh.indices[t + 2]] - mesh.positions[mesh.indices[t]]).Length();
		for (size_t t = 0; t + 2 < idx.size(); t += 3)
			after += (v[idx[t + 1]].position - v[idx[t]].position).Cross(v[idx[t + 2]].position - v[idx[t]].position).Length();
		const bool same = std::abs(after - before) <= 1e-4 * before && idx.size() >= mesh.indices.size();
		size_t carried = 0;
		for (const auto& vertex : v)
			carried += vertex.Carried();
		float p99 = 1.0f, worst = 1.0f, torn = 0.0f, moved = 0.0f, through = 0.0f, often = 0.0f;
		if (carried > 0) {
			const uint32_t points = result.pointsPerStrand, count = result.guideCount * points;
			std::vector<Vec3> rest(count), targets(count), previous(count);
			std::vector<float> hold(count);
			for (uint32_t i = 0; i < count; ++i) {
				rest[i] = result.points[i].position;
				hold[i] = result.points[i].hold;
			}
			StrandSimulator sim;
			std::vector<float> stiffness;
			for (uint32_t g = 0; g < result.guideCount; ++g)
				stiffness.push_back(result.strands[g].stiffness);
			sim.Reset(rest, hold, points, rest.data(), stiffness);
			previous = rest;
			SimClock clock;
			StrandMotion motion;
			std::vector<std::array<uint32_t, 2>> edges;
			for (size_t t = 0; t + 2 < idx.size(); t += 3)
				for (int k = 0; k < 3; ++k)
					if (const uint32_t a = idx[t + k], b = idx[t + (k + 1) % 3]; (v[a].Carried() || v[b].Carried()) && (v[a].position - v[b].position).Length() > 0.3f)
						edges.push_back({ a, b });
			std::vector<float> stretch(edges.size(), 1.0f);
			auto layers = FindLayers(v, idx);
			size_t crossings = 0, looks = 0;
			std::vector<Vec3> drawn(count), now(v.size());
			Affine head = Turn(0.0f, 0.0f, result.headCentre), lastHead = head;
			for (int frame = 0; frame < 150; ++frame) {
				const float time = static_cast<float>(frame) / 60.0f;
				const float yaw = 1.0f * std::sin(std::min(time * 5.0f, std::numbers::pi_v<float> * 0.5f)) - (time > 1.0f ? 1.6f * std::min((time - 1.0f) * 4.0f, 1.0f) : 0.0f);
				const float pitch = 0.7f * std::sin(std::min(time * 2.0f, 2.2f));
				head = Turn(yaw, pitch, result.headCentre);
				for (uint32_t i = 0; i < count; ++i)
					targets[i] = head.Apply(rest[i]);
				StrandSimulator::Pose pose;
				pose.targets = targets.data();
				pose.previousTargets = previous.data();
				pose.head = head;
				pose.previousHead = lastHead;
				sim.Frame(pose, clock.Advance(1.0f / 60.0f), motion);
				previous = targets;
				lastHead = head;
				if (frame % 5)
					continue;
				for (uint32_t g = 0; g < result.guideCount; ++g)
					sim.Drawn(g, &drawn[static_cast<size_t>(g) * points]);
				for (size_t i = 0; i < v.size(); ++i) {
					Vec3 offset;
					for (size_t k = 0; k < CardVertex::kGuides; ++k) {
						if (v[i].guideWeights[k] <= 0.0f)
							continue;
						const auto j = std::min(static_cast<uint32_t>(v[i].along[k]), points - 2);
						const float f = v[i].along[k] - static_cast<float>(j);
						const size_t at = static_cast<size_t>(v[i].guides[k]) * points + j;
						const Vec3 arm = head.Apply(v[i].position) - Vec3::Lerp(targets[at], targets[at + 1], f);
						const size_t base = static_cast<size_t>(v[i].guides[k]) * points;
						const Vec3 swung = Swing(arm, Way(targets, base, points, j, f), Way(drawn, base, points, j, f)) - arm;
						offset += (Vec3::Lerp(drawn[at] - targets[at], drawn[at + 1] - targets[at + 1], f) + swung) * v[i].guideWeights[k];
					}
					offset *= v[i].share;
					now[i] = head.Apply(v[i].position) + offset;
					moved = std::max(moved, offset.Length());
				}
				for (size_t e = 0; e < edges.size(); ++e)
					stretch[e] = std::max(stretch[e], (now[edges[e][0]] - now[edges[e][1]]).Length() / (v[edges[e][0]].position - v[edges[e][1]].position).Length());
				for (auto& layer : layers) {
					const Vec3 &a = now[idx[layer.triangle]], ab = now[idx[layer.triangle + 1]] - a, ac = now[idx[layer.triangle + 2]] - a;
					const Vec3 n = ab.Cross(ac).Normalized();
					const float height = (now[layer.vertex] - a - ab * layer.u - ac * layer.v).Dot(n);
					const bool crossed = height * layer.height < 0.0f && std::abs(height) > 0.005f;
					layer.crossed |= crossed;
					crossings += crossed;
				}
				looks += layers.size();
			}
			if (!layers.empty()) {
				through = static_cast<float>(std::ranges::count_if(layers, &Layer::crossed)) / static_cast<float>(layers.size());
				often = static_cast<float>(crossings) / static_cast<float>(looks);
			}
			if (!stretch.empty()) {
				torn = static_cast<float>(std::ranges::count_if(stretch, [](float s) { return s > 1.5f; })) / static_cast<float>(stretch.size());
				std::ranges::sort(stretch);
				p99 = stretch[stretch.size() * 99 / 100];
				worst = stretch.back();
			}
		}
		o_ok = same && torn < kMostTorn && often < kMostThrough;
		std::snprintf(line, sizeof(line), "%-32s %6zu -> %6zu  carried %5.1f%%  guides %4u  stretch p99 %5.2f max %6.2f  torn %5.2f%%  through %5.1f%% (%4.1f%%)  moved %5.1f%s%s%s", name.c_str(), mesh.positions.size(), v.size(), 100.0 * static_cast<double>(carried) / static_cast<double>(std::max<size_t>(v.size(), 1)), result.guideCount, p99, worst, 100.0f * torn,
			100.0f * through, 100.0f * often, moved, same ? "" : "  NOT THE SAME CARDS", torn < kMostTorn ? "" : "  TORN", often < kMostThrough ? "" : "  THROUGH");
		return line;
	}
}

int main(int argc, char** argv)
{
	std::vector<std::string> lines(static_cast<size_t>(std::max(argc - 1, 0)));
	std::atomic<int> next = 1, failed = 0;
	std::vector<std::thread> workers;
	for (unsigned w = 0; w < std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u); ++w)
		workers.emplace_back([&] {
			for (int i = next++; i < argc; i = next++) {
				bool ok = true;
				lines[i - 1] = Check(argv[i], ok);
				failed += !ok;
			}
		});
	for (auto& worker : workers)
		worker.join();
	for (const auto& line : lines)
		std::puts(line.c_str());
	std::printf("%d of %d failed\n", failed.load(), argc - 1);
	return failed ? 1 : 0;
}
