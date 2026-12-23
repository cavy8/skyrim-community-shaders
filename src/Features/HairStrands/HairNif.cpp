#include "HairNif.h"

#include <cstring>

#include <DirectXPackedVector.h>

namespace Strands
{
	namespace
	{
		constexpr uint32_t kFileVersion = 0x14020007;  // 20.2.0.7
		constexpr uint32_t kStreamSE = 100;
		constexpr uint32_t kHairTintShader = 6;           // BSLightingShaderProperty's shader type
		constexpr uint32_t kHairTintFlag = 1u << 18;      // shader flags 1
		constexpr uint32_t kBackLightingFlag = 1u << 27;  // shader flags 2
		constexpr uint32_t kFlowSlot = 7;
		constexpr uint32_t kMaxCount = 1u << 20;  // of anything in a hair file

		/** Reads little-endian values; past the end it gives zeros and says so. */
		struct Reader
		{
			std::span<const uint8_t> bytes;
			size_t at = 0;
			bool ok = true;

			bool Has(size_t a_size)
			{
				ok = ok && a_size <= bytes.size() - std::min(at, bytes.size());
				return ok;
			}
			template <class T>
			T Get()
			{
				T value{};
				if (Has(sizeof(T))) {
					std::memcpy(&value, bytes.data() + at, sizeof(T));
					at += sizeof(T);
				}
				return value;
			}
			template <class T>
			std::vector<T> Array(size_t a_count)
			{
				std::vector<T> values;
				if (a_count <= kMaxCount * 4 && Has(a_count * sizeof(T))) {
					values.resize(a_count);
					std::memcpy(values.data(), bytes.data() + at, a_count * sizeof(T));
					at += a_count * sizeof(T);
				} else
					ok = false;
				return values;
			}
			void Skip(size_t a_size)
			{
				if (Has(a_size))
					at += a_size;
			}
			std::string Text()
			{
				const auto size = Get<uint32_t>();
				if (!Has(size))
					return {};
				std::string text(reinterpret_cast<const char*>(bytes.data()) + at, size);
				at += size;
				return text;
			}
		};

		struct Transform
		{
			std::array<float, 9> rotate{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
			float3 translate;
			float scale = 1.0f;

			float3 Turn(const float3& a_v) const
			{
				return { rotate[0] * a_v.x + rotate[1] * a_v.y + rotate[2] * a_v.z, rotate[3] * a_v.x + rotate[4] * a_v.y + rotate[5] * a_v.z, rotate[6] * a_v.x + rotate[7] * a_v.y + rotate[8] * a_v.z };
			}
			float3 operator()(const float3& a_p) const { return Turn(a_p) * scale + translate; }
			Transform Inverse() const
			{
				Transform inverse;
				for (int r = 0; r < 3; ++r)
					for (int c = 0; c < 3; ++c)
						inverse.rotate[r * 3 + c] = rotate[c * 3 + r];
				inverse.scale = scale != 0.0f ? 1.0f / scale : 1.0f;
				inverse.translate = inverse.Turn(translate) * -inverse.scale;
				return inverse;
			}
			Transform operator*(const Transform& a_other) const
			{
				Transform product;
				for (int r = 0; r < 3; ++r)
					for (int c = 0; c < 3; ++c)
						product.rotate[r * 3 + c] = rotate[r * 3] * a_other.rotate[c] + rotate[r * 3 + 1] * a_other.rotate[3 + c] + rotate[r * 3 + 2] * a_other.rotate[6 + c];
				product.scale = scale * a_other.scale;
				product.translate = (*this)(a_other.translate);
				return product;
			}
		};

		Transform ReadTransform(Reader& a_in)
		{
			Transform t;
			t.rotate = a_in.Get<std::array<float, 9>>();
			t.translate = a_in.Get<float3>();
			t.scale = a_in.Get<float>();
			return t;
		}

		float Half(const uint8_t* a_data)
		{
			uint16_t value;
			std::memcpy(&value, a_data, sizeof(value));
			return DirectX::PackedVector::XMConvertHalfToFloat(value);
		}
		float UnpackByte(uint8_t a_value) { return a_value / 255.0f * 2.0f - 1.0f; }

		struct Shape
		{
			std::string name, diffuse, flow;
			HairMeshData mesh;
			std::vector<Transform> skinToBone;
		};

		/** The file's blocks: where each is, and what. */
		struct File
		{
			std::span<const uint8_t> bytes;
			std::vector<std::string> types, strings;
			std::vector<uint16_t> typeOf;
			std::vector<size_t> start;
			std::vector<uint32_t> size;

			bool Open(std::span<const uint8_t> a_bytes, std::string& o_error)
			{
				bytes = a_bytes;
				Reader in{ bytes };
				const auto line = std::ranges::find(bytes, static_cast<uint8_t>('\n'));
				if (line == bytes.end() || bytes.size() < 20 || std::memcmp(bytes.data(), "Gamebryo", 8) != 0) {
					o_error = "not a nif file";
					return false;
				}
				in.at = static_cast<size_t>(line - bytes.begin()) + 1;
				const auto version = in.Get<uint32_t>();
				in.Skip(1 + 4);
				const auto blocks = in.Get<uint32_t>();
				const auto stream = in.Get<uint32_t>();
				if (version != kFileVersion || stream != kStreamSE) {
					o_error = std::format("not a Skyrim SE nif (version {:#x}, stream {})", version, stream);
					return false;
				}
				for (int i = 0; i < 3; ++i)  // author, process script, export script
					in.Skip(in.Get<uint8_t>());
				const auto typeCount = in.Get<uint16_t>();
				for (uint32_t i = 0; i < typeCount && in.ok; ++i)
					types.push_back(in.Text());
				typeOf = in.Array<uint16_t>(blocks);
				size = in.Array<uint32_t>(blocks);
				const auto stringCount = in.Get<uint32_t>();
				in.Skip(4);
				for (uint32_t i = 0; i < stringCount && in.ok; ++i)
					strings.push_back(in.Text());
				in.Skip(static_cast<size_t>(in.Get<uint32_t>()) * 4);
				size_t at = in.at;
				for (const uint32_t s : size) {
					start.push_back(at);
					at += s;
				}
				if (!in.ok || at > bytes.size()) {
					o_error = "the nif file is cut short";
					return false;
				}
				return true;
			}

			/** A block by reference, if it is one of a type whose name ends with a_type. */
			bool Block(int32_t a_ref, std::string_view a_type, Reader& o_in) const
			{
				if (a_ref < 0 || static_cast<size_t>(a_ref) >= start.size())
					return false;
				const uint16_t type = typeOf[a_ref] & 0x7FFF;
				if (type >= types.size() || !types[type].ends_with(a_type))
					return false;
				o_in = { bytes.subspan(start[a_ref], size[a_ref]) };
				return true;
			}
			std::string Name(int32_t a_index) const { return a_index >= 0 && static_cast<size_t>(a_index) < strings.size() ? strings[a_index] : std::string{}; }
		};

		/** An object's name, past its extra data and controller. */
		std::string ReadName(const File& a_file, Reader& a_in)
		{
			const auto name = a_file.Name(a_in.Get<int32_t>());
			a_in.Skip(static_cast<size_t>(a_in.Get<uint32_t>()) * 4 + 4);
			return name;
		}

		bool ReadPartitions(const File& a_file, int32_t a_ref, const std::vector<float>& a_dynamic, Shape& io_shape, std::string& o_error)
		{
			Reader in;
			if (!a_file.Block(a_ref, "NiSkinPartition", in)) {
				o_error = "no skin partition";
				return false;
			}
			auto& mesh = io_shape.mesh;
			const auto partitions = in.Get<uint32_t>();
			const auto dataSize = in.Get<uint32_t>(), stride = in.Get<uint32_t>();
			const auto description = in.Get<uint64_t>();
			const auto vertices = in.Array<uint8_t>(dataSize);

			// SSE packs vertex attributes in a fixed order (see GetVertexLayout).
			const auto flags = static_cast<uint32_t>(description >> 44);
			uint32_t offset = 0;
			const auto take = [&](uint32_t a_flag, uint32_t a_bytes) {
				if (!(flags & a_flag))
					return -1;
				const auto here = static_cast<int32_t>(offset);
				offset += a_bytes;
				return here;
			};
			const int32_t position = take(0x1, 16), uv = take(0x2, 4);
			take(0x4, 4);
			const int32_t normal = take(0x8, 4), tangent = normal >= 0 ? take(0x10, 4) : -1;
			const int32_t colour = take(0x20, 4);
			const int32_t skinning = take(0x40, 12);
			take(0x100, 4);
			if (!in.ok || vertices.empty() || stride != offset || skinning < 0 || uv < 0) {
				o_error = "vertex data in a layout this code does not read";
				return false;
			}
			const size_t count = vertices.size() / stride;
			if (position < 0 && a_dynamic.size() < count * 4) {
				o_error = "no positions";
				return false;
			}

			const size_t boneCount = mesh.boneNames.size();
			for (uint32_t p = 0; p < partitions && in.ok; ++p) {
				const auto own = in.Get<uint16_t>(), triangles = in.Get<uint16_t>(), boned = in.Get<uint16_t>(), strips = in.Get<uint16_t>(), weights = in.Get<uint16_t>();
				in.Skip(boned * 2u);
				if (in.Get<uint8_t>())
					in.Skip(own * 2u);  // vertex map: the triangles below index the shape's vertices
				if (in.Get<uint8_t>())
					in.Skip(own * weights * 4u);
				const auto lengths = in.Array<uint16_t>(strips);
				if (in.Get<uint8_t>())
					in.Skip(strips ? std::accumulate(lengths.begin(), lengths.end(), size_t{ 0 }) * 2 : triangles * 6u);
				if (in.Get<uint8_t>())
					in.Skip(own * weights * size_t{ 1 });
				in.Skip(2 + 8);  // level of detail, global vertex buffer, vertex description
				for (const uint16_t index : in.Array<uint16_t>(triangles * 3u)) {
					if (index >= count) {
						o_error = "triangle index out of range";
						return false;
					}
					mesh.indices.push_back(index);
				}
			}
			if (!in.ok || mesh.indices.empty()) {
				o_error = "no triangles";
				return false;
			}

			mesh.positions.resize(count);
			mesh.uvs.resize(count);
			if (normal >= 0)
				mesh.normals.resize(count);
			if (tangent >= 0) {
				mesh.tangents.resize(count);
				mesh.bitangents.resize(count);
			}
			if (colour >= 0)
				mesh.colours.resize(count);
			mesh.boneIndices.assign(count, {});
			mesh.boneWeights.assign(count, {});
			for (size_t v = 0; v < count; ++v) {
				const uint8_t* vertex = vertices.data() + v * stride;
				std::array<float, 4> p;
				std::memcpy(p.data(), position >= 0 ? static_cast<const void*>(vertex + position) : a_dynamic.data() + v * 4, sizeof(p));
				mesh.positions[v] = { p[0], p[1], p[2] };
				mesh.uvs[v] = { Half(vertex + uv), Half(vertex + uv + 2) };
				if (normal >= 0) {
					const uint8_t* n = vertex + normal;
					mesh.normals[v] = { UnpackByte(n[0]), UnpackByte(n[1]), UnpackByte(n[2]) };
					mesh.normals[v].Normalize();
					if (tangent >= 0) {
						const uint8_t* t = vertex + tangent;
						mesh.tangents[v] = { p[3], UnpackByte(n[3]), UnpackByte(t[3]) };
						mesh.bitangents[v] = { UnpackByte(t[0]), UnpackByte(t[1]), UnpackByte(t[2]) };
					}
				}
				if (colour >= 0)
					std::memcpy(mesh.colours[v].data(), vertex + colour, 4);
				// The vertex data all partitions share has the shape's bones, not a partition's own.
				float total = 0.0f;
				for (int i = 0; i < 4; ++i) {
					const float weight = Half(vertex + skinning + i * 2);
					const uint8_t bone = vertex[skinning + 8 + i];
					if (!(weight > 0.0f) || bone >= boneCount)
						continue;
					mesh.boneIndices[v][i] = bone;
					mesh.boneWeights[v][i] = weight;
					total += weight;
				}
				if (total > 0.0f)
					for (auto& weight : mesh.boneWeights[v])
						weight /= total;
			}
			return true;
		}

		/** False (without an error) for a shape that is no hair. */
		bool ReadShape(const File& a_file, Reader a_in, bool a_dynamicShape, const std::function<bool(const std::string&)>& a_isOther, Shape& o_shape, std::string& o_error)
		{
			o_shape = {};
			o_shape.name = ReadName(a_file, a_in);
			a_in.Skip(4 + 52 + 4 + 16);  // flags, transform, collision, bounding sphere
			const auto skin = a_in.Get<int32_t>(), shader = a_in.Get<int32_t>(), alpha = a_in.Get<int32_t>();
			if (a_isOther(o_shape.name))
				return false;

			Reader in;
			if (!a_file.Block(alpha, "NiAlphaProperty", in))
				return false;
			ReadName(a_file, in);
			if (const auto flags = in.Get<uint16_t>(); !(flags & 0x1) && !(flags & 0x200))  // neither blending nor testing
				return false;
			if (!a_file.Block(shader, "BSLightingShaderProperty", in))
				return false;
			const auto type = in.Get<uint32_t>();
			ReadName(a_file, in);
			const auto flags1 = in.Get<uint32_t>(), flags2 = in.Get<uint32_t>();
			if (type != kHairTintShader && !(flags1 & kHairTintFlag))
				return false;
			in.Skip(16);
			if (!a_file.Block(in.Get<int32_t>(), "BSShaderTextureSet", in))
				return false;
			const auto textures = in.Get<uint32_t>();
			for (uint32_t i = 0; i < textures && in.ok; ++i) {
				auto path = in.Text();
				if (i == 0)
					o_shape.diffuse = std::move(path);
				else if (i == kFlowSlot && (flags2 & kBackLightingFlag))
					o_shape.flow = std::move(path);
			}
			if (o_shape.diffuse.empty() || !a_file.Block(skin, "SkinInstance", in))
				return false;

			const auto data = in.Get<int32_t>(), partition = in.Get<int32_t>();
			in.Skip(4);
			for (const int32_t bone : in.Array<int32_t>(in.Get<uint32_t>())) {
				Reader node;
				o_shape.mesh.boneNames.push_back(a_file.Block(bone, "Node", node) ? a_file.Name(node.Get<int32_t>()) : std::string{});
			}
			if (!a_file.Block(data, "NiSkinData", in)) {
				o_error = "no skin data";
				return false;
			}
			ReadTransform(in);
			const auto bones = in.Get<uint32_t>();
			const bool weights = in.Get<uint8_t>() != 0;
			for (uint32_t b = 0; b < bones && in.ok; ++b) {
				o_shape.skinToBone.push_back(ReadTransform(in));
				in.Skip(16);
				const auto vertices = in.Get<uint16_t>();
				in.Skip(weights ? vertices * 6u : 0u);
			}
			if (!in.ok || o_shape.skinToBone.size() != o_shape.mesh.boneNames.size() || bones == 0) {
				o_error = "damaged skin data";
				return false;
			}
			for (const auto& t : o_shape.skinToBone)
				o_shape.mesh.boneBindPositions.push_back(t.Inverse().translate);

			std::vector<float> dynamic;
			if (a_dynamicShape) {
				a_in.Skip(8);  // vertex description
				a_in.Skip(2);  // triangles
				const auto vertices = a_in.Get<uint16_t>();
				a_in.Skip(a_in.Get<uint32_t>());  // the shape's own vertex data, which skinned shapes keep in the partition
				a_in.Skip(4 + 4);                 // the sizes of its particle data (none) and dynamic data
				dynamic = a_in.Array<float>(vertices * 4u);
			}
			return ReadPartitions(a_file, partition, dynamic, o_shape, o_error);
		}

		bool SameMesh(const Shape& a, const Shape& b)
		{
			const auto same = [](const auto& a_a, const auto& a_b) { return a_a.size() == a_b.size() && std::memcmp(a_a.data(), a_b.data(), a_a.size() * sizeof(a_a[0])) == 0; };
			return same(a.mesh.positions, b.mesh.positions) && same(a.mesh.uvs, b.mesh.uvs) && a.mesh.indices == b.mesh.indices && a.mesh.boneIndices == b.mesh.boneIndices &&
			       same(a.mesh.boneWeights, b.mesh.boneWeights) && a.mesh.boneNames == b.mesh.boneNames;
		}

		/** As the renderer's AppendShape: in the host's skin space, through the bone the member leans on most, on the host's bones. */
		bool Append(HairMeshData& io_mesh, const Shape& a_host, const Shape& a_member)
		{
			std::vector<int32_t> map;
			for (const auto& name : a_member.mesh.boneNames) {
				const auto it = std::ranges::find(a_host.mesh.boneNames, name);
				if (it == a_host.mesh.boneNames.end())
					return false;
				map.push_back(static_cast<int32_t>(it - a_host.mesh.boneNames.begin()));
			}
			std::vector<float> use(map.size(), 0.0f);
			for (size_t v = 0; v < a_member.mesh.boneIndices.size(); ++v)
				for (int i = 0; i < 4; ++i)
					use[a_member.mesh.boneIndices[v][i]] += a_member.mesh.boneWeights[v][i];
			const auto lean = static_cast<size_t>(std::ranges::max_element(use) - use.begin());
			if (!(use[lean] > 0.0f))
				return false;
			const Transform toHost = a_host.skinToBone[map[lean]].Inverse() * a_member.skinToBone[lean];

			const auto base = static_cast<uint32_t>(io_mesh.positions.size());
			const size_t count = a_member.mesh.positions.size();
			const auto merge = [&](std::vector<float3>& io_values, const std::vector<float3>& a_values) {
				if (io_values.size() != base || a_values.size() != count) {
					io_values.clear();
					return;
				}
				for (const auto& value : a_values) {
					float3 d = toHost.Turn(value);
					d.Normalize();
					io_values.push_back(d);
				}
			};
			merge(io_mesh.normals, a_member.mesh.normals);
			merge(io_mesh.tangents, a_member.mesh.tangents);
			merge(io_mesh.bitangents, a_member.mesh.bitangents);
			if (!io_mesh.colours.empty() || !a_member.mesh.colours.empty()) {
				io_mesh.colours.resize(base, { 255, 255, 255, 255 });
				io_mesh.colours.insert(io_mesh.colours.end(), a_member.mesh.colours.begin(), a_member.mesh.colours.end());
				io_mesh.colours.resize(base + count, { 255, 255, 255, 255 });
			}
			for (const auto& p : a_member.mesh.positions)
				io_mesh.positions.push_back(toHost(p));
			io_mesh.uvs.insert(io_mesh.uvs.end(), a_member.mesh.uvs.begin(), a_member.mesh.uvs.end());
			for (auto indices : a_member.mesh.boneIndices) {
				for (auto& index : indices)
					index = static_cast<uint16_t>(map[index]);
				io_mesh.boneIndices.push_back(indices);
			}
			io_mesh.boneWeights.insert(io_mesh.boneWeights.end(), a_member.mesh.boneWeights.begin(), a_member.mesh.boneWeights.end());
			for (const uint32_t index : a_member.mesh.indices)
				io_mesh.indices.push_back(base + index);
			return true;
		}
	}

	bool ReadHairNif(std::span<const uint8_t> a_bytes, bool a_head, const std::function<bool(const std::string& a_shape)>& a_isOther, std::vector<NifHair>& o_hairs, std::string& o_error)
	{
		o_hairs.clear();
		o_error.clear();
		File file;
		if (!file.Open(a_bytes, o_error))
			return false;
		std::vector<Shape> shapes;
		for (size_t b = 0; b < file.start.size(); ++b) {
			Reader in;
			if (!file.Block(static_cast<int32_t>(b), "TriShape", in))
				continue;
			Shape shape;
			std::string error;
			if (ReadShape(file, in, file.types[file.typeOf[b] & 0x7FFF] == "BSDynamicTriShape", a_isOther, shape, error)) {
				if (std::ranges::none_of(shapes, [&](const Shape& a_s) { return SameMesh(a_s, shape) && a_s.diffuse == shape.diffuse; }))
					shapes.push_back(std::move(shape));
			} else if (!error.empty())
				o_error = shape.name + ": " + error;
		}

		const auto alike = [](const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; };
		std::vector<bool> taken(shapes.size(), false);
		for (size_t h = 0; h < shapes.size(); ++h) {
			if (taken[h])
				continue;
			NifHair hair{ { shapes[h].name }, shapes[h].mesh, shapes[h].diffuse, shapes[h].flow };
			for (size_t m = h + 1; m < shapes.size() && !a_head; ++m)
				if (!taken[m] && alike(shapes[m].diffuse, shapes[h].diffuse) && Append(hair.mesh, shapes[h], shapes[m])) {
					taken[m] = true;
					hair.shapes.push_back(shapes[m].name);
				}
			o_hairs.push_back(std::move(hair));
		}
		return true;
	}
}
