// Checks CardsToStrands::Grower, hair grown from guides as one field over a surface, and
// MakeGuides, guides made from card guides. Builds on any platform with a C++20 compiler:
//
//   g++ -std=c++20 -O2 -I src/Features/HairStrands/CardsToStrands
//       tools/hair_cards_to_strands/groom_check.cpp
//       src/Features/HairStrands/CardsToStrands/CardsToStrands.cpp
//       src/Features/HairStrands/CardsToStrands/Groom.cpp -o build/groom_check
//   (one command)
//
//   groom_check [mesh.ctsm [groom.density=60]]
//
// Checks scalp density, deterministic single-guide assignment, exact guide paths, partings,
// same-owner clumping, independence from neighboring guide edits and legacy card attraction,
// source support, phase alignment, MakeGuides and growth time. Optional .ctsm input times
// conversion and regrowth. Exit code 1 on failure.

#include "CardsToStrands.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using namespace CardsToStrands;

namespace
{
	constexpr float kRadius = 9.0f;
	constexpr float kPi = 3.14159265358979f;
	int failures = 0;

	void Expect(bool a_ok, const char* a_what, double a_value = 0.0)
	{
		std::printf("  %s %s (%.4g)\n", a_ok ? "ok  " : "FAIL", a_what, a_value);
		if (!a_ok)
			++failures;
	}

	HeadShape Sphere()
	{
		return { Vec3(), [](const Vec3&) { return kRadius; } };
	}

	Vec3 OnSphere(float a_azimuth, float a_elevation)
	{
		return Vec3(std::cos(a_elevation) * std::cos(a_azimuth), std::cos(a_elevation) * std::sin(a_azimuth), std::sin(a_elevation)) * kRadius;
	}

	/** A guide from a root on the sphere: out a little, then along a_way (in the tangent plane), then hanging down. */
	Guide MakeGuide(const Vec3& a_root, const Vec3& a_way, float a_length, uint32_t a_points = 16, float a_lift = 0.3f)
	{
		Guide g;
		const Vec3 n = a_root.Normalized();
		Vec3 way = a_way - n * a_way.Dot(n);
		way.Normalize();
		const Vec3 across = n.Cross(way).Normalized();
		Vec3 p = a_root;
		const float step = a_length / static_cast<float>(a_points - 1);
		for (uint32_t k = 0; k < a_points; ++k) {
			// Lifting off, then along the way, turning down as it goes.
			const float t = static_cast<float>(k) / static_cast<float>(a_points - 1);
			Vec3 d = way * (1.0f - t) + Vec3(0.0f, 0.0f, -1.0f) * t + n * a_lift;
			d.Normalize();
			StrandPoint point;
			point.position = p;
			// A card's: square to the hair and to across it, facing out.
			point.normal = d.Cross(across).Normalized();
			if (point.normal.Dot(n) < 0.0f)
				point.normal = -point.normal;
			point.uv = Vec2(0.5f, t);
			point.weights = { 1.0f, 0.0f, 0.0f, 0.0f };
			point.t = t;
			g.points.push_back(point);
			p += d * step;
		}
		return g;
	}

	/** Guides over the top of the sphere (elevation above a_minElevation), a_spacing apart, combed back (-y). */
	std::vector<Guide> Cap(float a_spacing, float a_minElevation, float a_length)
	{
		std::vector<Guide> guides;
		for (float e = kPi * 0.5f - 1e-3f; e > a_minElevation; e -= a_spacing / kRadius) {
			const float ring = 2.0f * kPi * kRadius * std::cos(e);
			const int count = std::max(1, static_cast<int>(ring / a_spacing));
			for (int k = 0; k < count; ++k)
				guides.push_back(MakeGuide(OnSphere(2.0f * kPi * k / count + e, e), Vec3(0.0f, -1.0f, 0.0f), a_length));
		}
		return guides;
	}

	GroomSettings Plain()
	{
		GroomSettings s;
		s.density = 60.0f;  // enough samples per density-check patch to bound statistical error
		s.clumpStrength = 0.0f;
		s.lengthVariation = 0.0f;
		s.keepOutside = false;
		return s;
	}

	struct Grown
	{
		std::vector<StrandPoint> points;
		std::vector<Strand> strands;
	};

	Grown GrowAll(const Groom& a_groom, uint32_t a_points)
	{
		const Grower grower(a_groom, Sphere(), a_points);
		Grown out;
		grower.GrowAll(out.points, out.strands);
		return out;
	}

	float NearestGuide(const std::vector<Guide>& a_guides, const Vec3& a_p)
	{
		float best = FLT_MAX;
		for (const auto& g : a_guides)
			best = std::min(best, (g.points[0].position - a_p).Length());
		return best;
	}

	void CheckDensity()
	{
		std::printf("roots at the density within the cutoff, none beyond:\n");
		Groom groom;
		groom.settings = Plain();
		groom.guides = Cap(1.5f, 0.4f, 6.0f);
		const uint32_t n = 8;
		const Grown grown = GrowAll(groom, n);
		const float maxDistance = groom.settings.maxGuideDistance;
		float beyond = 0.0f;
		for (size_t s = 0; s < grown.strands.size(); ++s)
			beyond = std::max(beyond, NearestGuide(groom.guides, grown.points[s * n].position));
		Expect(beyond <= maxDistance + 1e-3f, "no root further from a guide than maxGuideDistance", beyond);
		// Patches of radius 1 at full density: wholly within 3/4 of the cutoff of a guide.
		const float patch = 1.0f;
		double worst = 0.0;
		int patches = 0;
		for (float e = 0.5f; e < 1.45f; e += 0.12f) {
			for (float a = 0.0f; a < 2.0f * kPi; a += 0.37f) {
				const Vec3 c = OnSphere(a, e);
				bool inside = true;
				for (int k = 0; k < 8 && inside; ++k) {
					const Vec3 edge = (c + Vec3(std::cos(k * kPi / 4), std::sin(k * kPi / 4), 0.0f) * patch).Normalized() * kRadius;
					inside = NearestGuide(groom.guides, edge) <= 0.75f * maxDistance;
				}
				if (!inside)
					continue;
				size_t count = 0;
				for (size_t s = 0; s < grown.strands.size(); ++s)
					count += (grown.points[s * n].position - c).Length() <= patch ? 1 : 0;
				// The patch's area on the sphere: a cap of chord radius 1.
				const float h = kRadius - std::sqrt(kRadius * kRadius - patch * patch);
				const double expected = groom.settings.density * 2.0f * kPi * kRadius * h;
				worst = std::max(worst, std::abs(count / expected - 1.0));
				++patches;
			}
		}
		// 188 roots a patch: random cells give about +-7% (one standard deviation); allow 25%.
		Expect(patches > 20 && worst < 0.25, "every patch within 25% of the density", worst);
	}

	void CheckStable()
	{
		std::printf("roots stay put when guides change:\n");
		Groom groom;
		groom.settings = Plain();
		groom.guides = Cap(1.5f, 0.4f, 6.0f);
		const uint32_t n = 8;
		const Grown before = GrowAll(groom, n);
		// Move one guide, bend another, add one.
		for (auto& p : groom.guides[5].points)
			p.position += Vec3(0.3f, 0.2f, 0.0f);
		groom.guides[5].points[0].position = groom.guides[5].points[0].position.Normalized() * kRadius;
		for (auto& p : groom.guides[9].points)
			p.position += Vec3(0.0f, 0.0f, p.t * 2.0f);
		groom.guides.push_back(MakeGuide(OnSphere(1.0f, 0.6f), Vec3(1.0f, 0.0f, 0.0f), 4.0f));
		const Grown after = GrowAll(groom, n);
		std::map<uint32_t, Vec3> roots;
		for (size_t s = 0; s < before.strands.size(); ++s)
			roots[before.strands[s].cell] = before.points[s * n].position;
		size_t shared = 0, moved = 0;
		for (size_t s = 0; s < after.strands.size(); ++s) {
			const auto it = roots.find(after.strands[s].cell);
			if (it == roots.end())
				continue;
			++shared;
			moved += it->second == after.points[s * n].position ? 0 : 1;
		}
		Expect(shared > before.strands.size() * 9 / 10 && moved == 0, "cells growing before and after root in the same place", static_cast<double>(moved));
	}

	void CheckAtGuide()
	{
		std::printf("a strand at a guide's root is that guide:\n");
		Groom groom;
		groom.settings = Plain();
		groom.guides = Cap(1.5f, 0.4f, 6.0f);
		const uint32_t n = 16;
		const Grower grower(groom, Sphere(), n);
		float worst = 0.0f;
		std::vector<StrandPoint> points(n);
		for (size_t g = 0; g < groom.guides.size(); g += 7) {
			Grower::Root root;
			root.position = groom.guides[g].points[0].position;
			root.normal = root.position.Normalized();
			Strand strand;
			if (!grower.Grow(root, points.data(), strand)) {
				worst = FLT_MAX;
				break;
			}
			for (uint32_t k = 0; k < n; ++k)
				worst = std::max(worst, (points[k].position - groom.guides[g].points[k].position).Length());
		}
		Expect(worst < 0.01f, "its points within 0.01 of the guide's", worst);
	}

	void CheckAlternatives()
	{
		std::printf("nearest-guide paths; opposite guides and partings:\n");
		const uint32_t n = 16;
		const float length = 6.0f;
		// Two rows of guides over the crown, 1.5 apart either side of x = 0, both combed +x or combed apart.
		const auto onTop = [](float a_x, float a_y) { return Vec3(a_x, a_y, kRadius).Normalized() * kRadius; };
		const auto rows = [&](bool a_apart) {
			std::vector<Guide> guides;
			for (int k = -3; k <= 3; ++k) {
				guides.push_back(MakeGuide(onTop(0.75f, static_cast<float>(k)), Vec3(1.0f, 0.0f, 0.0f), length));
				guides.push_back(MakeGuide(onTop(-0.75f, static_cast<float>(k)), Vec3(a_apart ? -1.0f : 1.0f, 0.0f, 0.0f), length));
			}
			return guides;
		};
		// The tip's offset from the root of each kind of guide.
		const auto tipOffset = [&](const Guide& a_g) { return a_g.points.back().position - a_g.points.front().position; };
		const auto classify = [&](const Groom& a_groom, int& o_plus, int& o_minus, int& o_between, int& o_wrongSide) {
			const Grown grown = GrowAll(a_groom, n);
			o_plus = o_minus = o_between = o_wrongSide = 0;
			for (size_t s = 0; s < grown.strands.size(); ++s) {
				const Vec3 root = grown.points[s * n].position;
				if (std::abs(root.y) > 2.5f || std::abs(root.x) > 2.0f)
					continue;  // along the rows only
				// Against the nearest guide of each row (the rows' guides fan out a little over the sphere).
				const auto nearestOf = [&](size_t a_first) {
					size_t best = a_first;
					for (size_t g = a_first; g < a_groom.guides.size(); g += 2)
						if ((a_groom.guides[g].points[0].position - root).Length() < (a_groom.guides[best].points[0].position - root).Length())
							best = g;
					return tipOffset(a_groom.guides[best]);
				};
				const Vec3 tip = grown.points[s * n + n - 1].position - root;
				const float dp = (tip - nearestOf(0)).Length(), dm = (tip - nearestOf(1)).Length();
				const float limit = 0.15f * length;
				if (dp < limit)
					++o_plus;
				else if (dm < limit)
					++o_minus;
				else
					++o_between;
				if ((root.x > 0.3f && dp >= limit) || (root.x < -0.3f && dm >= limit))
					++o_wrongSide;
			}
		};
		Groom groom;
		groom.settings = Plain();
		groom.guides = rows(false);
		{
			// Alike curves blend. A midpoint tie belongs to the lower index and lies between the
			// two curves, nearer its own.
			Groom bent = groom;
			bent.guides.resize(2);
			for (auto& p : bent.guides[1].points)
				p.position += Vec3(0.0f, p.t, 0.0f);
			Grower::Root root;
			root.position = ((bent.guides[0].points[0].position + bent.guides[1].points[0].position) * 0.5f).Normalized() * kRadius;
			root.normal = root.position.Normalized();
			std::array<StrandPoint, n> a{}, b{}, c{};
			Strand sa, sb, sc;
			Grower::Influence influence;
			const Grower both(bent, Sphere(), n);
			const bool grew = both.Grow(root, a.data(), sa, &influence);
			Groom first = bent, second = bent;
			first.guides.resize(1);
			second.guides.erase(second.guides.begin());
			const Grower onlyFirst(first, Sphere(), n), onlySecond(second, Sphere(), n);
			bool between = grew && influence.main == 0 && influence.count == 2 && onlyFirst.Grow(root, b.data(), sb) && onlySecond.Grow(root, c.data(), sc);
			const float apart = (b[n - 1].position - c[n - 1].position).Length();
			const float toOwn = (a[n - 1].position - b[n - 1].position).Length(), toOther = (a[n - 1].position - c[n - 1].position).Length();
			between = between && toOwn > 1e-4f && toOwn < toOther && toOther < apart;
			Expect(between, "an alike guide tie belongs to the lower index and lies between both curves, nearer its own", toOwn);
		}

		groom.guides = rows(true);
		int plus, minus, between, wrong;
		classify(groom, plus, minus, between, wrong);
		Expect(between == 0, "combed apart: every strand takes one side's shape, none between", between);
		Expect(plus > 20 && minus > 20, "both sides' shapes grow", std::min(plus, minus));
		// A parting along x = 0, the length of the rows.
		PartingLine line;
		for (float y = -5.0f; y <= 5.01f; y += 1.0f)
			line.points.push_back(onTop(0.0f, y));
		groom.partings = { line };
		classify(groom, plus, minus, between, wrong);
		Expect(wrong == 0 && between == 0, "with a parting, each side takes its own side's shape only", wrong);
	}

	void CheckSingleOwner()
	{
		std::printf("single-guide ownership:\n");
		constexpr uint32_t n = 24;
		Groom groom;
		groom.settings = Plain();
		groom.settings.clumpStrength = 1.0f;
		groom.settings.subClumpStrength = 0.5f;
		groom.guides = {
			MakeGuide(OnSphere(0.0f, 1.45f), Vec3(0.0f, -1.0f, 0.0f), 15.0f),
			MakeGuide(OnSphere(3.14159f, 1.45f), Vec3(0.0f, -1.0f, 0.0f), 15.0f)
		};
		const Grower before(groom, Sphere(), n);
		auto changed = groom;
		for (auto& p : changed.guides[1].points)
			p.position += Vec3(0.0f, 6.0f * p.t, 3.0f * p.t);
		const Grower after(changed, Sphere(), n);
		bool single = true, unaffected = true, ownedClumps = true;
		uint32_t checked = 0;
		std::vector<Grower::Root> roots;
		std::vector<Grower::ClumpInfo> clumps, subs;
		before.Clumps(false, clumps);
		before.Clumps(true, subs);
		for (uint32_t row = 0; row < before.Rows(); ++row) {
			before.Roots(row, roots);
			for (const auto& root : roots) {
				std::array<StrandPoint, n> a{}, b{};
				Strand sa, sb;
				Grower::Influence ia, ib;
				if (!before.Grow(root, a.data(), sa, &ia))
					continue;
				single &= ia.count >= 1 && ia.guides[0] == ia.main;
				for (const auto& c : clumps)
					if (c.cell == ia.clump)
						ownedClumps &= c.influence.main == ia.main;
				for (const auto& c : subs)
					if (c.cell == ia.subClump)
						ownedClumps &= c.influence.main == ia.main;
				if (sa.groomGuide != 0)
					continue;
				++checked;
				unaffected &= after.Grow(root, b.data(), sb, &ib) && ib.main == 0;
				for (uint32_t k = 0; k < n; ++k)
					unaffected &= a[k].position == b[k].position;
			}
		}
		Expect(single && checked > 100, "every root has one guide, first among those it looked at", checked);
		Expect(unaffected, "editing another guide cannot change the owner's strands");
		Expect(ownedClumps && !clumps.empty() && !subs.empty(), "clumps and sub-clumps have the strand's owner");
	}

	void CheckDeterministic()
	{
		std::printf("deterministic:\n");
		Groom groom;
		groom.settings = GroomSettings{};  // clumps, length variation, keeping outside
		groom.settings.subClumpStrength = 0.3f;
		groom.settings.frizz = 0.1f;
		groom.settings.flyaways = 0.05f;
		groom.guides = Cap(1.5f, 0.4f, 6.0f);
		const uint32_t n = 12;
		const Grown a = GrowAll(groom, n), b = GrowAll(groom, n);
		const bool same = a.strands.size() == b.strands.size() && std::memcmp(a.points.data(), b.points.data(), a.points.size() * sizeof(StrandPoint)) == 0;
		Expect(same, "growing twice gives the same strands", static_cast<double>(a.strands.size()));
		// Row by row, rows in reverse, as a tool growing rows on threads may finish them.
		const Grower grower(groom, Sphere(), n);
		std::vector<std::vector<StrandPoint>> rows(grower.Rows());
		std::vector<std::vector<Strand>> rowStrands(grower.Rows());
		for (uint32_t r = grower.Rows(); r-- > 0;)
			grower.GrowRow(r, rows[r], rowStrands[r]);
		std::vector<StrandPoint> joined;
		for (const auto& r : rows)
			joined.insert(joined.end(), r.begin(), r.end());
		Expect(joined.size() == a.points.size() && std::memcmp(joined.data(), a.points.data(), joined.size() * sizeof(StrandPoint)) == 0, "row by row gives the same strands", static_cast<double>(joined.size()));
		// Influences name the guides a strand took after, the first the one it takes most after.
		bool influences = true;
		std::vector<Grower::Root> roots;
		for (uint32_t r = 0; r < grower.Rows() && influences; r += 17) {
			grower.Roots(r, roots);
			for (const auto& root : roots) {
				Grower::Influence influence;
				std::vector<StrandPoint> points(n);
				Strand strand;
				if (grower.Grow(root, points.data(), strand, &influence))
					influences = influences && influence.count >= 1 && influence.guides[0] == influence.main && strand.groomGuide == influence.main && strand.cell == root.cell;
			}
		}
		Expect(influences, "each strand's influences and cell are its own", 0.0);
	}

	void CheckCardHair()
	{
		std::printf("cards bound roots without redirecting guide paths:\n");
		constexpr uint32_t n = 24;
		Groom groom;
		groom.settings = Plain();
		groom.guides = Cap(2.0f, 0.7f, 15.0f);
		for (auto& g : groom.guides)
			g.cardGuide = 0;
		std::vector<Vec3> shell;
		for (const auto& g : groom.guides)
			for (const auto& p : g.points)
				shell.push_back(p.position + p.normal * 0.4f);
		groom.cards = MakeCardHair(std::move(shell), Sphere());
		groom.settings.fillVolume = groom.settings.followCards = 0.0f;
		const Grown plain = GrowAll(groom, n);
		groom.settings.fillVolume = groom.settings.followCards = 1.0f;
		groom.settings.cardReach = 4.0f;
		const Grown attraction = GrowAll(groom, n);
		Expect(!plain.strands.empty() && plain.points.size() == attraction.points.size() &&
				   std::memcmp(plain.points.data(), attraction.points.data(), plain.points.size() * sizeof(StrandPoint)) == 0,
			"legacy card attraction settings cannot change the assigned guide path", static_cast<double>(plain.strands.size()));
		for (auto& g : groom.guides)
			g.cardGuide = -1;
		const Grown own = GrowAll(groom, n);
		groom.cards.reset();
		const Grown without = GrowAll(groom, n);
		Expect(own.points.size() == without.points.size() &&
				   std::memcmp(own.points.data(), without.points.data(), own.points.size() * sizeof(StrandPoint)) == 0,
			"edited guides keep their paths with or without source cards");
	}

	void CheckCardSmoothness()
	{
		std::printf("card samples must not add frizz to a straight guide:\n");
		constexpr uint32_t n = 32;
		Groom groom;
		groom.settings = Plain();
		groom.settings.fillVolume = 0.0f;
		Guide guide;
		guide.cardGuide = 0;
		for (uint32_t k = 0; k < n; ++k) {
			StrandPoint p;
			p.position = Vec3(0.3f * k, 0.0f, kRadius);
			p.normal = Vec3(0.0f, 0.0f, 1.0f);
			p.t = static_cast<float>(k) / (n - 1);
			guide.points.push_back(p);
		}
		groom.guides.push_back(guide);
		std::vector<Vec3> samples;
		// Discrete samples of a flat strip: their longitudinal phase and tiny sampling error
		// must not become bends or sideways zigzags in the grown hair.
		for (uint32_t k = 0; k < 60; ++k)
			samples.emplace_back(0.17f * k + 0.04f, (k % 2 ? 0.04f : -0.04f), kRadius + 0.4f);
		groom.cards = MakeCardHair(std::move(samples), Sphere());
		Grower::Root root;
		root.position = guide.points.front().position;
		root.normal = Vec3(0.0f, 0.0f, 1.0f);
		std::vector<StrandPoint> points(n);
		Strand strand;
		const Grower grower(groom, Sphere(), n);
		Expect(grower.Grow(root, points.data(), strand), "straight guide grows");
		float bend = 0.0f, lengthError = 0.0f;
		for (uint32_t k = 1; k < n; ++k) {
			const Vec3 segment = points[k].position - points[k - 1].position;
			lengthError = std::max(lengthError, std::abs(segment.Length() - 0.3f));
			if (k > 8) {
				const Vec3 previous = points[k - 1].position - points[k - 2].position;
				bend = std::max(bend, (segment.Normalized() - previous.Normalized()).Length());
			}
		}
		Expect(bend < 0.08f, "flat card samples keep the strand smooth past the root transition", bend);
		Expect(lengthError < 1e-3f && points[0].position == root.position, "root and segment lengths stay fixed", lengthError);
		groom.settings.followCards = 0.0f;
		root.position.x = -0.4f;
		const Grower joined(groom, Sphere(), n);
		const bool grewJoined = joined.Grow(root, points.data(), strand);
		Expect(grewJoined && points.back().position.x > 9.15f,
			"a scattered root rejoins the source lock rather than translating its whole length", points.back().position.x);
		root.position.y = -1.0f;
		Expect(!joined.Grow(root, points.data(), strand), "no card-made hair rooted outside the painted scalp footprint");
		groom.guides[0].cardGuide = -1;
		const Grower edited(groom, Sphere(), n);
		Expect(edited.Grow(root, points.data(), strand) && std::abs(points.back().position.y - root.position.y) < 0.02f,
			"hand-styled guides can grow outside the original footprint and keep their shape");
	}

	void CheckSharedCardRoots()
	{
		std::printf("separate locks gathered at one scalp root:\n");
		constexpr uint32_t n = 32;
		Groom groom;
		groom.settings = Plain();
		const Vec3 crown(0.0f, 0.0f, kRadius);
		groom.cards = MakeCardHair({ crown }, Sphere());
		for (int i = 0; i < 4; ++i) {
			const float angle = 0.5f * kPi * i;
			Guide guide = MakeGuide(crown, Vec3(std::cos(angle), std::sin(angle), 0.0f), 24.0f, n);
			guide.cardGuide = i;
			groom.guides.push_back(guide);
		}
		const Grown first = GrowAll(groom, n);
		const Grown second = GrowAll(groom, n);
		const Grower check(groom, Sphere(), n);
		std::array<int, 4> counts{};
		bool stable = first.strands.size() == second.strands.size();
		bool regrows = true;
		float error = 0.0f;
		for (size_t i = 0; i < first.strands.size(); ++i) {
			const auto& strand = first.strands[i];
			stable = stable && strand.cell == second.strands[i].cell && strand.groomGuide == second.strands[i].groomGuide;
			Grower::Root root;
			Grower::Influence owner;
			regrows = regrows && check.RootOf(strand.cell, root) && root.position == first.points[i * n].position &&
			          check.Influences(root, owner) && owner.main == strand.groomGuide;
			++counts.at(strand.groomGuide);
			const Vec3 tip = groom.guides.at(strand.groomGuide).points.back().position;
			error = std::max(error, (first.points[(i + 1) * n - 1].position - tip).Length());
		}
		Expect(stable, "repeated growth keeps the same cells and owners");
		Expect(regrows, "cell lookup and influence queries reproduce reservations");
		Expect(*std::min_element(counts.begin(), counts.end()) >= 2, "each divergent lock receives strands");
		Expect(error < 0.8f, "assigned strands reach their own tips", error);
		groom.densityMask = [](const Vec3&) { return 0.0f; };
		Expect(GrowAll(groom, n).strands.empty(), "reservations respect zero density");
		groom.densityMask = {};

		// A tightly folded end. A fixed chord can skip several turns and
		// spend their remaining length extending the last segment.
		groom.guides.resize(1);
		auto& path = groom.guides.front().points;
		for (uint32_t k = 0; k < n; ++k) {
			const float x = k <= 10 ? static_cast<float>(k) : 10.0f + 0.9f * (k % 2);
			path[k].position = crown + Vec3(x, 0.0f, k > 10 ? -0.1f * (k - 10) : 0.0f);
		}
		const Grower grower(groom, Sphere(), n);
		Grower::Root root;
		root.position = crown;
		root.normal = Vec3(0.0f, 0.0f, 1.0f);
		std::array<StrandPoint, n> points;
		Strand strand;
		const bool grew = grower.Grow(root, points.data(), strand);
		const float miss = (points.back().position - path.back().position).Length();
		Expect(grew && miss < 1e-3f, "a folded card ends at the source tip", miss);
	}

	void CheckScalpAndCardWidth()
	{
		std::printf("automatic scalp and card width:\n");
		constexpr uint32_t n = 32;
		Groom groom;
		groom.settings = Plain();
		groom.settings.fillVolume = 0.0f;
		groom.settings.followCards = 1.0f;
		Guide guide;
		guide.cardGuide = 0;
		for (uint32_t k = 0; k < n; ++k) {
			StrandPoint p;
			p.position = Vec3(0.3f * k, 0.0f, kRadius);
			p.normal = Vec3(0.0f, 0.0f, 1.0f);
			p.uv = Vec2(static_cast<float>(k) / (n - 1), 0.0f);
			guide.points.push_back(p);
		}
		groom.guides = { guide };
		std::vector<Vec3> samples;
		// A broad card with a gap between discrete painted rows. The gap is texture coverage,
		// not a groove for every strand to gather into.
		for (float x = -1.0f; x < 11.0f; x += 0.2f)
			for (float y : { -0.8f, -0.4f, 0.4f, 0.8f })
				samples.emplace_back(x, y, kRadius + 0.3f);
		groom.cards = MakeCardHair(samples, Sphere());
		std::vector<StrandPoint> a(n), b(n);
		Strand strand;
		Grower::Root root;
		root.normal = Vec3(0.0f, 0.0f, 1.0f);
		root.position = Vec3(0.0f, -0.15f, kRadius);
		const Grower grower(groom, Sphere(), n);
		bool width = grower.Grow(root, a.data(), strand);
		root.position.y = 0.15f;
		width = grower.Grow(root, b.data(), strand) && width;
		float error = 0.0f;
		for (uint32_t k = 8; k < n; ++k)
			error = std::max(error, std::abs(b[k].position.y - a[k].position.y - 0.3f));
		Expect(width && error < 0.03f, "a flat painted card preserves transverse spacing", error);
		groom.settings.followCards = 0.0f;
		root.position = Vec3(1.8f, 0.0f, kRadius);
		const Grower shifted(groom, Sphere(), n);
		bool forward = shifted.Grow(root, a.data(), strand);
		float least = 1.0f;
		for (uint32_t k = 1; k < n; ++k)
			least = std::min(least, a[k].position.x - a[k - 1].position.x);
		Expect(forward && least > 0.0f, "a root farther along a card does not double back to its start", least);
		Expect(forward && std::abs(a.back().position.x - guide.points.back().position.x) < 0.03f,
			"phase-aligned roots keep the source tip", a.back().position.x);
		Expect(forward && std::abs(a.front().uv.x - 1.8f / 9.3f) < 0.01f && std::abs(a.back().uv.x - 1.0f) < 1e-5f,
			"texture sampling starts at the root's phase and keeps the source tip", a.front().uv.x);

		// Hanging cards near a spherical fit must not authorize roots on an ear or forehead.
		for (const Vec3 d : { Vec3(1.0f, 0.0f, -0.2f).Normalized(), Vec3(0.0f, 1.0f, 0.2f).Normalized() }) {
			root.position = d * kRadius;
			root.normal = d;
			groom.guides = { MakeGuide(root.position, Vec3(0.0f, 0.0f, -1.0f), 10.0f, n) };
			groom.guides[0].cardGuide = 0;
			groom.cards = MakeCardHair({ root.position, root.position + d * 0.2f }, Sphere());
			const Grower automatic(groom, Sphere(), n);
			Expect(!automatic.Grow(root, a.data(), strand), "hanging cards do not plant automatic face or ear roots");
			groom.guides[0].cardGuide = -1;
			const Grower edited(groom, Sphere(), n);
			Expect(edited.Grow(root, a.data(), strand), "edited guides retain explicit root placement");
		}
		Guide low;
		low.cardGuide = 0;
		for (uint32_t k = 0; k < n; ++k) {
			StrandPoint p;
			p.position = Vec3(8.6f, 0.0f, -10.0f * static_cast<float>(k) / (n - 1));
			p.normal = Vec3(1.0f, 0.0f, 0.0f);
			low.points.push_back(p);
		}
		std::vector<Guide> made;
		std::vector<PartingLine> partings;
		const HeadShape cap{ Vec3(), [](const Vec3& d) { return d.z >= -0.2f ? kRadius : 0.0f; } };
		GroomSettings settings = Plain();
		settings.keepOutside = true;
		MakeGuides({ low }, Sphere(), settings, made, partings, &cap);
		const bool rebound = !made.empty() && made[0].points[0].position.z > 1.0f;
		Expect(rebound, "a low card is rebound to the scalp edge rather than discarded");
		Expect(rebound && (made[0].points.back().position - low.points.back().position).Length() < 0.03f,
			"local scalp contact keeps the hanging source tail in place");
		Guide shortLock = guide;
		shortLock.cardGuide = 1;
		shortLock.points.resize(n - 5);
		settings.keepOutside = false;
		settings.guideSpacing = 1.0f;
		MakeGuides({ guide, shortLock }, Sphere(), settings, made, partings);
		bool longTip = false, shortTip = false;
		for (const auto& g : made) {
			longTip = longTip || (g.points.back().position - guide.points.back().position).Length() < 0.03f;
			shortTip = shortTip || (g.points.back().position - shortLock.points.back().position).Length() < 0.03f;
		}
		Expect(longTip && shortTip, "similar locks with distinct source tips retain guides for both layers");
	}

	void CheckTime()
	{
		std::printf("time:\n");
		Groom groom;
		groom.settings = GroomSettings{};
		groom.guides = Cap(1.5f, -0.2f, 20.0f);
		// About 20,000 strands.
		groom.settings.density = 20000.0f / (2.0f * kPi * kRadius * kRadius * (1.0f + std::sin(0.2f)) * 1.05f);
		const uint32_t n = 24;
		const auto start = std::chrono::steady_clock::now();
		const Grown grown = GrowAll(groom, n);
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		std::printf("  %zu strands of %u points from %zu guides\n", grown.strands.size(), n, groom.guides.size());
		Expect(seconds * 20000.0 / std::max<size_t>(grown.strands.size(), 1) < 0.5, "20,000 strands in under 0.5 s on one thread (s)", seconds * 20000.0 / std::max<size_t>(grown.strands.size(), 1));
	}

	void CheckMakeGuides()
	{
		std::printf("MakeGuides:\n");
		// Cards as they are laid: strips rooted along a parting at x = 0, 1 unit apart from y = -4
		// to 4, combed out either side over the scalp and down.
		std::vector<Guide> cards;
		for (const float x : { -0.5f, 0.5f }) {
			for (float y = -4.0f; y <= 4.01f; y += 1.0f) {
				const Vec3 root = Vec3(x, y, kRadius).Normalized() * kRadius;
				Guide g = MakeGuide(root, Vec3(x > 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f), 12.0f, 24, 0.05f);
				g.cardGuide = static_cast<int32_t>(cards.size());
				cards.push_back(std::move(g));
			}
		}
		GroomSettings settings;
		std::vector<Guide> guides;
		std::vector<PartingLine> partings;
		MakeGuides(cards, Sphere(), settings, guides, partings);
		// Across the way the hair is combed (along it, the hair lies further on the scalp), the
		// outermost cards are rooted at y = +-4.
		float closest = FLT_MAX, outermost = 0.0f;
		size_t inset = 0;
		for (size_t a = 0; a < guides.size(); ++a) {
			const Vec3 ra = guides[a].points[0].position;
			outermost = std::max(outermost, std::abs(ra.y));
			inset += std::abs(ra.y) <= 4.0f - 0.5f * settings.maxGuideDistance ? 1 : 0;
			for (size_t b = a + 1; b < guides.size(); ++b) {
				const Vec3 rb = guides[b].points[0].position;
				// Being on one side of a parting alone does not make two locks the same hair:
				// different source tips now retain separate guides even when their roots are close.
				if ((ra.x > 0.0f) == (rb.x > 0.0f) &&
					(guides[a].points.back().position - guides[b].points.back().position).Length() <= 0.5f * settings.guideSpacing)
					closest = std::min(closest, (ra - rb).Length());
			}
		}
		Expect(guides.size() >= 8, "guides made", static_cast<double>(guides.size()));
		Expect(closest < FLT_MAX && closest >= settings.guideSpacing - 1e-3f, "guides of the same hair at least guideSpacing apart", closest);
		// Inside the outermost cards, and most of them far enough inside that their hair at full
		// density reaches the edge, not past it. Where the cards' hair would be bald otherwise (a
		// corner, the end of a stretch) a guide lies nearer it.
		Expect(outermost < 4.0f, "every guide lies inside the outermost cards", outermost);
		Expect(inset * 3 >= guides.size() * 2, "two in three at least half the cutoff inside them", static_cast<double>(inset) / std::max<size_t>(guides.size(), 1));
		bool points = true;
		for (const auto& g : guides)
			points = points && g.points.size() == settings.guidePoints && g.cardGuide >= 0;
		Expect(points, "each has guidePoints points and the card guide it came from", 0.0);
		// A parting along x = 0.
		float off = FLT_MAX;
		for (const auto& line : partings)
			for (const auto& p : line.points)
				off = std::min(off, std::abs(p.x));
		Expect(!partings.empty() && off < 0.3f, "a parting laid between hair combed apart", static_cast<double>(partings.size()));
	}

	// ---- An optional mesh, converted, and its hair regrown from the guides made ----

	CardMesh ReadMesh(const char* a_path)
	{
		std::ifstream in(a_path, std::ios::binary);
		if (!in)
			throw std::runtime_error(std::string("cannot open ") + a_path);
		const auto get = [&]<class T>(T& o_v) { in.read(reinterpret_cast<char*>(&o_v), sizeof(T)); };
		const auto fill = [&]<class T>(std::vector<T>& o_v, size_t a_n) {
			o_v.resize(a_n);
			if (a_n)
				in.read(reinterpret_cast<char*>(o_v.data()), sizeof(T) * a_n);
		};
		uint32_t magic, version, vertices, indices, bones, normals;
		get(magic);
		get(version);
		if (magic != 0x4D535443u || version != 1)
			throw std::runtime_error("not a CTSM version 1 mesh");
		get(vertices);
		get(indices);
		get(bones);
		get(normals);
		CardMesh mesh;
		fill(mesh.positions, vertices);
		if (normals)
			fill(mesh.normals, vertices);
		fill(mesh.uvs, vertices);
		fill(mesh.boneIndices, vertices);
		fill(mesh.boneWeights, vertices);
		fill(mesh.indices, indices);
		for (uint32_t b = 0; b < bones; ++b) {
			uint32_t length;
			get(length);
			std::string name(length, '\0');
			in.read(name.data(), length);
			mesh.boneNames.push_back(name);
			Vec3 p;
			get(p);
			mesh.boneBindPositions.push_back(p);
		}
		get(mesh.coverage.width);
		get(mesh.coverage.height);
		fill(mesh.coverage.alpha, static_cast<size_t>(mesh.coverage.width) * mesh.coverage.height);
		fill(mesh.coverage.shade, static_cast<size_t>(mesh.coverage.width) * mesh.coverage.height);
		get(mesh.flow.width);
		get(mesh.flow.height);
		fill(mesh.flow.rg, static_cast<size_t>(mesh.flow.width) * mesh.flow.height * 2);
		if (!in)
			throw std::runtime_error("truncated mesh file");
		return mesh;
	}

	void TimeMesh(const char* a_path, Settings a_settings)
	{
		std::printf("%s:\n", a_path);
		const CardMesh mesh = ReadMesh(a_path);
		Result result;
		std::string error;
		auto start = std::chrono::steady_clock::now();
		if (!Convert(mesh, a_settings, result, error)) {
			std::printf("  not converted: %s\n", error.c_str());
			++failures;
			return;
		}
		const double convert = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		std::printf("  converted in %.0f ms: %u strands x %u points, %zu guides, %zu partings\n", convert, result.StrandCount(), result.pointsPerStrand, result.groomGuides.size(), result.partings.size());
		const Scalp& scalp = result.scalp;
		const HeadShape surface{ scalp.centre, [&scalp](const Vec3& a_d) { return scalp.Radius(a_d); } };
		const HeadShape collider{ scalp.centre, [&scalp](const Vec3& a_d) { return a_d.z < -0.2f ? 0.0f : scalp.Radius(a_d); } };
		// Guides made again from the card guides as bound (their paths only).
		std::vector<Guide> cards;
		for (uint32_t g = 0; g < result.guides.size(); ++g) {
			const auto& curve = result.guides[g];
			if (curve.kind != GuideKind::Rooted && curve.kind != GuideKind::Merged && curve.kind != GuideKind::Bridged)
				continue;
			Guide card;
			card.cardGuide = static_cast<int32_t>(g);
			for (size_t k = 0; k < curve.path.size(); ++k) {
				StrandPoint p;
				p.position = curve.path[k];
				p.normal = (curve.path[k] - scalp.centre).Normalized();
				p.t = static_cast<float>(k) / static_cast<float>(std::max<size_t>(curve.path.size() - 1, 1));
				card.points.push_back(p);
			}
			cards.push_back(std::move(card));
		}
		GroomSettings made = a_settings.groom;
		made.clearance = 0.0f;
		std::vector<Guide> madeGuides;
		std::vector<PartingLine> madePartings;
		start = std::chrono::steady_clock::now();
		MakeGuides(cards, surface, made, madeGuides, madePartings, &collider);
		std::printf("  made %zu guides and %zu partings from %zu card guides in %.1f ms\n", madeGuides.size(), madePartings.size(), cards.size(),
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
		Groom groom;
		groom.guides = result.groomGuides;
		groom.partings = result.partings;
		groom.settings = a_settings.groom;
		groom.settings.seed = a_settings.seed;
		groom.settings.clearance = 0.0f;
		groom.cards = result.cardHair;
		start = std::chrono::steady_clock::now();
		std::vector<StrandPoint> points;
		std::vector<Strand> strands;
		const Grower grower(groom, surface, result.pointsPerStrand, &collider);
		const double prepared = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		std::vector<Grower::Root> roots, all;
		start = std::chrono::steady_clock::now();
		for (uint32_t r = 0; r < grower.Rows(); ++r) {
			grower.Roots(r, roots);
			all.insert(all.end(), roots.begin(), roots.end());
		}
		const double rooted = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		start = std::chrono::steady_clock::now();
		std::vector<StrandPoint> strandPoints(grower.PointsPerStrand());
		for (const auto& root : all) {
			Strand strand;
			if (grower.Grow(root, strandPoints.data(), strand))
				strands.push_back(strand);
		}
		const double grown = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		std::printf("  regrown on one thread: prepared %.1f ms, %zu candidate roots %.1f ms, %zu strands %.1f ms (%.1f us a strand)\n", prepared, all.size(), rooted,
			strands.size(), grown, 1000.0 * grown / std::max<size_t>(strands.size(), 1));
	}
}

int main(int argc, char** argv)
{
	try {
		if (argc >= 2) {
			Settings settings;
			for (int i = 2; i < argc; ++i) {
				const char* eq = std::strchr(argv[i], '=');
				if (eq && std::strncmp(argv[i], "groom.density", eq - argv[i]) == 0)
					settings.groom.density = std::stof(eq + 1);
			}
			TimeMesh(argv[1], settings);
		} else {
			CheckDensity();
			CheckStable();
			CheckAtGuide();
			CheckAlternatives();
			CheckSingleOwner();
			CheckDeterministic();
			CheckMakeGuides();
			CheckCardHair();
			CheckCardSmoothness();
			CheckSharedCardRoots();
			CheckScalpAndCardWidth();
			CheckTime();
		}
	} catch (const std::exception& e) {
		std::printf("%s\n", e.what());
		return 1;
	}
	std::printf(failures ? "FAILED\n" : "OK\n");
	return failures ? 1 : 0;
}
