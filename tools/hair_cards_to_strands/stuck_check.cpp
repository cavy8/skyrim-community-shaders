// Finds hair that hangs but does not move: long hair the conversion took for a bun, a tie or held hair.
//
//   stuck_check [--render DIR] [--list files.txt] [mesh.ctsm ...]
//
// Converts each hair as the game's Strands look does (Settings::carryCards) and measures its painted cards.
// Hair hangs where it is lower than the skull's middle and more than 3 units off the scalp. Of that hair it is
// stuck where it takes less than a quarter of its guides' motion, or where its guides are held there.
//
// One line per hair: the area hanging, the area of it stuck, and of the connected piece with the most of it below the
// neck (8 units under the skull's middle): that area, how low and how far off the head it reaches, and how it was
// read. Hair with more than 25 square units of one piece stuck below the neck fails: braids, locs and tails all swing,
// while hair drawn tight round the nape into one stays.
//
// --render draws each hair from the front, the side and the back: loose hair that moves blue, braids that move
// green, held hair on the head grey, stuck hair red.
//
// Build (from a Visual Studio developer shell):
//   cl /std:c++latest /O2 /EHsc /I src/Features/HairStrands/CardsToStrands tools/hair_cards_to_strands/stuck_check.cpp
//       src/Features/HairStrands/CardsToStrands/CardsToStrands.cpp src/Features/HairStrands/CardsToStrands/Groom.cpp

#define main ConvertMain
#include "convert.cpp"
#undef main

#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <numeric>
#include <thread>

namespace
{
	constexpr float kOffScalp = 3.0f;     // units: nearer hair lies on the head
	constexpr float kLeastShare = 0.25f;  // of its guides' motion: hair taking less does not move
	constexpr float kMostHold = 0.9f;     // hair held firmer than this does not move
	constexpr float kMostStuck = 25.0f;   // square units, of one piece...
	constexpr float kNeck = 8.0f;         // ...this many units under the skull's middle and lower
	constexpr float kPainted = 0.3f;      // alpha
	constexpr int kPicture = 460;         // pixels, of each view

	struct Face
	{
		std::array<uint32_t, 3> v{};
		float area = 0.0f;
		bool hangs = false;
		bool stuck = false;
		bool held = false;
		Region region = Region::Strands;
	};

	void Draw(const std::string& a_path, const Result& a_result, const CardMesh& a_mesh, const std::vector<Face>& a_faces)
	{
		std::vector<uint8_t> picture(static_cast<size_t>(kPicture) * 3 * kPicture * 3, 255);
		Vec3 low(1e9f), high(-1e9f);
		for (const auto& v : a_result.cardVertices) {
			low = Vec3::Min(low, v.position);
			high = Vec3::Max(high, v.position);
		}
		const Vec3 middle = (low + high) * 0.5f, size = high - low;
		const float scale = (kPicture - 10) / std::max({ size.x, size.y, size.z });
		for (int view = 0; view < 3; ++view) {
			std::vector<float> depth(static_cast<size_t>(kPicture) * kPicture, -1e9f);
			// x to the right, y towards the viewer: from the front (+y), the side (+x) and the back (-y).
			const auto place = [&](const Vec3& a_p) {
				const Vec3 p = a_p - middle;
				const float across = view == 0 ? -p.x : view == 1 ? p.y :
				                                                    p.x;
				const float near = view == 0 ? p.y : view == 1 ? p.x :
				                                                 -p.y;
				return Vec3(across * scale + kPicture * 0.5f, kPicture * 0.5f - p.z * scale, near);
			};
			for (const auto& face : a_faces) {
				const auto& va = a_result.cardVertices[face.v[0]];
				const auto& vb = a_result.cardVertices[face.v[1]];
				const auto& vc = a_result.cardVertices[face.v[2]];
				const Vec3 a = place(va.position), b = place(vb.position), c = place(vc.position);
				const float whole = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
				if (std::abs(whole) < 1e-6f)
					continue;
				const Vec3 normal = (vb.position - va.position).Cross(vc.position - va.position).Normalized();
				const Vec3 to = view == 0 ? Vec3(0.3f, 0.9f, 0.3f) : view == 1 ? Vec3(0.9f, 0.3f, 0.3f) :
				                                                                 Vec3(-0.3f, -0.9f, 0.3f);
				const float light = 0.45f + 0.55f * std::abs(normal.Dot(to));
				const Vec3 colour = face.stuck ? Vec3(230, 40, 30) : face.region == Region::Strands ? Vec3(90, 140, 235) :
				                                                 face.hangs                         ? Vec3(70, 190, 90) :
				                                                                                      Vec3(165, 165, 165);
				const int x0 = std::max(0, static_cast<int>(std::min({ a.x, b.x, c.x }))), x1 = std::min(kPicture - 1, static_cast<int>(std::max({ a.x, b.x, c.x })) + 1);
				const int y0 = std::max(0, static_cast<int>(std::min({ a.y, b.y, c.y }))), y1 = std::min(kPicture - 1, static_cast<int>(std::max({ a.y, b.y, c.y })) + 1);
				for (int y = y0; y <= y1; ++y) {
					for (int x = x0; x <= x1; ++x) {
						const float px = x + 0.5f, py = y + 0.5f;
						const float u = ((px - a.x) * (c.y - a.y) - (py - a.y) * (c.x - a.x)) / whole;
						const float w = ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x)) / whole;
						if (u < 0.0f || w < 0.0f || u + w > 1.0f)
							continue;
						const float z = a.z + (b.z - a.z) * u + (c.z - a.z) * w;
						const size_t at = static_cast<size_t>(y) * kPicture + x;
						const Vec2 uv = va.uv + (vb.uv - va.uv) * u + (vc.uv - va.uv) * w;
						if (z <= depth[at] || a_mesh.coverage.Sample(uv.x, uv.y) < kPainted)
							continue;
						depth[at] = z;
						float shade = light;
						if (!a_mesh.coverage.shade.empty()) {
							const auto tx = static_cast<int>((uv.x - std::floor(uv.x)) * a_mesh.coverage.width) % static_cast<int>(a_mesh.coverage.width);
							const auto ty = static_cast<int>((uv.y - std::floor(uv.y)) * a_mesh.coverage.height) % static_cast<int>(a_mesh.coverage.height);
							shade *= 0.55f + 0.7f * a_mesh.coverage.shade[static_cast<size_t>(ty) * a_mesh.coverage.width + tx] / 255.0f;
						}
						auto* pixel = &picture[(static_cast<size_t>(y) * kPicture * 3 + view * kPicture + x) * 3];
						for (int k = 0; k < 3; ++k)
							pixel[k] = static_cast<uint8_t>(std::clamp(colour[k] * shade, 0.0f, 255.0f));
					}
				}
			}
		}
		std::ofstream out(a_path, std::ios::binary);
		out << "P6\n"
			<< kPicture * 3 << ' ' << kPicture << "\n255\n";
		out.write(reinterpret_cast<const char*>(picture.data()), static_cast<std::streamsize>(static_cast<size_t>(kPicture) * 3 * kPicture * 3));
	}

	/** @brief One hair's line; sets o_fails, and o_score to its largest stuck piece. */
	std::string Check(const std::string& a_path, const std::string& a_render, bool& o_fails, float& o_score)
	{
		std::string name = a_path.substr(a_path.find_last_of("/\\") + 1);
		name = name.substr(0, name.rfind('.'));
		const auto mesh = ReadMesh(a_path.c_str());
		Settings settings;
		settings.carryCards = true;
		Result result;
		std::string error;
		char line[320];
		if (!Convert(mesh, settings, result, error)) {
			std::snprintf(line, sizeof(line), "%-24s not converted: %s", name.c_str(), error.c_str());
			return line;
		}
		std::vector<Face> faces(result.cardIndices.size() / 3);
		std::vector<float> holds(result.cardVertices.size());
		for (size_t i = 0; i < holds.size(); ++i) {
			const auto& v = result.cardVertices[i];
			float hold = 0.0f;
			for (size_t g = 0; g < CardVertex::kGuides; ++g) {
				if (v.guideWeights[g] <= 0.0f)
					continue;
				const auto k = std::min(static_cast<uint32_t>(v.along[g] + 0.5f), result.pointsPerStrand - 1);
				hold += v.guideWeights[g] * result.points[static_cast<size_t>(v.guides[g]) * result.pointsPerStrand + k].hold;
			}
			holds[i] = v.Carried() ? hold : 1.0f;
		}
		const auto& scalp = result.scalp;
		float hanging = 0.0f, stuck = 0.0f;
		std::map<std::array<float, 3>, uint32_t> places;
		std::vector<uint32_t> parent;
		const auto find = [&](uint32_t a_i) {
			while (parent[a_i] != a_i)
				a_i = parent[a_i] = parent[parent[a_i]];
			return a_i;
		};
		std::vector<uint32_t> placeOf(result.cardVertices.size());
		for (size_t i = 0; i < placeOf.size(); ++i) {
			const auto& p = result.cardVertices[i].position;
			const auto [it, fresh] = places.try_emplace({ p.x, p.y, p.z }, static_cast<uint32_t>(parent.size()));
			if (fresh)
				parent.push_back(it->second);
			placeOf[i] = it->second;
		}
		for (size_t f = 0; f < faces.size(); ++f) {
			auto& face = faces[f];
			Vec3 at;
			Vec2 uv;
			float share = 0.0f, hold = 0.0f;
			bool loose = false;
			for (int k = 0; k < 3; ++k) {
				face.v[k] = result.cardIndices[f * 3 + k];
				const auto& v = result.cardVertices[face.v[k]];
				at += v.position / 3.0f;
				uv += v.uv / 3.0f;
				share += v.share * (v.Carried() ? 1.0f : 0.0f) / 3.0f;
				hold += holds[face.v[k]] / 3.0f;
				loose |= v.loose;
			}
			face.region = loose ? Region::Strands : Region::Cards;
			if (mesh.coverage.Sample(uv.x, uv.y) < kPainted)
				continue;
			const auto& a = result.cardVertices[face.v[0]].position;
			face.area = (result.cardVertices[face.v[1]].position - a).Cross(result.cardVertices[face.v[2]].position - a).Length() * 0.5f;
			face.hangs = at.z < scalp.centre.z && scalp.Height(at) > kOffScalp;
			if (!face.hangs)
				continue;
			hanging += face.area;
			face.stuck = share < kLeastShare || hold > kMostHold;
			face.held = hold > kMostHold;
			if (!face.stuck)
				continue;
			stuck += face.area;
			for (int k = 1; k < 3; ++k)
				parent[find(placeOf[face.v[k]])] = find(placeOf[face.v[0]]);
		}
		// Sheets stuck side by side are one piece: joined where they come within a cell of each other.
		std::map<std::array<int, 3>, uint32_t> cells;
		for (const auto& face : faces) {
			if (!face.stuck)
				continue;
			const auto& p = result.cardVertices[face.v[0]].position;
			const std::array<int, 3> cell{ static_cast<int>(std::floor(p.x / 1.5f)), static_cast<int>(std::floor(p.y / 1.5f)), static_cast<int>(std::floor(p.z / 1.5f)) };
			const auto [it, fresh] = cells.try_emplace(cell, placeOf[face.v[0]]);
			if (!fresh)
				parent[find(placeOf[face.v[0]])] = find(it->second);
		}
		struct Piece
		{
			float area = 0.0f, low = 1e9f, off = 0.0f;  // of its part below the neck
			float kept = 0.0f, held = 0.0f;             // of the area: read as a braid, a tie or held hair; loose, but its guides are held
		};
		std::map<uint32_t, Piece> pieces;
		for (const auto& face : faces) {
			if (!face.stuck)
				continue;
			auto& piece = pieces[find(placeOf[face.v[0]])];
			const auto& p = result.cardVertices[face.v[0]].position;
			if (p.z > scalp.centre.z - kNeck)
				continue;
			piece.area += face.area;
			if (face.region == Region::Cards)
				piece.kept += face.area;
			else if (face.held)
				piece.held += face.area;
			piece.low = std::min(piece.low, p.z - scalp.centre.z);
			piece.off = std::max(piece.off, scalp.Height(p));
		}
		Piece worst;
		int count = 0;
		for (const auto& [root, piece] : pieces) {
			count += piece.area > kMostStuck;
			if (piece.area > worst.area)
				worst = piece;
		}
		o_fails = count > 0;
		o_score = worst.area;
		std::snprintf(line, sizeof(line), "%-24s hanging %7.0f stuck %7.0f (%3.0f%%)  below the neck %6.0f, down to %5.1f, %5.1f off the head, %3.0f%% kept %3.0f%% held  pieces %d%s", name.c_str(), hanging, stuck,
			hanging > 0.0f ? 100.0f * stuck / hanging : 0.0f, worst.area, worst.area > 0.0f ? worst.low : 0.0f, worst.off,
			worst.area > 0.0f ? 100.0f * worst.kept / worst.area : 0.0f, worst.area > 0.0f ? 100.0f * worst.held / worst.area : 0.0f, count, o_fails ? "  STUCK" : "");
		if (!a_render.empty())
			Draw(a_render + "/" + name + ".ppm", result, mesh, faces);
		return line;
	}
}

int main(int argc, char** argv)
{
	std::string render;
	std::vector<std::string> files;
	for (int i = 1; i < argc; ++i) {
		const std::string key = argv[i];
		if (key == "--render" && i + 1 < argc) {
			render = argv[++i];
		} else if (key == "--list" && i + 1 < argc) {
			std::ifstream in(argv[++i]);
			for (std::string file; std::getline(in, file);)
				if (!file.empty())
					files.push_back(file);
		} else {
			files.push_back(key);
		}
	}
	std::vector<std::pair<float, std::string>> lines(files.size());
	std::atomic<size_t> next{ 0 };
	std::atomic<int> failures{ 0 };
	std::vector<std::thread> threads;
	for (unsigned t = 0; t < std::min(10u, std::max(1u, std::thread::hardware_concurrency())); ++t) {
		threads.emplace_back([&] {
			for (size_t i; (i = next++) < files.size();) {
				bool fails = false;
				try {
					lines[i].second = Check(files[i], render, fails, lines[i].first);
				} catch (const std::exception& e) {
					lines[i].second = files[i] + ": " + e.what();
				}
				failures += fails;
			}
		});
	}
	for (auto& thread : threads)
		thread.join();
	std::ranges::stable_sort(lines, std::greater{}, &std::pair<float, std::string>::first);
	for (const auto& [score, line] : lines)
		std::printf("%s\n", line.c_str());
	std::printf("%d of %zu hold hanging hair still\n", failures.load(), files.size());
	return failures > 0 ? 1 : 0;
}
