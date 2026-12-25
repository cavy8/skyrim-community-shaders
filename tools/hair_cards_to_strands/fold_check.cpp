// Finds hair that folds up on itself or flies up when its wearer turns: guides (StrandSimulator), what follows them
// (the cards, and the strands that take their place in motion) and hanging braids (ChainSimulator) of real hair, over a
// body, in a quarter turn on the spot at the speed the game turns.
//
//   fold_check [--guides] [--snap] [--fps N] [--hitch] [--list files.txt] [mesh.ctsm ...]
//
// A list holds a file per line, or name|file. Each hair is converted twice, as the game's Strands look does: into cards
// carried by guides (Settings::carryCards) and into strands grown under them, and simulated with the default style.
// --snap: before it turns, the wearer is turned the other way about from one frame to the next, as when a script places it.
// --fps N: at so many frames a second, 60 if not given. --hitch: with a frame of 200 ms in the middle of the turn.
//
// Folded is how much more the hair turns over 6 units of its length (12 of a braid's) than it does as styled: long
// hair thrown about trails in an arc, and a fold past a right angle there is a hook. Risen is how far a point of a
// guide comes above its styled place, as a share of its length. Strayed is how far, in units, a guide's point gets from where the
// guides styled beside it went (the median of them): a lock that leaves the hair about it. Torn are the cards' edges drawn out of shape. One line
// per hair: for the cards and the strands, the share of guides that fold, their 99th percentile and highest rise, and the same
// of what follows them; for the braids the sharpest. --guides lists what folds or strays.
//
// Build (from a Visual Studio developer shell):
//   cl /std:c++latest /O2 /EHsc /I src/Features/HairStrands/CardsToStrands tools/hair_cards_to_strands/fold_check.cpp
//       src/Features/HairStrands/CardsToStrands/CardsToStrands.cpp src/Features/HairStrands/CardsToStrands/Groom.cpp
//       src/Features/HairStrands/CardsToStrands/Motion.cpp

#define main ConvertMain
#include "convert.cpp"
#undef main

#include "Motion.h"

#include <array>
#include <atomic>
#include <cmath>
#include <numbers>
#include <string>
#include <thread>

namespace
{
	constexpr float kPi = std::numbers::pi_v<float>;
	constexpr float kHook = 90.0f;                   // degrees
	constexpr float kStrandArc = 6.0f;               // units along a strand,
	constexpr float kBraidArc = 12.0f;               // and along a braid
	constexpr float kTurnSpeed = 4.36f;              // radians/s: 250 degrees
	constexpr float kMoveSpeed = 60.0f;              // units/s, sideways
	constexpr float kStand = 0.5f, kWatched = 2.5f;  // seconds: standing before the turn, and in all
	constexpr float kHitch = 0.2f;                   // seconds: a long frame,
	constexpr float kHitchAt = 0.65f;                // which begins here
	constexpr uint32_t kMostStrands = 1500;          // looked at

	constexpr float kBeside = 2.0f;       // units: guides' points styled so near each other should go together,
	constexpr uint32_t kMostBeside = 7;   // so many of them, the nearest, looked at
	constexpr uint32_t kLeastBeside = 3;  // and none stray where there are fewer
	constexpr float kStrayed = 5.0f;      // units
	constexpr float kTorn = 1.6f;         // times its length: an edge of a card pulled out of shape

	bool snap = false;
	bool hitch = false;
	float frameTime = 1.0f / 60.0f;

	Affine Yaw(float a_yaw, const Vec3& a_about, const Vec3& a_move)
	{
		const float c = std::cos(a_yaw), s = std::sin(a_yaw);
		Affine m;
		m.rows[0] = { c, -s, 0.0f, a_about.x - c * a_about.x + s * a_about.y + a_move.x };
		m.rows[1] = { s, c, 0.0f, a_about.y - s * a_about.x - c * a_about.y + a_move.y };
		m.rows[2] = { 0.0f, 0.0f, 1.0f, a_move.z };
		return m;
	}

	// How much more a curve turns between any two of its segments up to a_arc apart than as styled, degrees.
	float Fold(const Vec3* a_now, const Vec3* a_rest, uint32_t a_count, uint32_t a_first, float a_arc)
	{
		float worst = 0.0f;
		for (uint32_t i = a_first; i + 1 < a_count; ++i) {
			float arc = 0.0f;
			const Vec3 now = (a_now[i + 1] - a_now[i]).Normalized(), rest = (a_rest[i + 1] - a_rest[i]).Normalized();
			for (uint32_t j = i + 1; j + 1 < a_count; ++j) {
				arc += 0.5f * ((a_rest[j] - a_rest[j - 1]).Length() + (a_rest[j + 1] - a_rest[j]).Length());
				if (arc > a_arc && j > i + 1)
					break;
				const auto angle = [](const Vec3& a_a, const Vec3& a_b) { return std::acos(std::clamp(a_a.Dot(a_b), -1.0f, 1.0f)) * 180.0f / kPi; };
				worst = std::max(worst, angle(now, (a_now[j + 1] - a_now[j]).Normalized()) - angle(rest, (a_rest[j + 1] - a_rest[j]).Normalized()));
			}
		}
		return worst;
	}

	/** What a guide's point does to what hangs on it: HairStrandsSkin::MakeJoint. */
	struct Turn
	{
		Vec3 x, y, z;  // where the axes go

		Vec3 operator()(const Vec3& a_v) const { return x * a_v.x + y * a_v.y + z * a_v.z; }
		/** @brief This turn, then the least that takes where it points unit vector a_rest to a_now. */
		Turn On(const Vec3& a_rest, const Vec3& a_now) const
		{
			const Vec3 from = (*this)(a_rest), axis = from.Cross(a_now);
			const float c = from.Dot(a_now), k = 1.0f / std::max(1.0f + c, 1e-4f);
			const auto turned = [&](const Vec3& a_v) { return a_v * c + axis.Cross(a_v) + axis * (axis.Dot(a_v) * k); };
			return { turned(x), turned(y), turned(z) };
		}
	};

	/** Down the cards, from vertex to vertex the way the hair runs: lines at least kStrandArc long. */
	std::vector<std::vector<uint32_t>> Runs(const Result& a_result)
	{
		const auto& cards = a_result.cardVertices;
		std::vector<uint32_t> next(cards.size(), UINT32_MAX);
		std::vector<float> best(cards.size(), 0.7f);
		std::vector<uint8_t> led(cards.size(), 0);
		for (size_t t = 0; t + 2 < a_result.cardIndices.size(); t += 3)
			for (int k = 0; k < 6; ++k) {
				const uint32_t a = a_result.cardIndices[t + k % 3], b = a_result.cardIndices[t + (k + (k < 3 ? 1 : 2)) % 3];
				if (const Vec3 d = cards[b].position - cards[a].position; d.Length() > 0.2f && d.Normalized().Dot(cards[a].flow) > best[a]) {
					best[a] = d.Normalized().Dot(cards[a].flow);
					next[a] = b;
				}
			}
		for (const uint32_t n : next)
			if (n != UINT32_MAX)
				led[n] = 1;
		std::vector<std::vector<uint32_t>> runs;
		for (uint32_t v = 0; v < cards.size(); ++v) {
			if (led[v] || !cards[v].Carried())
				continue;
			std::vector<uint32_t> run;
			float length = 0.0f;
			for (uint32_t at = v; at != UINT32_MAX && run.size() < 64; at = next[at]) {
				length += run.empty() ? 0.0f : (cards[at].position - cards[run.back()].position).Length();
				run.push_back(at);
			}
			if (length >= kStrandArc)
				runs.push_back(std::move(run));
		}
		return runs;
	}

	struct Found
	{
		std::vector<float> folds, rises, strays;  // of each guide or braid, the worst at any time
		float Worst() const { return folds.empty() ? 0.0f : std::ranges::max(folds); }
		float Rise() const { return rises.empty() ? 0.0f : std::ranges::max(rises); }
		float Hooked() const
		{
			return folds.empty() ? 0.0f : 100.0f * static_cast<float>(std::ranges::count_if(folds, [](float a_f) { return a_f > kHook; })) / static_cast<float>(folds.size());
		}
		float Strayed() const
		{
			return strays.empty() ? 0.0f : 100.0f * static_cast<float>(std::ranges::count_if(strays, [](float a_s) { return a_s > kStrayed; })) / static_cast<float>(strays.size());
		}
		float Percentile(float a_share) const
		{
			if (folds.empty())
				return 0.0f;
			auto sorted = folds;
			std::ranges::sort(sorted);
			return sorted[static_cast<size_t>(a_share * static_cast<float>(sorted.size() - 1))];
		}
	};

	/** The points of other guides styled nearest each guide's point. */
	std::vector<std::vector<uint32_t>> Beside(const std::vector<Vec3>& a_rest, uint32_t a_points)
	{
		std::vector<std::vector<uint32_t>> beside(a_rest.size());
		std::vector<std::pair<float, uint32_t>> found;
		for (uint32_t i = 0; i < a_rest.size(); ++i) {
			if (i % a_points < 2)
				continue;
			found.clear();
			for (uint32_t g = 0; g < a_rest.size() / a_points; ++g) {
				std::pair<float, uint32_t> nearest{ kBeside, UINT32_MAX };
				for (uint32_t j = g * a_points + 1; j < (g + 1) * a_points && g != i / a_points; ++j)
					nearest = std::min(nearest, { (a_rest[j] - a_rest[i]).Length(), j });
				if (nearest.second != UINT32_MAX)
					found.push_back(nearest);
			}
			std::ranges::sort(found);
			for (size_t k = 0; k < found.size() && k < kMostBeside; ++k)
				beside[i].push_back(found[k].second);
		}
		return beside;
	}

	/** The body as its bones' capsules have it (StrandRenderer::UpdateColliders), about the bind pose's skull. */
	std::vector<Capsule> Body(const Vec3& a_skull)
	{
		const auto at = [&](float a_x, float a_y, float a_z) { return a_skull + Vec3(a_x, a_y, a_z); };
		return {
			{ at(0, -2, -13), at(0, 0, -5), 3.0f }, { at(0, -1, -30), at(0, -2, -13), 5.5f }, { at(0, 1, -42), at(0, -1, -30), 6.5f },
			{ at(-2, -2, -15), at(-12, -3, -16), 3.5f }, { at(2, -2, -15), at(12, -3, -16), 3.5f },
			{ at(-12, -3, -16), at(-18, -2, -32), 3.0f }, { at(12, -3, -16), at(18, -2, -32), 3.0f }
		};
	}

	/** Where the head is so many seconds in: standing, then turning. */
	Affine HeadAt(float a_time)
	{
		const float time = a_time - kStand, angle = std::clamp(time * kTurnSpeed, 0.0f, 0.5f * kPi);
		return Yaw(snap && time < 0.0f ? 0.5f * kPi : angle, Vec3(0.0f, 0.0f, 0.0f), Vec3(kMoveSpeed * angle / kTurnSpeed, 0.0f, 0.0f));
	}

	/** What became of one conversion of a hair in the turn. */
	struct Outcome
	{
		uint32_t guideCount = 0;
		uint32_t guidePoints = 0;
		Found guides, followers, braids;
		float torn = 0.0f;  // percent of the cards' edges
		std::string list;   // of what folds

		bool Folds() const { return guides.Percentile(0.99f) > kHook || followers.Percentile(0.99f) > kHook || braids.Worst() > kHook; }
	};

	Outcome Turned(const Result& a_result, bool a_each)
	{
		Outcome out;
		char line[512];
		// The guides, as StrandAssetData::BindGuides makes them.
		const uint32_t n = a_result.pointsPerStrand, guides = a_result.guideCount;
		std::vector<float> lengths, stiffness;
		for (uint32_t g = 0; g < guides; ++g) {
			lengths.push_back(a_result.strands[g].length);
			stiffness.push_back(a_result.strands[g].stiffness);
		}
		auto sorted = lengths;
		std::ranges::sort(sorted);
		const uint32_t m = guides ? GuideSampling::Points(sorted[guides * 9 / 10]) : 0;
		std::vector<Vec3> rest(static_cast<size_t>(guides) * m), own(n);
		std::vector<float> hold(rest.size()), held(n);
		for (uint32_t g = 0; g < guides; ++g) {
			for (uint32_t i = 0; i < n; ++i) {
				own[i] = a_result.points[g * n + i].position;
				held[i] = a_result.points[g * n + i].hold;
			}
			GuideSampling::Sample(own.data(), held.data(), n, m, &rest[g * m], &hold[g * m]);
		}
		out.guideCount = guides;
		out.guidePoints = m;

		// The cards: their edges longer than a seam, and the lines down them.
		const auto& cards = a_result.cardVertices;
		std::vector<std::pair<uint32_t, uint32_t>> edges;
		for (size_t t = 0; t + 2 < a_result.cardIndices.size(); t += 3)
			for (int k = 0; k < 3; ++k)
				if (const uint32_t a = a_result.cardIndices[t + k], b = a_result.cardIndices[t + (k + 1) % 3]; a < b && (cards[a].Carried() || cards[b].Carried()) && (cards[a].position - cards[b].position).Length() > 0.3f)
					edges.push_back({ a, b });
		std::vector<float> stretch(edges.size());
		const auto runs = Runs(a_result);
		std::vector<Vec3> placed(cards.size()), offsets(rest.size()), now, styledRun;
		std::vector<Turn> turns(rest.size());

		// Some of the strands that follow the guides.
		std::vector<uint32_t> strands;
		std::vector<float> strandHold;
		if (cards.empty() || a_result.StrandCount() > guides)
			for (uint32_t s = guides; s < a_result.StrandCount(); s += std::max(1u, (a_result.StrandCount() - guides) / kMostStrands))
				strands.push_back(s);
		std::vector<Vec3> strandRest(n), strandTarget(n), strandNow(n);
		strandHold.resize(n);

		const auto styled = Body(a_result.headCentre);
		const auto& scalp = a_result.scalp;
		const HeadShape head{ scalp.centre, [&scalp](const Vec3& a_d) { return a_d.z < -0.2f ? 0.0f : scalp.Radius(a_d); } };
		StrandSimulator sim;
		std::vector<Vec3> targets(rest.size()), previous, drawn(m);
		std::vector<ChainSimulator> chains(a_result.chains.size());
		Affine pose = HeadAt(0.0f), last = pose;
		std::vector<Capsule> body(styled.size()), lastBody;
		const auto stand = [&] {
			for (size_t c = 0; c < body.size(); ++c)
				body[c] = { pose.Apply(styled[c].a), pose.Apply(styled[c].b), styled[c].radius };
			for (size_t i = 0; i < rest.size(); ++i)
				targets[i] = pose.Apply(rest[i]);
		};
		stand();
		lastBody = body;
		previous = targets;
		if (guides)
			sim.Reset(rest, hold, m, targets.data(), stiffness);
		for (size_t c = 0; c < chains.size(); ++c)
			chains[c].Reset(a_result.chains[c], pose);
		out.guides = { std::vector<float>(guides), std::vector<float>(guides), std::vector<float>(guides) };
		const auto beside = Beside(rest, std::max(m, 1u));
		out.braids = { std::vector<float>(chains.size()), std::vector<float>(chains.size()), {} };
		out.followers.folds.resize(runs.size() + strands.size());

		SimClock clock;
		const StrandMotion motion;
		const ChainSettings braidMotion;
		for (float time = 0.0f; time < kWatched;) {
			const float length = hitch && time <= kHitchAt && time + frameTime > kHitchAt ? kHitch : frameTime;
			time += length;
			pose = HeadAt(time);
			stand();
			const SimFrame step = clock.Advance(length);
			StrandSimulator::Pose p;
			p.targets = targets.data();
			p.previousTargets = previous.data();
			p.head = pose;
			p.previousHead = last;
			p.headShape = &head;
			p.capsules = body.data();
			p.previousCapsules = lastBody.data();
			p.capsuleCount = static_cast<uint32_t>(body.size());
			if (guides)
				sim.Frame(p, step, motion);
			for (uint32_t g = 0; g < guides; ++g) {
				sim.Drawn(g, drawn.data());
				out.guides.folds[g] = std::max(out.guides.folds[g], Fold(drawn.data(), &targets[g * m], m, 1, kStrandArc));
				Turn turn{ Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f) };
				for (uint32_t i = 0; i < m; ++i) {
					if (i >= 2)
						out.guides.rises[g] = std::max(out.guides.rises[g], (drawn[i].z - targets[g * m + i].z) / std::max(lengths[g], 1.0f));
					const uint32_t a = i ? i - 1 : 0, b = std::min(i + 1, m - 1);
					turn = turn.On((targets[g * m + b] - targets[g * m + a]).Normalized(), (drawn[b] - drawn[a]).Normalized());
					turns[g * m + i] = turn;
					offsets[g * m + i] = drawn[i] - targets[g * m + i];
				}
			}
			for (uint32_t i = 0; i < offsets.size(); ++i) {
				if (beside[i].size() < kLeastBeside)
					continue;
				const auto median = [&](float Vec3::* a_axis) {
					std::array<float, kMostBeside> values;
					for (size_t k = 0; k < beside[i].size(); ++k)
						values[k] = offsets[beside[i][k]].*a_axis;
					std::sort(values.begin(), values.begin() + beside[i].size());
					return values[beside[i].size() / 2];
				};
				float& stray = out.guides.strays[i / m];
				stray = std::max(stray, (offsets[i] - Vec3(median(&Vec3::x), median(&Vec3::y), median(&Vec3::z))).Length());
			}
			for (size_t c = 0; c < chains.size(); ++c) {
				const auto& chain = a_result.chains[c];
				// As StrandRenderer::WriteChains steps them.
				for (uint32_t s = 0; s < step.steps; ++s) {
					const float f = std::clamp(step.firstStep + static_cast<float>(s) * step.stepFraction, 0.0f, 1.0f);
					const Vec3 late = chains[c].Joints()[0] - Vec3::Lerp(last.Apply(chain.joints[0]), pose.Apply(chain.joints[0]), f - step.stepFraction);
					auto after = body, before = body;
					for (size_t b = 0; b < body.size(); ++b) {
						const float start = f - step.stepFraction;
						after[b] = { Vec3::Lerp(lastBody[b].a, body[b].a, f), Vec3::Lerp(lastBody[b].b, body[b].b, f), body[b].radius };
						before[b] = { Vec3::Lerp(lastBody[b].a, body[b].a, start) + late, Vec3::Lerp(lastBody[b].b, body[b].b, start) + late, body[b].radius };
					}
					chains[c].Step(chain, Blend(last, pose, chain.joints[0], f), SimClock::kStepTime, braidMotion, after.data(), after.size(), before.data(), {}, 0.0f, step.skipped);
				}
				std::vector<Vec3> place;
				for (const auto& joint : chain.joints)
					place.push_back(pose.Apply(joint));
				const auto& joints = chains[c].Joints();
				out.braids.folds[c] = std::max(out.braids.folds[c], Fold(joints.data(), place.data(), static_cast<uint32_t>(joints.size()), 0, kBraidArc));
			}

			// The cards go with the guides, as CardSkin.cs.hlsl has it.
			for (size_t c = 0; c < cards.size() && guides; ++c) {
				const auto& v = cards[c];
				placed[c] = pose.Apply(v.position);
				Vec3 move;
				float total = 0.0f;
				for (size_t k = 0; k < CardVertex::kGuides && v.guideWeights[k] > 0.0f; ++k) {
					const float along = GuideSampling::Index(v.along[k] / static_cast<float>(n - 1), m);
					const uint32_t j = std::min(static_cast<uint32_t>(along), m - 2);
					for (uint32_t e = 0; e < 2; ++e) {
						const uint32_t i = v.guides[k] * m + j + e;
						const float weight = v.guideWeights[k] * (e ? along - static_cast<float>(j) : 1.0f - along + static_cast<float>(j));
						const Vec3 arm = pose.ApplyLinear(v.position - rest[i]);
						move += (offsets[i] + turns[i](arm) - arm) * weight;
						total += weight;
					}
				}
				if (total > 0.0f)
					placed[c] += move * (v.share / total);
			}
			for (size_t e = 0; e < edges.size(); ++e) {
				const auto& [a, b] = edges[e];
				stretch[e] = std::max(stretch[e], (placed[a] - placed[b]).Length() / (cards[a].position - cards[b].position).Length());
			}
			for (size_t c = 0; c < runs.size(); ++c) {
				now.clear();
				styledRun.clear();
				for (const uint32_t v : runs[c]) {
					now.push_back(placed[v]);
					styledRun.push_back(cards[v].position);
				}
				out.followers.folds[c] = std::max(out.followers.folds[c], Fold(now.data(), styledRun.data(), static_cast<uint32_t>(now.size()), 0, kStrandArc));
			}
			for (size_t k = 0; k < strands.size() && guides; ++k) {
				const Strand& strand = a_result.strands[strands[k]];
				StrandSimulator::Follower follower;
				for (uint32_t i = 0; i < n; ++i) {
					const auto& point = a_result.points[static_cast<size_t>(strands[k]) * n + i];
					strandRest[i] = point.position;
					strandTarget[i] = pose.Apply(point.position);
					strandHold[i] = point.hold;
				}
				follower.points = n;
				follower.rest = strandRest.data();
				follower.targets = strandTarget.data();
				follower.hold = strandHold.data();
				follower.guides = { strand.guide, strand.nearGuides[0], strand.nearGuides[1] };
				follower.weights = { 1.0f - strand.nearWeights[0] - strand.nearWeights[1], strand.nearWeights[0], strand.nearWeights[1] };
				for (size_t g = 0; g < 3; ++g)
					follower.guideLengths[g] = lengths[follower.guides[g]];
				sim.Follow(follower, p, strandNow.data());
				float& fold = out.followers.folds[runs.size() + k];
				fold = std::max(fold, Fold(strandNow.data(), strandTarget.data(), n, 1, kStrandArc));
			}
			previous = targets;
			last = pose;
			lastBody = body;
		}

		if (!edges.empty())
			out.torn = 100.0f * static_cast<float>(std::ranges::count_if(stretch, [](float a_s) { return a_s > kTorn; })) / static_cast<float>(edges.size());
		for (uint32_t g = 0; g < guides && a_each; ++g)
			if (out.guides.folds[g] > kHook || out.guides.strays[g] > kStrayed) {
				const Vec3 &from = rest[g * m], &to = rest[g * m + m - 1];
				std::snprintf(line, sizeof(line), "\n    guide %u from (%.1f %.1f %.1f) to (%.1f %.1f %.1f): %.1f units long, stiffness %.2f, folded %.0f, risen %.2f, strayed %.1f", g, from.x, from.y, from.z, to.x, to.y, to.z, lengths[g],
					stiffness[g], out.guides.folds[g], out.guides.rises[g], out.guides.strays[g]);
				out.list += line;
			}
		for (size_t c = 0; c < runs.size() + strands.size() && a_each; ++c)
			if (out.followers.folds[c] > kHook) {
				const bool card = c < runs.size();
				const uint32_t strand = card ? 0 : strands[c - runs.size()], guide = card ? cards[runs[c].back()].guides[0] : a_result.strands[strand].guide;
				const Vec3 from = card ? cards[runs[c].front()].position : a_result.points[static_cast<size_t>(strand) * n].position;
				const Vec3 to = card ? cards[runs[c].back()].position : a_result.points[static_cast<size_t>(strand) * n + n - 1].position;
				std::snprintf(line, sizeof(line), "\n    %s from (%.1f %.1f %.1f) to (%.1f %.1f %.1f) on guide %u: folded %.0f", card ? "cards" : "strand", from.x, from.y, from.z, to.x, to.y, to.z, guide, out.followers.folds[c]);
				out.list += line;
			}
		return out;
	}

	std::string Check(const std::string& a_name, const std::string& a_path, bool a_each, bool& o_fails)
	{
		CardMesh mesh = ReadMesh(a_path.c_str());
		Settings settings;
		Result result;
		std::string text(std::max<size_t>(24, a_name.size()), ' '), error;
		std::ranges::copy(a_name, text.begin());
		std::string list;
		char line[512];
		for (const bool carry : { true, false }) {
			settings.carryCards = carry;
			if (!Convert(mesh, settings, result, error)) {
				text += std::string(carry ? " no cards: " : " no strands: ") + error;
				continue;
			}
			const Outcome turned = Turned(result, a_each);
			std::snprintf(line, sizeof(line), " %s: guides %4u of %2u points, fold %5.1f%%, 99th %4.0f, rise %4.2f, strayed %4.1f%%, following fold %5.1f%%, 99th %4.0f", carry ? "cards" : " | strands", turned.guideCount, turned.guidePoints, turned.guides.Hooked(),
				turned.guides.Percentile(0.99f), turned.guides.Rise(), turned.guides.Strayed(), turned.followers.Hooked(), turned.followers.Percentile(0.99f));
			text += line;
			if (carry) {
				std::snprintf(line, sizeof(line), ", torn %4.1f%%", turned.torn);
				text += line;
			}
			if (!result.chains.empty()) {
				std::snprintf(line, sizeof(line), ", %zu braids %4.0f", result.chains.size(), turned.braids.Worst());
				text += line;
			}
			o_fails |= turned.Folds();
			list += turned.list;
		}
		return text + (o_fails ? "  FOLDS" : "") + list;
	}
}

int main(int argc, char** argv)
{
	std::vector<std::string> files;
	bool each = false;
	for (int i = 1; i < argc; ++i) {
		const std::string key = argv[i];
		if (key == "--guides") {
			each = true;
		} else if (key == "--snap") {
			snap = true;
		} else if (key == "--hitch") {
			hitch = true;
		} else if (key == "--fps" && i + 1 < argc) {
			frameTime = 1.0f / std::max(std::stof(argv[++i]), 1.0f);
		} else if (key == "--list" && i + 1 < argc) {
			std::ifstream in(argv[++i]);
			for (std::string file; std::getline(in, file);)
				if (!file.empty())
					files.push_back(file);
		} else {
			files.push_back(key);
		}
	}
	std::vector<std::string> lines(files.size());
	std::atomic<size_t> next{ 0 };
	std::atomic<int> failures{ 0 };
	std::vector<std::thread> threads;
	for (unsigned t = 0; t < std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u); ++t) {
		threads.emplace_back([&] {
			for (size_t i; (i = next++) < files.size();) {
				const size_t bar = files[i].find('|');
				const std::string path = bar == std::string::npos ? files[i] : files[i].substr(bar + 1);
				std::string name = bar == std::string::npos ? path.substr(path.find_last_of("/\\") + 1) : files[i].substr(0, bar);
				bool fails = false;
				try {
					lines[i] = Check(name, path, each, fails);
				} catch (const std::exception& e) {
					lines[i] = name + ": " + e.what();
				}
				failures += fails;
			}
		});
	}
	for (auto& thread : threads)
		thread.join();
	for (const auto& line : lines)
		std::puts(line.c_str());
	std::printf("%d of %zu fold\n", failures.load(), files.size());
	return failures ? 1 : 0;
}
