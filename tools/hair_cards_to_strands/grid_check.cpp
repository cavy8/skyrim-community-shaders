// Standalone D3D11 WARP regression test. Pass the cs_5_0 binaries compiled from
// GuideGrid.cs.hlsl and StrandSim.cs.hlsl, in that order. Optionally append
// StrandSkin.cs.hlsl and the StrandLighting vertex shader to test motion.
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
	void Check(HRESULT hr)
	{
		if (FAILED(hr)) {
			std::fprintf(stderr, "D3D11 failure 0x%08lx\n", hr);
			std::exit(2);
		}
	}

	struct Float3
	{
		float x, y, z;
	};

	struct Rest
	{
		Float3 position;
		float u;
		Float3 normal;
		float v;
		UINT bones[2], weights = 255, binding;
	};

	struct Guide
	{
		float rotation[4];
		Float3 position;
		float pad0;
		Float3 previous;
		float pad1;
		float history[4];
		Float3 offset;
		float pad3;
		Float3 previousOffset;
		float pad4;
		Float3 drawn;
		float pad5;
		Float3 lastDrawn;
		float pad6;
	};

	struct Constants
	{
		UINT points = 6, bones = 1, samples = 3, guides = 2;
		UINT head = 0, flags = 65;
		float weight = 1, guidance = 0;
		Float3 shift{};
		UINT steps = 1;
		Float3 previousToCurrent{};
		float first = 1, fraction = 1, alpha = 1, dt = 1.f / 60, teleport = 40;
		// No wind, gravity, local or global pulls, colliders or distance iterations.
		float damping = 0, local = 0, global = 0, range = 0;
		float gravity = 0, vsp = 0, threshold = 1.208f, limit = 20;
		float unused[120]{};
		UINT chainBase = 1, step = 0, historyPoints = 0, pad = 0;
	};
	static_assert(sizeof(Rest) == 48 && sizeof(Guide) == 128 && sizeof(Constants) == 608);

	using State = std::array<Guide, 6>;
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;

	ComPtr<ID3D11ComputeShader> Shader(const char* path)
	{
		std::ifstream file(path, std::ios::binary);
		std::vector<char> data{ std::istreambuf_iterator<char>(file), {} };
		ComPtr<ID3D11ComputeShader> result;
		Check(device->CreateComputeShader(data.data(), data.size(), nullptr, &result));
		return result;
	}

	struct Buffer
	{
		ComPtr<ID3D11Buffer> resource;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11UnorderedAccessView> uav;

		Buffer(UINT count, UINT stride, UINT flags, const void* data = nullptr)
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = count * stride;
			desc.BindFlags = flags;
			if (!flags) {
				desc.Usage = D3D11_USAGE_STAGING;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			} else if (flags != D3D11_BIND_CONSTANT_BUFFER && flags != D3D11_BIND_STREAM_OUTPUT) {
				desc.StructureByteStride = stride;
				desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			}
			D3D11_SUBRESOURCE_DATA initial{ data };
			Check(device->CreateBuffer(&desc, data ? &initial : nullptr, &resource));
			if (flags & D3D11_BIND_SHADER_RESOURCE)
				Check(device->CreateShaderResourceView(resource.Get(), nullptr, &srv));
			if (flags & D3D11_BIND_UNORDERED_ACCESS)
				Check(device->CreateUnorderedAccessView(resource.Get(), nullptr, &uav));
		}
	};

	// Stream out the two world positions that feed Lighting's motion vectors.
	// The second draw changes pose, strand frame, LOD width and pixel floor.
	bool CheckRibbon(const char* skinPath, const char* vertexPath)
	{
		context->ClearState();
		auto skin = Shader(skinPath);
		std::ifstream file(vertexPath, std::ios::binary);
		std::vector<char> data{ std::istreambuf_iterator<char>(file), {} };
		ComPtr<ID3D11VertexShader> vs;
		ComPtr<ID3D11GeometryShader> stream;
		Check(device->CreateVertexShader(data.data(), data.size(), nullptr, &vs));
		const D3D11_SO_DECLARATION_ENTRY outputs[] = { { 0, "POSITION", 1, 0, 4, 0 }, { 0, "POSITION", 2, 0, 4, 0 } };
		constexpr UINT stride = 8 * sizeof(float);
		Check(device->CreateGeometryShaderWithStreamOutput(data.data(), data.size(), outputs, 2, &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &stream));

		constexpr UINT read = D3D11_BIND_SHADER_RESOURCE;
		constexpr UINT divisions = 6, vertices = 2 * (2 * divisions + 1);
		struct Draw
		{
			UINT samples = 3, subdivisions = divisions;
			float width = 1.f, floor = .001f;
			Float3 eye{};
			float root = .12f;
			Float3 previousEye{};
			float tip = .05f;
			float wave = .2f, waveLength = 4.f, radius = .3f, period = 1.6f;
			float start = .15f, frizz = .2f, flyaways = .4f, coherence = .9f;
			float previousWidth = 1.f, previousFloor = .001f;
			UINT curlAsPainted = 1;
			float pad = 0;
		} draw;
		static_assert(sizeof(Draw) == 96);
		Constants settings;
		settings.points = 3;
		settings.guides = 1;
		settings.flags = 0;
		Rest points[3]{};
		points[0].position = { 0, 0, 12 };
		points[1].position = { .04f, 0, 11.9f };
		points[1].binding = 1200;
		points[2].position = { 1, .2f, 6 };
		points[2].binding = 65535;
		for (auto& p : points)
			p.normal = { 0, 1, 0 };
		float bones[6][4] = { { 1 }, { 0, 1 }, { 0, 0, 1 }, { 1 }, { 0, 1 }, { 0, 0, 1 } };
		// Mirrors HairStrands::StrandInfo: painted straight at the root and curly at the tip.
		const struct
		{
			float length = 6.2f, random = .2f;
			UINT guide = 0;
			float clumpRandom = .7f, width = 1.f;
			UINT curl = 0xFFC08000;
			float curlShift = 1.3f;
		} info;
		static_assert(sizeof(info) == 28);
		Buffer rest(3, sizeof(Rest), read, points), palette(6, 16, read), strands(1, sizeof(info), read, &info);
		Buffer skinned(3, 48, read | D3D11_BIND_UNORDERED_ACCESS);
		Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER), drawCB(1, sizeof(Draw), D3D11_BIND_CONSTANT_BUFFER);
		Buffer output(vertices, stride, D3D11_BIND_STREAM_OUTPUT), staging(vertices, stride, 0);
		ID3D11ShaderResourceView* inputs[] = { rest.srv.Get(), palette.srv.Get(), strands.srv.Get() };
		ID3D11ShaderResourceView* geometry[] = { rest.srv.Get(), strands.srv.Get(), skinned.srv.Get() };
		context->CSSetShaderResources(0, 3, inputs);
		context->CSSetConstantBuffers(0, 1, cb.resource.GetAddressOf());
		context->CSSetShader(skin.Get(), nullptr, 0);
		context->VSSetConstantBuffers(7, 1, drawCB.resource.GetAddressOf());
		context->VSSetShader(vs.Get(), nullptr, 0);
		context->GSSetShader(stream.Get(), nullptr, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
		float first[vertices][3]{};
		for (int frame = 0; frame < 2; ++frame) {
			if (frame) {
				settings.historyPoints = 3;
				bones[0][0] = bones[1][1] = 0;
				bones[0][1] = -1;
				bones[1][0] = 1;
				bones[3][3] = 2;  // previous skinning alone would miss prior contact
				draw.width = 2;
				draw.floor = .03f;
			}
			context->UpdateSubresource(cb.resource.Get(), 0, nullptr, &settings, 0, 0);
			context->UpdateSubresource(palette.resource.Get(), 0, nullptr, bones, 0, 0);
			context->UpdateSubresource(drawCB.resource.Get(), 0, nullptr, &draw, 0, 0);
			ID3D11ShaderResourceView* noView = nullptr;
			context->VSSetShaderResources(2, 1, &noView);
			context->CSSetUnorderedAccessViews(0, 1, skinned.uav.GetAddressOf(), nullptr);
			context->Dispatch(1, 1, 1);
			ID3D11UnorderedAccessView* none = nullptr;
			context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
			context->VSSetShaderResources(0, 3, geometry);
			const UINT offset = 0;
			context->SOSetTargets(1, output.resource.GetAddressOf(), &offset);
			context->Draw(vertices, 0);
			context->SOSetTargets(0, nullptr, nullptr);
			context->CopyResource(staging.resource.Get(), output.resource.Get());
			D3D11_MAPPED_SUBRESOURCE mapped;
			Check(context->Map(staging.resource.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			const auto* values = static_cast<const float*>(mapped.pData);
			bool ok = true;
			for (UINT i = 0; i < vertices; ++i) {
				const auto* v = values + 8 * i;
				ok &= v[3] == 1 && v[7] == 1;
				for (UINT k = 0; k < 3; ++k) {
					if (!frame)
						first[i][k] = v[k];
					else
						ok &= std::abs(v[4 + k] - first[i][k]) < 1e-5f;
				}
			}
			context->Unmap(staging.resource.Get(), 0);
			if (!ok)
				return false;
		}
		return true;
	}
}

int main(int argc, char** argv)
{
	if (argc != 3 && argc != 5)
		return 2;
	Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
	auto scatter = Shader(argv[1]);
	auto simulate = Shader(argv[2]);
	constexpr UINT read = D3D11_BIND_SHADER_RESOURCE, both = read | D3D11_BIND_UNORDERED_ACCESS;
	Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
	Buffer grid(32 * 32 * 48, 40, both);
	Buffer guides(6, sizeof(Guide), both);
	Buffer staging(6, sizeof(Guide), 0);
	Buffer rest(6, sizeof(Rest), read);
	const float identity[6][4] = { { 1 }, { 0, 1 }, { 0, 0, 1 }, { 1 }, { 0, 1 }, { 0, 0, 1 } };
	const float info[2][5] = { { 10 }, { 10 } };
	Buffer palette(6, 16, read, identity);
	Buffer strands(2, 20, read, info);
	ID3D11ShaderResourceView* views[] = { rest.srv.Get(), palette.srv.Get(), strands.srv.Get() };
	context->CSSetShaderResources(0, 3, views);
	context->CSSetConstantBuffers(0, 1, cb.resource.GetAddressOf());

	// Symmetric, parallel locks. Only the tips can move. Give each the same
	// inward compression and opposing velocities. The root pose is stationary.
	auto run = [&](float radius, float compression, float speed, UINT steps = 1, bool split = false, float camera = 0.f) {
		Rest points[6]{};
		State state{};
		for (int i = 0; i < 6; ++i) {
			const float sign = i < 3 ? -1.f : 1.f;
			const bool tip = i % 3 == 2;
			points[i].position = { sign * radius, 0, float(10 - 5 * (i % 3)) };
			auto& g = state[i];
			g.position = points[i].position;
			g.position.x -= camera;
			if (tip) {
				g.position.x -= sign * compression;
				g.offset.x = g.drawn.x = -sign * compression;
				g.previousOffset.x = g.offset.x - sign * speed;
			}
			g.previous = g.position;
			if (tip)
				g.previous.x -= sign * speed;
		}
		context->UpdateSubresource(rest.resource.Get(), 0, nullptr, points, 0, 0);
		context->UpdateSubresource(guides.resource.Get(), 0, nullptr, state.data(), 0, 0);
		for (UINT i = 0; i < steps; ++i) {
			Constants settings;
			settings.steps = split ? 1 : steps;
			settings.first = settings.fraction = 1.f / settings.steps;
			settings.step = split ? 0 : i;
			settings.shift.x = i ? 0.f : camera;
			context->UpdateSubresource(cb.resource.Get(), 0, nullptr, &settings, 0, 0);
			constexpr UINT zero[4]{};
			ID3D11ShaderResourceView* none = nullptr;
			context->CSSetShaderResources(9, 1, &none);
			context->ClearUnorderedAccessViewUint(grid.uav.Get(), zero);
			context->CSSetUnorderedAccessViews(0, 1, grid.uav.GetAddressOf(), nullptr);
			context->CSSetShaderResources(3, 1, guides.srv.GetAddressOf());
			context->CSSetShader(scatter.Get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
			context->CSSetShaderResources(3, 1, &none);
			context->CSSetUnorderedAccessViews(0, 1, guides.uav.GetAddressOf(), nullptr);
			context->CSSetShaderResources(9, 1, grid.srv.GetAddressOf());
			context->CSSetShader(simulate.Get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
		}
		context->CopyResource(staging.resource.Get(), guides.resource.Get());
		D3D11_MAPPED_SUBRESOURCE mapping;
		Check(context->Map(staging.resource.Get(), 0, D3D11_MAP_READ, 0, &mapping));
		std::memcpy(state.data(), mapping.pData, sizeof(state));
		context->Unmap(staging.resource.Get(), 0);
		return state;
	};
	const auto still = run(.2f, 0, 0);
	const auto packed = run(.7f, .5f, 0);
	const auto crossed = run(.5f, .7f, 0);
	const auto close = run(.2f, 0, .1f);
	const auto isolated = run(5.f, 0, .1f);
	const auto slow = run(.7f, .5f, 0, 2, false, 8.f);
	const auto fast = run(.7f, .5f, 0, 2, true);
	const float push = packed[5].position.x - .2f;
	const float slip = close[5].position.x - .2f;
	const float free = isolated[5].position.x - 5.f;
	const float rate = std::abs(slow[5].position.x - fast[5].position.x);
	const float history = std::abs(slow[5].lastDrawn.x + .5f);
	std::printf("outward push %.6f, nearby speed %.6f, free speed %.6f, rate error %.6f, history error %.6f\n", push, slip, free, rate, history);
	const bool ok = std::abs(still[5].position.x - .2f) < 1e-6f && push > .005f && push < .041f && crossed[5].position.x > -.195f &&
	                std::abs(packed[2].position.x + packed[5].position.x) < 1e-5f && slip > 0 && slip < .099f &&
	                std::abs(free - .1f) < 1e-5f && rate < 1e-5f && history < 1e-6f && slow[5].position.x > packed[5].position.x;
	if (argc == 5) {
		const bool motion = CheckRibbon(argv[3], argv[4]);
		std::printf("ribbon history %s\n", motion ? "passed" : "failed");
		if (!motion)
			return 1;
	}
	return ok ? 0 : 1;
}
