#include "CardField.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Strands
{
	namespace
	{
		constexpr float kCellSize = 0.5f;      // units between cells, at actor scale 1: a braid is a few cells thick
		constexpr float kOutsideBand = 2.0f;   // cells the field reaches either side of a card
		constexpr float kMinClearance = 0.1f;  // units: the least a strand is kept off a card, at actor scale 1
		constexpr float kMaxClearance = 0.4f;  // units: the most, where its styled place is further off
		constexpr float kMaxMotion = 64.0f;    // units: a card moving further in a frame jumped
		constexpr float kStaticMargin = 1.0f;  // units round the head's cards: some ride the neck or SMP bones
		constexpr float kChainMargin = 0.5f;   // units round a chain's cards, past their reach from its joints
		constexpr uint32_t kMaxGridAxis = 128;
		constexpr uint32_t kMaxGridCells = 512 * 1024;  // 10 MB of textures
		constexpr uint32_t kMaxCoarsening = 8;          // the cells grow (x1.25) at most this often to fit
		constexpr uint32_t kRefresh = 30;               // frames a field on no chain serves: what little its cards move on the head by
		// BodySdf.cs.hlsl's sign tests: unused, as no card has an inside band.
		constexpr float kInsideCos = -0.25f;
		constexpr float kInsideBandCos = -0.7f;
		constexpr float kInsideScale = 1.0f / 32.0f;

		float SegmentDistance(const CardsToStrands::Vec3& a_p, const CardsToStrands::Vec3& a_a, const CardsToStrands::Vec3& a_b)
		{
			const CardsToStrands::Vec3 ab = a_b - a_a;
			const float lengthSquared = ab.LengthSquared();
			const float t = lengthSquared > 1e-12f ? std::clamp((a_p - a_a).Dot(ab) / lengthSquared, 0.0f, 1.0f) : 0.0f;
			return (a_p - (a_a + ab * t)).Length();
		}
	}

	std::unique_ptr<CardCollisionMesh> BuildCardCollisionMesh(const std::vector<CardVertex>& a_vertices, const std::vector<uint32_t>& a_indices, const std::vector<CardsToStrands::ChainCurve>& a_chains)
	{
		const auto triangleCount = static_cast<uint32_t>(a_indices.size() / 3);
		if (a_vertices.empty() || triangleCount == 0)
			return nullptr;

		auto mesh = std::make_unique<CardCollisionMesh>();
		mesh->vertexCount = static_cast<uint32_t>(a_vertices.size());
		mesh->triangleCount = triangleCount;
		mesh->staticLow = float3(std::numeric_limits<float>::max());
		mesh->staticHigh = float3(-std::numeric_limits<float>::max());
		mesh->chainReach.assign(a_chains.size(), 0.0f);

		std::vector<CollisionVertex> vertices(a_vertices.size());
		for (size_t v = 0; v < a_vertices.size(); ++v) {
			const CardVertex& card = a_vertices[v];
			vertices[v] = { card.position, PackCollisionNormal(card.normal), card.bones01, card.bones23, card.weights, 0 };

			// Which chain it hangs on, if any: the chain of its first weighted joint.
			const uint32_t bones[4] = { card.bones01 & 0xFFFF, card.bones01 >> 16, card.bones23 & 0xFFFF, card.bones23 >> 16 };
			int32_t chain = -1;
			for (uint32_t k = 0; k < 4 && chain < 0; ++k) {
				if (((card.weights >> (k * 8)) & 0xFF) == 0)
					continue;
				for (size_t c = 0; c < a_chains.size(); ++c) {
					if (bones[k] >= a_chains[c].firstBone && bones[k] < a_chains[c].firstBone + a_chains[c].joints.size()) {
						chain = static_cast<int32_t>(c);
						break;
					}
				}
			}
			if (chain < 0) {
				mesh->staticLow = float3::Min(mesh->staticLow, card.position);
				mesh->staticHigh = float3::Max(mesh->staticHigh, card.position);
				continue;
			}
			const auto& joints = a_chains[chain].joints;
			const CardsToStrands::Vec3 p(card.position.x, card.position.y, card.position.z);
			float nearest = joints.empty() ? 0.0f : (p - joints[0]).Length();
			for (size_t j = 0; j + 1 < joints.size(); ++j)
				nearest = std::min(nearest, SegmentDistance(p, joints[j], joints[j + 1]));
			mesh->chainReach[chain] = std::max(mesh->chainReach[chain], nearest);
		}

		std::vector<uint32_t> triangles(static_cast<size_t>(triangleCount) * 4);
		for (uint32_t t = 0; t < triangleCount; ++t) {
			for (uint32_t k = 0; k < 3; ++k)
				triangles[t * 4 + k] = std::min(a_indices[t * 3 + k], mesh->vertexCount - 1);
			triangles[t * 4 + 3] = 0;  // no inside band: a card is a sheet
		}

		D3D11_SUBRESOURCE_DATA verticesInit{ vertices.data(), 0, 0 };
		mesh->vertices = std::make_unique<Buffer>(StructuredDesc(sizeof(CollisionVertex), mesh->vertexCount, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &verticesInit, "HairStrands::CardCollisionVertices");
		mesh->vertices->CreateSRV(BufferSRVDesc(mesh->vertexCount));
		D3D11_SUBRESOURCE_DATA trianglesInit{ triangles.data(), 0, 0 };
		mesh->triangles = std::make_unique<Buffer>(StructuredDesc(16, triangleCount, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &trianglesInit, "HairStrands::CardCollisionTriangles");
		mesh->triangles->CreateSRV(BufferSRVDesc(triangleCount));
		return mesh;
	}

	namespace
	{
		/** The head bone's pose in one frame's palette rows. */
		struct Head
		{
			std::array<float3, 3> axes;  // columns
			float3 origin;
			float scale = 0.0f;
		};

		Head HeadPose(const float4* a_rows)
		{
			Head head;
			head.scale = float3(a_rows[0].x, a_rows[1].x, a_rows[2].x).Length();
			const float inverse = 1.0f / std::max(head.scale, 1e-6f);
			head.axes = { float3(a_rows[0].x, a_rows[1].x, a_rows[2].x) * inverse, float3(a_rows[0].y, a_rows[1].y, a_rows[2].y) * inverse, float3(a_rows[0].z, a_rows[1].z, a_rows[2].z) * inverse };
			head.origin = float3(a_rows[0].w, a_rows[1].w, a_rows[2].w);
			return head;
		}

		bool Valid(const CardFieldRequest& a_request)
		{
			return a_request.mesh && a_request.palette && a_request.bones > 0 && a_request.headBone < a_request.bones && a_request.palette->size() >= static_cast<size_t>(a_request.bones) * 6 &&
			       HeadPose(&(*a_request.palette)[static_cast<size_t>(a_request.headBone) * 3]).scale > 1e-4f;
		}
	}

	bool CardField::Build(const CardFieldRequest& a_request, FieldBuilder& a_builder)
	{
		if (!Valid(a_request)) {
			field.built = false;
			return false;
		}
		if (field.built && of == a_request.mesh && a_request.chainJoints.empty() && ++age < kRefresh)
			return false;
		of = a_request.mesh;
		age = 0;
		field.built = false;
		const CardCollisionMesh& mesh = *a_request.mesh;
		const auto& rows = *a_request.palette;

		// The head's axes and scale: the grid is fixed on the head, so the field holds still on it.
		const float4* headRows = &rows[static_cast<size_t>(a_request.headBone) * 3];
		const Head head = HeadPose(headRows);
		const float scale = head.scale;
		const auto toLocal = [&](const float3& a_p) {
			const float3 d = a_p - head.origin;
			return float3(head.axes[0].Dot(d), head.axes[1].Dot(d), head.axes[2].Dot(d));
		};
		const auto skinToWorld = [&](const float3& a_p) {
			const float4 p(a_p.x, a_p.y, a_p.z, 1.0f);
			return float3(headRows[0].Dot(p), headRows[1].Dot(p), headRows[2].Dot(p));
		};

		// Where the cards are: the head's round their skin-space box, each chain's round its joints.
		float3 low(std::numeric_limits<float>::max());
		float3 high(-std::numeric_limits<float>::max());
		if (mesh.staticLow.x <= mesh.staticHigh.x) {
			for (int corner = 0; corner < 8; ++corner) {
				const float3 p((corner & 1) ? mesh.staticHigh.x : mesh.staticLow.x, (corner & 2) ? mesh.staticHigh.y : mesh.staticLow.y,
					(corner & 4) ? mesh.staticHigh.z : mesh.staticLow.z);
				const float3 local = toLocal(skinToWorld(p));
				low = float3::Min(low, local - float3(kStaticMargin * scale));
				high = float3::Max(high, local + float3(kStaticMargin * scale));
			}
		}
		for (size_t c = 0; c < a_request.chainJoints.size() && c < mesh.chainReach.size(); ++c) {
			if (!a_request.chainJoints[c])
				continue;
			const float margin = (mesh.chainReach[c] + kChainMargin) * scale;
			for (const auto& joint : *a_request.chainJoints[c]) {
				const float3 local = toLocal(float3(joint.x, joint.y, joint.z));
				low = float3::Min(low, local - float3(margin));
				high = float3::Max(high, local + float3(margin));
			}
		}
		// Only as far as the strands reach.
		const float3 reachCentre = toLocal(a_request.reachCentre);
		low = float3::Max(low, reachCentre - float3(a_request.reach));
		high = float3::Min(high, reachCentre + float3(a_request.reach));

		float cellSize = kCellSize * scale;
		std::array<uint32_t, 3> size{};
		float3 start;
		for (uint32_t attempt = 0;; ++attempt) {
			const float3 bandLow = low - float3(kOutsideBand * cellSize);
			const float3 bandHigh = high + float3(kOutsideBand * cellSize);
			if (!(bandLow.x < bandHigh.x && bandLow.y < bandHigh.y && bandLow.z < bandHigh.z))
				return false;
			start = float3(std::floor(bandLow.x / cellSize), std::floor(bandLow.y / cellSize), std::floor(bandLow.z / cellSize));
			size = { static_cast<uint32_t>(std::max(std::ceil(bandHigh.x / cellSize) - start.x, 1.0f)), static_cast<uint32_t>(std::max(std::ceil(bandHigh.y / cellSize) - start.y, 1.0f)),
				static_cast<uint32_t>(std::max(std::ceil(bandHigh.z / cellSize) - start.z, 1.0f)) };
			const bool fits = size[0] <= kMaxGridAxis && size[1] <= kMaxGridAxis && size[2] <= kMaxGridAxis && static_cast<uint64_t>(size[0]) * size[1] * size[2] <= kMaxGridCells;
			if (fits)
				break;
			if (attempt >= kMaxCoarsening)
				return false;
			cellSize *= 1.25f;
		}
		field.start = start;
		field.size = size;
		field.cellSize = cellSize;
		field.scale = scale;

		FieldBuild build;
		build.vertices = mesh.vertices->srv.get();
		build.triangles = mesh.triangles->srv.get();
		build.sheet = true;
		build.field = &field;
		auto& cb = build.constants;
		std::ranges::copy(field.ToGrid(head.axes, head.origin, scale), cb.worldToGrid);
		for (int a = 0; a < 3; ++a)
			cb.gridSize[a] = size[a];
		cb.gridToWorld[0] = { head.axes[0].x * cellSize, head.axes[1].x * cellSize, head.axes[2].x * cellSize, 0.0f };
		cb.gridToWorld[1] = { head.axes[0].y * cellSize, head.axes[1].y * cellSize, head.axes[2].y * cellSize, 0.0f };
		cb.gridToWorld[2] = { head.axes[0].z * cellSize, head.axes[1].z * cellSize, head.axes[2].z * cellSize, 0.0f };
		cb.vertexCount = mesh.vertexCount;
		cb.triangleCount = mesh.triangleCount;
		cb.entryCount = a_request.bones;
		cb.outsideBand = kOutsideBand;
		cb.insideScale = kInsideScale;
		cb.cellSize = cellSize;
		cb.maxMotion = kMaxMotion * scale;
		cb.insideCos = kInsideCos;
		// Cards are long and the cells small: a card may span the whole grid.
		cb.maxExtent = static_cast<float>(std::max({ size[0], size[1], size[2] })) + 2.0f * kOutsideBand;
		cb.insideBandCos = kInsideBandCos;

		// The palette: this frame's rows, then last frame's, both relative to this frame's camera.
		const size_t rowCount = static_cast<size_t>(a_request.bones) * 3;
		const float shift[3] = { a_request.previousToCurrent.x, a_request.previousToCurrent.y, a_request.previousToCurrent.z };
		build.palette.assign(rows.begin(), rows.begin() + rowCount * 2);
		for (size_t i = 0; i < rowCount; ++i)
			build.palette[rowCount + i].w += shift[i % 3];
		a_builder.Add(std::move(build));
		return true;
	}

	bool CardField::View(const CardFieldRequest& a_request, CardFieldView& o_view) const
	{
		if (!field.built || !Valid(a_request) || of != a_request.mesh)
			return false;
		const auto& rows = *a_request.palette;
		const Head head = HeadPose(&rows[static_cast<size_t>(a_request.headBone) * 3]);
		Head before = HeadPose(&rows[static_cast<size_t>(a_request.bones + a_request.headBone) * 3]);
		before.origin += a_request.previousToCurrent;

		auto& view = o_view.constants;
		std::ranges::copy(field.ToGrid(head.axes, head.origin, head.scale), view.toGrid);
		view.gridSize = float3(static_cast<float>(field.size[0]), static_cast<float>(field.size[1]), static_cast<float>(field.size[2]));
		view.minClearance = kMinClearance * head.scale;
		view.maxClearance = kMaxClearance * head.scale;
		view.trust = kOutsideBand * field.cellSize;
		view.cellSize = field.cellSize;
		view.moves = field.motion ? 1u : 0u;
		// The head's move over the frame, as that of what ends it at camera-relative point p, where the field is:
		// p - (R (p - o1) + o0), R = A0 A1^T.
		const float3 jump = head.origin - before.origin;
		if (jump.Length() <= kMaxMotion * head.scale) {
			const auto axis = [](const float3& a_v, int a_r) { return a_r == 0 ? a_v.x : (a_r == 1 ? a_v.y : a_v.z); };
			for (int r = 0; r < 3; ++r) {
				float3 row;
				for (int k = 0; k < 3; ++k)
					row += head.axes[k] * axis(before.axes[k], r);
				view.rootMove[r] = { (r == 0 ? 1.0f : 0.0f) - row.x, (r == 1 ? 1.0f : 0.0f) - row.y, (r == 2 ? 1.0f : 0.0f) - row.z, row.Dot(head.origin) - axis(before.origin, r) };
			}
		}
		o_view.motion = field.motion;
		o_view.surface = field.surface->srv.get();
		return true;
	}
}
