// lock_check [-o <dir>] <mesh.ctsm>...: CutLocks on real hair.
//
// Converts each hair as cards carried by strands and cuts it into locks. FAIL: at rest the locks are not the
// cards again (their area, texture and all, to half a hundredth), an index or a guide is out of range, or the two sides of a card
// are not cut alike, or the hairs drawn on them jump where what is cut borders on what is not, or moving the locks by their movers (BuildCardMesh) puts them elsewhere than moving each
// vertex by its own guides; or a strand laid on the locks is broken, lies off its card or reads its texture elsewhere, or
// the first tenth of the strands leaves locks bare that the rest cover; or of the strands grown under the cards
// (GrowStrands) one that is seen is a scrap or turns a corner, or cards that show hair give way
// (CardVertex::Covered) where hardly any run as it does, as on a line between two cards, or their locks come apart where
// they were cut when the hair is moved, or more strands stand up over the cards on the head than the conversion's own.
// Prints how much finer the mesh became, the time the cutting took, how wide the locks are, how much of the hair that
// hangs loose was cut, how many movers it has and how far off they put it, and how many strands of how many points there
// are and how deep they cover the locks.
//
// -o writes each hair's locks for drawing: <name>.locks, per triangle corner position, uv, lock, across, along.
//
// Build: as cache_check.cpp, with HairLocks.cpp and CardMovers.cpp.
#define main CacheMain
#include "cache_check.cpp"
#undef main

#include "CardMovers.h"
#include "HairLocks.h"

#include <map>
#include <set>
#include <tuple>

namespace
{
	/** Whether two ways to go by the guides (CardVertex::guides, along and follow) are more than a rounding apart. */
	bool Differ(const std::array<uint32_t, 8>& a_a, const std::array<uint32_t, 8>& a_b)
	{
		std::map<uint32_t, std::array<double, 2>> weights, alongs;
		for (int side = 0; side < 2; ++side) {
			const auto& way = side ? a_b : a_a;
			for (uint32_t k = 0; k < 6; ++k) {
				const uint32_t guide = way[k / 2] >> (16 * (k % 2)) & 0xFFFFu;
				const double weight = (way[6 + k / 4] >> (8 * (k % 4)) & 0xFFu) / 255.0;
				weights[guide][side] += weight;
				alongs[guide][side] += weight * ((way[3 + k / 2] >> (16 * (k % 2))) & 0xFFFFu) / 2048.0;
			}
		}
		double off = 0.0;
		for (const auto& [guide, weight] : weights)
			off += std::abs(weight[0] - weight[1]) + std::abs(alongs[guide][0] - alongs[guide][1]);
		return off > 0.25;
	}

	/** Checks the strands laid on the locks, and prints how many there are. */
	bool CheckStrands(const StrandAssetData& a_hair, const CardMesh& a_moving, const std::string& a_name)
	{
		const auto& v = a_hair.cardVertices;
		const auto& points = a_hair.cardStrandPoints;
		const auto& ends = a_hair.cardStrandEnds;
		bool ok = !ends.empty() && ends.back() == points.size() && std::ranges::is_sorted(ends) && a_moving.strandPoints.size() == points.size();
		// The cards in cells, to find the one a point lies on.
		constexpr float kCell = 1.0f;
		std::map<std::array<int, 3>, std::vector<uint32_t>> cells;
		const auto cell = [](float a_x) { return static_cast<int>(std::floor(a_x / kCell)); };
		double area = 0.0;
		for (uint32_t t = a_hair.locks.firstIndex; t + 2 < a_hair.locks.firstIndex + a_hair.locks.indexCount; t += 3) {
			const float3 &a = v[a_hair.cardIndices[t]].position, &b = v[a_hair.cardIndices[t + 1]].position, &c = v[a_hair.cardIndices[t + 2]].position;
			const float3 lo = float3::Min(a, float3::Min(b, c)), hi = float3::Max(a, float3::Max(b, c));
			for (int x = cell(lo.x - 0.1f); x <= cell(hi.x + 0.1f); ++x)
				for (int y = cell(lo.y - 0.1f); y <= cell(hi.y + 0.1f); ++y)
					for (int z = cell(lo.z - 0.1f); z <= cell(hi.z + 0.1f); ++z)
						cells[{ x, y, z }].push_back(t);
			if (v[a_hair.cardIndices[t]].Loose())
				area += 0.5 * (b - a).Cross(c - a).Length();
		}
		size_t off = 0, tried = 0, broken = 0, from = 0;
		double length = 0.0;
		std::map<uint32_t, std::array<double, 2>> covered;  // of each lock, by the first tenth and by all
		for (size_t s = 0; s < ends.size(); from = ends[s++]) {
			if (ends[s] < from + 2)
				++broken;
			for (size_t i = from; i < ends[s]; ++i) {
				const auto& p = points[i];
				for (const auto& mover : p.movers)
					ok = ok && mover.vertex >= a_hair.locks.firstVertex && mover.vertex < v.size() && mover.next >= a_hair.locks.firstVertex && mover.next < v.size() && mover.share >= 0.0f && mover.share <= 1.0f;
				ok = ok && std::isfinite(p.position.x + p.position.y + p.position.z + p.normal.x + p.u + p.v + p.acrossU + p.off + p.turn + p.lift);
				if (i + 1 < ends[s]) {
					const float step = (points[i + 1].position - p.position).Length();
					length += step;
					broken += step > 3.0f || points[i + 1].run <= p.run - 1e-3f || points[i + 1].along < p.along;
					covered[p.clump][1] += step;
					covered[p.clump][0] += s < (ends.size() + 9) / 10 ? step : 0.0;
				}
				// One point in eleven, for time. The locks have lost vertices since the strands were laid (CutLocks may move an
				// edge by 0.06 units), and curled strands leave their line, on a card that bends by a little.
				if (i % 11)
					continue;
				++tried;
				bool lies = false;
				const float reach = a_hair.paintedCurl ? 0.15f : 0.07f;
				const float textureReach = a_hair.paintedCurl ? 0.02f : 0.002f;
				if (const auto it = cells.find({ cell(p.position.x), cell(p.position.y), cell(p.position.z) }); it != cells.end())
					for (const uint32_t t : it->second) {
						const CardVertex &a = v[a_hair.cardIndices[t]], &b = v[a_hair.cardIndices[t + 1]], &c = v[a_hair.cardIndices[t + 2]];
						float3 normal = (b.position - a.position).Cross(c.position - a.position);
						const float twice = normal.LengthSquared();
						if (twice < 1e-10f)
							continue;
						const float3 at = p.position - a.position;
						const float x = at.Cross(c.position - a.position).Dot(normal) / twice, y = (b.position - a.position).Cross(at).Dot(normal) / twice;
						normal.Normalize();
						const float slack = reach / std::sqrt(std::sqrt(twice)) + 0.02f;
						if (x < -slack || y < -slack || x + y > 1.0f + slack || std::abs(at.Dot(normal)) > reach)
							continue;
						if (std::abs(std::lerp(a.u, b.u, x) + (c.u - a.u) * y - p.u) <= textureReach + slack * 0.05f && std::abs(std::lerp(a.v, b.v, x) + (c.v - a.v) * y - p.v) <= textureReach + slack * 0.05f) {
							lies = true;
							break;
						}
					}
				off += !lies;
			}
		}
		size_t bare = 0;
		for (const auto& [lock, by] : covered)
			bare += by[1] > 30.0 && by[0] < 0.02 * by[1];
		ok = ok && broken == 0 && off * 50 <= tried && bare * 10 < covered.size() + 10;
		std::printf("%-34s %zu strands of %zu points in all, %.1f deep, %zu broken, %.2f%% off their card, %zu of %zu locks bare at a tenth%s\n", a_name.c_str(), ends.size(), points.size(), length * a_hair.cardStrandWidth / std::max(area, 1.0), broken, 100.0 * static_cast<double>(off) / static_cast<double>(std::max<size_t>(tried, 1)), bare, covered.size(), ok ? "" : "  FAIL");
		return ok;
	}

	/** Where a point of a hair swung about by its guides, each bending its own way, goes from a_position. */
	float3 Swung(const StrandAssetData& a_hair, const CardMover& a_mover, const float3& a_position)
	{
		float3 moved;
		float total = 0.0f;
		for (uint32_t k = 0; k < CardsToStrands::CardVertex::kGuides; ++k) {
			const auto weight = static_cast<float>((a_mover.follow[k / 4] >> (8 * (k % 4))) & 0xFFu);
			if (weight <= 0.0f)
				break;
			const uint32_t guide = (a_mover.guides[k / 2] >> (16 * (k % 2))) & 0xFFFFu;
			const float along = static_cast<float>((a_mover.along[k / 2] >> (16 * (k % 2))) & 0xFFFFu) / 2048.0f / static_cast<float>(a_hair.pointsPerStrand - 1);
			const float3 root = a_hair.points[guide * a_hair.pointsPerStrand].position, off = a_position - root;
			float3 axis(std::sin(root.x * 0.6f + guide), std::cos(root.y * 0.6f + guide), 0.4f);
			axis.Normalize();
			const float angle = 0.8f * std::pow(along, 1.5f), s = std::sin(angle), c = std::cos(angle);
			moved += (axis.Cross(off) * s + axis.Cross(axis.Cross(off)) * (1.0f - c)) * weight;
			total += weight;
		}
		return total > 0.0f ? a_position + moved * (static_cast<float>((a_mover.follow[1] >> 16) & 0xFFu) / 255.0f / total) : a_position;
	}

	// How many strands stand up over every card on the upper half of the head, by more than any lies loosely on them.
	uint32_t StandingUp(const StrandAssetData& a_strands, const StrandAssetData& a_cards, const HairMeshData& a_mesh)
	{
		constexpr int kRound = 384, kDown = 192;
		constexpr float kPi = 3.14159265f, kAbout = 0.4f, kUp = 0.6f;  // units
		const float3 centre = a_strands.headCentre;
		// How far off the head's centre the outermost card lies, by direction.
		std::vector<float> outermost(static_cast<size_t>(kRound) * kDown);
		const auto direction = [&](const float3& a_off, float a_far) {
			return std::array{ static_cast<int>((std::atan2(a_off.y, a_off.x) / (2.0f * kPi) + 0.5f) * kRound), std::clamp(static_cast<int>(std::acos(std::clamp(a_off.z / a_far, -1.0f, 1.0f)) / kPi * kDown), 0, kDown - 1) };
		};
		for (size_t t = 0; t + 2 < a_cards.HairIndexCount(); t += 3) {
			const CardVertex* v[3] = { &a_cards.cardVertices[a_cards.cardIndices[t]], &a_cards.cardVertices[a_cards.cardIndices[t + 1]], &a_cards.cardVertices[a_cards.cardIndices[t + 2]] };
			const float longest = std::max({ float3::Distance(v[0]->position, v[1]->position), float3::Distance(v[1]->position, v[2]->position), float3::Distance(v[2]->position, v[0]->position) });
			const int steps = std::clamp(static_cast<int>(longest / 0.15f) + 1, 1, 200);
			for (int i = 0; i <= steps; ++i)
				for (int j = 0; i + j <= steps; ++j) {
					const float b = static_cast<float>(i) / static_cast<float>(steps), c = static_cast<float>(j) / static_cast<float>(steps), a = 1.0f - b - c;
					const float3 off = v[0]->position * a + v[1]->position * b + v[2]->position * c - centre;
					const float far_ = off.Length();
					if (far_ < 1e-3f || a_mesh.coverage.Sample(v[0]->u * a + v[1]->u * b + v[2]->u * c, v[0]->v * a + v[1]->v * b + v[2]->v * c) < 0.2f)
						continue;
					const auto [round, down] = direction(off, far_);
					float& most = outermost[static_cast<size_t>(down) * kRound + round % kRound];
					most = std::max(most, far_);
				}
		}
		const uint32_t n = a_strands.pointsPerStrand;
		uint32_t standing = 0;
		for (uint32_t s = 0; s < a_strands.StrandCount(); ++s) {
			bool up = false;
			for (uint32_t i = 0; i < n && !up; ++i) {
				const float3 off = a_strands.points[static_cast<size_t>(s) * n + i].position - centre;
				const float far_ = off.Length();
				if (off.z < 0.15f * a_strands.headRadius || far_ > 1.9f * a_strands.headRadius)
					continue;
				const auto [round, down] = direction(off, far_);
				const int downs = std::max(1, static_cast<int>(kAbout / far_ / kPi * kDown + 0.5f));
				const int rounds = std::clamp(static_cast<int>(kAbout / far_ / (2.0f * kPi) * kRound / std::max(0.05f, std::sin((static_cast<float>(down) + 0.5f) / kDown * kPi)) + 0.5f), 1, kRound / 2);
				float most = 0.0f;
				for (int y = std::max(0, down - downs); y <= std::min(kDown - 1, down + downs); ++y)
					for (int x = -rounds; x <= rounds; ++x)
						most = std::max(most, outermost[static_cast<size_t>(y) * kRound + (round + x + kRound) % kRound]);
				up = most > 0.0f && far_ > most + kUp;
			}
			standing += up;
		}
		return standing;
	}

	// The strands generated for the same hair put under its cards (GrowStrands): what each goes with must be what it went with
	// alone, and the cards that hang must have strands to give way to.
	bool CheckGrown(const std::string& a_name, const HairMeshData& a_mesh, const StrandStyle& a_style)
	{
		StrandAssetData cards, grown;
		std::string error;
		if (!GenerateStrands(a_mesh, a_style, cards, error))
			return true;
		if (std::ranges::none_of(cards.cardVertices, [](const CardVertex& a_v) { return a_v.Carried() && a_v.Loose(); }) || !GenerateStrands(a_mesh, GeneratedStyle(a_style), grown, error) || grown.guideCount == 0) {
			std::printf("%-34s nothing grows under it %s\n", a_name.c_str(), error.c_str());
			return true;
		}
		CutLocks(cards, a_mesh.coverage, false);
		const StrandAssetData strandsAlone = grown;
		StrandAssetData cardsAlone = cards;
		if (!GrowStrands(cards, std::move(grown), a_mesh.coverage)) {
			std::printf("%-34s FAILED: its strands do not go with its cards\n", a_name.c_str());
			return false;
		}
		cardsAlone.BindGuides(cards.guidePointCount);
		const uint32_t first = strandsAlone.guideCount, carriers = cardsAlone.guideCount, n = cards.pointsPerStrand;
		bool ok = cards.guideCount == first + carriers && cards.StrandCount() >= first + carriers && cards.points.size() == static_cast<size_t>(cards.StrandCount()) * n &&
		          cards.guidePoints.size() == static_cast<size_t>(cards.guideCount) * cards.guidePointCount && cards.cardStrandPoints.empty();
		// Beside the guides, every strand is one of its own, or one set over (which goes as the one it was made from).
		std::set<std::tuple<uint32_t, uint32_t, float>> own;
		const auto goes = [](const StrandInfo& a_strand) { return std::tuple(a_strand.guide, a_strand.nearGuides, a_strand.length); };
		for (const auto& strand : strandsAlone.strands)
			own.insert(goes(strand));
		for (uint32_t s = 0; ok && s < cards.StrandCount(); ++s) {
			const auto& strand = cards.strands[s];
			ok = strand.guide < cards.guideCount && (strand.nearGuides & 0xFFFFu) < cards.guideCount && (strand.nearGuides >> 16) < cards.guideCount;
			const bool carrier = s >= first && s < first + carriers;
			if (carrier) {
				ok = ok && strand.guide == s && strand.length == cardsAlone.strands[s - first].length;
				for (uint32_t i = 0; i < n; ++i)
					ok = ok && cards.points[s * n + i].position == cards.points[s * n].position && (cards.points[s * n + i].binding & 0xFFFFu) == 0;
			} else {
				ok = ok && strand.guide < first && own.contains(goes(strand));
				// One not to be seen must stay so wherever its guide goes.
				const std::span<const RestPoint> points(&cards.points[s * n], n);
				if (std::ranges::all_of(points, [&](const RestPoint& a_point) { return a_point.position == points[0].position; }))
					ok = ok && std::ranges::all_of(points, [&](const RestPoint& a_point) { return a_point.binding == 0 && a_point.bones01 == points[0].bones01 && a_point.bones23 == points[0].bones23 && a_point.weights == points[0].weights; });
			}
		}
		for (const auto& point : cards.points)
			ok = ok && std::max({ point.bones01 & 0xFFFFu, point.bones01 >> 16, point.bones23 & 0xFFFFu, point.bones23 >> 16 }) < std::max(static_cast<size_t>(cards.chainBoneBase) + cards.chainBoneCount, a_mesh.boneNames.size());
		for (size_t k = 0; ok && k < cardsAlone.guidePoints.size(); ++k)
			ok = cards.guidePoints[static_cast<size_t>(first) * cards.guidePointCount + k].position == cardsAlone.guidePoints[k].position;
		// None that is seen may be a scrap of hair, or turn a corner no hair does.
		double sum = 0.0, squares = 0.0;
		for (const auto& strand : strandsAlone.strands) {
			sum += strand.length;
			squares += strand.length * strand.length;
		}
		uint32_t seen = 0, scraps = 0, corners = 0;
		for (uint32_t s = 0; s < cards.StrandCount(); ++s) {
			const auto part = [&](uint32_t a_i) { return cards.points[s * n + a_i + 1].position - cards.points[s * n + a_i].position; };
			float length = 0.0f;
			for (uint32_t i = 0; i + 1 < n; ++i)
				length += part(i).Length();
			if (length == 0.0f)
				continue;
			++seen;
			scraps += length < std::min(2.0, 0.2 * squares / sum);
			const auto across = [&](uint32_t a_i) { return part(a_i).Dot(part(a_i + 1)) < 0.26f * part(a_i).Length() * part(a_i + 1).Length(); };
			const auto straight = [&](uint32_t a_i) { return part(a_i).Dot(part(a_i + 1)) > 0.87f * part(a_i).Length() * part(a_i + 1).Length(); };
			bool corner = false;
			for (uint32_t i = 1; i + 3 < n; ++i)
				corner |= across(i) && straight(i - 1) && straight(i + 1);
			corners += corner;
		}
		ok = ok && scraps == 0 && corners == 0;
		// Where cards give way there must be strands to be seen in their place: how deep those that run as its hair does lie
		// close about a line through the card.
		std::map<std::array<int, 3>, std::vector<std::array<float3, 2>>> cells;
		const auto cell = [](float a_x) { return static_cast<int>(std::floor(a_x / 2.0f)); };
		uint32_t open = 0;
		for (uint32_t s = 0; s < cards.StrandCount(); ++s) {
			const float place = cards.strands[s].random * 31.7f;
			const float start = cards.strands[s].width < 0.0f ? std::min(6.0f, 0.4f * cards.strands[s].length) * (place - std::floor(place)) : 0.0f;
			open += cards.strands[s].width < 0.0f;
			float along = 0.0f;
			for (uint32_t i = 0; i + 1 < n; ++i) {
				const float3 &from = cards.points[s * n + i].position, &to = cards.points[s * n + i + 1].position;
				const float length = (to - from).Length();
				if ((along += length) < start)
					continue;
				const int parts = std::max(1, static_cast<int>(std::ceil(length / 0.4f)));
				for (int k = 0; k < parts; ++k) {
					const float3 at = float3::Lerp(from, to, (static_cast<float>(k) + 0.5f) / static_cast<float>(parts));
					cells[{ cell(at.x), cell(at.y), cell(at.z) }].push_back({ at, (to - from) / static_cast<float>(parts) });
				}
			}
		}
		constexpr float kAbout = 0.4f;
		const auto deep = [&](const float3& a_at, const float3& a_normal, const float3& a_way) {
			double sum = 0.0;
			for (int k = 0; k < 27; ++k)
				if (const auto it = cells.find({ cell(a_at.x) + k % 3 - 1, cell(a_at.y) + k / 3 % 3 - 1, cell(a_at.z) + k / 9 - 1 }); it != cells.end())
					for (const auto& [at, way] : it->second) {
						const float3 off = at - a_at;
						const float height = off.Dot(a_normal);
						sum += std::abs(height) < 1.5f && (off - a_normal * height).LengthSquared() < kAbout * kAbout && std::abs(way.Dot(a_way)) >= 0.5f * way.Length() * a_way.Length() ? way.Length() : 0.0;
					}
			return sum * a_style.rootWidth / (3.14159 * kAbout * kAbout);
		};
		double covered = 0.0, hanging = 0.0, bare = 0.0;
		for (size_t i = 0; ok && i < cards.cardVertices.size(); ++i) {
			const auto &vertex = cards.cardVertices[i], &alone = cardsAlone.cardVertices[i];
			ok = vertex.along == alone.along && vertex.follow == alone.follow;
			for (size_t k = 0; k < CardsToStrands::CardVertex::kGuides && ((vertex.follow[k / 4] >> (8 * (k % 4))) & 0xFFu) != 0; ++k)
				ok = ok && vertex.Guide(k) == alone.Guide(k) + first;
		}
		for (size_t t = cards.locks.firstIndex; t + 2 < cards.cardIndices.size(); t += 3) {
			const CardVertex* v[3] = { &cards.cardVertices[cards.cardIndices[t]], &cards.cardVertices[cards.cardIndices[t + 1]], &cards.cardVertices[cards.cardIndices[t + 2]] };
			if (!v[0]->Loose() || !v[1]->Loose() || !v[2]->Loose())
				continue;
			const double size = 0.5 * (v[1]->position - v[0]->position).Cross(v[2]->position - v[0]->position).Length();
			hanging += size;
			const double share = (v[0]->Covered() + v[1]->Covered() + v[2]->Covered()) / 3.0;
			covered += size * share;
			if (share <= 0.0 || size < 1e-5 || a_mesh.coverage.Sample((v[0]->u + v[1]->u + v[2]->u) / 3.0f, (v[0]->v + v[1]->v + v[2]->v) / 3.0f) < 0.35f)
				continue;
			float3 normal = (v[1]->position - v[0]->position).Cross(v[2]->position - v[0]->position);
			normal.Normalize();
			bare += deep((v[0]->position + v[1]->position + v[2]->position) / 3.0f, normal, v[0]->Flow() + v[1]->Flow() + v[2]->Flow()) < 0.5 ? size * share : 0.0;
		}
		const double bareShare = hanging > 0.0 ? 100.0 * bare / hanging : 0.0;
		// Where locks meet they must go on doing so wherever the hair comes to rest.
		const auto moving = BuildCardMesh(cards);
		std::map<std::array<int, 3>, std::array<float3, 2>> meets;
		float apart = 0.0f;
		for (size_t t = cards.locks.firstIndex; t < cards.cardIndices.size(); ++t) {
			const auto& vertex = moving.vertices[cards.cardIndices[t]];
			const float3 at = float3::Lerp(Swung(cards, moving.movers[vertex.mover], vertex.position), Swung(cards, moving.movers[vertex.nextMover], vertex.position), vertex.Share());
			const auto rounded = [](float a_x) { return static_cast<int>(std::lround(a_x * 1000.0f)); };
			auto& [least, most] = meets.try_emplace({ rounded(vertex.position.x), rounded(vertex.position.y), rounded(vertex.position.z) }, std::array{ at, at }).first->second;
			least = float3::Min(least, at);
			most = float3::Max(most, at);
			apart = std::max(apart, (most - least).Length());
		}
		// Where the conversion left some standing, a few set over from those stand as well.
		const uint32_t stood = StandingUp(strandsAlone, cards, a_mesh), stand = StandingUp(cards, cards, a_mesh);
		ok = ok && bareShare < 0.5 && apart < 0.1f && stand <= 2 * stood + 5;
		std::printf("%-34s %u strands (%u converted) and %u guides grow under it, %u scraps and %u corners among them, %u start in the open, %u guides carry its cards; %.0f%% of what is loose covered, %.2f%% by next to nothing; %zu movers for its locks, which come apart by %.3f at most; %u strands stand up over the head, %u as converted%s\n", a_name.c_str(), seen, strandsAlone.StrandCount(), first, scraps, corners, open, carriers,
			hanging > 0.0 ? 100.0 * covered / hanging : 0.0, bareShare, moving.movers.size() - moving.lockFirstMover, apart, stand, stood, ok ? "" : "  FAILED");
		return ok;
	}
}

int main(int argc, char** argv)
{
	std::string folder;
	int failures = 0;
	for (int a = 1; a < argc; ++a) {
		if (std::string(argv[a]) == "-o" && a + 1 < argc) {
			folder = argv[++a];
			continue;
		}
		HairMeshData mesh;
		std::string name = argv[a], error;
		name = name.substr(name.find_last_of("/\\") + 1);
		StrandStyle style;
		StrandAssetData hair;
		if (!ReadMesh(argv[a], mesh)) {
			std::printf("%-34s unreadable\n", name.c_str());
			++failures;
			continue;
		}
		if (!GenerateStrands(mesh, style, hair, error)) {
			std::printf("%-34s not converted: %s\n", name.c_str(), error.c_str());
			continue;
		}
		failures += CheckGrown(name, mesh, style) ? 0 : 1;
		const size_t ownVertices = hair.cardVertices.size(), ownIndices = hair.cardIndices.size();
		if (const auto& curl = hair.paintedCurl)
			std::printf("%-34s painted with %s %.2f long swinging %.2f\n", name.c_str(), curl.coiled ? "curls" : "waves", curl.length, curl.amplitude);
		const auto start = std::chrono::steady_clock::now();
		CutLocks(hair, mesh.coverage);
		const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

		const auto& v = hair.cardVertices;
		const LockSet& set = hair.locks;
		const size_t vertices = set.firstVertex, indices = set.firstIndex, lastVertex = v.size(), lastIndex = hair.cardIndices.size();
		bool ok = set && vertices == ownVertices && indices == ownIndices && lastIndex == indices + set.indexCount && hair.lockPlaces.size() == v.size() - ownVertices;
		if (ok) {
			for (size_t i = indices; i < lastIndex; ++i)
				ok = ok && hair.cardIndices[i] >= vertices && hair.cardIndices[i] < lastVertex;
			// The hairs drawn on a sheet (CardPlace) go on from what is cut to what is not.
			std::map<std::array<float, 3>, uint32_t> places;
			size_t shared = 0, jumps = 0;
			for (size_t i = vertices; i < lastVertex; ++i) {
				if ((v[i].hair >> 16 & 0xFFu) == 0)
					continue;  // none are drawn there
				const auto [at, first] = places.try_emplace({ v[i].position.x, v[i].position.y, v[i].position.z }, v[i].place & 0xFFFFu);
				const auto off = static_cast<int>(std::max(at->second, v[i].place & 0xFFFFu) - std::min(at->second, v[i].place & 0xFFFFu)) % 32768;  // it starts again every 32 units
				shared += !first;
				jumps += !first && std::min(off, 32768 - off) > 8;
			}
			std::printf("%-34s %zu of %zu vertices at one place have their hairs apart\n", name.c_str(), jumps, shared);
			ok = ok && jumps * 1000 <= shared;
			ok = ok && std::ranges::all_of(v, [](const CardVertex& a_v) { return std::isfinite(a_v.position.x + a_v.position.y + a_v.position.z + a_v.normal.x + a_v.tangent.x); });
			// The area in space, and in the texture weighed by where it lies there.
			const auto measure = [&](size_t a_from, size_t a_to, bool a_loose) {
				std::array<double, 4> sum{};
				for (size_t t = a_from; t + 2 < a_to; t += 3) {
					const uint32_t* i = &hair.cardIndices[t];
					if (std::max({ i[0], i[1], i[2] }) >= lastVertex) {
						ok = false;
						return sum;
					}
					if (a_loose && !(v[i[0]].Loose() && v[i[1]].Loose() && v[i[2]].Loose() && v[i[0]].Carried() && v[i[1]].Carried() && v[i[2]].Carried()))
						continue;
					const double space = 0.5 * (v[i[1]].position - v[i[0]].position).Cross(v[i[2]].position - v[i[0]].position).Length();
					const double texture = 0.5 * ((v[i[1]].u - v[i[0]].u) * (v[i[2]].v - v[i[0]].v) - (v[i[2]].u - v[i[0]].u) * (v[i[1]].v - v[i[0]].v));
					sum[0] += space;
					sum[1] += texture;
					sum[2] += texture * (v[i[0]].u + v[i[1]].u + v[i[2]].u) / 3.0;
					sum[3] += space * (v[i[0]].v + v[i[1]].v + v[i[2]].v) / 3.0;
				}
				return sum;
			};
			const auto cards = measure(0, ownIndices, false), locks = measure(indices, lastIndex, false), loose = measure(0, ownIndices, true);
			double texture = 0.0;
			for (int k = 0; k < 4; ++k) {
				const double size = std::max(std::abs(cards[k]), k == 1 || k == 2 ? 0.05 : 1.0);
				texture = std::max(texture, std::abs(cards[k] - locks[k]) / size);
			}
			ok = ok && texture < 5e-3;
			// Seams: a side of a triangle that no other goes along is a rim. Locks have the rims of the cards and no more,
			// unless one kept a vertex its neighbour gave up. The
			// normals tell the sides of a card apart, so a triangle turned over shows as a rim, too.
			const auto rim = [&](size_t a_from, size_t a_to) {
				std::map<std::array<int64_t, 7>, std::pair<int, double>> edges;
				for (size_t t = a_from; t + 2 < a_to; t += 3) {
					const uint32_t* i = &hair.cardIndices[t];
					const bool front = (v[i[1]].position - v[i[0]].position).Cross(v[i[2]].position - v[i[0]].position).Dot(v[i[0]].normal + v[i[1]].normal + v[i[2]].normal) > 0.0f;
					for (size_t k = 0; k < 3; ++k) {
						const float3 &a = v[i[k]].position, &b = v[i[(k + 1) % 3]].position;
						const auto q = [](float a_x) { return static_cast<int64_t>(std::llround(a_x * 1000.0f)); };
						const std::array<int64_t, 3> from{ q(a.x), q(a.y), q(a.z) }, to{ q(b.x), q(b.y), q(b.z) };
						if (from == to)
							continue;
						const auto& [lo, hi] = std::minmax(from, to);
						auto& edge = edges[{ lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], front }];
						edge.first += from < to ? 1 : -1;
						edge.second = (b - a).Length();
					}
				}
				std::array<double, 2> length{};
				for (const auto& [key, edge] : edges) {
					length[0] += std::abs(edge.first) * edge.second;
					length[1] += edge.second;
				}
				return length;
			};
			const auto rimCards = rim(0, ownIndices), rimLocks = rim(indices, lastIndex);
			const double seams = 100.0 * (rimLocks[0] - rimCards[0]) / rimLocks[1];
			ok = ok && seams < 1.0;
			for (size_t i = vertices; i < lastVertex; ++i)
				for (size_t k = 0; v[i].Carried() && k < CardsToStrands::CardVertex::kGuides; ++k)
					ok = ok && v[i].Guide(k) < hair.guideCount;

			// The two sides of a card modelled twice stay copies of each other, in the cards and in the locks.
			const auto paired = [](size_t a_from, size_t a_to, const auto& a_at) {
				std::map<std::array<std::array<int64_t, 3>, 3>, std::pair<int, double>> found;
				for (size_t t = a_from; t + 2 < a_to; t += 3) {
					std::array<std::array<int64_t, 3>, 3> key;
					for (size_t k = 0; k < 3; ++k) {
						const auto p = a_at(t + k);
						key[k] = { std::llround(p.x * 10000.0), std::llround(p.y * 10000.0), std::llround(p.z * 10000.0) };
					}
					std::ranges::sort(key);
					auto& here = found[key];
					++here.first;
					here.second += 0.5 * (a_at(t + 1) - a_at(t)).Cross(a_at(t + 2) - a_at(t)).Length();
				}
				double all = 0.0, twice = 0.0;
				for (const auto& [key, here] : found) {
					all += here.second;
					twice += here.first > 1 ? here.second : 0.0;
				}
				return all > 0.0 ? 100.0 * twice / all : 0.0;
			};
			const auto converted = [&](size_t a_i) { return v[hair.cardIndices[a_i]].position; };
			const double twiceMesh = paired(0, mesh.indices.size(), [&](size_t a_i) { return mesh.positions[mesh.indices[a_i]]; });
			const double twiceCards = paired(0, ownIndices, converted), twiceLocks = paired(indices, lastIndex, converted);
			ok = ok && twiceCards > twiceMesh - 1.0 && twiceLocks > twiceMesh - 1.0;

			// The vertices of one lock at one place go alike, whichever side of the card they are on, or it
			// would tear. A lock is told by a byte, which locks side by side never share.
			std::map<std::array<int64_t, 3>, std::set<std::pair<uint32_t, std::array<uint32_t, 8>>>> ways;
			for (size_t i = vertices; i < lastVertex; ++i) {
				const uint32_t lock = (v[i].hair >> 16) & 0xFFu;
				if (lock == 0 || !v[i].Loose())
					continue;
				const auto q = [](float a_x) { return static_cast<int64_t>(std::llround(a_x * 1000.0f)); };
				ways[{ q(v[i].position.x), q(v[i].position.y), q(v[i].position.z) }].insert({ lock, { v[i].guides[0], v[i].guides[1], v[i].guides[2], v[i].along[0], v[i].along[1], v[i].along[2], v[i].follow[0], v[i].follow[1] } });
			}
			size_t apart = 0;
			for (const auto& [place, here] : ways)
				for (auto first = here.begin(); first != here.end(); ++first)
					for (auto second = std::next(first); second != here.end() && second->first == first->first; ++second)
						apart += Differ(first->second, second->second);
			// How far across the hair the cut triangles reach: a lock's width, or less.
			double cut = 0.0;
			std::vector<double> widths;
			for (size_t t = indices; t + 2 < lastIndex; t += 3) {
				const uint32_t* i = &hair.cardIndices[t];
				const auto place = [&](int a_k) { return std::pair{ static_cast<float>(v[i[a_k]].place & 0xFFFF) / 1024.0f, static_cast<float>(v[i[a_k]].place >> 16) / 256.0f }; };
				const auto [least, most] = std::minmax({ place(0).first, place(1).first, place(2).first });
				if (!v[i[0]].Loose() || ((v[i[0]].hair >> 16) & 0xFF) == 0 || most - least < 1e-3f)
					continue;
				const double space = 0.5 * (v[i[1]].position - v[i[0]].position).Cross(v[i[2]].position - v[i[0]].position).Length();
				cut += space;
				widths.push_back(most - least);
			}
			// The locks swung by their movers, and every vertex by its own guides.
			const auto moving = BuildCardMesh(hair);
			const size_t firstMover = moving.lockFirstMover, endMover = moving.movers.size();
			std::vector<float> misses;
			float swung = 0.0f;
			for (size_t i = vertices; i < lastVertex; ++i) {
				const auto& vertex = moving.vertices[i];
				ok = ok && vertex.mover >= firstMover && vertex.mover < endMover && vertex.nextMover >= firstMover && vertex.nextMover < endMover;
				if (vertex.mover >= moving.movers.size() || vertex.nextMover >= moving.movers.size() || !v[i].Carried())
					continue;
				const float3 own = Swung(hair, { v[i].position, v[i].bones01, v[i].bones23, v[i].weights, v[i].guides, v[i].along, v[i].follow }, v[i].position);
				misses.push_back((float3::Lerp(Swung(hair, moving.movers[vertex.mover], v[i].position), Swung(hair, moving.movers[vertex.nextMover], v[i].position), vertex.Share()) - own).Length());
				swung = std::max(swung, (own - v[i].position).Length());
			}
			std::ranges::sort(misses);
			const auto miss = [&](double a_p) { return misses.empty() ? 0.0f : misses[static_cast<size_t>(a_p * static_cast<double>(misses.size() - 1))]; };
			ok = ok && miss(0.5) < 0.02f && miss(0.99) < 0.2f;
			std::printf("%-34s %zu movers for the cards, %zu for the locks; swung up to %.1f units they miss by %.4f (median), %.3f (99%%), %.2f (most)\n", name.c_str(), firstMover, endMover - firstMover, swung, miss(0.5), miss(0.99), miss(1.0));
			ok = CheckStrands(hair, moving, name) && ok;
			std::ranges::sort(widths);
			const auto at = [&](double a_p) { return widths.empty() ? 0.0 : widths[static_cast<size_t>(a_p * static_cast<double>(widths.size() - 1))]; };
			ok = ok && apart <= 5;
			size_t swinging = 0, unknown = 0;
			for (size_t i = 0; i < ownVertices; ++i) {
				swinging += v[i].Carried();
				unknown += (v[i].hair & 0xFFFFu) == 0;
			}
			std::printf("%-34s %3zu%% swings, flow unknown on %zu, %6zu>%7zu vertices, %6zu>%7zu triangles, %5.0f ms, spans %.2f %.2f %.2f, %3.0f%% cut, off %.1e, %zu apart, %u woven pieces, triangles %u swing as ropes and %u stay, two-sided %.0f %.0f %.0f%%, seams %.2f%%%s\n", name.c_str(), 100 * swinging / std::max<size_t>(ownVertices, 1), unknown, ownVertices, lastVertex - vertices, ownIndices / 3,
				(lastIndex - indices) / 3, took, at(0.1), at(0.5), at(0.95), loose[0] > 0.0 ? 100.0 * cut / loose[0] : 0.0, texture, apart, hair.conversion.wovenPieces, hair.conversion.chainTriangles, hair.conversion.cardTriangles, twiceMesh, twiceCards, twiceLocks, seams, ok ? "" : "  FAIL");
			if (!folder.empty()) {
				std::ofstream file(folder + "/" + name + ".locks", std::ios::binary);
				for (size_t t = indices; t < lastIndex; ++t) {
					const auto& x = v[hair.cardIndices[t]];
					const float row[8] = { x.position.x, x.position.y, x.position.z, x.u, x.v, static_cast<float>((x.hair >> 16) & 0xFF), static_cast<float>(x.place & 0xFFFF) / 1024.0f, static_cast<float>(x.place >> 16) / 256.0f };
					file.write(reinterpret_cast<const char*>(row), sizeof(row));
				}
			}
		}
		failures += !ok;
	}
	return failures > 0;
}
