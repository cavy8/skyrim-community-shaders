#include "DistanceField.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Globals.h"
#include "Utils/D3D.h"

namespace Strands
{
	D3D11_BUFFER_DESC StructuredDesc(uint32_t a_stride, uint32_t a_count, D3D11_USAGE a_usage, UINT a_bind, UINT a_cpu)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = a_stride * a_count;
		desc.Usage = a_usage;
		desc.BindFlags = a_bind;
		desc.CPUAccessFlags = a_cpu;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = a_stride;
		return desc;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC BufferSRVDesc(uint32_t a_count)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		desc.Buffer.FirstElement = 0;
		desc.Buffer.NumElements = a_count;
		return desc;
	}

	D3D11_UNORDERED_ACCESS_VIEW_DESC BufferUAVDesc(uint32_t a_count)
	{
		D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		desc.Buffer.FirstElement = 0;
		desc.Buffer.NumElements = a_count;
		return desc;
	}

	std::unique_ptr<Texture3D> MakeVolume(const std::array<uint32_t, 3>& a_size, DXGI_FORMAT a_format, bool a_srv, const char* a_name)
	{
		D3D11_TEXTURE3D_DESC desc{};
		desc.Width = a_size[0];
		desc.Height = a_size[1];
		desc.Depth = a_size[2];
		desc.MipLevels = 1;
		desc.Format = a_format;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | (a_srv ? D3D11_BIND_SHADER_RESOURCE : 0);
		auto texture = std::make_unique<Texture3D>(desc, a_name);
		D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
		uav.Format = a_format;
		uav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
		uav.Texture3D.MipSlice = 0;
		uav.Texture3D.FirstWSlice = 0;
		uav.Texture3D.WSize = a_size[2];
		texture->CreateUAV(uav);
		if (a_srv) {
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = a_format;
			srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
			srv.Texture3D.MostDetailedMip = 0;
			srv.Texture3D.MipLevels = 1;
			texture->CreateSRV(srv);
		}
		return texture;
	}

	uint32_t PackCollisionNormal(const float3& a_normal)
	{
		const float l1 = std::abs(a_normal.x) + std::abs(a_normal.y) + std::abs(a_normal.z);
		float2 p{ 0.0f, 0.0f };
		float z = 1.0f;
		if (l1 > 1e-12f) {
			p = { a_normal.x / l1, a_normal.y / l1 };
			z = a_normal.z;
		}
		if (z < 0.0f)
			p = { (1.0f - std::abs(p.y)) * (p.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::abs(p.x)) * (p.y >= 0.0f ? 1.0f : -1.0f) };
		const auto snorm = [](float a_value) {
			return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(a_value, -1.0f, 1.0f) * 32767.0f))));
		};
		return snorm(p.x) | (snorm(p.y) << 16);
	}

	std::array<float4, 3> DistanceField::ToGrid(const std::array<float3, 3>& a_axes, const float3& a_origin, float a_scale) const
	{
		// Axes^T (p - origin) / cell - start.
		const float cell = cellSize * a_scale / scale;
		const float starts[3] = { start.x, start.y, start.z };
		std::array<float4, 3> rows;
		for (int a = 0; a < 3; ++a) {
			const float3 axis = a_axes[a] / cell;
			rows[a] = { axis.x, axis.y, axis.z, -axis.Dot(a_origin) - starts[a] };
		}
		return rows;
	}

	bool FieldBuilder::Prepare(const FieldBuild& a_build, Scratch& io_scratch)
	{
		const auto& cb = a_build.constants;
		const auto rows = static_cast<uint32_t>(a_build.palette.size());
		auto& field = *a_build.field;
		const auto fits = [&](const std::array<uint32_t, 3>& a_capacity) { return cb.gridSize[0] <= a_capacity[0] && cb.gridSize[1] <= a_capacity[1] && cb.gridSize[2] <= a_capacity[2]; };
		// Grown on every axis it must, kept on the others.
		const auto grown = [&](const std::array<uint32_t, 3>& a_capacity) {
			std::array<uint32_t, 3> size;
			for (int a = 0; a < 3; ++a)
				size[a] = std::max(a_capacity[a], (cb.gridSize[a] + 7) / 8 * 8);
			return size;
		};
		try {
			if (!constants)
				constants = std::make_unique<ConstantBuffer>(ConstantBufferDesc<BodySdfCB>(), "HairStrands::DistanceFieldCB");
			if (io_scratch.paletteCapacity < rows) {
				const uint32_t capacity = (rows + 383) / 384 * 384;
				io_scratch.paletteCapacity = 0;
				io_scratch.palette = std::make_unique<Buffer>(StructuredDesc(sizeof(float4), capacity, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE), nullptr, "HairStrands::FieldPalette");
				io_scratch.palette->CreateSRV(BufferSRVDesc(capacity));
				io_scratch.paletteCapacity = capacity;
			}
			if (io_scratch.skinnedCapacity < cb.vertexCount) {
				const uint32_t capacity = (cb.vertexCount + 4095) / 4096 * 4096;
				io_scratch.skinnedCapacity = 0;
				io_scratch.skinned = std::make_unique<Buffer>(StructuredDesc(sizeof(SkinnedCollisionVertex), capacity, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0), nullptr, "HairStrands::FieldVertices");
				io_scratch.skinned->CreateSRV(BufferSRVDesc(capacity));
				io_scratch.skinned->CreateUAV(BufferUAVDesc(capacity));
				io_scratch.skinnedCapacity = capacity;
			}
			if (!io_scratch.cells || !io_scratch.motion || !fits(io_scratch.capacity)) {
				const auto size = grown(io_scratch.capacity);
				io_scratch.capacity = {};
				io_scratch.cells = MakeVolume(size, DXGI_FORMAT_R32_UINT, false, "HairStrands::FieldCells");
				io_scratch.motion = MakeVolume(size, DXGI_FORMAT_R16G16B16A16_FLOAT, true, "HairStrands::FieldMotion");
				io_scratch.capacity = size;
			}
			if (!field.surface || !fits(field.capacity)) {
				const auto size = grown(field.capacity);
				field.capacity = {};
				field.surface = MakeVolume(size, a_build.sheet ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R16G16_FLOAT, true, "HairStrands::FieldSurface");
				field.capacity = size;
			}
		} catch (const std::exception& e) {
			logger::error("[HairStrands] Could not create a distance field: {}", e.what());
			return false;
		}
		auto* context = globals::d3d::context;
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(io_scratch.palette->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
			return false;
		std::memcpy(mapped.pData, a_build.palette.data(), a_build.palette.size() * sizeof(float4));
		context->Unmap(io_scratch.palette->resource.get(), 0);
		return true;
	}

	void FieldBuilder::Run(const BodySdfPrograms& a_programs)
	{
		Finish();
		if (builds.empty() || !a_programs.Ready()) {
			builds.clear();
			return;
		}
		scratch.resize(std::max(scratch.size(), builds.size()));
		std::vector<bool> ready(builds.size());
		for (size_t i = 0; i < builds.size(); ++i) {
			builds[i].field->built = false;
			ready[i] = Prepare(builds[i], scratch[i]);
		}

		auto* context = globals::d3d::context;
		globals::profiler->BeginPass("HairStrands::Fields");
		const auto each = [&](ID3D11ComputeShader* a_shader, auto&& a_dispatch) {
			if (a_shader)
				context->CSSetShader(a_shader, nullptr, 0);
			for (size_t i = 0; i < builds.size(); ++i)
				if (ready[i])
					a_dispatch(builds[i], scratch[i]);
			ID3D11UnorderedAccessView* noUAVs[5]{};
			context->CSSetUnorderedAccessViews(0, 5, noUAVs, nullptr);
			ID3D11ShaderResourceView* noSRVs[4]{};
			context->CSSetShaderResources(0, 4, noSRVs);
		};
		const auto bind = [&](const FieldBuild& a_build, const Scratch& a_scratch, bool a_skinned) {
			constants->Update(a_build.constants);
			ID3D11Buffer* buffer = constants->CB();
			context->CSSetConstantBuffers(0, 1, &buffer);
			ID3D11ShaderResourceView* srvs[4] = { a_build.vertices, a_scratch.palette->srv.get(), a_build.triangles, a_skinned ? a_scratch.skinned->srv.get() : nullptr };
			context->CSSetShaderResources(0, 4, srvs);
		};
		each(a_programs.skin.get(), [&](const FieldBuild& a_build, const Scratch& a_scratch) {
			bind(a_build, a_scratch, false);
			ID3D11UnorderedAccessView* uav = a_scratch.skinned->uav.get();
			context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
			context->Dispatch((a_build.constants.vertexCount + 63) / 64, 1, 1);
		});
		each(nullptr, [&](const FieldBuild&, const Scratch& a_scratch) {
			constexpr UINT empty[4] = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
			context->ClearUnorderedAccessViewUint(a_scratch.cells->uav.get(), empty);
		});
		each(a_programs.splat.get(), [&](const FieldBuild& a_build, const Scratch& a_scratch) {
			ID3D11UnorderedAccessView* uav = a_scratch.cells->uav.get();
			context->CSSetUnorderedAccessViews(1, 1, &uav, nullptr);
			bind(a_build, a_scratch, true);
			context->Dispatch((a_build.constants.triangleCount + 63) / 64, 1, 1);
		});
		each(nullptr, [&](const FieldBuild& a_build, const Scratch& a_scratch) {
			ID3D11UnorderedAccessView* uavs[4] = { a_scratch.cells->uav.get(), a_scratch.motion->uav.get(), nullptr, nullptr };
			uavs[a_build.sheet ? 3 : 2] = a_build.field->surface->uav.get();
			context->CSSetUnorderedAccessViews(1, 4, uavs, nullptr);
			bind(a_build, a_scratch, true);
			context->CSSetShader(a_build.sheet ? a_programs.finalizeSheet.get() : a_programs.finalize.get(), nullptr, 0);
			const auto& size = a_build.constants.gridSize;
			context->Dispatch((size[0] + 3) / 4, (size[1] + 3) / 4, (size[2] + 3) / 4);
		});
		globals::profiler->EndPass();

		for (size_t i = 0; i < builds.size(); ++i) {
			if (!ready[i])
				continue;
			auto& field = *builds[i].field;
			field.built = true;
			field.motion = scratch[i].motion->srv.get();
			field.motionTexel = { 1.0f / scratch[i].capacity[0], 1.0f / scratch[i].capacity[1], 1.0f / scratch[i].capacity[2] };
			moving.push_back(&field);
		}
		builds.clear();
	}

	void FieldBuilder::Finish()
	{
		for (auto* field : moving)
			field->motion = nullptr;
		moving.clear();
	}

	void FieldBuilder::Reset()
	{
		Finish();
		builds.clear();
		scratch.clear();
		constants.reset();
	}

	uint64_t FieldBuilder::GpuBytes() const
	{
		uint64_t bytes = 0;
		for (const auto& item : scratch)
			bytes += static_cast<uint64_t>(item.capacity[0]) * item.capacity[1] * item.capacity[2] * (4 + 8) + static_cast<uint64_t>(item.skinnedCapacity) * sizeof(SkinnedCollisionVertex) +
			         static_cast<uint64_t>(item.paletteCapacity) * sizeof(float4);
		return bytes;
	}
}
