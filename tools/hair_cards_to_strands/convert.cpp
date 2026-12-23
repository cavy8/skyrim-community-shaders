// Command-line front end for the engine-agnostic hair cards to strands conversion
// (src/Features/HairStrands/CardsToStrands). Builds on any platform with a C++20 compiler:
//
//   g++ -std=c++20 -O2 -I src/Features/HairStrands/CardsToStrands
//       tools/hair_cards_to_strands/convert.cpp
//       src/Features/HairStrands/CardsToStrands/CardsToStrands.cpp
//       src/Features/HairStrands/CardsToStrands/Groom.cpp -o build/cards_to_strands
//   (one command; check.py builds it the same way)
//
//   cards_to_strands <mesh.ctsm> <out.ctsr> [key=value ...]
//
// Settings keys match CardsToStrands::Settings (density, segmentLength, clumpSize, ...), plus
// seeding=auto|scalp|area, flowAxis=auto|v|-v|u|-u, keepWoven=0|1, keepFlat=0|1, and excludeUV / chainUV
// rectangles as minU,minV,maxU,maxV (each may be given more than once), and regions=<file>: one
// byte per mesh triangle, a CardsToStrands::RegionChoice (0 Auto, 1 Strands, 2 Cards, 3 Chain),
// as Settings::triangleRegions; flow=<file>: one byte per mesh triangle, a FlowChoice (0 Auto,
// 1 Reverse), as Settings::triangleFlow; and attach=x,y,z[,radius] (more than once for more), as
// Settings::attachPoints; and groom.<key>=value for Settings::groom (groom.density,
// groom.guideSpacing, groom.maxGuideDistance, groom.clumpSize, ...). The file formats are
// written and read by tools/hair_cards_to_strands/ctsio.py; see that file for the layout.

#include "CardsToStrands.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace CardsToStrands;

namespace
{
	class Reader
	{
	public:
		explicit Reader(const char* a_path) :
			in(a_path, std::ios::binary)
		{
			if (!in)
				throw std::runtime_error(std::string("cannot open ") + a_path);
		}

		template <class T>
		T Get()
		{
			T value{};
			in.read(reinterpret_cast<char*>(&value), sizeof(T));
			if (!in)
				throw std::runtime_error("truncated mesh file");
			return value;
		}

		template <class T>
		void Fill(std::vector<T>& o_values, size_t a_count)
		{
			o_values.resize(a_count);
			if (a_count)
				in.read(reinterpret_cast<char*>(o_values.data()), sizeof(T) * a_count);
			if (!in)
				throw std::runtime_error("truncated mesh file");
		}

	private:
		std::ifstream in;
	};

	CardMesh ReadMesh(const char* a_path)
	{
		Reader r(a_path);
		if (r.Get<uint32_t>() != 0x4D535443u)  // "CTSM"
			throw std::runtime_error("not a CTSM mesh file");
		if (r.Get<uint32_t>() != 1)
			throw std::runtime_error("unsupported CTSM version");
		CardMesh mesh;
		const auto vertices = r.Get<uint32_t>();
		const auto indices = r.Get<uint32_t>();
		const auto bones = r.Get<uint32_t>();
		const auto hasNormals = r.Get<uint32_t>();
		r.Fill(mesh.positions, vertices);
		if (hasNormals)
			r.Fill(mesh.normals, vertices);
		r.Fill(mesh.uvs, vertices);
		r.Fill(mesh.boneIndices, vertices);
		r.Fill(mesh.boneWeights, vertices);
		r.Fill(mesh.indices, indices);
		for (uint32_t b = 0; b < bones; ++b) {
			const auto length = r.Get<uint32_t>();
			std::vector<char> name;
			r.Fill(name, length);
			mesh.boneNames.emplace_back(name.begin(), name.end());
			mesh.boneBindPositions.push_back(r.Get<Vec3>());
		}
		mesh.coverage.width = r.Get<uint32_t>();
		mesh.coverage.height = r.Get<uint32_t>();
		const size_t texels = static_cast<size_t>(mesh.coverage.width) * mesh.coverage.height;
		r.Fill(mesh.coverage.alpha, texels);
		r.Fill(mesh.coverage.shade, texels);
		mesh.flow.width = r.Get<uint32_t>();
		mesh.flow.height = r.Get<uint32_t>();
		r.Fill(mesh.flow.rg, static_cast<size_t>(mesh.flow.width) * mesh.flow.height * 2);
		return mesh;
	}

	void Apply(Settings& io_settings, const std::string& a_key, const std::string& a_value)
	{
		const auto number = [&] { return std::stof(a_value); };
		if (a_key == "seeding")
			io_settings.seeding = a_value == "area" ? Seeding::Area : (a_value == "scalp" || a_value == "roots" ? Seeding::Scalp : Seeding::Auto);
		else if (a_key == "flowAxis")
			io_settings.flowAxis = a_value == "v" ? FlowAxis::V : a_value == "-v" ? FlowAxis::NegV :
			                                                  a_value == "u"      ? FlowAxis::U :
			                                                  a_value == "-u"     ? FlowAxis::NegU :
			                                                                        FlowAxis::Auto;
		else if (a_key == "density")
			io_settings.density = number();
		else if (a_key == "segmentLength")
			io_settings.segmentLength = number();
		else if (a_key == "lengthScale")
			io_settings.lengthScale = number();
		else if (a_key == "volume")
			io_settings.volume = number();
		else if (a_key == "layerJitter")
			io_settings.layerJitter = number();
		else if (a_key == "clumpStrength")
			io_settings.clumpStrength = number();
		else if (a_key == "clumpSize")
			io_settings.clumpSize = number();
		else if (a_key == "clumpTwist")
			io_settings.clumpTwist = number();
		else if (a_key == "fill")
			io_settings.fill = number();
		else if (a_key == "shortLength")
			io_settings.shortLength = number();
		else if (a_key == "coverageThreshold")
			io_settings.coverageThreshold = number();
		else if (a_key == "tipVariation")
			io_settings.tipVariation = number();
		else if (a_key == "seed")
			io_settings.seed = static_cast<uint32_t>(std::stoul(a_value));
		else if (a_key.starts_with("groom.")) {
			GroomSettings& g = io_settings.groom;
			const std::string key = a_key.substr(6);
			if (key == "density")
				g.density = number();
			else if (key == "guideSpacing")
				g.guideSpacing = number();
			else if (key == "guidePoints")
				g.guidePoints = static_cast<uint32_t>(std::stoul(a_value));
			else if (key == "maxGuideDistance")
				g.maxGuideDistance = number();
			else if (key == "clumpSize")
				g.clumpSize = number();
			else if (key == "clumpStrength")
				g.clumpStrength = number();
			else if (key == "clumpProfile")
				g.clumpProfile = number();
			else if (key == "subClumpSize")
				g.subClumpSize = number();
			else if (key == "subClumpStrength")
				g.subClumpStrength = number();
			else if (key == "twist")
				g.twist = number();
			else if (key == "lengthVariation")
				g.lengthVariation = number();
			else if (key == "frizz")
				g.frizz = number();
			else if (key == "flyaways")
				g.flyaways = number();
			else if (key == "fillVolume")
				g.fillVolume = number();
			else if (key == "followCards")
				g.followCards = number();
			else if (key == "cardReach")
				g.cardReach = number();
			else if (key == "keepOutside")
				g.keepOutside = a_value != "0";
			else
				throw std::runtime_error("unknown setting " + a_key);
		} else if (a_key == "keepWoven")
			io_settings.keepWoven = a_value != "0";
		else if (a_key == "keepFlat")
			io_settings.keepFlat = a_value != "0";
		else if (a_key == "regions") {
			std::ifstream in(a_value, std::ios::binary);
			if (!in)
				throw std::runtime_error("cannot open " + a_value);
			const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			io_settings.triangleRegions.clear();
			for (const char byte : bytes)
				io_settings.triangleRegions.push_back(static_cast<RegionChoice>(std::min<uint8_t>(static_cast<uint8_t>(byte), 3)));
		} else if (a_key == "flow") {
			std::ifstream in(a_value, std::ios::binary);
			if (!in)
				throw std::runtime_error("cannot open " + a_value);
			const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			io_settings.triangleFlow.clear();
			for (const char byte : bytes)
				io_settings.triangleFlow.push_back(static_cast<FlowChoice>(std::min<uint8_t>(static_cast<uint8_t>(byte), 1)));
		} else if (a_key == "excludeUV" || a_key == "chainUV" || a_key == "attach") {
			std::vector<float> values;
			for (size_t at = 0; at <= a_value.size();) {
				const size_t comma = a_value.find(',', at);
				values.push_back(std::stof(a_value.substr(at, comma - at)));
				at = comma == std::string::npos ? a_value.size() + 1 : comma + 1;
			}
			if (a_key == "attach") {
				if (values.size() != 3 && values.size() != 4)
					throw std::runtime_error("attach takes x,y,z[,radius]");
				io_settings.attachPoints.push_back({ Vec3(values[0], values[1], values[2]), values.size() == 4 ? values[3] : AttachPoint{}.radius });
			} else {
				if (values.size() != 4)
					throw std::runtime_error(a_key + " takes minU,minV,maxU,maxV");
				(a_key == "chainUV" ? io_settings.chainUV : io_settings.excludeUV).push_back({ values[0], values[1], values[2], values[3] });
			}
		} else
			throw std::runtime_error("unknown setting " + a_key);
	}

	template <class T>
	void Put(std::ofstream& a_out, const T& a_value)
	{
		a_out.write(reinterpret_cast<const char*>(&a_value), sizeof(T));
	}

	void WriteResult(const char* a_path, const Result& a_result)
	{
		std::ofstream out(a_path, std::ios::binary);
		if (!out)
			throw std::runtime_error(std::string("cannot write ") + a_path);
		Put(out, 0x52535443u);  // "CTSR"
		Put(out, 4u);
		Put(out, a_result.pointsPerStrand);
		Put(out, a_result.StrandCount());
		Put(out, a_result.guideCount);
		for (const auto& p : a_result.points) {
			Put(out, p.position);
			Put(out, p.normal);
			Put(out, p.uv);
			Put(out, p.t);
			Put(out, p.bones);
			Put(out, p.weights);
		}
		for (const auto& s : a_result.strands) {
			Put(out, s.length);
			Put(out, s.random);
			Put(out, s.guide);
			Put(out, s.clumpRandom);
			Put(out, s.cardGuide);
			Put(out, static_cast<uint32_t>(s.scalpRooted));
		}
		Put(out, a_result.headBone);
		Put(out, a_result.headCentre);
		Put(out, a_result.headRadius);
		Put(out, a_result.scalp.centre);
		Put(out, a_result.scalp.sphereRadius);
		Put(out, static_cast<uint32_t>(a_result.scalp.fitted));
		Put(out, a_result.scalp.radii);
		const auto& st = a_result.stats;
		for (uint32_t v : { st.totalTriangles, st.convertedTriangles, st.cardGuides, st.redundantGuides, st.rootedGuides, st.continuedGuides, st.mergedGuides, st.bridgedGuides, st.droppedGuides, static_cast<uint32_t>(st.seedingUsed) })
			Put(out, v);
		Put(out, st.flowMapShare);
		for (uint32_t v : { st.gatheredGuides, st.tiedGuides, st.cardTriangles, st.chainTriangles, st.wovenPieces })
			Put(out, v);
		Put(out, static_cast<uint32_t>(a_result.guides.size()));
		for (const auto& guide : a_result.guides) {
			Put(out, static_cast<uint32_t>(guide.kind));
			Put(out, guide.strands);
			Put(out, guide.tie);
			Put(out, static_cast<uint32_t>(guide.path.size()));
			for (const auto& p : guide.path)
				Put(out, p);
		}
		Put(out, static_cast<uint32_t>(a_result.triangleRegions.size()));
		for (const Region region : a_result.triangleRegions)
			Put(out, static_cast<uint8_t>(region));
		Put(out, static_cast<uint32_t>(a_result.chains.size()));
		for (const auto& chain : a_result.chains) {
			Put(out, static_cast<uint32_t>(chain.joints.size()));
			Put(out, chain.pinnedJoints);
			Put(out, chain.radius);
			Put(out, chain.parentBone);
			Put(out, chain.firstBone);
			Put(out, chain.triangles);
			for (const auto& p : chain.joints)
				Put(out, p);
		}
		Put(out, static_cast<uint32_t>(a_result.ties.size()));
		for (const auto& tie : a_result.ties) {
			Put(out, tie.centre);
			Put(out, tie.radius);
			Put(out, tie.chain);
			Put(out, tie.gathered);
			Put(out, tie.tails);
		}
		Put(out, a_result.chainBoneBase);
		Put(out, a_result.chainBoneCount);
		Put(out, static_cast<uint32_t>(a_result.cardVertices.size()));
		for (const auto& v : a_result.cardVertices) {
			Put(out, v.position);
			Put(out, v.normal);
			Put(out, v.tangent);
			Put(out, v.bitangent);
			Put(out, v.uv);
			Put(out, v.bones);
			Put(out, v.weights);
			Put(out, v.source);
		}
		Put(out, static_cast<uint32_t>(a_result.cardIndices.size()));
		for (uint32_t i : a_result.cardIndices)
			Put(out, i);
		Put(out, static_cast<uint32_t>(a_result.groomGuides.size()));
		for (const auto& guide : a_result.groomGuides) {
			Put(out, guide.cardGuide);
			Put(out, static_cast<uint32_t>(guide.points.size()));
			for (const auto& p : guide.points)
				Put(out, p.position);
		}
		Put(out, static_cast<uint32_t>(a_result.partings.size()));
		for (const auto& line : a_result.partings) {
			Put(out, static_cast<uint32_t>(line.points.size()));
			for (const auto& p : line.points)
				Put(out, p);
		}
		for (const auto& s : a_result.strands)
			Put(out, s.cell);
		for (const auto& s : a_result.strands)
			Put(out, s.groomGuide);
		Put(out, a_result.paintedCurl.amplitude);
		Put(out, a_result.paintedCurl.length);
		Put(out, static_cast<uint32_t>(a_result.paintedCurl.coiled));
		for (const auto& s : a_result.strands) {
			Put(out, s.curl);
			Put(out, s.curlShift);
		}
	}
}

int main(int argc, char** argv)
{
	if (argc < 3) {
		std::cerr << "usage: cards_to_strands <mesh.ctsm> <out.ctsr> [key=value ...]\n";
		return 2;
	}
	try {
		const CardMesh mesh = ReadMesh(argv[1]);
		Settings settings;
		for (int i = 3; i < argc; ++i) {
			const char* eq = std::strchr(argv[i], '=');
			if (!eq)
				throw std::runtime_error(std::string("expected key=value: ") + argv[i]);
			Apply(settings, std::string(argv[i], static_cast<size_t>(eq - argv[i])), std::string(eq + 1));
		}
		Result result;
		std::string error;
		const auto start = std::chrono::steady_clock::now();
		if (!Convert(mesh, settings, result, error)) {
			std::cerr << "not converted: " << error << "\n";
			return 1;
		}
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		WriteResult(argv[2], result);
		const auto& st = result.stats;
		std::printf("%u strands x %u points, avg length %.1f, %u card guides (%u redundant, %u rooted, %u continued, %u merged, %u bridged, %u dropped, %u gathered, %u tied); %u guides, %u partings; %u woven pieces, %zu chains, %zu ties; kept as cards: %u + %u on chains of %u triangles; %.0f ms\n",
			result.StrandCount(), result.pointsPerStrand, result.averageLength, st.cardGuides, st.redundantGuides, st.rootedGuides, st.continuedGuides, st.mergedGuides, st.bridgedGuides, st.droppedGuides,
			st.gatheredGuides, st.tiedGuides, st.groomGuides, st.partings, st.wovenPieces, result.chains.size(), result.ties.size(), st.cardTriangles, st.chainTriangles, st.totalTriangles, ms);
	} catch (const std::exception& e) {
		std::cerr << e.what() << "\n";
		return 1;
	}
	return 0;
}
