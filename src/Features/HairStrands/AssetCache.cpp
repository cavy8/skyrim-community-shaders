#include "AssetCache.h"

#include <bit>
#include <cstring>
#include <fstream>
#include <unordered_map>

#include <Windows.h>
// The plugin's build targets Windows 7, for which the header leaves this Windows 8 API out.
#pragma push_macro("NTDDI_VERSION")
#undef NTDDI_VERSION
#define NTDDI_VERSION 0x06020000
#include <ShlObj.h>
#include <compressapi.h>
#pragma pop_macro("NTDDI_VERSION")
#pragma comment(lib, "Cabinet.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Shell32.lib")

namespace Strands
{
	namespace
	{
		constexpr char kMagic[8] = { 'C', 'S', 'H', 'A', 'I', 'R', '4', '\0' };
		constexpr size_t kCardSkinWords = 13;  // a CardVertex's bones, guides and colour
		constexpr const char* kExtension = ".hair";
		constexpr uint32_t kMaxEntries = 8;                  // on one topology: heads too unlike one another to fit one from another
		constexpr uint64_t kMaxSectionBytes = 256ull << 20;  // guards against reading a damaged file's sizes
		constexpr float kPositionSteps = 1024.0f;
		constexpr float kSourceSteps = 4096.0f;
		constexpr float kUVSteps = 65536.0f;
		constexpr float kUnitSteps = 2047.0f;
		constexpr float kExact = 0.01f;       // vertices this near an entry's are the same mesh
		constexpr float kMaxFit = 4.0f;       // an entry is fitted if nearly all vertices moved no further than this...
		constexpr float kMaxOutlier = 8.0f;   // ...and none further than this
		constexpr float kFitCell = 1.0f;      // the movement is worked out on a grid this fine
		constexpr uint32_t kFitVertices = 8;  // from this many vertices round each grid point

		struct Header
		{
			char magic[8];
			CacheKey key;
			uint64_t meshBytes, meshPacked;    // the source mesh, unpacked and as stored
			uint64_t assetBytes, assetPacked;  // the asset
			uint64_t check;                    // Hash of both sections as stored
		};

		uint64_t Hash(const void* a_data, size_t a_bytes, uint64_t a_hash = 0xCBF29CE484222325ull)
		{
			// FNV-1a over 8-byte words: megabytes of mesh on every lookup.
			const auto* p = static_cast<const uint8_t*>(a_data);
			for (; a_bytes >= 8; a_bytes -= 8, p += 8) {
				uint64_t word;
				std::memcpy(&word, p, 8);
				a_hash = (a_hash ^ word) * 0x100000001B3ull;
				a_hash ^= a_hash >> 29;
			}
			for (; a_bytes; --a_bytes, ++p)
				a_hash = (a_hash ^ *p) * 0x100000001B3ull;
			return a_hash;
		}

		template <class T>
		uint64_t Hash(const std::vector<T>& a_values, uint64_t a_hash)
		{
			const uint64_t count = a_values.size();
			return Hash(a_values.data(), a_values.size() * sizeof(T), Hash(&count, sizeof(count), a_hash));
		}

		/** Numbers as bytes a general compressor does well on: small ones short, like next to like. */
		struct Writer
		{
			std::vector<uint8_t> bytes;

			template <class T>
			void Raw(const T& a_value)
			{
				const auto* p = reinterpret_cast<const uint8_t*>(&a_value);
				bytes.insert(bytes.end(), p, p + sizeof(T));
			}
			void Number(int64_t a_value)
			{
				auto v = (static_cast<uint64_t>(a_value) << 1) ^ static_cast<uint64_t>(a_value >> 63);
				for (; v >= 0x80; v >>= 7)
					bytes.push_back(static_cast<uint8_t>(v | 0x80));
				bytes.push_back(static_cast<uint8_t>(v));
			}
			/** Records' bytes, all first bytes first. */
			template <class T>
			void Planes(const std::vector<T>& a_values)
			{
				Number(static_cast<int64_t>(a_values.size()));
				const auto* p = reinterpret_cast<const uint8_t*>(a_values.data());
				for (size_t b = 0; b < sizeof(T); ++b)
					for (size_t i = 0; i < a_values.size(); ++i)
						bytes.push_back(p[i * sizeof(T) + b]);
			}
			void Text(const std::string& a_text)
			{
				Number(static_cast<int64_t>(a_text.size()));
				bytes.insert(bytes.end(), a_text.begin(), a_text.end());
			}
		};

		struct Reader
		{
			const std::vector<uint8_t>& bytes;
			size_t at = 0;
			bool ok = true;

			template <class T>
			T Raw()
			{
				T value{};
				if (bytes.size() - at < sizeof(T)) {
					ok = false;
					return value;
				}
				std::memcpy(&value, bytes.data() + at, sizeof(T));
				at += sizeof(T);
				return value;
			}
			int64_t Number()
			{
				uint64_t v = 0;
				for (int shift = 0; shift < 64; shift += 7) {
					if (at >= bytes.size()) {
						ok = false;
						return 0;
					}
					const uint8_t b = bytes[at++];
					v |= static_cast<uint64_t>(b & 0x7F) << shift;
					if (!(b & 0x80))
						break;
				}
				return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1);
			}
			/** A number of records of which each takes at least a_bytes more bytes. */
			size_t Count(size_t a_bytes)
			{
				const int64_t count = Number();
				if (count < 0 || static_cast<uint64_t>(count) > (bytes.size() - at) / a_bytes) {
					ok = false;
					return 0;
				}
				return static_cast<size_t>(count);
			}
			template <class T>
			void Planes(std::vector<T>& o_values)
			{
				o_values.resize(Count(sizeof(T)));
				auto* p = reinterpret_cast<uint8_t*>(o_values.data());
				for (size_t b = 0; b < sizeof(T); ++b)
					for (size_t i = 0; i < o_values.size(); ++i)
						p[i * sizeof(T) + b] = bytes[at++];
			}
			std::string Text()
			{
				const size_t size = Count(1);
				std::string text(reinterpret_cast<const char*>(bytes.data()) + at, size);
				at += size;
				return text;
			}
		};

		/** A run of numbers along a line, each written as how it departs from carrying on straight. */
		template <size_t N>
		struct Line
		{
			std::array<int64_t, N> last{}, step{};
			bool begun = false;

			std::array<int64_t, N> Guess() const
			{
				std::array<int64_t, N> guess = last;
				for (size_t i = 0; i < N; ++i)
					guess[i] += step[i];
				return guess;
			}
			void Pass(const std::array<int64_t, N>& a_value)
			{
				for (size_t i = 0; i < N; ++i)
					step[i] = begun ? a_value[i] - last[i] : 0;
				last = a_value;
				begun = true;
			}
			void Write(Writer& o_out, const std::array<int64_t, N>& a_value)
			{
				const auto guess = Guess();
				for (size_t i = 0; i < N; ++i)
					o_out.Number(a_value[i] - guess[i]);
				Pass(a_value);
			}
			std::array<int64_t, N> Read(Reader& a_in)
			{
				auto value = Guess();
				for (auto& v : value)
					v += a_in.Number();
				Pass(value);
				return value;
			}
			/** Starts another line near where the last one began. */
			void Restart(const std::array<int64_t, N>& a_near)
			{
				last = a_near;
				step = {};
				begun = false;
			}
		};

		int64_t Quantise(float a_value, float a_steps)
		{
			return std::isfinite(a_value) ? static_cast<int64_t>(std::llround(static_cast<double>(std::clamp(a_value, -1e6f, 1e6f)) * a_steps)) : 0;
		}
		std::array<int64_t, 3> Quantise(const float3& a_v, float a_steps) { return { Quantise(a_v.x, a_steps), Quantise(a_v.y, a_steps), Quantise(a_v.z, a_steps) }; }
		float3 Restore(const std::array<int64_t, 3>& a_v, float a_steps) { return { static_cast<float>(a_v[0]) / a_steps, static_cast<float>(a_v[1]) / a_steps, static_cast<float>(a_v[2]) / a_steps }; }

		/** A unit vector on an octahedron unfolded to a square. */
		std::array<int64_t, 2> FoldUnit(const float3& a_n)
		{
			const float sum = std::abs(a_n.x) + std::abs(a_n.y) + std::abs(a_n.z);
			if (!(sum > 1e-6f))
				return { 0, 0 };
			float x = a_n.x / sum, y = a_n.y / sum;
			if (a_n.z < 0.0f) {
				const float fx = (1.0f - std::abs(y)) * (x < 0.0f ? -1.0f : 1.0f);
				y = (1.0f - std::abs(x)) * (y < 0.0f ? -1.0f : 1.0f);
				x = fx;
			}
			return { Quantise(x, kUnitSteps), Quantise(y, kUnitSteps) };
		}
		float3 UnfoldUnit(const std::array<int64_t, 2>& a_v)
		{
			float x = static_cast<float>(a_v[0]) / kUnitSteps, y = static_cast<float>(a_v[1]) / kUnitSteps;
			const float z = 1.0f - std::abs(x) - std::abs(y);
			if (z < 0.0f) {
				const float fx = (1.0f - std::abs(y)) * (x < 0.0f ? -1.0f : 1.0f);
				y = (1.0f - std::abs(x)) * (y < 0.0f ? -1.0f : 1.0f);
				x = fx;
			}
			const float length = std::sqrt(x * x + y * y + z * z);
			return { x / length, y / length, z / length };
		}

		/** An entry's source mesh: where its vertices were, and the names of its bones. */
		struct Source
		{
			std::vector<float3> positions;
			std::vector<std::string> bones;
		};

		std::vector<uint8_t> PackSource(const HairMeshData& a_mesh)
		{
			Writer out;
			out.Number(static_cast<int64_t>(a_mesh.positions.size()));
			Line<3> line;
			for (const auto& p : a_mesh.positions) {
				line.step = {};
				line.Write(out, Quantise(p, kSourceSteps));
			}
			out.Number(static_cast<int64_t>(a_mesh.boneNames.size()));
			for (const auto& name : a_mesh.boneNames)
				out.Text(name);
			return std::move(out.bytes);
		}

		bool UnpackSource(const std::vector<uint8_t>& a_bytes, Source& o_source)
		{
			Reader in{ a_bytes };
			o_source.positions.resize(in.Count(3));
			Line<3> line;
			for (auto& p : o_source.positions) {
				line.step = {};
				p = Restore(line.Read(in), kSourceSteps);
			}
			o_source.bones.resize(in.Count(1));
			for (auto& name : o_source.bones)
				name = in.Text();
			return in.ok;
		}

		std::vector<uint8_t> PackAsset(const StrandAssetData& a_asset)
		{
			Writer out;
			out.Raw(a_asset.pointsPerStrand);
			out.Raw(a_asset.guideCount);
			out.Raw(a_asset.headBone);
			out.Raw(a_asset.headCentre);
			out.Raw(a_asset.headRadius);
			out.Raw(a_asset.averageLength);
			out.Raw(a_asset.flowMapShare);
			out.Raw(a_asset.seedingUsed);
			out.Raw(a_asset.convertedTriangles);
			out.Raw(a_asset.totalTriangles);
			out.Raw(a_asset.conversion);
			out.Raw(a_asset.paintedCurl);
			out.Raw(a_asset.chainBoneBase);
			out.Raw(a_asset.chainBoneCount);
			out.Raw(a_asset.carried);
			out.Planes(a_asset.strands);

			// Each attribute by itself, strand by strand: along a strand all of them change slowly.
			const uint32_t perStrand = a_asset.pointsPerStrand;
			const auto alongStrands = [&]<size_t N>(Line<N> a_line, auto&& a_value) {
				std::array<int64_t, N> start{};
				for (size_t i = 0; i < a_asset.points.size(); ++i) {
					if (i % perStrand == 0)
						a_line.Restart(start);
					const std::array<int64_t, N> value = a_value(a_asset.points[i]);
					a_line.Write(out, value);
					if (i % perStrand == 0)
						start = value;
				}
			};
			alongStrands(Line<3>{}, [](const RestPoint& a_p) { return Quantise(a_p.position, kPositionSteps); });
			alongStrands(Line<2>{}, [](const RestPoint& a_p) { return std::array<int64_t, 2>{ Quantise(a_p.u, kUVSteps), Quantise(a_p.v, kUVSteps) }; });
			alongStrands(Line<2>{}, [](const RestPoint& a_p) { return FoldUnit(a_p.normal); });
			std::vector<std::array<uint8_t, 12>> skin(a_asset.points.size());
			std::array<uint8_t, 12> last{};
			for (size_t i = 0; i < skin.size(); ++i) {
				const auto now = std::bit_cast<std::array<uint8_t, 12>>(std::array{ a_asset.points[i].bones01, a_asset.points[i].bones23, a_asset.points[i].weights });
				for (size_t b = 0; b < now.size(); ++b)
					skin[i][b] = static_cast<uint8_t>(now[b] - last[b]);
				last = now;
			}
			out.Planes(skin);

			out.Number(static_cast<int64_t>(a_asset.cardVertices.size()));
			Line<16> card;
			for (const auto& v : a_asset.cardVertices) {
				const auto p = Quantise(v.position, kSourceSteps), n = Quantise(v.normal, kUnitSteps), t = Quantise(v.tangent, kUnitSteps), b = Quantise(v.bitangent, kUnitSteps);
				card.step = {};
				card.Write(out, { p[0], p[1], p[2], n[0], n[1], n[2], t[0], t[1], t[2], b[0], b[1], b[2], Quantise(v.u, kUVSteps), Quantise(v.v, kUVSteps), 0, 0 });
			}
			std::vector<std::array<uint32_t, kCardSkinWords>> cardSkin;
			cardSkin.reserve(a_asset.cardVertices.size());
			for (const auto& v : a_asset.cardVertices)
				cardSkin.push_back({ v.bones01, v.bones23, v.weights, v.guides[0], v.guides[1], v.guides[2], v.along[0], v.along[1], v.along[2], v.follow[0], v.follow[1], v.colour, v.hair });
			out.Planes(cardSkin);
			out.Number(static_cast<int64_t>(a_asset.cardIndices.size()));
			int64_t index = 0;
			for (const uint32_t i : a_asset.cardIndices) {
				out.Number(static_cast<int64_t>(i) - index);
				index = i;
			}

			out.Number(static_cast<int64_t>(a_asset.chains.size()));
			for (const auto& chain : a_asset.chains) {
				out.Planes(chain.joints);
				out.Raw(chain.pinnedJoints);
				out.Raw(chain.radius);
				out.Raw(chain.parentBone);
				out.Raw(chain.firstBone);
				out.Raw(chain.triangles);
			}
			return std::move(out.bytes);
		}

		bool UnpackAsset(const std::vector<uint8_t>& a_bytes, StrandAssetData& o_asset)
		{
			Reader in{ a_bytes };
			o_asset.pointsPerStrand = in.Raw<uint32_t>();
			o_asset.guideCount = in.Raw<uint32_t>();
			o_asset.headBone = in.Raw<int32_t>();
			o_asset.headCentre = in.Raw<float3>();
			o_asset.headRadius = in.Raw<float>();
			o_asset.averageLength = in.Raw<float>();
			o_asset.flowMapShare = in.Raw<float>();
			o_asset.seedingUsed = in.Raw<SeedMode>();
			o_asset.convertedTriangles = in.Raw<uint32_t>();
			o_asset.totalTriangles = in.Raw<uint32_t>();
			o_asset.conversion = in.Raw<CardsToStrands::Stats>();
			o_asset.paintedCurl = in.Raw<CardsToStrands::PaintedCurl>();
			o_asset.chainBoneBase = in.Raw<uint32_t>();
			o_asset.chainBoneCount = in.Raw<uint32_t>();
			o_asset.carried = in.Raw<bool>();
			in.Planes(o_asset.strands);
			const uint32_t perStrand = o_asset.pointsPerStrand;
			if (!in.ok || perStrand > CardsToStrands::Limits::kMaxPointsPerStrand || (perStrand == 0 && !o_asset.strands.empty()))
				return false;
			o_asset.points.assign(o_asset.strands.size() * perStrand, RestPoint{});
			const auto alongStrands = [&]<size_t N>(Line<N> a_line, auto&& a_set) {
				std::array<int64_t, N> start{};
				for (size_t i = 0; i < o_asset.points.size() && in.ok; ++i) {
					if (i % perStrand == 0)
						a_line.Restart(start);
					const auto value = a_line.Read(in);
					a_set(o_asset.points[i], value);
					if (i % perStrand == 0)
						start = value;
				}
			};
			alongStrands(Line<3>{}, [](RestPoint& o_p, const auto& a_v) { o_p.position = Restore(a_v, kPositionSteps); });
			alongStrands(Line<2>{}, [](RestPoint& o_p, const auto& a_v) { o_p.u = static_cast<float>(a_v[0]) / kUVSteps, o_p.v = static_cast<float>(a_v[1]) / kUVSteps; });
			alongStrands(Line<2>{}, [](RestPoint& o_p, const auto& a_v) { o_p.normal = UnfoldUnit(a_v); });
			std::vector<std::array<uint8_t, 12>> skin;
			in.Planes(skin);
			if (!in.ok || skin.size() != o_asset.points.size())
				return false;
			std::array<uint8_t, 12> last{};
			for (size_t i = 0; i < skin.size(); ++i) {
				for (size_t b = 0; b < last.size(); ++b)
					last[b] = static_cast<uint8_t>(last[b] + skin[i][b]);
				const auto words = std::bit_cast<std::array<uint32_t, 3>>(last);
				o_asset.points[i].bones01 = words[0];
				o_asset.points[i].bones23 = words[1];
				o_asset.points[i].weights = words[2];
			}

			o_asset.cardVertices.assign(in.Count(16), CardVertex{});
			Line<16> card;
			for (auto& v : o_asset.cardVertices) {
				card.step = {};
				const auto q = card.Read(in);
				v.position = Restore({ q[0], q[1], q[2] }, kSourceSteps);
				v.normal = Restore({ q[3], q[4], q[5] }, kUnitSteps);
				v.tangent = Restore({ q[6], q[7], q[8] }, kUnitSteps);
				v.bitangent = Restore({ q[9], q[10], q[11] }, kUnitSteps);
				v.u = static_cast<float>(q[12]) / kUVSteps;
				v.v = static_cast<float>(q[13]) / kUVSteps;
			}
			std::vector<std::array<uint32_t, kCardSkinWords>> cardSkin;
			in.Planes(cardSkin);
			if (!in.ok || cardSkin.size() != o_asset.cardVertices.size())
				return false;
			for (size_t i = 0; i < cardSkin.size(); ++i) {
				auto& v = o_asset.cardVertices[i];
				v.bones01 = cardSkin[i][0];
				v.bones23 = cardSkin[i][1];
				v.weights = cardSkin[i][2];
				std::copy_n(cardSkin[i].begin() + 3, 3, v.guides.begin());
				std::copy_n(cardSkin[i].begin() + 6, 3, v.along.begin());
				std::copy_n(cardSkin[i].begin() + 9, 2, v.follow.begin());
				v.colour = cardSkin[i][11];
				v.hair = cardSkin[i][12];
				for (size_t k = 0; v.Carried() && k < CardsToStrands::CardVertex::kGuides; ++k)
					if (v.Guide(k) >= o_asset.guideCount)
						return false;
			}
			o_asset.cardIndices.resize(in.Count(1));
			int64_t index = 0;
			for (auto& i : o_asset.cardIndices) {
				index += in.Number();
				if (index < 0 || static_cast<size_t>(index) >= o_asset.cardVertices.size())
					return false;
				i = static_cast<uint32_t>(index);
			}

			o_asset.chains.resize(in.Count(16));
			uint32_t joints = 0;
			for (auto& chain : o_asset.chains) {
				in.Planes(chain.joints);
				chain.pinnedJoints = in.Raw<uint32_t>();
				chain.radius = in.Raw<float>();
				chain.parentBone = in.Raw<int32_t>();
				chain.firstBone = in.Raw<uint32_t>();
				chain.triangles = in.Raw<uint32_t>();
				joints += static_cast<uint32_t>(chain.joints.size());
			}
			if (!in.ok || joints != o_asset.chainBoneCount || o_asset.guideCount > o_asset.strands.size())
				return false;
			return std::ranges::none_of(o_asset.strands, [&](const StrandInfo& a_s) {
				return a_s.guide >= o_asset.guideCount || (a_s.nearGuides & 0xFFFF) >= o_asset.guideCount || (a_s.nearGuides >> 16) >= o_asset.guideCount;
			});
		}

		bool Compress(const std::vector<uint8_t>& a_bytes, std::vector<uint8_t>& o_packed)
		{
			COMPRESSOR_HANDLE compressor = nullptr;
			if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &compressor))
				return false;
			SIZE_T size = 0;
			::Compress(compressor, a_bytes.data(), a_bytes.size(), nullptr, 0, &size);
			o_packed.resize(size);
			const bool ok = size > 0 && ::Compress(compressor, a_bytes.data(), a_bytes.size(), o_packed.data(), o_packed.size(), &size);
			CloseCompressor(compressor);
			o_packed.resize(ok ? size : 0);
			return ok;
		}

		bool Decompress(const std::vector<uint8_t>& a_packed, uint64_t a_bytes, std::vector<uint8_t>& o_bytes)
		{
			DECOMPRESSOR_HANDLE decompressor = nullptr;
			if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &decompressor))
				return false;
			o_bytes.resize(static_cast<size_t>(a_bytes));
			SIZE_T size = 0;
			const bool ok = ::Decompress(decompressor, a_packed.data(), a_packed.size(), o_bytes.data(), o_bytes.size(), &size) && size == a_bytes;
			CloseDecompressor(decompressor);
			return ok;
		}

		/** An entry's file: its source mesh is read on opening, its asset on request. */
		struct Entry
		{
			std::filesystem::path path;
			std::ifstream file;
			Header header{};
			std::vector<uint8_t> meshPacked;
			Source source;

			bool Open(const std::filesystem::path& a_path, const CacheKey& a_key, uint32_t a_vertices)
			{
				path = a_path;
				file.open(a_path, std::ios::binary);
				if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) || std::memcmp(header.magic, kMagic, sizeof(kMagic)) != 0 || header.key != a_key ||
					std::max({ header.meshBytes, header.meshPacked, header.assetBytes, header.assetPacked }) > kMaxSectionBytes)
					return false;
				meshPacked.resize(static_cast<size_t>(header.meshPacked));
				std::vector<uint8_t> bytes;
				return file.read(reinterpret_cast<char*>(meshPacked.data()), static_cast<std::streamsize>(meshPacked.size())) &&
				       Decompress(meshPacked, header.meshBytes, bytes) && UnpackSource(bytes, source) && source.positions.size() == a_vertices;
			}

			bool ReadAsset(StrandAssetData& o_asset)
			{
				std::vector<uint8_t> packed(static_cast<size_t>(header.assetPacked)), bytes;
				return file.read(reinterpret_cast<char*>(packed.data()), static_cast<std::streamsize>(packed.size())) &&
				       Hash(packed, Hash(meshPacked, 0)) == header.check && Decompress(packed, header.assetBytes, bytes) && UnpackAsset(bytes, o_asset);
			}
		};

		/** How a mesh's vertices lie against an entry's: moved together, and then each by itself. */
		struct Fit
		{
			float3 shift;
			float most = FLT_MAX;  // how far nearly all vertices moved by themselves
			float farthest = FLT_MAX;

			bool Exact() const { return farthest <= kExact; }
			bool Close() const { return most <= kMaxFit && farthest <= kMaxOutlier; }
		};

		Fit Compare(const std::vector<float3>& a_from, const std::vector<float3>& a_to)
		{
			Fit fit;
			if (a_from.empty() || a_from.size() != a_to.size())
				return fit;
			std::vector<float> values(a_from.size());
			const auto median = [&](float float3::* a_axis) {
				for (size_t i = 0; i < values.size(); ++i)
					values[i] = a_to[i].*a_axis - a_from[i].*a_axis;
				std::ranges::nth_element(values, values.begin() + values.size() / 2);
				return values[values.size() / 2];
			};
			fit.shift = { median(&float3::x), median(&float3::y), median(&float3::z) };
			for (size_t i = 0; i < values.size(); ++i)
				values[i] = (a_to[i] - a_from[i] - fit.shift).Length();
			const auto nearly = values.begin() + values.size() * 95 / 100;
			std::ranges::nth_element(values, nearly);
			fit.most = *nearly;
			fit.farthest = *std::max_element(nearly, values.end());
			return fit;
		}

		/** How the space round a mesh moved, from how its vertices did: each grid point as the vertices nearest it. */
		class Movement
		{
		public:
			Movement(const std::vector<float3>& a_from, const std::vector<float3>& a_to, const float3& a_shift) :
				from(a_from), shift(a_shift)
			{
				moved.reserve(a_from.size());
				for (uint32_t i = 0; i < a_from.size(); ++i) {
					moved.push_back(a_to[i] - a_from[i] - a_shift);
					cells[Key(Cell(a_from[i].x), Cell(a_from[i].y), Cell(a_from[i].z))].push_back(i);
				}
			}

			float3 operator()(const float3& a_p)
			{
				const int x = Cell(a_p.x), y = Cell(a_p.y), z = Cell(a_p.z);
				const float fx = a_p.x / kFitCell - x, fy = a_p.y / kFitCell - y, fz = a_p.z / kFitCell - z;
				float3 sum = shift;
				for (int k = 0; k < 8; ++k)
					sum += At(x + (k & 1), y + (k >> 1 & 1), z + (k >> 2)) * ((k & 1 ? fx : 1.0f - fx) * (k & 2 ? fy : 1.0f - fy) * (k & 4 ? fz : 1.0f - fz));
				return a_p + sum;
			}

		private:
			static int Cell(float a_v) { return static_cast<int>(std::floor(a_v / kFitCell)); }
			static uint64_t Key(int a_x, int a_y, int a_z)
			{
				const auto part = [](int a_v) { return static_cast<uint64_t>(a_v + (1 << 20)) & 0x1FFFFF; };
				return part(a_x) | part(a_y) << 21 | part(a_z) << 42;
			}

			const float3& At(int a_x, int a_y, int a_z)
			{
				const auto [it, fresh] = grid.try_emplace(Key(a_x, a_y, a_z));
				if (!fresh)
					return it->second;
				const float3 p{ a_x * kFitCell, a_y * kFitCell, a_z * kFitCell };
				std::array<std::pair<float, uint32_t>, kFitVertices> nearest;
				nearest.fill({ FLT_MAX, 0 });
				for (int reach = 1; reach <= kMaxReach; ++reach) {
					// The shell of cells this far out; done once it can hold nothing nearer.
					for (int dx = -reach; dx < reach; ++dx)
						for (int dy = -reach; dy < reach; ++dy)
							for (int dz = -reach; dz < reach; ++dz) {
								if (reach > 1 && std::max({ dx < 0 ? -dx : dx + 1, dy < 0 ? -dy : dy + 1, dz < 0 ? -dz : dz + 1 }) < reach)
									continue;
								const auto cell = cells.find(Key(a_x + dx, a_y + dy, a_z + dz));
								if (cell == cells.end())
									continue;
								for (const uint32_t i : cell->second)
									if (const float d = (from[i] - p).LengthSquared(); d < nearest.back().first) {
										nearest.back() = { d, i };
										std::ranges::sort(nearest);
									}
							}
					if (nearest.back().first <= reach * reach * kFitCell * kFitCell)
						break;
				}
				float total = 0.0f;
				float3 sum;
				for (const auto& [d, i] : nearest) {
					if (d == FLT_MAX)
						continue;
					const float weight = 1.0f / (d + 0.01f);
					sum += moved[i] * weight;
					total += weight;
				}
				if (total > 0.0f)
					it->second = sum / total;
				return it->second;
			}

			static constexpr int kMaxReach = 8;  // a strand further than this from any card moves with the hair as a whole
			const std::vector<float3>& from;
			float3 shift;
			std::vector<float3> moved;
			std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
			std::unordered_map<uint64_t, float3> grid;
		};

		void FitTo(const Source& a_source, const HairMeshData& a_mesh, const Fit& a_fit, StrandAssetData& io_asset)
		{
			Movement move(a_source.positions, a_mesh.positions, a_fit.shift);
			const bool together = a_fit.Exact();
			const auto fit = [&](const float3& a_p) { return together ? a_p + a_fit.shift : move(a_p); };
			const uint32_t perStrand = io_asset.pointsPerStrand;
			for (size_t s = 0; s < io_asset.strands.size(); ++s) {
				auto* points = &io_asset.points[s * perStrand];
				float before = 0.0f, after = 0.0f;
				float3 last;
				for (uint32_t i = 0; i < perStrand; ++i) {
					const float3 was = points[i].position;
					points[i].position = fit(was);
					if (i > 0) {
						before += (was - last).Length();
						after += (points[i].position - points[i - 1].position).Length();
					}
					last = was;
				}
				if (before > 1e-4f)
					io_asset.strands[s].length *= after / before;
			}
			for (auto& vertex : io_asset.cardVertices)
				vertex.position = fit(vertex.position);
			for (auto& chain : io_asset.chains)
				for (auto& joint : chain.joints) {
					const float3 p = fit({ joint.x, joint.y, joint.z });
					joint = { p.x, p.y, p.z };
				}
			io_asset.headCentre += a_fit.shift;
		}

		/** Puts an asset on a_mesh's bones, by name. False if hair hangs on a bone the mesh has not. */
		bool Rebone(const Source& a_source, const HairMeshData& a_mesh, StrandAssetData& io_asset)
		{
			if (a_source.bones == a_mesh.boneNames)
				return true;
			const auto oldCount = static_cast<uint32_t>(a_source.bones.size()), newCount = static_cast<uint32_t>(a_mesh.boneNames.size());
			std::vector<int32_t> map(oldCount, -1);
			for (uint32_t b = 0; b < oldCount; ++b)
				if (const auto it = std::ranges::find(a_mesh.boneNames, a_source.bones[b]); it != a_mesh.boneNames.end())
					map[b] = static_cast<int32_t>(it - a_mesh.boneNames.begin());
			bool ok = true;
			const auto bone = [&](uint32_t a_bone, bool a_used) -> uint32_t {
				if (a_bone >= oldCount)
					return a_bone - oldCount + newCount;
				ok = ok && (map[a_bone] >= 0 || !a_used);
				return static_cast<uint32_t>(std::max(map[a_bone], 0));
			};
			const auto rebone = [&](uint32_t& io_bones01, uint32_t& io_bones23, const std::array<bool, 4>& a_used) {
				io_bones01 = bone(io_bones01 & 0xFFFF, a_used[0]) | bone(io_bones01 >> 16, a_used[1]) << 16;
				io_bones23 = bone(io_bones23 & 0xFFFF, a_used[2]) | bone(io_bones23 >> 16, a_used[3]) << 16;
			};
			const auto weight = [](uint32_t a_weights, int a_k) { return (a_weights >> (8 * a_k)) & 0xFF; };
			for (auto& p : io_asset.points)
				rebone(p.bones01, p.bones23, { weight(p.weights, 0) > 0, weight(p.weights, 1) > 0, weight(p.weights, 2) > 0, weight(p.weights, 0) + weight(p.weights, 1) + weight(p.weights, 2) < 255 });
			for (auto& v : io_asset.cardVertices)
				rebone(v.bones01, v.bones23, { weight(v.weights, 0) > 0, weight(v.weights, 1) > 0, weight(v.weights, 2) > 0, weight(v.weights, 3) > 0 });
			for (auto& chain : io_asset.chains) {
				if (chain.parentBone >= 0)
					chain.parentBone = static_cast<int32_t>(bone(static_cast<uint32_t>(chain.parentBone), true));
				chain.firstBone = chain.firstBone - oldCount + newCount;
			}
			if (io_asset.headBone >= 0)
				io_asset.headBone = static_cast<int32_t>(bone(static_cast<uint32_t>(io_asset.headBone), true));
			io_asset.chainBoneBase = newCount;
			return ok && newCount + io_asset.chainBoneCount <= 0xFFFF;
		}
	}

	CacheKey AssetCache::MakeKey(const HairMeshData& a_mesh, uint64_t a_style)
	{
		CacheKey key;
		key.topology = Hash(a_mesh.indices, Hash(a_mesh.uvs, 0xCBF29CE484222325ull));
		const std::array<uint32_t, 4> sizes{ a_mesh.coverage.width, a_mesh.coverage.height, a_mesh.flow.width, a_mesh.flow.height };
		key.inputs = Hash(sizes.data(), sizeof(sizes), a_style ^ (static_cast<uint64_t>(CardsToStrands::kConverterVersion) * 0x9E3779B97F4A7C15ull));
		key.inputs = Hash(a_mesh.flow.rg, Hash(a_mesh.coverage.shade, Hash(a_mesh.coverage.alpha, key.inputs)));
		return key;
	}

	std::filesystem::path AssetCache::EntryPath(const CacheKey& a_key, uint32_t a_index) const
	{
		return directory / std::format("{:016x}_{:016x}_{}{}", a_key.topology, a_key.inputs, a_index, kExtension);
	}

	AssetCache::Hit AssetCache::Load(const HairMeshData& a_mesh, const CacheKey& a_key, StrandAssetData& o_asset) const
	{
		const auto vertices = static_cast<uint32_t>(a_mesh.positions.size());
		std::vector<std::pair<Fit, std::unique_ptr<Entry>>> close;
		std::error_code ec;
		for (uint32_t i = 0; i < kMaxEntries; ++i) {
			const auto path = EntryPath(a_key, i);
			if (!std::filesystem::exists(path, ec))
				break;
			auto entry = std::make_unique<Entry>();
			if (!entry->Open(path, a_key, vertices))
				continue;
			const Fit fit = Compare(entry->source.positions, a_mesh.positions);
			if (fit.Close())
				close.emplace_back(fit, std::move(entry));
			if (fit.Exact())
				break;
		}
		std::ranges::stable_sort(close, {}, [](const auto& a_c) { return a_c.first.most; });
		for (auto& [fit, entry] : close) {
			o_asset = {};
			if (!entry->ReadAsset(o_asset) || !Rebone(entry->source, a_mesh, o_asset))
				continue;
			if (!fit.Exact() || fit.shift.Length() > kExact)
				FitTo(entry->source, a_mesh, fit, o_asset);
			std::filesystem::last_write_time(entry->path, std::filesystem::file_time_type::clock::now(), ec);
			return fit.Exact() ? Hit::Exact : Hit::Fitted;
		}
		o_asset = {};
		return Hit::None;
	}

	bool AssetCache::Contains(const HairMeshData& a_mesh, const CacheKey& a_key) const
	{
		std::error_code ec;
		for (uint32_t i = 0; i < kMaxEntries; ++i) {
			const auto path = EntryPath(a_key, i);
			if (!std::filesystem::exists(path, ec))
				return false;
			Entry entry;
			if (entry.Open(path, a_key, static_cast<uint32_t>(a_mesh.positions.size())) && Compare(entry.source.positions, a_mesh.positions).Close())
				return true;
		}
		return false;
	}

	bool AssetCache::Store(const HairMeshData& a_mesh, const CacheKey& a_key, const StrandAssetData& a_asset) const
	{
		static_assert(std::is_trivially_copyable_v<CardsToStrands::Stats> && std::is_trivially_copyable_v<CardsToStrands::PaintedCurl> && std::is_trivially_copyable_v<StrandInfo>);
		if (directory.empty())
			return false;
		const auto mesh = PackSource(a_mesh), asset = PackAsset(a_asset);
		std::vector<uint8_t> meshPacked, assetPacked;
		if (!Compress(mesh, meshPacked) || !Compress(asset, assetPacked))
			return false;
		Header header{};
		std::memcpy(header.magic, kMagic, sizeof(kMagic));
		header.key = a_key;
		header.meshBytes = mesh.size();
		header.meshPacked = meshPacked.size();
		header.assetBytes = asset.size();
		header.assetPacked = assetPacked.size();
		header.check = Hash(assetPacked, Hash(meshPacked, 0));

		const std::scoped_lock lock(writeMutex);
		std::error_code ec;
		uint32_t index = 0;
		for (; index < kMaxEntries; ++index) {
			// A file that does not open (cut short, or from another format) is written over.
			const auto path = EntryPath(a_key, index);
			if (!std::filesystem::exists(path, ec) || !Entry{}.Open(path, a_key, static_cast<uint32_t>(a_mesh.positions.size())))
				break;
		}
		if (index == kMaxEntries)
			return false;

		std::filesystem::create_directories(directory, ec);
		const auto path = EntryPath(a_key, index);
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		constexpr Header kUnfinished{};
		file.write(reinterpret_cast<const char*>(&kUnfinished), sizeof(kUnfinished));
		file.write(reinterpret_cast<const char*>(meshPacked.data()), static_cast<std::streamsize>(meshPacked.size()));
		file.write(reinterpret_cast<const char*>(assetPacked.data()), static_cast<std::streamsize>(assetPacked.size()));
		file.flush();
		file.seekp(0);
		file.write(reinterpret_cast<const char*>(&header), sizeof(header));
		file.close();
		if (!file) {
			std::filesystem::remove(path, ec);
			return false;
		}
		return true;
	}

	std::filesystem::path AssetCache::DefaultDirectory()
	{
		wchar_t* folder = nullptr;
		std::filesystem::path path;
		if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder)))
			path = std::filesystem::path(folder) / "CommunityShaders" / "HairStrands" / "Cache" / std::format("v{}", CardsToStrands::kConverterVersion);
		CoTaskMemFree(folder);
		return path;
	}

	void AssetCache::DropOldVersions() const
	{
		const auto isVersion = [](const std::string& a_name) {
			return a_name.size() > 1 && a_name.front() == 'v' && std::ranges::all_of(a_name.substr(1), [](unsigned char c) { return std::isdigit(c) != 0; });
		};
		if (!isVersion(directory.filename().string()))
			return;
		std::vector<std::filesystem::path> old;
		std::error_code ec;
		for (std::filesystem::directory_iterator it(directory.parent_path(), ec), end; !ec && it != end; it.increment(ec))
			if (it->path().filename() != directory.filename() && isVersion(it->path().filename().string()))
				old.push_back(it->path());
		for (const auto& path : old)
			std::filesystem::remove_all(path, ec);
	}

	AssetCache::Usage AssetCache::Measure() const
	{
		Usage usage;
		std::error_code ec;
		for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
			if (it->path().extension() != kExtension)
				continue;
			std::error_code ignored;
			const auto size = it->file_size(ignored);
			++usage.entries;
			usage.bytes += ignored ? 0 : size;
		}
		return usage;
	}

	void AssetCache::Trim(uint64_t a_bytes) const
	{
		// Lookups stop at the first number that is free, so a hair's entries go together.
		struct Hair
		{
			std::vector<std::filesystem::path> files;
			std::filesystem::file_time_type used = std::filesystem::file_time_type::min();
			uint64_t bytes = 0;
		};
		std::unordered_map<std::string, Hair> hairs;
		uint64_t total = 0;
		std::error_code ec;
		for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
			if (it->path().extension() != kExtension)
				continue;
			std::error_code timeError, sizeError;
			const auto used = it->last_write_time(timeError);
			const auto bytes = it->file_size(sizeError);
			if (timeError || sizeError)
				continue;
			const auto name = it->path().stem().string();
			auto& hair = hairs[name.substr(0, name.rfind('_'))];
			hair.files.push_back(it->path());
			hair.used = std::max(hair.used, used);
			hair.bytes += bytes;
			total += bytes;
		}
		std::vector<const Hair*> oldest;
		for (const auto& [name, hair] : hairs)
			oldest.push_back(&hair);
		std::ranges::sort(oldest, {}, &Hair::used);
		for (const auto* hair : oldest) {
			if (total <= a_bytes)
				break;
			for (const auto& file : hair->files)
				std::filesystem::remove(file, ec);
			total -= hair->bytes;
		}
	}

	void AssetCache::Clear() const
	{
		std::vector<std::filesystem::path> files;
		std::error_code ec;
		for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
			if (it->path().extension() == kExtension)
				files.push_back(it->path());
		for (const auto& file : files)
			std::filesystem::remove(file, ec);
	}
}
