#include "BodySdf.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <numeric>
#include <unordered_set>

#include "Globals.h"
#include "State.h"
#include "Utils/D3D.h"

namespace Strands
{
	namespace
	{
		// The field (BodySdf.cs.hlsl).
		constexpr float kCellSize = 1.25f;           // units between cells, at actor scale 1
		constexpr float kOutsideBand = 2.0f;         // cells the field reaches in front of a surface
		constexpr float kMaxInsideBand = 6.0f;       // cells it reaches behind one, where the mesh is that thick
		constexpr float kInsideCos = -0.25f;         // a cell nearer level with the surface than this is outside
		constexpr float kInsideBandCos = -0.7f;      // the inside band takes cells within about 45 degrees of straight behind
		constexpr float kMaxMotion = 64.0f;          // units: a surface moving further in a frame jumped
		constexpr float kMaxTriangleExtent = 32.0f;  // cells: a triangle's box this large is a broken skin
		constexpr uint32_t kInsideBandSteps = 32;    // steps of a triangle's inside band byte per cell
		constexpr uint32_t kMaxGridAxis = 128;
		constexpr uint32_t kMaxGridCells = 512 * 1024;  // 10 MB of textures
		constexpr uint32_t kMaxCoarsening = 8;          // the cells grow (x1.25) at most this often to fit
		constexpr uint32_t kFieldsPerFrame = 2;         // built at most: the player's, and the others in turn
		constexpr float kTurnDistance = 150.0f;         // units: an actor twice this far waits as long again for its turn as one this far
		constexpr float kStirred = 0.1f;                // units, at actor scale 1: a body that moved no further since its field was built keeps it
		// The collision mesh, in skin units (about world units).
		constexpr float kClusterSize = 1.25f;       // vertices within a cell this size are merged
		constexpr uint32_t kMaxClusterRetries = 3;  // each 1.5x coarser, while over the triangle budget
		constexpr uint32_t kMaxTriangles = 65536;
		constexpr float kMaxEdge = 2.0f;  // cluster cells: longer triangle edges are split
		constexpr uint32_t kMaxSplitDepth = 5;
		constexpr float kThinSheet = 0.6f;      // opposite faces closer than this are one sheet
		constexpr float kHeadWeight = 0.5f;     // a vertex this much on the head (or bones under it) is the head field's
		constexpr float kRayCell = 2.0f;        // cells of the grid the thickness rays walk
		constexpr float kThicknessTilt = 0.7f;  // radians: the tilt of four of the five thickness rays
		constexpr float kRayTolerance = 0.02f;  // barycentric slack, so rays do not slip between triangles
		constexpr uint32_t kMaxRayCells = 1u << 21;
		constexpr uint32_t kOpenRays = 16;      // rays over the half space before a face that try whether it is open to the outside
		constexpr uint32_t kOpenRaysOut = 3;    // this many of them get out where it is
		constexpr float kOpenDistance = 80.0f;  // units: past what hits nothing this far away nothing is
		// Rebuilds.
		constexpr uint32_t kStableFrames = 10;  // what is worn must hold still this long before a rebuild
		constexpr uint32_t kEvictFrames = 300;  // an actor unseen this long is forgotten
		constexpr uint32_t kRetryFrames = 30;   // how often one no mesh could be built of is looked at again
		constexpr int kMaxSceneDepth = 64;
		constexpr uint32_t kProbeVertices = 8;  // vertices hashed per mesh: body morphs move them
		constexpr float kAbsent = 1e7f;         // units: where the vertices of a source not drawn this frame go

		using EShaderPropertyFlag = RE::BSShaderProperty::EShaderPropertyFlag;

		uint32_t RenderFrame()
		{
			return globals::state->frameCount;
		}

		float3 ToFloat3(const RE::NiPoint3& a_point)
		{
			return { a_point.x, a_point.y, a_point.z };
		}

		using Rows3 = std::array<float4, 3>;

		// A transform's 3x4 rows: rotation times scale, then translation.
		Rows3 Rows(const RE::NiTransform& a_transform)
		{
			Rows3 rows;
			for (int r = 0; r < 3; ++r) {
				rows[r] = { a_transform.rotate.entry[r][0] * a_transform.scale, a_transform.rotate.entry[r][1] * a_transform.scale,
					a_transform.rotate.entry[r][2] * a_transform.scale, a_transform.translate[r] };
			}
			return rows;
		}

		/** @brief The columns of a rotation. */
		std::array<float3, 3> Axes(const RE::NiMatrix3& a_rotation)
		{
			std::array<float3, 3> axes;
			for (int c = 0; c < 3; ++c)
				axes[c] = float3(a_rotation.entry[0][c], a_rotation.entry[1][c], a_rotation.entry[2][c]);
			return axes;
		}

		float3 Apply(const Rows3& a_rows, const float3& a_p)
		{
			const float4 p(a_p.x, a_p.y, a_p.z, 1.0f);
			return { a_rows[0].Dot(p), a_rows[1].Dot(p), a_rows[2].Dot(p) };
		}

		// Skin to world for a skin instance's bone, as the game skins it: bone world x skin to bone.
		RE::NiTransform SkinToWorld(const RE::NiSkinInstance* a_skin, uint32_t a_bone)
		{
			const RE::NiTransform* world = a_skin->boneWorldTransforms ? a_skin->boneWorldTransforms[a_bone] : nullptr;
			if (!world && a_skin->bones && a_skin->bones[a_bone])
				world = &a_skin->bones[a_bone]->world;
			const auto& skinToBone = a_skin->skinData->GetBoneDataSkinToBone(a_bone);
			return world ? (*world) * skinToBone : skinToBone;
		}

		bool IsUnder(const RE::NiAVObject* a_node, const RE::NiAVObject* a_ancestor)
		{
			for (int depth = 0; a_node && a_ancestor && depth < kMaxSceneDepth; ++depth, a_node = a_node->parent) {
				if (a_node == a_ancestor)
					return true;
			}
			return false;
		}

		struct Fnv  // FNV-1a
		{
			uint64_t hash = 14695981039346656037ull;

			void Mix(uint64_t a_value)
			{
				for (int b = 0; b < 8; ++b)
					hash = (hash ^ ((a_value >> (b * 8)) & 0xFF)) * 1099511628211ull;
			}
		};

		// --- What an actor wears ---

		const RE::BSLightingShaderProperty* LitProperty(RE::BSGeometry* a_geometry)
		{
			auto* property = a_geometry->GetGeometryRuntimeData().shaderProperty.get();
			if (!property || property->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
				return nullptr;
			return static_cast<const RE::BSLightingShaderProperty*>(property);
		}

		// The hair-tint material: hair (worn as equipment, or a stray head part), not a surface.
		bool IsHairTint(const RE::BSLightingShaderProperty* a_property)
		{
			return (a_property->material && a_property->material->GetFeature() == RE::BSShaderMaterial::Feature::kHairTint) ||
			       a_property->flags.any(EShaderPropertyFlag::kHairTint);
		}

		// A hash of a few of the mesh's vertex positions (0 without a CPU copy): body morphs move them.
		uint64_t Probe(RE::BSGeometry* a_geometry, const RE::NiSkinInstance* a_skin, uint32_t a_vertexCount)
		{
			const uint8_t* raw = nullptr;
			const RE::BSGraphics::VertexDesc* desc = nullptr;
			if (a_skin) {
				const auto* partition = a_skin->skinPartition.get();
				for (uint32_t p = 0; p < partition->numPartitions && !raw; ++p) {
					const auto& part = partition->partitions[p];
					if (part.buffData && part.buffData->rawVertexData) {
						raw = part.buffData->rawVertexData;
						desc = &part.vertexDesc;
					}
				}
			} else if (const auto* data = a_geometry->GetGeometryRuntimeData().rendererData; data && data->rawVertexData) {
				raw = data->rawVertexData;
				desc = &data->vertexDesc;
			}
			if (!raw || a_vertexCount == 0)
				return 0;
			const auto layout = GetVertexLayout(*desc);
			if (layout.position < 0 || layout.stride == 0 || GetDeclaredStride(*desc) != layout.stride)
				return 0;
			Fnv fnv;
			for (uint32_t k = 0; k < kProbeVertices; ++k) {
				const uint64_t v = static_cast<uint64_t>(a_vertexCount) * k / kProbeVertices;
				uint32_t bits[3];
				std::memcpy(bits, raw + v * layout.stride + layout.position, sizeof(bits));
				fnv.Mix(bits[0] | (static_cast<uint64_t>(bits[1]) << 32));
				fnv.Mix(bits[2]);
			}
			return fnv.hash;
		}

		struct SourceKey
		{
			const void* geometry = nullptr;  // compared only
			const void* skin = nullptr;      // null: rigid
			uint32_t vertexCount = 0;
			uint32_t triangleCount = 0;

			bool operator==(const SourceKey&) const = default;
		};

		// --- The build, copied on the render thread and run on a worker ---

		struct SourceCopy
		{
			bool rigid = false;
			bool twoSided = false;
			bool failed = false;  // its GPU readback failed
			uint32_t entryBase = 0;
			uint32_t entryCount = 0;
			std::vector<uint8_t> headBones;  // per entry: the head, or a bone under it
			std::vector<uint8_t> arms;       // per entry: 1 for the left arm's bones, 2 for the right's, 0 for all else
			std::vector<Rows3> rows;         // per entry: skin to world when copied
			SkinnedMeshCopy skinned;
			RigidMeshCopy rigidCopy;
		};

		struct BuildInput
		{
			uint64_t signature = 0;
			std::vector<SourceCopy> sources;
			uint32_t entryCount = 0;
			size_t unreadable = 0;
			float3 axisPoint;    // world, when copied: a point on the body's long axis
			float3 axisUp;       // world: along the body
			float scale = 1.0f;  // world units to a skin unit
		};

		struct MeshData
		{
			std::vector<CollisionVertex> vertices;
			std::vector<std::array<uint32_t, 4>> triangles;  // three vertices, the inside band byte
			std::vector<float4> spheres;                     // per entry: centre (its source's skin space), radius; radius < 0: no vertex
			std::string summary;
			std::string error;
		};

		// Up to eight bones and weights, merged.
		struct WeightSet
		{
			std::array<uint16_t, 8> bones{};
			std::array<float, 8> weights{};
			uint32_t count = 0;

			void Add(uint16_t a_bone, float a_weight)
			{
				if (!(a_weight > 0.0f))
					return;
				for (uint32_t i = 0; i < count; ++i) {
					if (bones[i] == a_bone) {
						weights[i] += a_weight;
						return;
					}
				}
				if (count < bones.size()) {
					bones[count] = a_bone;
					weights[count++] = a_weight;
					return;
				}
				const auto lightest = static_cast<size_t>(std::ranges::min_element(weights) - weights.begin());
				if (weights[lightest] < a_weight) {
					bones[lightest] = a_bone;
					weights[lightest] = a_weight;
				}
			}

			void Add(const WeightSet& a_other, float a_scale)
			{
				for (uint32_t i = 0; i < a_other.count; ++i)
					Add(a_other.bones[i], a_other.weights[i] * a_scale);
			}

			// The four heaviest as palette entries from a_base and unorm8 weights summing to 255.
			void Pack(uint32_t a_base, CollisionVertex& o_vertex) const
			{
				std::array<uint32_t, 8> order;
				std::iota(order.begin(), order.end(), 0u);
				std::sort(order.begin(), order.begin() + count, [&](uint32_t a, uint32_t b) { return weights[a] > weights[b]; });
				const uint32_t used = std::min(count, 4u);
				float total = 0.0f;
				for (uint32_t i = 0; i < used; ++i)
					total += weights[order[i]];
				std::array<uint32_t, 4> entry{ a_base, a_base, a_base, a_base };
				std::array<int32_t, 4> bytes{ 255, 0, 0, 0 };
				if (total > 0.0f) {
					int32_t sum = 0;
					for (uint32_t i = 0; i < used; ++i) {
						entry[i] = a_base + bones[order[i]];
						bytes[i] = static_cast<int32_t>(std::lround(weights[order[i]] / total * 255.0f));
						sum += bytes[i];
					}
					bytes[0] = std::clamp(bytes[0] + 255 - sum, 0, 255);
				}
				o_vertex.bones01 = (entry[0] & 0xFFFF) | (entry[1] << 16);
				o_vertex.bones23 = (entry[2] & 0xFFFF) | (entry[3] << 16);
				o_vertex.weights = static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) | (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
			}

			// Skin to world blended over these bones, from a source's rows.
			Rows3 Blend(const std::vector<Rows3>& a_rows) const
			{
				Rows3 rows{};
				float total = 0.0f;
				for (uint32_t i = 0; i < count; ++i) {
					if (bones[i] >= a_rows.size())
						continue;
					for (int r = 0; r < 3; ++r)
						rows[r] += a_rows[bones[i]][r] * weights[i];
					total += weights[i];
				}
				if (!(total > 0.0f))
					return a_rows.empty() ? Rows3{} : a_rows[0];
				for (auto& row : rows)
					row /= total;
				return rows;
			}
		};

		using Triangle = std::array<uint32_t, 3>;

		// One source's collision mesh, in its skin space.
		struct SourceMesh
		{
			std::vector<float3> positions;
			std::vector<float3> normals;
			std::vector<WeightSet> weights;
			std::vector<Triangle> triangles;
			std::vector<uint8_t> bands;  // per triangle: its inside band byte

			// While it is built.
			std::vector<float3> posed;        // about BuildInput::axisPoint, in the pose the meshes were copied in
			std::vector<float3> faceNormals;  // per triangle
			std::vector<uint8_t> dropped;     // per triangle: left out
			std::vector<uint8_t> sheet;       // per triangle: one face of a thin pair, or of a two-sided material
		};

		float3 FaceNormal(const std::vector<float3>& a_positions, const Triangle& a_triangle, float* o_twiceArea = nullptr)
		{
			const float3& a = a_positions[a_triangle[0]];
			float3 n = (a_positions[a_triangle[1]] - a).Cross(a_positions[a_triangle[2]] - a);
			const float length = n.Length();
			if (o_twiceArea)
				*o_twiceArea = length;
			return length > 1e-12f ? n / length : float3::Zero;
		}

		// Möller-Trumbore, with a little barycentric slack.
		bool RayTriangle(const float3& a_origin, const float3& a_direction, const float3& a_a, const float3& a_b, const float3& a_c, float& o_t)
		{
			const float3 e1 = a_b - a_a;
			const float3 e2 = a_c - a_a;
			const float3 p = a_direction.Cross(e2);
			const float det = e1.Dot(p);
			if (std::abs(det) < 1e-12f)
				return false;
			const float inverse = 1.0f / det;
			const float3 s = a_origin - a_a;
			const float u = s.Dot(p) * inverse;
			if (u < -kRayTolerance || u > 1.0f + kRayTolerance)
				return false;
			const float3 q = s.Cross(e1);
			const float v = a_direction.Dot(q) * inverse;
			if (v < -kRayTolerance || u + v > 1.0f + kRayTolerance)
				return false;
			o_t = e2.Dot(q) * inverse;
			return o_t > 0.0f;
		}

		// The triangles of one mesh by the cells of a coarse grid they overlap, for rays.
		class TriangleGrid
		{
		public:
			TriangleGrid(const SourceMesh& a_mesh, const std::vector<uint8_t>& a_dropped) :
				mesh(a_mesh)
			{
				float3 low(std::numeric_limits<float>::max());
				float3 high(-std::numeric_limits<float>::max());
				for (const auto& p : mesh.positions) {
					low = float3::Min(low, p);
					high = float3::Max(high, p);
				}
				cell = kRayCell;
				const float3 extent = float3::Max(high - low, float3(1e-3f));
				for (;;) {
					for (int a = 0; a < 3; ++a)
						dims[a] = static_cast<int32_t>(std::ceil(Axis(extent, a) / cell)) + 1;
					if (static_cast<uint64_t>(dims[0]) * dims[1] * dims[2] <= kMaxRayCells)
						break;
					cell *= 1.5f;
				}
				origin = low;
				const size_t cells = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
				start.assign(cells + 1, 0);
				const auto visit = [&](uint32_t a_triangle, auto&& a_action) {
					float3 lo = mesh.positions[mesh.triangles[a_triangle][0]];
					float3 hi = lo;
					for (int k = 1; k < 3; ++k) {
						lo = float3::Min(lo, mesh.positions[mesh.triangles[a_triangle][k]]);
						hi = float3::Max(hi, mesh.positions[mesh.triangles[a_triangle][k]]);
					}
					int32_t first[3], last[3];
					for (int a = 0; a < 3; ++a) {
						first[a] = Clamp(static_cast<int32_t>(std::floor((Axis(lo, a) - Axis(origin, a)) / cell)), a);
						last[a] = Clamp(static_cast<int32_t>(std::floor((Axis(hi, a) - Axis(origin, a)) / cell)), a);
					}
					for (int32_t z = first[2]; z <= last[2]; ++z)
						for (int32_t y = first[1]; y <= last[1]; ++y)
							for (int32_t x = first[0]; x <= last[0]; ++x)
								a_action(Index(x, y, z));
				};
				for (uint32_t t = 0; t < mesh.triangles.size(); ++t) {
					if (!a_dropped[t])
						visit(t, [&](size_t a_cell) { ++start[a_cell + 1]; });
				}
				std::partial_sum(start.begin(), start.end(), start.begin());
				items.resize(start.back());
				std::vector<uint32_t> fill(start.begin(), start.end() - 1);
				for (uint32_t t = 0; t < mesh.triangles.size(); ++t) {
					if (!a_dropped[t])
						visit(t, [&](size_t a_cell) { items[fill[a_cell]++] = t; });
				}
			}

			// How far a ray can go through the mesh's cells.
			float Extent() const
			{
				return cell * std::sqrt(static_cast<float>(dims[0] * dims[0] + dims[1] * dims[1] + dims[2] * dims[2]));
			}

			// The nearest hit within a_maxT on a triangle a_accept takes; -1 if none.
			template <class Accept>
			int32_t Cast(const float3& a_origin, const float3& a_direction, float a_maxT, Accept&& a_accept, float& o_t) const
			{
				int32_t best = -1;
				o_t = a_maxT;
				size_t lastCell = std::numeric_limits<size_t>::max();
				bool entered = false;
				const float step = cell * 0.5f;
				for (float s = 0.0f; s <= a_maxT + step && s <= o_t + cell; s += step) {
					const float3 p = a_origin + a_direction * s;
					int32_t c[3];
					bool inside = true;
					for (int a = 0; a < 3; ++a) {
						c[a] = static_cast<int32_t>(std::floor((Axis(p, a) - Axis(origin, a)) / cell));
						inside = inside && c[a] >= 0 && c[a] < dims[a];
					}
					if (!inside) {
						if (entered)
							break;  // out of the grid's box, which it cannot enter again
						continue;
					}
					entered = true;
					const size_t index = Index(c[0], c[1], c[2]);
					if (index == lastCell)
						continue;
					lastCell = index;
					for (uint32_t k = start[index]; k < start[index + 1]; ++k) {
						const uint32_t t = items[k];
						if (!a_accept(t))
							continue;
						const auto& triangle = mesh.triangles[t];
						float hit;
						if (RayTriangle(a_origin, a_direction, mesh.positions[triangle[0]], mesh.positions[triangle[1]], mesh.positions[triangle[2]], hit) && hit <= o_t) {
							o_t = hit;
							best = static_cast<int32_t>(t);
						}
					}
				}
				return best;
			}

		private:
			static float Axis(const float3& a_v, int a_axis) { return a_axis == 0 ? a_v.x : (a_axis == 1 ? a_v.y : a_v.z); }
			int32_t Clamp(int32_t a_value, int a_axis) const { return std::clamp(a_value, 0, dims[a_axis] - 1); }
			size_t Index(int32_t a_x, int32_t a_y, int32_t a_z) const { return (static_cast<size_t>(a_z) * dims[1] + a_y) * dims[0] + a_x; }

			const SourceMesh& mesh;
			float3 origin;
			float cell = kRayCell;
			int32_t dims[3]{};
			std::vector<uint32_t> start;
			std::vector<uint32_t> items;
		};

		struct ClusterKey
		{
			int32_t x, y, z;
			uint32_t boneOctant;
			bool operator==(const ClusterKey&) const = default;
		};

		struct ClusterKeyHash
		{
			size_t operator()(const ClusterKey& a_key) const
			{
				Fnv fnv;
				fnv.Mix(static_cast<uint32_t>(a_key.x) | (static_cast<uint64_t>(static_cast<uint32_t>(a_key.y)) << 32));
				fnv.Mix(static_cast<uint32_t>(a_key.z) | (static_cast<uint64_t>(a_key.boneOctant) << 32));
				return static_cast<size_t>(fnv.hash);
			}
		};

		// One decoded source as a collision mesh: the head's triangles dropped, vertices merged within
		// cells of a_clusterSize (never across bones or facing octants, so the two sides of a plate and
		// parts on different bones stay apart), sheets made one-sided and facing away from the body.
		void MergeSourceMesh(const SourceCopy& a_source, const HairMeshData& a_mesh, const BuildInput& a_input, float a_clusterSize, SourceMesh& o_mesh)
		{
			o_mesh = {};
			const size_t vertexCount = a_mesh.positions.size();
			const auto& indices = a_mesh.indices;

			// The head's vertices (and the triangles wholly on it) are the head field's. A vertex on no
			// bone would be skinned to the camera: no triangle of it is kept.
			std::vector<uint8_t> onHead(vertexCount, 0);
			std::vector<uint8_t> unskinned(vertexCount, 0);
			if (!a_source.rigid) {
				for (size_t v = 0; v < vertexCount; ++v) {
					float weight = 0.0f;
					float total = 0.0f;
					for (int i = 0; i < 4; ++i) {
						const uint16_t bone = a_mesh.boneIndices[v][i];
						total += a_mesh.boneWeights[v][i];
						if (bone < a_source.headBones.size() && a_source.headBones[bone])
							weight += a_mesh.boneWeights[v][i];
					}
					onHead[v] = weight >= kHeadWeight;
					unskinned[v] = !(total > 1e-3f);
				}
			}
			std::vector<Triangle> kept;
			kept.reserve(indices.size() / 3);
			for (size_t t = 0; t + 2 < indices.size(); t += 3) {
				const Triangle triangle{ indices[t], indices[t + 1], indices[t + 2] };
				if (triangle[0] >= vertexCount || triangle[1] >= vertexCount || triangle[2] >= vertexCount)
					continue;
				if (onHead[triangle[0]] && onHead[triangle[1]] && onHead[triangle[2]])
					continue;
				if (unskinned[triangle[0]] || unskinned[triangle[1]] || unskinned[triangle[2]])
					continue;
				kept.push_back(triangle);
			}
			if (kept.empty())
				return;

			// Vertex normals: the mesh's own, or from its faces where it has none.
			std::vector<float3> normals(vertexCount, float3::Zero);
			for (const auto& triangle : kept) {
				const float3& a = a_mesh.positions[triangle[0]];
				const float3 n = (a_mesh.positions[triangle[1]] - a).Cross(a_mesh.positions[triangle[2]] - a);
				for (const uint32_t v : triangle)
					normals[v] += n;
			}
			for (size_t v = 0; v < vertexCount; ++v) {
				const bool own = a_mesh.normals.size() == vertexCount && a_mesh.normals[v].LengthSquared() > 0.25f;
				normals[v] = own ? a_mesh.normals[v] : normals[v];
				if (!(normals[v].LengthSquared() > 1e-20f))
					normals[v] = float3(0.0f, 0.0f, 1.0f);
				normals[v].Normalize();
			}

			// Merge vertices: within a cell, on the same main bone, facing the same octant.
			std::vector<int32_t> cluster(vertexCount, -1);
			std::unordered_map<ClusterKey, uint32_t, ClusterKeyHash> clusters;
			std::vector<std::array<double, 3>> sums;
			std::vector<uint32_t> counts;
			const auto weightsOf = [&](size_t a_v) {
				WeightSet set;
				if (a_source.rigid)
					set.Add(0, 1.0f);
				else
					for (int i = 0; i < 4; ++i)
						set.Add(a_mesh.boneIndices[a_v][i], a_mesh.boneWeights[a_v][i]);
				return set;
			};
			for (const auto& triangle : kept) {
				for (const uint32_t v : triangle) {
					if (cluster[v] >= 0)
						continue;
					const WeightSet set = weightsOf(v);
					uint32_t mainBone = 0;
					float mainWeight = -1.0f;
					for (uint32_t i = 0; i < set.count; ++i) {
						if (set.weights[i] > mainWeight) {
							mainWeight = set.weights[i];
							mainBone = set.bones[i];
						}
					}
					const float3& p = a_mesh.positions[v];
					const float3& n = normals[v];
					const uint32_t octant = (n.x >= 0.0f ? 1u : 0u) | (n.y >= 0.0f ? 2u : 0u) | (n.z >= 0.0f ? 4u : 0u);
					const ClusterKey key{ static_cast<int32_t>(std::floor(p.x / a_clusterSize)), static_cast<int32_t>(std::floor(p.y / a_clusterSize)),
						static_cast<int32_t>(std::floor(p.z / a_clusterSize)), (mainBone << 3) | octant };
					const auto [it, added] = clusters.try_emplace(key, static_cast<uint32_t>(o_mesh.positions.size()));
					if (added) {
						o_mesh.positions.emplace_back();
						o_mesh.normals.emplace_back(float3::Zero);
						o_mesh.weights.emplace_back();
						sums.push_back({ 0.0, 0.0, 0.0 });
						counts.push_back(0);
					}
					const uint32_t c = it->second;
					cluster[v] = static_cast<int32_t>(c);
					sums[c][0] += p.x;
					sums[c][1] += p.y;
					sums[c][2] += p.z;
					++counts[c];
					o_mesh.normals[c] += n;
					o_mesh.weights[c].Add(set, 1.0f);
				}
			}
			for (size_t c = 0; c < o_mesh.positions.size(); ++c) {
				o_mesh.positions[c] = float3(static_cast<float>(sums[c][0] / counts[c]), static_cast<float>(sums[c][1] / counts[c]), static_cast<float>(sums[c][2] / counts[c]));
				if (!(o_mesh.normals[c].LengthSquared() > 1e-20f))
					o_mesh.normals[c] = float3(0.0f, 0.0f, 1.0f);
				o_mesh.normals[c].Normalize();
			}

			// The merged triangles, without degenerate ones and repeats, wound to face their normals.
			std::unordered_set<uint64_t> seen;
			for (const auto& triangle : kept) {
				Triangle merged{ static_cast<uint32_t>(cluster[triangle[0]]), static_cast<uint32_t>(cluster[triangle[1]]), static_cast<uint32_t>(cluster[triangle[2]]) };
				if (merged[0] == merged[1] || merged[1] == merged[2] || merged[0] == merged[2])
					continue;
				float twiceArea = 0.0f;
				const float3 n = FaceNormal(o_mesh.positions, merged, &twiceArea);
				if (!(twiceArea > 1e-6f))
					continue;
				if (n.Dot(o_mesh.normals[merged[0]] + o_mesh.normals[merged[1]] + o_mesh.normals[merged[2]]) < 0.0f)
					std::swap(merged[1], merged[2]);
				const auto first = static_cast<size_t>(std::ranges::min_element(merged) - merged.begin());
				const uint64_t key = (static_cast<uint64_t>(merged[first]) << 42) | (static_cast<uint64_t>(merged[(first + 1) % 3]) << 21) | merged[(first + 2) % 3];
				if (seen.insert(key).second)
					o_mesh.triangles.push_back(merged);
			}
			const size_t triangleCount = o_mesh.triangles.size();
			if (triangleCount == 0)
				return;

			// Which way is out: away from the body's long axis, in the pose the meshes were copied in.
			auto& faceNormals = o_mesh.faceNormals;
			faceNormals.resize(triangleCount);
			std::vector<float> areas(triangleCount);
			std::vector<float> outward(triangleCount, 0.0f);
			{
				auto& posed = o_mesh.posed;
				posed.resize(o_mesh.positions.size());
				for (size_t c = 0; c < posed.size(); ++c)
					posed[c] = Apply(o_mesh.weights[c].Blend(a_source.rows), o_mesh.positions[c]) - a_input.axisPoint;
				for (size_t t = 0; t < triangleCount; ++t) {
					faceNormals[t] = FaceNormal(o_mesh.positions, o_mesh.triangles[t], &areas[t]);
					const auto& triangle = o_mesh.triangles[t];
					const float3 n = FaceNormal(posed, triangle);
					float3 radial = (posed[triangle[0]] + posed[triangle[1]] + posed[triangle[2]]) / 3.0f;
					radial -= a_input.axisUp * radial.Dot(a_input.axisUp);
					const float length = radial.Length();
					outward[t] = length > 1e-3f ? n.Dot(radial / length) : 0.0f;
				}
			}

			// Sheets: of two faces closer than kThinSheet back to back (a thin plate, or one surface
			// with its back faces modelled), the one facing out stays. Across a sheet the field would
			// flip sign from cell to cell, and a plate thinner than a cell slips between them.
			auto& dropped = o_mesh.dropped;
			auto& sheet = o_mesh.sheet;
			dropped.assign(triangleCount, 0);
			sheet.assign(triangleCount, 0);
			{
				const TriangleGrid grid(o_mesh, dropped);
				for (uint32_t t = 0; t < triangleCount; ++t) {
					const float3& n = faceNormals[t];
					const auto& triangle = o_mesh.triangles[t];
					const float3 centroid = (o_mesh.positions[triangle[0]] + o_mesh.positions[triangle[1]] + o_mesh.positions[triangle[2]]) / 3.0f;
					constexpr float lift = 0.01f;
					float hit;
					const int32_t partner = grid.Cast(
						centroid + n * lift, -n, kThinSheet + lift, [&](uint32_t a_other) { return a_other != t && faceNormals[a_other].Dot(n) < -0.5f; }, hit);
					sheet[t] = partner >= 0;
					if (partner >= 0 && (outward[t] < outward[partner] || (outward[t] == outward[partner] && t > static_cast<uint32_t>(partner))))
						dropped[t] = 1;
				}
			}

			// Two-sided materials are single sheets: turned to face out, as most of their area does.
			if (a_source.twoSided) {
				double vote = 0.0;
				for (size_t t = 0; t < triangleCount; ++t) {
					if (!dropped[t])
						vote += static_cast<double>(areas[t]) * outward[t];
				}
				if (vote < 0.0) {
					for (size_t t = 0; t < triangleCount; ++t) {
						std::swap(o_mesh.triangles[t][1], o_mesh.triangles[t][2]);
						faceNormals[t] = -faceNormals[t];
					}
					for (auto& normal : o_mesh.normals)
						normal = -normal;
				}
				std::ranges::fill(sheet, uint8_t{ 1 });
			}
		}

		// All of the merged meshes as they were posed when copied.
		struct PosedBody
		{
			SourceMesh mesh;  // posed positions
			std::vector<float3> faceNormals;
			std::vector<uint8_t> dropped;
			std::vector<uint8_t> arms;    // per triangle: the arm it moves with (SourceCopy::arms), or 0
			std::vector<uint32_t> first;  // per source: its first triangle
		};

		PosedBody PoseMeshes(const std::vector<SourceMesh>& a_meshes, const BuildInput& a_input)
		{
			PosedBody body;
			for (size_t s = 0; s < a_meshes.size(); ++s) {
				const auto& mesh = a_meshes[s];
				const auto& arms = a_input.sources[s].arms;
				const auto base = static_cast<uint32_t>(body.mesh.positions.size());
				body.first.push_back(static_cast<uint32_t>(body.mesh.triangles.size()));
				body.mesh.positions.insert(body.mesh.positions.end(), mesh.posed.begin(), mesh.posed.end());
				for (const auto& triangle : mesh.triangles) {
					body.mesh.triangles.push_back({ base + triangle[0], base + triangle[1], base + triangle[2] });
					body.faceNormals.push_back(FaceNormal(body.mesh.positions, body.mesh.triangles.back()));
					std::array<float, 3> weights{};
					for (const uint32_t v : triangle)
						for (uint32_t i = 0; i < mesh.weights[v].count; ++i)
							weights[mesh.weights[v].bones[i] < arms.size() ? arms[mesh.weights[v].bones[i]] : 0] += mesh.weights[v].weights[i];
					body.arms.push_back(static_cast<uint8_t>(std::ranges::max_element(weights) - weights.begin()));
				}
				body.dropped.insert(body.dropped.end(), mesh.dropped.begin(), mesh.dropped.end());
			}
			return body;
		}

		// Whether what lies before a_origin on the side of a_normal is shut in by the body and what it
		// wears: next to no way out of there leads past them. The outside of an arm shuts in nothing of the
		// rest, nor that of an arm: it hangs there only for now.
		bool ShutIn(const PosedBody& a_body, const TriangleGrid& a_grid, const float3& a_origin, const float3& a_normal, uint32_t a_triangle, float a_reach)
		{
			float3 u = a_normal.Cross(std::abs(a_normal.z) < 0.9f ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f));
			u.Normalize();
			const float3 v = a_normal.Cross(u);
			uint32_t out = 0;
			for (uint32_t k = 0; k < kOpenRays && out < kOpenRaysOut; ++k) {
				// Evenly over the half space, more of them the nearer the normal (a golden spiral, in an order
				// that soon has some on every side).
				const float s = (static_cast<float>((k * 7) % kOpenRays) + 0.5f) / kOpenRays;
				const float angle = 2.39996323f * static_cast<float>(k);
				const float across = std::sqrt(s), along = std::sqrt(1.0f - s);
				const float3 direction = a_normal * along + (u * std::cos(angle) + v * std::sin(angle)) * across;
				float distance;
				const int32_t hit = a_grid.Cast(a_origin, direction, a_reach, [&](uint32_t a_other) { return a_other != a_triangle; }, distance);
				if (hit < 0 || (a_body.arms[hit] != a_body.arms[a_triangle] && a_body.faceNormals[hit].Dot(direction) < 0.0f))
					++out;
			}
			return out < kOpenRaysOut;
		}

		// Clothes are shells, often lined, over a body that is there under them or is not. Hair can come
		// no nearer than the outermost of all that, so only that is kept: a face that looks into a shut
		// space (a lining, skin under a shirt) would tell hair that got in there that it is outside.
		// Behind a face that is kept the same shut space is solid. o_behind: per posed triangle, whether
		// it is shut in behind.
		void KeepOutermost(PosedBody& a_body, float a_scale, std::vector<uint8_t>& o_behind)
		{
			const size_t count = a_body.mesh.triangles.size();
			o_behind.assign(count, 0);
			std::vector<uint8_t> interior(count, 0);
			const TriangleGrid grid(a_body.mesh, a_body.dropped);
			const float reach = std::min(kOpenDistance * a_scale, grid.Extent());
			const float lift = 0.01f * a_scale;
			for (uint32_t t = 0; t < count; ++t) {
				if (a_body.dropped[t])
					continue;
				const float3& n = a_body.faceNormals[t];
				const auto& triangle = a_body.mesh.triangles[t];
				const float3 centroid = (a_body.mesh.positions[triangle[0]] + a_body.mesh.positions[triangle[1]] + a_body.mesh.positions[triangle[2]]) / 3.0f;
				interior[t] = ShutIn(a_body, grid, centroid + n * lift, n, t, reach);
				o_behind[t] = !interior[t] && ShutIn(a_body, grid, centroid - n * lift, -n, t, reach);
			}
			for (size_t t = 0; t < count; ++t)
				a_body.dropped[t] |= interior[t];
		}

		// Gives each triangle of a merged mesh its inside band and splits the long ones. a_first: its first
		// triangle among a_body's; a_grid: a_body's.
		void FinishSourceMesh(const PosedBody& a_body, const TriangleGrid& a_grid, const std::vector<uint8_t>& a_behind, uint32_t a_first, float a_scale, float a_clusterSize, SourceMesh& o_mesh)
		{
			const auto& faceNormals = o_mesh.faceNormals;
			const auto& sheet = o_mesh.sheet;
			const size_t triangleCount = o_mesh.triangles.size();
			if (triangleCount == 0)
				return;

			// Each triangle's inside band: how far behind it the field reaches (within kInsideBandCos of
			// straight behind). Half as far as the mesh is solid there, the shortest of five rays (straight
			// in and four tilted) to the face each leaves through: no further than the middle of a limb,
			// so a point just past a forearm, out of its near side's outside band, is never taken for the
			// inside of its far side. At least a cell (the cells just behind every surface filter with
			// those in front), at most kMaxInsideBand. A ray that leaves the mesh's box through no face
			// is open (past a collar's rim, a hem, a pauldron's edge) and does not count; however far
			// away, a face it leaves through closes it. Behind a triangle none of whose rays closes, or
			// a sheet (one face of a thin pair, a two-sided material), nothing is solid: its band is 0,
			// no inside, and the field is the distance either side of it. An inside there is the open
			// air behind the surface (above a collar's rim, between a collar and the neck), and hair in
			// it was thrown out across the surface. Where the space behind a triangle is shut in
			// (KeepOutermost) all of it is solid, whatever lies in it: there the rays go through everything
			// worn, to the outermost face each leaves through.
			const float maxInsideUnits = kMaxInsideBand * kCellSize;
			std::vector<uint8_t> bands(triangleCount, 0);
			{
				const TriangleGrid grid(o_mesh, o_mesh.dropped);
				const float tiltCos = std::cos(kThicknessTilt), tiltSin = std::sin(kThicknessTilt);
				for (uint32_t t = 0; t < triangleCount; ++t) {
					if (a_body.dropped[a_first + t])
						continue;
					const bool shut = a_behind[a_first + t] != 0;
					const auto& mesh = shut ? a_body.mesh : o_mesh;
					const float3& n = shut ? a_body.faceNormals[a_first + t] : faceNormals[t];
					const auto& triangle = mesh.triangles[shut ? a_first + t : t];
					const float3 centroid = (mesh.positions[triangle[0]] + mesh.positions[triangle[1]] + mesh.positions[triangle[2]]) / 3.0f;
					float3 u = n.Cross(std::abs(n.z) < 0.9f ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f));
					u.Normalize();
					const float3 v = n.Cross(u);
					const float3 directions[5] = { -n, -n * tiltCos + u * tiltSin, -n * tiltCos - u * tiltSin, -n * tiltCos + v * tiltSin, -n * tiltCos - v * tiltSin };
					constexpr float lift = 0.01f;
					float thickness = shut ? a_grid.Extent() : grid.Extent();
					bool solid = false;
					if (shut) {
						for (const auto& direction : directions) {
							float hit;
							if (a_grid.Cast(centroid - n * lift, direction, thickness, [&](uint32_t a_other) { return a_other != a_first + t && a_body.faceNormals[a_other].Dot(direction) > 0.1f; }, hit) >= 0) {
								thickness = std::min(thickness, hit);
								solid = true;
							}
						}
						thickness = solid ? thickness / a_scale : 0.0f;
						solid = true;
					} else if (!sheet[t]) {
						for (const auto& direction : directions) {
							float hit;
							if (grid.Cast(centroid - n * lift, direction, thickness, [&](uint32_t a_other) { return a_other != t && faceNormals[a_other].Dot(direction) > 0.1f; }, hit) >= 0) {
								thickness = std::min(thickness, hit);
								solid = true;
							}
						}
					}
					const float band = std::clamp(0.5f * thickness, kCellSize, maxInsideUnits);
					bands[t] = solid ? static_cast<uint8_t>(std::min(std::lround(band / kCellSize * kInsideBandSteps), 255l)) : 0;
				}
			}

			// Long triangles are split (shared midpoints), so each one's cells stay few. How long is in
			// cluster cells: at a fixed length, the splits of a coarser merge brought its triangles back.
			const float maxEdge = kMaxEdge * a_clusterSize;
			std::vector<Triangle> split;
			std::unordered_map<uint64_t, uint32_t> midpoints;
			const auto midpoint = [&](uint32_t a_a, uint32_t a_b) {
				const uint64_t key = (static_cast<uint64_t>(std::min(a_a, a_b)) << 32) | std::max(a_a, a_b);
				if (const auto it = midpoints.find(key); it != midpoints.end())
					return it->second;
				const auto index = static_cast<uint32_t>(o_mesh.positions.size());
				const float3 position = (o_mesh.positions[a_a] + o_mesh.positions[a_b]) * 0.5f;
				float3 normal = o_mesh.normals[a_a] + o_mesh.normals[a_b];
				normal = normal.LengthSquared() > 1e-12f ? normal / normal.Length() : o_mesh.normals[a_a];
				WeightSet set;
				set.Add(o_mesh.weights[a_a], 0.5f);
				set.Add(o_mesh.weights[a_b], 0.5f);
				o_mesh.positions.push_back(position);
				o_mesh.normals.push_back(normal);
				o_mesh.weights.push_back(set);
				midpoints.emplace(key, index);
				return index;
			};
			std::vector<std::pair<Triangle, uint32_t>> stack;
			for (size_t t = 0; t < triangleCount; ++t) {
				if (a_body.dropped[a_first + t])
					continue;
				stack.emplace_back(o_mesh.triangles[t], 0u);
				while (!stack.empty()) {
					const auto [triangle, depth] = stack.back();
					stack.pop_back();
					const float3& a = o_mesh.positions[triangle[0]];
					const float3& b = o_mesh.positions[triangle[1]];
					const float3& c = o_mesh.positions[triangle[2]];
					const float longest = std::max({ (b - a).LengthSquared(), (c - b).LengthSquared(), (a - c).LengthSquared() });
					if (depth >= kMaxSplitDepth || !(longest > maxEdge * maxEdge)) {
						split.push_back(triangle);
						o_mesh.bands.push_back(bands[t]);
						continue;
					}
					const uint32_t ab = midpoint(triangle[0], triangle[1]);
					const uint32_t bc = midpoint(triangle[1], triangle[2]);
					const uint32_t ca = midpoint(triangle[2], triangle[0]);
					stack.push_back({ Triangle{ triangle[0], ab, ca }, depth + 1 });
					stack.push_back({ Triangle{ ab, triangle[1], bc }, depth + 1 });
					stack.push_back({ Triangle{ ca, bc, triangle[2] }, depth + 1 });
					stack.push_back({ Triangle{ ab, bc, ca }, depth + 1 });
				}
			}
			o_mesh.triangles = std::move(split);
			o_mesh.posed = {};
			o_mesh.faceNormals = {};
			o_mesh.dropped = {};
			o_mesh.sheet = {};
		}

		// The whole collision mesh: every source decoded once, then merged and split, coarser while
		// over the triangle budget. Any thread.
		void BuildCollisionMesh(const BuildInput& a_input, MeshData& o_data)
		{
			o_data = {};
			std::vector<HairMeshData> decoded(a_input.sources.size());
			size_t unreadable = a_input.unreadable;
			for (size_t s = 0; s < a_input.sources.size(); ++s) {
				const auto& source = a_input.sources[s];
				std::string error;
				const bool ok = !source.failed && (source.rigid ? DecodeRigidMesh(source.rigidCopy, decoded[s], error) : DecodeSkinnedMesh(source.skinned, false, decoded[s], error));
				if (!ok) {
					decoded[s] = {};
					++unreadable;
				}
			}

			std::vector<SourceMesh> meshes(a_input.sources.size());
			float clusterSize = kClusterSize;
			size_t triangles = 0;
			ptrdiff_t shutIn = 0;
			for (uint32_t attempt = 0;; ++attempt) {
				triangles = 0;
				for (size_t s = 0; s < meshes.size(); ++s) {
					if (!decoded[s].positions.empty())
						MergeSourceMesh(a_input.sources[s], decoded[s], a_input, clusterSize, meshes[s]);
				}
				auto body = PoseMeshes(meshes, a_input);
				std::vector<uint8_t> behind;
				KeepOutermost(body, a_input.scale, behind);
				shutIn = std::ranges::count(body.dropped, uint8_t{ 1 });
				const TriangleGrid outermost(body.mesh, body.dropped);
				for (size_t s = 0; s < meshes.size(); ++s) {
					FinishSourceMesh(body, outermost, behind, body.first[s], a_input.scale, clusterSize, meshes[s]);
					triangles += meshes[s].triangles.size();
				}
				if (triangles <= kMaxTriangles || attempt >= kMaxClusterRetries)
					break;
				clusterSize *= 1.5f;
			}
			if (triangles == 0) {
				o_data.error = unreadable ? std::format("none of its {} meshes could be read ({} without vertex data or in an unknown layout)", a_input.sources.size() + a_input.unreadable, unreadable) :
				                            std::format("no surface outside the head in its {} meshes", a_input.sources.size());
				return;
			}

			size_t sources = 0;
			for (size_t s = 0; s < meshes.size() && o_data.triangles.size() < kMaxTriangles; ++s) {
				const auto& mesh = meshes[s];
				if (mesh.triangles.empty())
					continue;
				++sources;
				const auto base = static_cast<uint32_t>(o_data.vertices.size());
				for (size_t v = 0; v < mesh.positions.size(); ++v) {
					CollisionVertex vertex{};
					vertex.position = mesh.positions[v];
					vertex.normal = PackCollisionNormal(mesh.normals[v]);
					mesh.weights[v].Pack(a_input.sources[s].entryBase, vertex);
					o_data.vertices.push_back(vertex);
				}
				for (size_t t = 0; t < mesh.triangles.size() && o_data.triangles.size() < kMaxTriangles; ++t) {
					const auto& triangle = mesh.triangles[t];
					o_data.triangles.push_back({ base + triangle[0], base + triangle[1], base + triangle[2], mesh.bands[t] });
				}
			}

			// Per palette entry, a sphere round every vertex skinned to it: skinned by any blend of
			// its entries, a vertex stays inside the box round their spheres.
			std::vector<std::array<double, 4>> sums(a_input.entryCount, { 0.0, 0.0, 0.0, 0.0 });
			const auto forEntries = [](const CollisionVertex& a_vertex, auto&& a_action) {
				const uint32_t entries[4] = { a_vertex.bones01 & 0xFFFF, a_vertex.bones01 >> 16, a_vertex.bones23 & 0xFFFF, a_vertex.bones23 >> 16 };
				for (int i = 0; i < 4; ++i) {
					if ((a_vertex.weights >> (i * 8)) & 0xFF)
						a_action(entries[i]);
				}
			};
			for (const auto& vertex : o_data.vertices) {
				forEntries(vertex, [&](uint32_t a_entry) {
					if (a_entry < sums.size()) {
						sums[a_entry][0] += vertex.position.x;
						sums[a_entry][1] += vertex.position.y;
						sums[a_entry][2] += vertex.position.z;
						sums[a_entry][3] += 1.0;
					}
				});
			}
			o_data.spheres.assign(a_input.entryCount, float4(0.0f, 0.0f, 0.0f, -1.0f));
			for (size_t e = 0; e < sums.size(); ++e) {
				if (sums[e][3] > 0.0)
					o_data.spheres[e] = float4(static_cast<float>(sums[e][0] / sums[e][3]), static_cast<float>(sums[e][1] / sums[e][3]), static_cast<float>(sums[e][2] / sums[e][3]), 0.0f);
			}
			for (const auto& vertex : o_data.vertices) {
				forEntries(vertex, [&](uint32_t a_entry) {
					if (a_entry < o_data.spheres.size()) {
						auto& sphere = o_data.spheres[a_entry];
						sphere.w = std::max(sphere.w, (vertex.position - float3(sphere.x, sphere.y, sphere.z)).Length());
					}
				});
			}

			o_data.summary = std::format("{} meshes{}: {} vertices, {} triangles ({:.2f}-unit cells, {} faces no hair can reach left out{})", sources,
				unreadable ? std::format(" ({} unreadable)", unreadable) : std::string(), o_data.vertices.size(), o_data.triangles.size(), clusterSize, shutIn,
				triangles > kMaxTriangles ? std::format("; {} over the budget left out", triangles - kMaxTriangles) : std::string());
		}
	}

	BodySkeleton FindBodySkeleton(RE::NiAVObject* a_head)
	{
		BodySkeleton skeleton;
		const auto named = [](RE::NiAVObject* a_node, const char* a_name) -> RE::NiAVObject* {
			return a_node && _stricmp(a_node->name.c_str(), a_name) == 0 ? a_node : nullptr;
		};
		const auto set = [&](BodySlot a_slot, RE::NiAVObject* a_start, RE::NiAVObject* a_end) {
			if (a_start && a_end) {
				skeleton.start[static_cast<uint32_t>(a_slot)] = a_start;
				skeleton.end[static_cast<uint32_t>(a_slot)] = a_end;
			}
		};
		RE::NiAVObject* neck = a_head ? named(a_head->parent, "NPC Neck [Neck]") : nullptr;
		RE::NiAVObject* spine2 = neck ? named(neck->parent, "NPC Spine2 [Spn2]") : nullptr;
		RE::NiAVObject* spine1 = spine2 ? named(spine2->parent, "NPC Spine1 [Spn1]") : nullptr;
		RE::NiAVObject* spine = spine1 ? named(spine1->parent, "NPC Spine [Spn0]") : nullptr;
		set(BodySlot::Neck, neck, a_head);
		set(BodySlot::Chest, spine2, neck);
		set(BodySlot::Back, spine1, spine2);
		set(BodySlot::Waist, spine, spine1);
		if (!spine2)
			return skeleton;
		static const RE::BSFixedString clavicles[2] = { "NPC L Clavicle [LClv]", "NPC R Clavicle [RClv]" };
		static const RE::BSFixedString upperArms[2] = { "NPC L UpperArm [LUar]", "NPC R UpperArm [RUar]" };
		static const RE::BSFixedString forearms[2] = { "NPC L Forearm [LLar]", "NPC R Forearm [RLar]" };
		for (uint32_t side = 0; side < 2; ++side) {
			auto* clavicle = spine2->GetObjectByName(clavicles[side]);
			auto* upperArm = spine2->GetObjectByName(upperArms[side]);
			auto* forearm = upperArm ? upperArm->GetObjectByName(forearms[side]) : nullptr;
			set(static_cast<BodySlot>(static_cast<uint32_t>(BodySlot::LeftShoulder) + side), clavicle, upperArm);
			set(static_cast<BodySlot>(static_cast<uint32_t>(BodySlot::LeftArm) + side), upperArm, forearm);
		}
		return skeleton;
	}

	struct BodyCollision::LiveSource
	{
		RE::BSGeometry* geometry = nullptr;
		RE::NiSkinInstance* skin = nullptr;  // null: rigid
		uint32_t vertexCount = 0;
		uint32_t triangleCount = 0;
		bool twoSided = false;
		uint64_t probe = 0;  // Probe's hash; 0: unknown

		SourceKey Key() const { return { geometry, skin, vertexCount, triangleCount }; }

		// The same skinned mesh on the same bones: a clone drawn over it, as RaceMenu's overlays are.
		bool SameSurface(const LiveSource& a_other) const
		{
			if (!skin || !a_other.skin || vertexCount != a_other.vertexCount || triangleCount != a_other.triangleCount)
				return false;
			if (skin->skinPartition != a_other.skin->skinPartition && (probe == 0 || probe != a_other.probe))
				return false;
			const uint32_t bones = skin->skinData->GetBoneCount();
			return bones == a_other.skin->skinData->GetBoneCount() && std::equal(skin->bones, skin->bones + bones, a_other.skin->bones);
		}
	};

	struct BodyCollision::ActorBody
	{
		uint32_t lastSeenFrame = 0;  // RenderFrame()
		uint32_t updateFrame = UINT32_MAX;
		bool log = false;
		std::string name;

		// The collision mesh in use.
		std::vector<SourceKey> sources;       // in palette order
		std::vector<uint32_t> sourceEntries;  // each one's first palette entry
		uint32_t entryCount = 0;
		std::vector<float4> spheres;  // per entry: centre (its source's skin space), radius; radius < 0: none
		std::unique_ptr<Buffer> vertices;
		std::unique_ptr<Buffer> triangles;
		uint32_t vertexCount = 0;
		uint32_t triangleCount = 0;
		uint64_t signature = 0;  // what was worn when it was built (or last tried)

		// The pose it was last read in, in a frame it was chosen for.
		std::vector<float4> rows;          // per entry: skin to world, absolute
		std::vector<float4> previousRows;  // the frame before's
		uint32_t rowsFrame = UINT32_MAX;   // RenderFrame() of rows
		bool havePrevious = false;
		uint32_t readFrame = 0;  // RenderFrame() in which it was last read whole
		bool chosen = false;     // its field is to be built after this frame

		// The actor's root this frame: the grid's axes.
		RE::NiMatrix3 axes;
		float3 origin;
		float scale = 1.0f;
		uint32_t poseFrame = UINT32_MAX;  // RenderFrame() of these
		bool havePreviousRoot = false;    // the frame before's, for its move over the frame
		RE::NiMatrix3 previousAxes;
		float3 previousOrigin;
		float previousScale = 1.0f;

		// The field its hairs ask for: a ball round the furthest reaching of them.
		uint32_t requestFrame = UINT32_MAX;  // RenderFrame()
		float3 requestEye;
		float3 requestCentre;  // camera-relative
		float requestReach = 0.0f;
		float requestDistance = 0.0f;
		bool requestedByPlayer = false;

		DistanceField field;
		uint32_t fieldFrame = 0;          // RenderFrame() of the pose it was last found right for
		float3 fieldLow, fieldHigh;       // the box it was asked to cover, in the actor's axes
		std::vector<float3> fieldPlaces;  // where the body was in it (Places)

		// What it wears, and the next build.
		uint64_t seenSignature = 0;
		uint32_t seenFrame = 0;               // RenderFrame() since which it has been worn as it is
		std::shared_ptr<BuildInput> pending;  // copied, waiting for GPU readbacks
		std::future<std::unique_ptr<MeshData>> job;
		std::vector<SourceKey> jobSources;
		std::vector<uint32_t> jobEntries;
		uint32_t jobEntryCount = 0;
		uint64_t jobSignature = 0;

		bool Building() const { return pending || job.valid(); }
		uint64_t GpuBytes() const { return static_cast<uint64_t>(vertexCount) * sizeof(CollisionVertex) + static_cast<uint64_t>(triangleCount) * 16 + field.GpuBytes(4); }

		/**
		 * @brief The root's move over the frame, as a camera-relative point's move; 0 over a jump, or
		 * without the frame before's.
		 */
		std::array<float4, 3> RootMove(const float3& a_eye) const
		{
			// x -> R (x - o0) + o1 with R = (s1 / s0) A1 A0^T: (R - I) p + R (eye - o0) + o1 - eye.
			std::array<float4, 3> move{};
			if (!havePreviousRoot || (origin - previousOrigin).Length() > kMaxMotion * scale)
				return move;
			const float ratio = scale / previousScale;
			const float3 fromOrigin = a_eye - previousOrigin;
			const float3 toOrigin = origin - a_eye;
			const float to[3] = { toOrigin.x, toOrigin.y, toOrigin.z };
			for (int r = 0; r < 3; ++r) {
				float row[3];
				for (int c = 0; c < 3; ++c)
					row[c] = ratio * (axes.entry[r][0] * previousAxes.entry[c][0] + axes.entry[r][1] * previousAxes.entry[c][1] + axes.entry[r][2] * previousAxes.entry[c][2]);
				const float translation = row[0] * fromOrigin.x + row[1] * fromOrigin.y + row[2] * fromOrigin.z + to[r];
				move[r] = { row[0] - (r == 0 ? 1.0f : 0.0f), row[1] - (r == 1 ? 1.0f : 0.0f), row[2] - (r == 2 ? 1.0f : 0.0f), translation };
			}
			return move;
		}

		/** @brief A world position in the actor's axes, from a_origin. */
		float3 ToLocal(const float3& a_world, const float3& a_origin) const
		{
			const float3 d = a_world - a_origin;
			return float3(axes.entry[0][0] * d.x + axes.entry[1][0] * d.y + axes.entry[2][0] * d.z,
				axes.entry[0][1] * d.x + axes.entry[1][1] * d.y + axes.entry[2][1] * d.z,
				axes.entry[0][2] * d.x + axes.entry[1][2] * d.y + axes.entry[2][2] * d.z);
		}
	};

	BodyCollision::BodyCollision() = default;

	BodyCollision::~BodyCollision()
	{
		Reset();
	}

	void BodyCollision::Reset()
	{
		// A running build owns its input; its future waits for it here.
		actors.clear();
		sampler = nullptr;
		stats = {};
		fieldsThisFrame = 0;
	}

	void BodyCollision::BeginFrame()
	{
		const uint32_t frame = RenderFrame();
		// Never while a build runs: its future would wait for it here.
		std::erase_if(actors, [&](const auto& a_item) {
			const auto& body = *a_item.second;
			const bool running = body.job.valid() && body.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
			return !running && frame - body.lastSeenFrame > kEvictFrames;
		});

		stats = {};
		stats.fieldsBuilt = fieldsThisFrame;
		fieldsThisFrame = 0;
		for (const auto& [id, body] : actors) {
			if (body->vertices) {
				++stats.actors;
				stats.triangles += body->triangleCount;
				stats.gpuBytes += body->GpuBytes();
			}
			stats.pendingBuilds += body->Building() ? 1 : 0;
		}

		// Whose fields are built after this frame: they are read whole in it. The player's always, the
		// others by how long they have waited for how near they are.
		std::vector<std::pair<float, ActorBody*>> waiting;
		for (auto& [id, body] : actors) {
			body->chosen = false;
			if (body->vertices && body->requestFrame != UINT32_MAX && frame - body->requestFrame <= 2)
				waiting.emplace_back(!body->field.built || body->requestedByPlayer ? FLT_MAX : static_cast<float>(frame - body->fieldFrame) / (1.0f + body->requestDistance / kTurnDistance), body.get());
		}
		const size_t count = std::min<size_t>(waiting.size(), kFieldsPerFrame);
		std::ranges::partial_sort(waiting, waiting.begin() + count, [](const auto& a_a, const auto& a_b) {
			return a_a.second->requestedByPlayer != a_b.second->requestedByPlayer ? a_a.second->requestedByPlayer : a_a.first > a_b.first;
		});
		for (size_t i = 0; i < count; ++i)
			waiting[i].second->chosen = true;
	}

	bool BodyCollision::Reads(RE::FormID a_actor) const
	{
		const auto it = actors.find(a_actor);
		if (it == actors.end())
			return true;
		const auto& body = *it->second;
		// Until it has a mesh: at once if none was tried yet.
		return body.chosen || (!body.vertices && !body.Building() && (body.signature == 0 || RenderFrame() - body.readFrame >= kRetryFrames));
	}

	bool BodyCollision::HasMesh(RE::FormID a_actor) const
	{
		const auto it = actors.find(a_actor);
		return it != actors.end() && it->second->vertices;
	}

	void BodyCollision::Update(RE::Actor* a_actor, RE::NiAVObject* a_head, RE::BSGeometry* a_face, bool a_log)
	{
		if (!a_actor || !a_head)
			return;
		const bool reads = Reads(a_actor->GetFormID());
		auto& slot = actors[a_actor->GetFormID()];
		if (!slot)
			slot = std::make_unique<ActorBody>();
		auto& body = *slot;
		const uint32_t frame = RenderFrame();
		body.lastSeenFrame = frame;
		if (body.updateFrame == frame)
			return;
		body.updateFrame = frame;
		body.log = a_log;
		if (body.name.empty()) {
			const char* name = a_actor->GetName();
			body.name = std::format("{} ({:08X})", name && *name ? name : "actor", a_actor->GetFormID());
		}

		if (body.job.valid() && body.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
			TakeBuild(body);

		auto* root = a_actor->Get3D(false);
		if (!root) {
			body.rowsFrame = body.poseFrame = UINT32_MAX;
			return;
		}
		if (body.pending)
			PollBuild(body);

		const auto& world = root->world;
		body.havePreviousRoot = body.poseFrame != UINT32_MAX && body.poseFrame + 1 == frame;
		body.previousAxes = body.axes;
		body.previousOrigin = body.origin;
		body.previousScale = body.scale;
		body.axes = world.rotate;
		body.origin = ToFloat3(world.translate);
		body.scale = world.scale > 1e-3f ? world.scale : 1.0f;
		body.poseFrame = frame;
		if (!reads)
			return;
		body.readFrame = frame;

		// What it wears this frame: every lit geometry under its 3D (shown), but its head parts (the
		// hair among them) and hair worn as equipment; its head mesh for the neck.
		std::vector<LiveSource> live;
		const auto add = [&](RE::BSGeometry* a_geometry, bool a_underHead) {
			const auto* property = LitProperty(a_geometry);
			if (!property || IsHairTint(property))
				return;
			const auto& data = a_geometry->GetGeometryRuntimeData();
			LiveSource source;
			source.geometry = a_geometry;
			source.twoSided = property->flags.any(EShaderPropertyFlag::kTwoSided);
			if (auto* skin = data.skinInstance.get()) {
				if (!skin->skinPartition || !skin->skinData || !skin->bones || skin->skinData->GetBoneCount() == 0)
					return;
				source.skin = skin;
				source.vertexCount = skin->skinPartition->vertexCount;
				for (uint32_t p = 0; p < skin->skinPartition->numPartitions; ++p)
					source.triangleCount += skin->skinPartition->partitions[p].triangles;
			} else {
				// Rigid: what hangs on the body (shields, weapons, quivers), not on the head.
				auto* shape = a_geometry->AsTriShape();
				if (a_underHead || !shape || !data.rendererData)
					return;
				const auto& counts = shape->GetTrishapeRuntimeData();
				source.vertexCount = counts.vertexCount;
				source.triangleCount = counts.triangleCount;
			}
			if (source.vertexCount == 0 || source.triangleCount == 0)
				return;
			if (std::ranges::any_of(live, [&](const LiveSource& a_other) { return a_other.geometry == a_geometry; }))
				return;
			// Not the head mesh's: its vertices move with every expression.
			if (a_geometry != a_face)
				source.probe = Probe(a_geometry, source.skin, source.vertexCount);
			// One of each surface: copies would share out the mesh's triangles and coarsen its cells for
			// nothing. The last met, the first attached (children are visited from the last), is the
			// mesh itself rather than what is drawn over it.
			if (const auto same = std::ranges::find_if(live, [&](const LiveSource& a_other) { return a_other.SameSurface(source); }); same != live.end())
				*same = source;
			else
				live.push_back(source);
		};
		const RE::NiAVObject* faceNode = a_actor->GetFaceNodeSkinned();
		struct Item
		{
			RE::NiAVObject* object;
			int depth;
			bool underHead;
		};
		std::vector<Item> stack{ { root, 0, false } };
		while (!stack.empty()) {
			const Item item = stack.back();
			stack.pop_back();
			auto* object = item.object;
			if (!object || object == faceNode || object->GetAppCulled() || item.depth > kMaxSceneDepth)
				continue;
			const bool underHead = item.underHead || object == a_head;
			if (auto* geometry = object->AsGeometry()) {
				add(geometry, underHead);
				continue;
			}
			if (auto* node = object->AsNode()) {
				for (auto& child : node->GetChildren())
					stack.push_back({ child.get(), item.depth + 1, underHead });
			}
		}
		if (a_face && !a_face->GetAppCulled())
			add(a_face, false);
		Fnv fnv;
		for (const auto& source : live) {
			fnv.Mix(reinterpret_cast<uintptr_t>(source.geometry));
			fnv.Mix(reinterpret_cast<uintptr_t>(source.skin));
			fnv.Mix(source.vertexCount | (static_cast<uint64_t>(source.triangleCount) << 32) | (static_cast<uint64_t>(source.twoSided) << 63));
			fnv.Mix(source.probe);
		}
		const uint64_t signature = fnv.hash;

		// A rebuild once what is worn has held still (the first at once), one at a time.
		if (signature != body.seenSignature) {
			body.seenSignature = signature;
			body.seenFrame = frame;
		}
		const bool first = !body.vertices && body.signature == 0;
		if (!body.Building() && signature != body.signature && (first || frame - body.seenFrame >= kStableFrames))
			StartBuild(body, live, root, a_head, signature);

		// This frame's pose of the collision mesh: each source's bones as drawn now, or, for a source
		// no longer drawn, nothing far away.
		if (!body.vertices) {
			body.rowsFrame = UINT32_MAX;
			return;
		}
		const bool consecutive = body.rowsFrame != UINT32_MAX && body.rowsFrame + 1 == frame && body.rows.size() == static_cast<size_t>(body.entryCount) * 3;
		if (consecutive)
			body.previousRows.swap(body.rows);
		body.havePrevious = consecutive;
		body.rows.assign(static_cast<size_t>(body.entryCount) * 3, float4(0.0f, 0.0f, 0.0f, kAbsent));
		for (size_t s = 0; s < body.sources.size(); ++s) {
			const auto it = std::ranges::find_if(live, [&](const LiveSource& a_live) { return a_live.Key() == body.sources[s]; });
			if (it == live.end())
				continue;
			const uint32_t base = body.sourceEntries[s];
			const uint32_t end = s + 1 < body.sourceEntries.size() ? body.sourceEntries[s + 1] : body.entryCount;
			const auto write = [&](uint32_t a_entry, const Rows3& a_rows) {
				for (int r = 0; r < 3; ++r)
					body.rows[static_cast<size_t>(a_entry) * 3 + r] = a_rows[r];
			};
			if (it->skin) {
				const uint32_t bones = std::min(it->skin->skinData->GetBoneCount(), end - base);
				for (uint32_t b = 0; b < bones; ++b)
					write(base + b, Rows(SkinToWorld(it->skin, b)));
			} else if (base < end) {
				write(base, Rows(it->geometry->world));
			}
		}
		body.rowsFrame = frame;
	}

	void BodyCollision::StartBuild(ActorBody& a_body, const std::vector<LiveSource>& a_sources, RE::NiAVObject* a_root, RE::NiAVObject* a_head, uint64_t a_signature)
	{
		auto input = std::make_shared<BuildInput>();
		input->signature = a_signature;
		a_body.jobSources.clear();
		a_body.jobEntries.clear();
		const BodySkeleton skeleton = FindBodySkeleton(a_head);
		const auto armOf = [&](RE::NiAVObject* a_node) -> uint8_t {
			for (uint8_t side = 0; side < 2; ++side) {
				auto* upperArm = skeleton.start[static_cast<uint32_t>(BodySlot::LeftArm) + side];
				if (a_node && upperArm && IsUnder(a_node, upperArm))
					return side + 1;
			}
			return 0;
		};
		for (const auto& live : a_sources) {
			SourceCopy copy;
			copy.twoSided = live.twoSided;
			std::string error;
			if (live.skin) {
				const uint32_t bones = live.skin->skinData->GetBoneCount();
				if (input->entryCount + bones > 0xFFFF)
					break;
				if (!CopySkinnedMesh(live.geometry, true, copy.skinned, error)) {
					logger::debug("[HairStrands] {}: body collision skips {}: {}", a_body.name, live.geometry->name.c_str(), error);
					++input->unreadable;
					continue;
				}
				copy.entryCount = bones;
				copy.headBones.resize(bones);
				copy.arms.resize(bones);
				copy.rows.resize(bones);
				for (uint32_t b = 0; b < bones; ++b) {
					copy.headBones[b] = live.skin->bones[b] && IsUnder(live.skin->bones[b], a_head);
					copy.arms[b] = armOf(live.skin->bones[b]);
					copy.rows[b] = Rows(SkinToWorld(live.skin, b));
				}
			} else {
				if (input->entryCount + 1 > 0xFFFF)
					break;
				if (!CopyRigidMesh(live.geometry, copy.rigidCopy, error)) {
					logger::debug("[HairStrands] {}: body collision skips {}: {}", a_body.name, live.geometry->name.c_str(), error);
					++input->unreadable;
					continue;
				}
				copy.rigid = true;
				copy.entryCount = 1;
				copy.headBones = { 0 };
				copy.arms = { armOf(live.geometry) };
				copy.rows = { Rows(live.geometry->world) };
			}
			copy.entryBase = input->entryCount;
			input->entryCount += copy.entryCount;
			a_body.jobSources.push_back(live.Key());
			a_body.jobEntries.push_back(copy.entryBase);
			input->sources.push_back(std::move(copy));
		}
		// The body's long axis, for which way is out: up the root through the spine.
		const auto& rootWorld = a_root->world;
		input->axisUp = float3(rootWorld.rotate.entry[0][2], rootWorld.rotate.entry[1][2], rootWorld.rotate.entry[2][2]);
		input->axisUp.Normalize();
		input->scale = rootWorld.scale > 1e-3f ? rootWorld.scale : 1.0f;
		const auto* spine = skeleton.start[static_cast<uint32_t>(BodySlot::Back)];
		input->axisPoint = ToFloat3(spine ? spine->world.translate : rootWorld.translate);

		a_body.jobEntryCount = input->entryCount;
		a_body.jobSignature = a_signature;
		a_body.pending = std::move(input);
	}

	void BodyCollision::PollBuild(ActorBody& a_body)
	{
		bool waiting = false;
		for (auto& source : a_body.pending->sources) {
			if (source.failed)
				continue;
			const auto status = source.rigid ? PollMeshCopy(source.rigidCopy) : PollMeshCopy(source.skinned);
			if (status == ReadbackStatus::Pending)
				waiting = true;
			else if (status == ReadbackStatus::Failed)
				source.failed = true;
		}
		if (waiting)
			return;
		a_body.job = std::async(std::launch::async, [input = std::move(a_body.pending)]() -> std::unique_ptr<MeshData> {
			auto data = std::make_unique<MeshData>();
			try {
				BuildCollisionMesh(*input, *data);
			} catch (const std::exception& e) {
				*data = {};
				data->error = e.what();  // bad_alloc on an absurd mesh must not reach the render thread
			}
			return data;
		});
	}

	void BodyCollision::TakeBuild(ActorBody& a_body)
	{
		std::unique_ptr<MeshData> data;
		try {
			data = a_body.job.get();
		} catch (const std::exception& e) {
			logger::error("[HairStrands] {}: body collision build failed: {}", a_body.name, e.what());
		}
		a_body.signature = a_body.jobSignature;
		const auto log = [&](std::string_view a_text) {
			if (a_body.log)
				logger::info("[HairStrands] {}: {}", a_body.name, a_text);
			else
				logger::debug("[HairStrands] {}: {}", a_body.name, a_text);
		};
		const auto drop = [&]() {
			a_body.vertices.reset();
			a_body.triangles.reset();
			a_body.vertexCount = 0;
			a_body.triangleCount = 0;
			a_body.sources.clear();
			a_body.sourceEntries.clear();
			a_body.entryCount = 0;
			a_body.rowsFrame = UINT32_MAX;
			a_body.field.built = false;
			a_body.requestFrame = UINT32_MAX;
		};
		if (!data || !data->error.empty() || data->triangles.empty() || a_body.jobEntryCount == 0) {
			drop();
			log(std::format("no body collision ({}); collision uses bone capsules", data && !data->error.empty() ? data->error : std::string("nothing to collide with")));
			return;
		}
		const auto vertexCount = static_cast<uint32_t>(data->vertices.size());
		const auto triangleCount = static_cast<uint32_t>(data->triangles.size());
		const uint32_t entryCount = a_body.jobEntryCount;
		std::unique_ptr<Buffer> vertices, triangles;
		try {
			D3D11_SUBRESOURCE_DATA vertexInit{ data->vertices.data(), 0, 0 };
			vertices = std::make_unique<Buffer>(StructuredDesc(sizeof(CollisionVertex), vertexCount, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &vertexInit, "HairStrands::BodyVertices");
			vertices->CreateSRV(BufferSRVDesc(vertexCount));
			D3D11_SUBRESOURCE_DATA triangleInit{ data->triangles.data(), 0, 0 };
			triangles = std::make_unique<Buffer>(StructuredDesc(sizeof(uint32_t) * 4, triangleCount, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &triangleInit, "HairStrands::BodyTriangles");
			triangles->CreateSRV(BufferSRVDesc(triangleCount));
		} catch (const std::exception& e) {
			drop();
			logger::error("[HairStrands] {}: could not create the body collision buffers: {}", a_body.name, e.what());
			return;
		}
		drop();
		a_body.vertices = std::move(vertices);
		a_body.triangles = std::move(triangles);
		a_body.vertexCount = vertexCount;
		a_body.triangleCount = triangleCount;
		a_body.sources = std::move(a_body.jobSources);
		a_body.sourceEntries = std::move(a_body.jobEntries);
		a_body.entryCount = entryCount;
		a_body.spheres = std::move(data->spheres);
		a_body.spheres.resize(entryCount, float4(0.0f, 0.0f, 0.0f, -1.0f));
		a_body.jobSources.clear();
		a_body.jobEntries.clear();
		log(std::format("body collision from {}", data->summary));
	}

	bool BodyCollision::HasField(RE::FormID a_actor) const
	{
		const auto it = actors.find(a_actor);
		return it != actors.end() && it->second->field.built;
	}

	void BodyCollision::Request(RE::FormID a_actor, const float3& a_eye, const float3& a_centre, float a_reach, float a_distance, bool a_isPlayer)
	{
		const auto it = actors.find(a_actor);
		if (it == actors.end())
			return;
		auto& body = *it->second;
		const uint32_t frame = RenderFrame();
		// Every hair of the actor shares its field: as far as the longest of them reaches.
		if (body.requestFrame == frame && a_reach <= body.requestReach)
			return;
		body.requestFrame = frame;
		body.requestEye = a_eye;
		body.requestCentre = a_centre;
		body.requestReach = a_reach;
		body.requestDistance = a_distance;
		body.requestedByPlayer = a_isPlayer;
	}

	void BodyCollision::Build(FieldBuilder& a_builder)
	{
		for (auto& [id, slot] : actors) {
			auto& body = *slot;
			if (!body.chosen || !body.vertices || body.rowsFrame == UINT32_MAX || body.rowsFrame != body.poseFrame || body.requestFrame != body.rowsFrame)
				continue;

			// The grid, in the actor's axes: what the hair can reach, where the body is (a box round each
			// palette entry's sphere), and the outside band past that.
			float cellSize = kCellSize * body.scale;
			const float3 centre = body.ToLocal(body.requestCentre + body.requestEye, body.origin);
			const float3 reachLow = centre - float3(body.requestReach), reachHigh = centre + float3(body.requestReach);
			float3 bodyLow(std::numeric_limits<float>::max());
			float3 bodyHigh(-std::numeric_limits<float>::max());
			// Where the parts within reach are, and how they are turned.
			std::vector<float3> places;
			for (uint32_t e = 0; e < body.entryCount; ++e) {
				const float4& sphere = body.spheres[e];
				const float4* rows = &body.rows[static_cast<size_t>(e) * 3];
				const float scale = float3(rows[0].x, rows[1].x, rows[2].x).Length();
				if (sphere.w < 0.0f || !(scale > 1e-4f))
					continue;
				const Rows3 entryRows{ rows[0], rows[1], rows[2] };
				const float3 at(sphere.x, sphere.y, sphere.z);
				const float3 place = body.ToLocal(Apply(entryRows, at), body.origin);
				const float radius = sphere.w * scale;
				const float3 low = place - float3(radius), high = place + float3(radius);
				bodyLow = float3::Min(bodyLow, low);
				bodyHigh = float3::Max(bodyHigh, high);
				if (high.x < reachLow.x || high.y < reachLow.y || high.z < reachLow.z || low.x > reachHigh.x || low.y > reachHigh.y || low.z > reachHigh.z)
					continue;
				places.push_back(place);
				places.push_back(body.ToLocal(Apply(entryRows, at + float3(sphere.w, 0.0f, 0.0f)), body.origin));
				places.push_back(body.ToLocal(Apply(entryRows, at + float3(0.0f, sphere.w, 0.0f)), body.origin));
			}
			const float3 low = float3::Max(reachLow, bodyLow - float3(kOutsideBand * cellSize));
			const float3 high = float3::Min(reachHigh, bodyHigh + float3(kOutsideBand * cellSize));
			if (!(low.x < high.x && low.y < high.y && low.z < high.z)) {
				body.field.built = false;
				body.fieldFrame = body.rowsFrame;
				continue;
			}
			// A body as good as still keeps the field it has.
			const float still = kStirred * body.scale;
			const auto within = [&](const float3& a_a, const float3& a_b, float a_most) { return (a_a - a_b).LengthSquared() <= a_most * a_most; };
			if (body.field.built && places.size() == body.fieldPlaces.size() && within(low, body.fieldLow, cellSize) && within(high, body.fieldHigh, cellSize) &&
				std::ranges::equal(places, body.fieldPlaces, [&](const float3& a_a, const float3& a_b) { return within(a_a, a_b, still); })) {
				body.fieldFrame = body.rowsFrame;
				continue;
			}
			// Snapped to cells fixed on the actor, so the field holds still as the actor moves.
			std::array<uint32_t, 3> size{};
			float3 start;
			bool fits = false;
			for (uint32_t attempt = 0; attempt <= kMaxCoarsening && !fits; ++attempt) {
				cellSize = kCellSize * body.scale * std::pow(1.25f, static_cast<float>(attempt));
				start = float3(std::floor(low.x / cellSize), std::floor(low.y / cellSize), std::floor(low.z / cellSize));
				size = { static_cast<uint32_t>(std::max(std::ceil(high.x / cellSize) - start.x, 1.0f)), static_cast<uint32_t>(std::max(std::ceil(high.y / cellSize) - start.y, 1.0f)),
					static_cast<uint32_t>(std::max(std::ceil(high.z / cellSize) - start.z, 1.0f)) };
				fits = size[0] <= kMaxGridAxis && size[1] <= kMaxGridAxis && size[2] <= kMaxGridAxis && static_cast<uint64_t>(size[0]) * size[1] * size[2] <= kMaxGridCells;
			}
			if (!fits)
				continue;
			body.field.start = start;
			body.field.size = size;
			body.field.cellSize = cellSize;
			body.field.scale = body.scale;
			body.fieldFrame = body.rowsFrame;
			body.fieldLow = low;
			body.fieldHigh = high;
			body.fieldPlaces = std::move(places);

			FieldBuild build;
			build.vertices = body.vertices->srv.get();
			build.triangles = body.triangles->srv.get();
			build.field = &body.field;
			auto& cb = build.constants;
			std::ranges::copy(body.field.ToGrid(Axes(body.axes), body.origin - body.requestEye, body.scale), cb.worldToGrid);
			for (int a = 0; a < 3; ++a) {
				cb.gridToWorld[a] = { body.axes.entry[a][0] * cellSize, body.axes.entry[a][1] * cellSize, body.axes.entry[a][2] * cellSize, 0.0f };
				cb.gridSize[a] = size[a];
			}
			cb.vertexCount = body.vertexCount;
			cb.triangleCount = body.triangleCount;
			cb.entryCount = body.entryCount;
			cb.outsideBand = kOutsideBand;
			cb.insideScale = kCellSize * body.scale / (kInsideBandSteps * cellSize);
			cb.cellSize = cellSize;
			cb.maxMotion = kMaxMotion * body.scale;
			cb.insideCos = kInsideCos;
			cb.maxExtent = kMaxTriangleExtent;
			cb.insideBandCos = kInsideBandCos;

			const size_t rowCount = static_cast<size_t>(body.entryCount) * 3;
			const float eye[3] = { body.requestEye.x, body.requestEye.y, body.requestEye.z };
			build.palette.resize(rowCount * 2);
			for (size_t i = 0; i < rowCount; ++i) {
				build.palette[i] = body.rows[i];
				build.palette[i].w -= eye[i % 3];
				build.palette[rowCount + i] = body.havePrevious ? body.previousRows[i] : body.rows[i];
				build.palette[rowCount + i].w -= eye[i % 3];
			}
			a_builder.Add(std::move(build));
			++fieldsThisFrame;
		}
	}

	bool BodyCollision::View(RE::FormID a_actor, const float3& a_eye, BodyFieldView& o_view)
	{
		const auto it = actors.find(a_actor);
		if (it == actors.end())
			return false;
		const auto& body = *it->second;
		if (!body.field.built || body.poseFrame == UINT32_MAX)
			return false;
		if (!sampler) {
			D3D11_SAMPLER_DESC desc{};
			desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
			desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
			desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
			desc.MaxLOD = D3D11_FLOAT32_MAX;
			if (FAILED(globals::d3d::device->CreateSamplerState(&desc, sampler.put())))
				return false;
			Util::SetResourceName(sampler.get(), "HairStrands::BodySampler");
		}
		const auto& field = body.field;
		o_view.toGrid = field.ToGrid(Axes(body.axes), body.origin - a_eye, body.scale);
		o_view.size = float3(static_cast<float>(field.size[0]), static_cast<float>(field.size[1]), static_cast<float>(field.size[2]));
		o_view.texel = float3(1.0f / field.capacity[0], 1.0f / field.capacity[1], 1.0f / field.capacity[2]);
		o_view.trust = kOutsideBand * field.cellSize;
		o_view.rootMove = body.RootMove(a_eye);
		o_view.motion = body.havePrevious ? field.motion : nullptr;
		o_view.motionTexel = field.motionTexel;
		o_view.surface = field.surface->srv.get();
		o_view.sampler = sampler.get();
		return true;
	}
}
