// Checks the game's strand shaders against CardsToStrands::StrandSimulator (Motion.h), on Direct3D's
// software device (WARP), and the strands' motion vectors. Windows, from a Developer Command Prompt:
//
//   cl /std:c++20 /O2 /EHsc /I src\Features\HairStrands\CardsToStrands
//       tools\hair_cards_to_strands\gpu_check.cpp
//       src\Features\HairStrands\CardsToStrands\Motion.cpp d3d11.lib      (one command)
//   gpu_check.exe GuideGrid.cso StrandSim.cso StrandSkin.cso StrandLighting.cso
//
// The arguments are the compiled shaders: GuideGrid.cs.hlsl, StrandSim.cs.hlsl and StrandSkin.cs.hlsl
// (fxc /T cs_5_0 /D COMPUTESHADER), and StrandLighting.hlsl's vertex shader (/T vs_5_0 /D VSHADER),
// with package/Shaders and features/Hair Strands/Shaders as include directories.
//
// The guides and the hair following them go through the same frames in both: a head that turns (in one
// frame, too), nods, runs and stops, a camera that moves, uneven frame times, wind, shoulders and a head to collide
// with, hair held at its end, and hair pulling its neighbours along. They must stay together, but
// for the odd strand balanced on an edge: one that a second simulator, its targets a ten-thousandth of a
// unit off, parts from too. Then hair shaken over a lumpy body, in a distance field like the game's
// (which only the shader has), must stay out of it and come to rest on it.
// Exit code 1 on failure.

#include "Motion.h"

#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <numbers>
#include <random>

using Microsoft::WRL::ComPtr;
using namespace CardsToStrands;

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
	Float3 F(const Vec3& a_v) { return { a_v.x, a_v.y, a_v.z }; }

	// Mirrors HairStrands/Common.hlsli.
	struct RestPoint
	{
		Float3 position;
		float u;
		Float3 normal;
		float v;
		UINT bones[2], weights, binding;
	};
	struct StrandInfo
	{
		float length, random;
		UINT guide;
		float clumpRandom, width;
		UINT curl;
		float curlShift;
		UINT nearGuides, nearWeights;
		float stiffness = 1.0f;
	};
	struct GuidePoint
	{
		float rotation[4];
		Float3 position;
		float hold;
		Float3 velocity;
		float restarted;
		Float3 stepOffset;
		float pad0;
		Float3 previousStepOffset;
		float pad1;
		Float3 offset;
		float pad2;
		Float3 previousOffset;
		float pad3;
	};
	struct SkinnedPoint
	{
		Float3 position;
		float previousNormalX;
		Float3 previousPosition;
		float previousNormalY;
		Float3 normal;
		float previousNormalZ;
	};

	// Mirrors SkinCB in HairStrands/Skinning.hlsli.
	struct Constants
	{
		UINT pointCount, boneCount, pointsPerStrand, guideCount;
		UINT headBone, flags;
		float simWeight, guidance;
		Float3 eyeShift;
		UINT step;
		Float3 previousToCurrent;
		UINT steps;
		float firstStep, stepFraction, displayAlpha, stepTime;
		float teleportDistance, gravity, stiffness, holdScale;
		float damping, airDrag, cohesion, friction;
		float carriedTurn[4], excessTurn[4];
		Float3 excessFrom;
		uint32_t firstPoint;
		Float3 excessTo;
		UINT stepIndex;
		Float3 wind;
		float windTime;
		float inertia;
		UINT colliderCount, chainBoneBase, historyPoints;
		Float3 headFieldCentre;
		float bodyMinClearance;
		float colliders[16][4], previousColliders[16][4];
		float body[8][4];
		UINT guidePoints;
		Float3 bodyMotionTexel;
	};
	static_assert(sizeof(RestPoint) == 48 && sizeof(StrandInfo) == 40 && sizeof(GuidePoint) == 112 && sizeof(SkinnedPoint) == 48 && sizeof(Constants) == 880);
	enum Flags : UINT
	{
		kFollow = 1,
		kReset = 2,
		kCollide = 4,
		kHeadField = 8,
		kBodyField = 16,
		kGrid = 64,
		kBodyMoves = 128
	};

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

	template <class T>
	std::vector<T> ReadBack(const Buffer& a_buffer, const Buffer& a_staging, size_t a_count)
	{
		context->CopyResource(a_staging.resource.Get(), a_buffer.resource.Get());
		D3D11_MAPPED_SUBRESOURCE mapped;
		Check(context->Map(a_staging.resource.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		std::vector<T> values(a_count);
		std::memcpy(values.data(), mapped.pData, a_count * sizeof(T));
		context->Unmap(a_staging.resource.Get(), 0);
		return values;
	}

	constexpr UINT kGridCells = 16 * 16 * 24, kGridStride = 28, kJointStride = 48;

	constexpr float kSkullRadius = 7.4f;
	const Vec3 kSkull(0.0f, 0.0f, 120.0f);
	const Vec3 kNeck(0.0f, -1.0f, 112.0f);

	// The head's pose at a time: standing, running while turning and nodding, turning right round in a
	// frame on the way, then standing again.
	Affine HeadPose(float a_time)
	{
		const float moving = std::clamp(a_time - 0.3f, 0.0f, 1.0f) * std::clamp(3.0f - a_time, 0.0f, 1.0f);
		const float yaw = 0.7f * std::sin(4.0f * a_time) * moving + (a_time > 1.7f ? 2.8f : 0.0f), pitch = 0.35f * std::sin(6.0f * a_time) * moving;
		const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
		Affine pose;
		pose.rows = { { { cy, -sy * cp, sy * sp, 0.0f }, { sy, cy * cp, -cy * sp, 0.0f }, { 0.0f, sp, cp, 0.0f } } };
		const float ran = std::clamp(a_time - 0.3f, 0.0f, 2.2f) * 300.0f;
		const Vec3 translate = kNeck - pose.ApplyLinear(kNeck) + Vec3(0.0f, ran, 2.0f * std::sin(18.0f * a_time) * moving);
		for (int r = 0; r < 3; ++r)
			pose.rows[r][3] = translate[r];
		return pose;
	}

	struct Difference
	{
		double total = 0.0;
		size_t count = 0;
		float worst = 0.0f;

		void Add(float a_value)
		{
			total += a_value;
			++count;
			worst = std::max(worst, std::isfinite(a_value) ? a_value : 1e9f);
		}
		void Add(const Difference& a_other)
		{
			total += a_other.total;
			count += a_other.count;
			worst = std::max(worst, a_other.worst);
		}
		float Mean() const { return count ? static_cast<float>(total / static_cast<double>(count)) : 0.0f; }
	};

	// Hair off the back and sides of the head, waving down to the shoulders; one in eight ends held
	// where it is, as hair tied into a bun does. Returns the strands' lengths.
	std::vector<float> GrowHair(uint32_t a_strands, uint32_t a_points, std::mt19937& io_random, std::vector<Vec3>& o_rest, std::vector<float>& o_hold)
	{
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		std::vector<float> lengths;
		o_rest.clear();
		o_hold.clear();
		for (uint32_t s = 0; s < a_strands; ++s) {
			const float side = (unit(io_random) * 2.0f - 1.0f) * 2.0f, length = 14.0f + 20.0f * unit(io_random), phase = 6.0f * unit(io_random), wave = unit(io_random);
			const bool tied = s % 8 == 3;
			float total = 0.0f;
			for (uint32_t i = 0; i < a_points; ++i) {
				const float d = length * static_cast<float>(i) / static_cast<float>(a_points - 1);
				const float a = std::min(0.4f + d / 8.0f, 1.6f), down = std::max(d - 9.6f, 0.0f);
				const Vec3 out(std::sin(side), -std::cos(side), 0.0f), across(std::cos(side), std::sin(side), 0.0f);
				const Vec3 p = kSkull + out * (7.7f * std::sin(a) + 0.1f * down) + Vec3(0.0f, 0.0f, 7.7f * std::cos(a) - down) + across * (wave * std::sin(0.8f * d + phase) * std::min(d / 6.0f, 1.0f));
				total += i ? (p - o_rest.back()).Length() : 0.0f;
				o_rest.push_back(p);
				const float held = 0.9f * std::exp(-d / 6.0f);
				// As the shader reads it: eight bits.
				o_hold.push_back(std::round((tied ? std::max(held, std::clamp((static_cast<float>(i) - a_points * 0.6f) / (a_points * 0.3f), 0.0f, 1.0f)) : held) * 255.0f) / 255.0f);
			}
			lengths.push_back(total);
		}
		return lengths;
	}

	bool CheckMotion(const char* a_name, ID3D11ComputeShader* a_scatter, ID3D11ComputeShader* a_simulate, ID3D11ComputeShader* a_skin, const StrandMotion& a_motion, bool a_collide, const Vec3& a_wind)
	{
		context->ClearState();
		constexpr uint32_t n = 24, guides = 96, strands = 480, m = 14;  // points of a strand and of a guide
		std::mt19937 random(7);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);

		std::vector<Vec3> rest;
		std::vector<float> hold;
		const std::vector<float> lengths = GrowHair(strands, n, random, rest, hold);
		std::vector<StrandInfo> info(strands);
		for (uint32_t s = 0; s < strands; ++s)
			info[s] = { lengths[s], unit(random), s < guides ? s : 0u, 0.0f, 1.0f, 0, 0.0f, 0, 0, s % 4 == 3 ? 2.0f : 1.0f };
		std::vector<StrandSimulator::Follower> followers(strands);
		std::vector<RestPoint> points(rest.size());
		for (uint32_t s = 0; s < strands; ++s) {
			auto& follower = followers[s];
			follower.points = n;
			follower.rest = &rest[s * n];
			follower.hold = &hold[s * n];
			follower.guides = { s, s, s };
			if (s >= guides) {
				std::vector<std::pair<float, uint32_t>> nearest;
				for (uint32_t g = 0; g < guides; ++g) {
					float cost = 0.0f;
					for (uint32_t i = 0; i < n; i += 5)
						cost += (rest[s * n + i] - rest[g * n + i]).LengthSquared();
					nearest.emplace_back(cost, g);
				}
				std::ranges::sort(nearest);
				follower.guides = { nearest[0].second, nearest[1].second, nearest[2].second };
				const uint32_t second = 65535u * 3u / 10u, third = 65535u / 10u;
				info[s].guide = nearest[0].second;
				info[s].nearGuides = nearest[1].second | nearest[2].second << 16;
				info[s].nearWeights = second | third << 16;
				follower.weights = { 1.0f - (second + third) / 65535.0f, second / 65535.0f, third / 65535.0f };
			}
			std::array<uint32_t, n> binding{};
			BindStrand(&rest[s * n], n, binding.data());
			for (size_t k = 0; k < 3; ++k)
				follower.guideLengths[k] = lengths[follower.guides[k]];
			for (uint32_t i = 0; i < n; ++i) {
				auto& p = points[s * n + i];
				p.position = F(rest[s * n + i]);
				p.normal = { 0.0f, -1.0f, 0.0f };
				p.weights = 255u | static_cast<uint32_t>(std::lround(hold[s * n + i] * 255.0f)) << 24;
				p.binding = binding[i];
			}
		}

		constexpr UINT read = D3D11_BIND_SHADER_RESOURCE, both = read | D3D11_BIND_UNORDERED_ACCESS;
		constexpr UINT total = strands * n, simulated = guides * m;
		std::vector<Vec3> guideRest(simulated);
		std::vector<float> guideHold(simulated);
		std::vector<RestPoint> guidePoints(simulated);
		for (uint32_t g = 0; g < guides; ++g) {
			GuideSampling::Sample(&rest[g * n], &hold[g * n], n, m, &guideRest[g * m], &guideHold[g * m]);
			for (uint32_t i = g * m; i < (g + 1) * m; ++i) {
				guideHold[i] = std::round(guideHold[i] * 255.0f) / 255.0f;
				guidePoints[i].position = F(guideRest[i]);
				guidePoints[i].weights = 255u | static_cast<uint32_t>(std::lround(guideHold[i] * 255.0f)) << 24;
			}
		}
		Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER), grid(kGridCells, kGridStride, both);
		Buffer state(simulated, sizeof(GuidePoint), both), stateBack(simulated, sizeof(GuidePoint), 0), joints(simulated, kJointStride, both);
		Buffer guideBuffer(simulated, sizeof(RestPoint), read, guidePoints.data());
		Buffer skinned(total, sizeof(SkinnedPoint), both), skinnedBack(total, sizeof(SkinnedPoint), 0);
		Buffer restBuffer(total, sizeof(RestPoint), read, points.data()), palette(6, 16, read), strandInfo(strands, sizeof(StrandInfo), read, info.data());
		const std::vector<float> field(64 * 64, kSkullRadius);
		Buffer head(64 * 64, sizeof(float), read, field.data());
		ID3D11ShaderResourceView* views[] = { restBuffer.srv.Get(), palette.srv.Get(), strandInfo.srv.Get(), nullptr, head.srv.Get() };
		context->CSSetShaderResources(0, 5, views);
		context->CSSetConstantBuffers(0, 1, cb.resource.GetAddressOf());

		const HeadShape shape{ kSkull, [](const Vec3&) { return kSkullRadius; } };
		const std::array<Capsule, 3> body{ { { { -14.0f, -2.0f, 100.0f }, { 14.0f, -2.0f, 100.0f }, 4.0f }, { { 0.0f, -2.0f, 100.0f }, { 0.0f, -1.0f, 112.0f }, 3.0f }, { { 0.0f, -4.0f, 86.0f }, { 0.0f, -2.0f, 100.0f }, 6.0f } } };
		StrandSimulator reference, twin;
		SimClock clock;
		std::vector<Vec3> targets(rest.size()), guideTargets(simulated), previous;
		Affine pose = HeadPose(0.0f);
		const auto skinAll = [&] {
			for (size_t i = 0; i < rest.size(); ++i)
				targets[i] = pose.Apply(rest[i]);
			for (size_t i = 0; i < guideRest.size(); ++i)
				guideTargets[i] = pose.Apply(guideRest[i]);
		};
		skinAll();
		std::vector<Difference> guidesApart(guides), strandsApart(strands);
		std::vector<bool> balanced(guides);
		float swing = 0.0f, time = 0.0f;
		Vec3 eye = Vec3(60.0f, 100.0f, 120.0f), simEye = eye;
		std::vector<Vec3> drawn(n);
		double milliseconds = 0.0;
		constexpr int frames = 300;
		for (int frame = 0; frame < frames; ++frame) {
			const float dt = frame % 7 == 3 ? 1.0f / 25.0f : (frame % 3 == 1 ? 1.0f / 144.0f : 1.0f / 60.0f);
			time += dt;
			const Affine before = pose;
			const Vec3 eyeBefore = eye;
			pose = HeadPose(time);
			eye += Vec3(0.7f, 2.0f, -0.1f);
			previous = guideTargets;
			skinAll();
			const SimFrame now = clock.Advance(dt);
			std::array<Capsule, 3> after = body, earlier = body;
			for (size_t c = 0; c < body.size(); ++c) {
				const Vec3 a(0.0f, pose.rows[1][3], 0.0f), b(0.0f, before.rows[1][3], 0.0f);
				after[c] = { body[c].a + a, body[c].b + a, body[c].radius };
				earlier[c] = { body[c].a + b, body[c].b + b, body[c].radius };
			}
			StrandSimulator::Pose reach;
			reach.targets = guideTargets.data();
			reach.previousTargets = previous.data();
			reach.head = pose;
			reach.previousHead = before;
			reach.headShape = &shape;
			reach.capsules = after.data();
			reach.previousCapsules = earlier.data();
			reach.capsuleCount = a_collide ? 3 : 0;
			reach.wind = a_wind;
			HeadShape noHead = shape;
			noHead.surface = nullptr;
			if (!a_collide)
				reach.headShape = &noHead;
			std::vector<Vec3> nudged = guideTargets;
			for (uint32_t i = 0; i < simulated; ++i)
				nudged[i].x += i % m > 1 ? 1e-4f * (2.0f * unit(random) - 1.0f) : 0.0f;
			if (frame == 0) {
				std::vector<float> guideStiffness;
				for (uint32_t g = 0; g < guides; ++g)
					guideStiffness.push_back(info[g].stiffness);
				reference.Reset(guideRest, guideHold, m, guideTargets.data(), guideStiffness);
				twin.Reset(guideRest, guideHold, m, nudged.data(), guideStiffness);
			} else {
				reference.Frame(reach, now, a_motion);
				StrandSimulator::Pose apart = reach;
				apart.targets = nudged.data();
				twin.Frame(apart, now, a_motion);
			}

			Constants c{};
			c.pointCount = total;
			c.boneCount = c.chainBoneBase = 1;
			c.pointsPerStrand = n;
			c.guideCount = guides;
			c.guidePoints = m;
			c.stepIndex = now.index;
			c.flags = kFollow | (frame == 0 ? kReset : 0u) | (a_collide ? kCollide | kHeadField : 0u) | (a_motion.cohesion > 0.0f ? kGrid : 0u);
			c.simWeight = 1.0f;
			c.guidance = 0.35f;
			c.eyeShift = F(simEye - eye);
			c.previousToCurrent = F(eyeBefore - eye);
			c.steps = now.steps;
			c.firstStep = now.firstStep;
			c.stepFraction = now.stepFraction;
			c.displayAlpha = now.displayAlpha;
			c.stepTime = SimClock::kStepTime;
			c.teleportDistance = 40.0f;
			c.gravity = StrandMotion::kGravity * a_motion.gravity;
			c.stiffness = a_motion.stiffness;
			c.holdScale = a_motion.hold;
			c.damping = a_motion.damping;
			c.airDrag = a_motion.airDrag;
			c.cohesion = a_motion.cohesion;
			c.friction = a_motion.friction;
			c.inertia = a_motion.inertia;
			const auto toCamera = [&](Affine a_pose) {
				for (int r = 0; r < 3; ++r)
					a_pose.rows[r][3] -= eye[r];
				return a_pose;
			};
			const HeadTurn turn = MeasureTurn(toCamera(before), toCamera(pose), kSkull, now, a_motion.inertia);
			std::ranges::copy(turn.carried, c.carriedTurn);
			std::ranges::copy(turn.excess, c.excessTurn);
			c.excessFrom = F(turn.excessFrom);
			c.excessTo = F(turn.excessTo);
			c.wind = F(a_wind * a_motion.windResponse);
			c.windTime = now.time;
			c.colliderCount = a_collide ? 3 : 0;
			c.headFieldCentre = F(kSkull);
			for (size_t k = 0; k < 3; ++k) {
				const auto put = [&](float (&o_row)[4], const Vec3& a_p, float a_w) {
					const Vec3 p = a_p - eye;
					o_row[0] = p.x;
					o_row[1] = p.y;
					o_row[2] = p.z;
					o_row[3] = a_w;
				};
				put(c.colliders[k * 2], after[k].a, after[k].radius);
				put(c.colliders[k * 2 + 1], after[k].b, 0.0f);
				put(c.previousColliders[k * 2], turn.ApplyExcess(earlier[k].a - eye) + eye, earlier[k].radius);
				put(c.previousColliders[k * 2 + 1], turn.ApplyExcess(earlier[k].b - eye) + eye, 0.0f);
			}
			simEye = eye;
			float rows[6][4];
			for (int r = 0; r < 3; ++r)
				for (int k = 0; k < 4; ++k) {
					rows[r][k] = pose.rows[r][k] - (k == 3 ? eye[r] : 0.0f);
					rows[r + 3][k] = before.rows[r][k] - (k == 3 ? eyeBefore[r] : 0.0f);
				}
			context->UpdateSubresource(palette.resource.Get(), 0, nullptr, rows, 0, 0);

			ID3D11ShaderResourceView* noView = nullptr;
			ID3D11UnorderedAccessView* noTarget = nullptr;
			const auto started = std::chrono::steady_clock::now();
			context->CSSetShaderResources(0, 1, guideBuffer.srv.GetAddressOf());
			for (UINT step = 0; step < (frame ? std::max(now.steps, 1u) : 1u); ++step) {
				c.step = step;
				if (step)
					c.eyeShift = {};
				context->UpdateSubresource(cb.resource.Get(), 0, nullptr, &c, 0, 0);
				context->CSSetShaderResources(9, 1, &noView);
				if (c.flags & kGrid) {
					constexpr UINT zero[4]{};
					context->ClearUnorderedAccessViewUint(grid.uav.Get(), zero);
					context->CSSetUnorderedAccessViews(0, 1, grid.uav.GetAddressOf(), nullptr);
					context->CSSetShaderResources(3, 1, state.srv.GetAddressOf());
					context->CSSetShader(a_scatter, nullptr, 0);
					context->Dispatch((simulated + 63) / 64, 1, 1);
					context->CSSetShaderResources(3, 1, &noView);
				}
				ID3D11UnorderedAccessView* outputs[] = { state.uav.Get(), joints.uav.Get() };
				context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
				context->CSSetShaderResources(9, 1, grid.srv.GetAddressOf());
				context->CSSetShader(a_simulate, nullptr, 0);
				context->Dispatch((guides + 31) / 32, 1, 1);
			}
			// The game draws a frame later, past the next turn's excess; here it is drawn at once.
			const float unturned[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			std::ranges::copy(unturned, c.excessTurn);
			c.historyPoints = frame ? total : 0;
			context->UpdateSubresource(cb.resource.Get(), 0, nullptr, &c, 0, 0);
			context->CSSetShaderResources(0, 1, restBuffer.srv.GetAddressOf());
			context->CSSetUnorderedAccessViews(0, 1, skinned.uav.GetAddressOf(), nullptr);
			context->CSSetShaderResources(3, 1, state.srv.GetAddressOf());
			context->CSSetShader(a_skin, nullptr, 0);
			context->Dispatch((strands + 63) / 64, 1, 1);
			context->CSSetShaderResources(3, 1, &noView);
			context->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
			const auto guideState = ReadBack<GuidePoint>(state, stateBack, simulated);
			const auto hair = ReadBack<SkinnedPoint>(skinned, skinnedBack, total);
			milliseconds += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();

			for (uint32_t g = 0; g < guides; ++g)
				for (uint32_t i = 0; i < m; ++i)
					balanced[g] = balanced[g] || (twin.Positions(g)[i] - reference.Positions(g)[i]).Length() > 0.5f;
			for (uint32_t g = 0; g < guides; ++g)
				for (uint32_t i = 0; i < m; ++i) {
					const auto& p = guideState[g * m + i].position;
					guidesApart[g].Add((Vec3(p.x, p.y, p.z) + eye - reference.Positions(g)[i]).Length());
				}
			for (uint32_t s = 0; s < strands; ++s) {
				followers[s].targets = &targets[s * n];
				reference.Follow(followers[s], reach, drawn.data());
				for (uint32_t i = 0; i < n; ++i) {
					const auto& p = hair[s * n + i].position;
					strandsApart[s].Add((Vec3(p.x, p.y, p.z) + eye - drawn[i]).Length());
					swing = std::max(swing, (drawn[i] - targets[s * n + i]).Length());
				}
			}
		}
		Difference guideApart, strandApart;
		for (uint32_t g = 0; g < guides; ++g)
			if (!balanced[g])
				guideApart.Add(guidesApart[g]);
		for (uint32_t s = 0; s < strands; ++s)
			if (std::ranges::none_of(followers[s].guides, [&](uint32_t a_guide) { return balanced[a_guide]; }))
				strandApart.Add(strandsApart[s]);
		const auto edge = static_cast<uint32_t>(std::ranges::count(balanced, true));
		const bool ok = edge <= guides / 32 && guideApart.Mean() < 0.03f && guideApart.worst < 1.5f && strandApart.Mean() < 0.03f && strandApart.worst < 1.5f && swing > 1.0f;
		std::printf("%s  %-28s guides apart: mean %.5f, worst %.4f; strands: mean %.5f, worst %.4f; furthest swing %.2f units; %u balanced; %.1f ms a frame\n", ok ? "ok  " : "FAIL", a_name, guideApart.Mean(),
			guideApart.worst, strandApart.Mean(), strandApart.worst, swing, edge, milliseconds / frames);
		return ok;
	}

	struct Volume
	{
		ComPtr<ID3D11Texture3D> resource;
		ComPtr<ID3D11ShaderResourceView> srv;

		Volume(const UINT (&a_size)[3], DXGI_FORMAT a_format, UINT a_texel, const void* a_data)
		{
			const D3D11_TEXTURE3D_DESC desc{ a_size[0], a_size[1], a_size[2], 1, a_format, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
			const D3D11_SUBRESOURCE_DATA initial{ a_data, a_size[0] * a_texel, a_size[0] * a_size[1] * a_texel };
			Check(device->CreateTexture3D(&desc, &initial, &resource));
			Check(device->CreateShaderResourceView(resource.Get(), nullptr, &srv));
		}
	};

	// How far a point lies off a body in armour: a torso, a neck and shoulders under a raised collar,
	// overlapping plates and rivets, with an edge wherever two of them meet.
	float ArmourDistance(const Vec3& a_p)
	{
		const auto capsule = [&](const Vec3& a_a, const Vec3& a_b, float a_radius) {
			const Vec3 ab = a_b - a_a;
			return (a_p - (a_a + ab * std::clamp((a_p - a_a).Dot(ab) / ab.LengthSquared(), 0.0f, 1.0f))).Length() - a_radius;
		};
		float distance = std::min({ capsule({ 0, -1, 84 }, { 0, -1, 98 }, 8.0f), capsule({ 0, -2, 98 }, { 0, -1, 112 }, 3.2f), capsule({ -14, -2, 100 }, { 14, -2, 100 }, 4.2f) });
		for (int k = 0; k < 12; ++k) {
			const float a = 0.5236f * static_cast<float>(k), b = a + 0.5236f;
			distance = std::min({ distance, capsule({ 6.0f * std::sin(a), -2.0f - 6.0f * std::cos(a), 105 }, { 6.0f * std::sin(b), -2.0f - 6.0f * std::cos(b), 105 }, 0.9f),
				capsule({ 8.0f * std::sin(a), -1.0f - 8.0f * std::cos(a), 88 }, { 5.0f * std::sin(a), -1.0f - 7.0f * std::cos(a), 101 }, 1.4f) });
		}
		return distance;
	}

	// Hair shaken over a body in armour and then held still: it must stay out of the body and come to
	// rest on it.
	bool CheckBody(ID3D11ComputeShader* a_scatter, ID3D11ComputeShader* a_simulate, const StrandMotion& a_motion)
	{
		context->ClearState();
		constexpr uint32_t grown = 32, n = 14, guides = 512, total = guides * n;
		std::mt19937 random(11);
		std::vector<Vec3> strands, rest(total);
		std::vector<float> strandHold, hold(total);
		GrowHair(guides, grown, random, strands, strandHold);
		for (uint32_t g = 0; g < guides; ++g)
			GuideSampling::Sample(&strands[g * grown], &strandHold[g * grown], grown, n, &rest[g * n], &hold[g * n]);
		std::vector<RestPoint> points(total);
		for (uint32_t i = 0; i < total; ++i) {
			points[i].position = F(rest[i]);
			points[i].normal = { 0.0f, -1.0f, 0.0f };
			points[i].weights = 255u | static_cast<uint32_t>(std::lround(hold[i] * 255.0f)) << 24;
		}

		// The field as BodySdf.cs.hlsl leaves it: values out to two cells from the surface, none past
		// them (weight 0).
		constexpr float cell = 1.25f;
		constexpr UINT size[3] = { 48, 48, 48 };
		const Vec3 corner = Vec3(-30.0f, -32.0f, 76.0f), eye(60.0f, 100.0f, 120.0f);
		std::vector<std::array<float, 2>> surface(size[0] * size[1] * size[2]);
		std::vector<std::array<float, 4>> still(surface.size());
		for (UINT z = 0, at = 0; z < size[2]; ++z)
			for (UINT y = 0; y < size[1]; ++y)
				for (UINT x = 0; x < size[0]; ++x, ++at) {
					const float distance = ArmourDistance(corner + Vec3(x + 0.5f, y + 0.5f, z + 0.5f) * cell);
					if (distance < 2.0f * cell) {
						surface[at] = { distance, 1.0f };
						still[at] = { 0.0f, 0.0f, 0.0f, 1.0f };
					}
				}
		Volume surfaceField(size, DXGI_FORMAT_R32G32_FLOAT, 8, surface.data()), moveField(size, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, still.data());
		D3D11_SAMPLER_DESC linear{};
		linear.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		linear.AddressU = linear.AddressV = linear.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		linear.ComparisonFunc = D3D11_COMPARISON_NEVER;
		linear.MaxLOD = D3D11_FLOAT32_MAX;
		ComPtr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&linear, &sampler));

		constexpr UINT read = D3D11_BIND_SHADER_RESOURCE, both = read | D3D11_BIND_UNORDERED_ACCESS;
		Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER), grid(kGridCells, kGridStride, both);
		Buffer state(total, sizeof(GuidePoint), both), stateBack(total, sizeof(GuidePoint), 0), joints(total, kJointStride, both);
		Buffer restBuffer(total, sizeof(RestPoint), read, points.data()), palette(6, 16, read);
		const std::vector<float> field(64 * 64, kSkullRadius);
		Buffer head(64 * 64, sizeof(float), read, field.data());
		const std::vector<StrandInfo> info(guides);
		Buffer strandInfo(guides, sizeof(StrandInfo), read, info.data());
		ID3D11ShaderResourceView* views[] = { restBuffer.srv.Get(), palette.srv.Get(), strandInfo.srv.Get(), nullptr, head.srv.Get(), moveField.srv.Get(), surfaceField.srv.Get() };

		Constants c{};
		c.pointCount = total;
		c.boneCount = c.chainBoneBase = 1;
		c.pointsPerStrand = c.guidePoints = n;
		c.guideCount = guides;
		c.simWeight = 1.0f;
		c.steps = 1;
		c.firstStep = c.stepFraction = c.displayAlpha = 1.0f;
		c.stepTime = SimClock::kStepTime;
		c.teleportDistance = 40.0f;
		c.gravity = StrandMotion::kGravity * a_motion.gravity;
		c.stiffness = a_motion.stiffness;
		c.holdScale = a_motion.hold;
		c.damping = a_motion.damping;
		c.airDrag = a_motion.airDrag;
		c.cohesion = a_motion.cohesion;
		c.friction = a_motion.friction;
		c.inertia = a_motion.inertia;
		c.headFieldCentre = F(kSkull);
		c.bodyMinClearance = 0.14f;
		for (int a = 0; a < 3; ++a) {
			c.body[a][a] = 1.0f / cell;
			c.body[a][3] = (eye[a] - corner[a]) / cell;
			c.body[3][a] = static_cast<float>(size[a]);
			c.body[4][a] = 1.0f / static_cast<float>(size[a]);
		}
		c.bodyMotionTexel = { c.body[4][0], c.body[4][1], c.body[4][2] };
		c.body[3][3] = 0.35f;        // BodyMaxClearance
		c.body[4][3] = 2.0f * cell;  // BodyTrust

		const auto poseAt = [](float a_time) {
			const float share = std::clamp((2.0f - a_time) / 0.3f, 0.0f, 1.0f), yaw = 0.8f * std::sin(7.0f * a_time) * share, pitch = 0.3f * std::sin(5.0f * a_time) * share - 0.2f;
			const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
			Affine pose;
			pose.rows = { { { cy, -sy * cp, sy * sp, 0.0f }, { sy, cy * cp, -cy * sp, 0.0f }, { 0.0f, sp, cp, 0.0f } } };
			const Vec3 translate = kNeck - pose.ApplyLinear(kNeck) - Vec3(60.0f, 100.0f, 120.0f);
			for (int r = 0; r < 3; ++r)
				pose.rows[r][3] = translate[r];
			return pose;
		};
		SimClock clock;
		constexpr int frames = 480, last = 60;
		std::vector<Vec3> low(total, Vec3(1e9f, 1e9f, 1e9f)), high(total, Vec3(-1e9f, -1e9f, -1e9f));
		size_t touching = 0, inside = 0;
		float furthest = 0.0f;
		for (int frame = 0; frame < frames; ++frame) {
			const Affine before = poseAt(static_cast<float>(std::max(frame - 1, 0)) / 60.0f), pose = poseAt(static_cast<float>(frame) / 60.0f);
			const SimFrame now = clock.Advance(1.0f / 60.0f);
			c.stepIndex = now.index;
			c.flags = kFollow | kCollide | kHeadField | kBodyField | kBodyMoves | kGrid | (frame == 0 ? kReset : 0u);
			const HeadTurn turn = MeasureTurn(before, pose, kSkull, now, a_motion.inertia);
			std::ranges::copy(turn.carried, c.carriedTurn);
			std::ranges::copy(turn.excess, c.excessTurn);
			c.excessFrom = F(turn.excessFrom);
			c.excessTo = F(turn.excessTo);
			float rows[6][4];
			for (int r = 0; r < 3; ++r)
				for (int k = 0; k < 4; ++k) {
					rows[r][k] = pose.rows[r][k];
					rows[r + 3][k] = before.rows[r][k];
				}
			context->UpdateSubresource(palette.resource.Get(), 0, nullptr, rows, 0, 0);
			context->UpdateSubresource(cb.resource.Get(), 0, nullptr, &c, 0, 0);
			ID3D11ShaderResourceView* noView = nullptr;
			constexpr UINT zero[4]{};
			context->CSSetShaderResources(0, 7, views);
			context->CSSetConstantBuffers(0, 1, cb.resource.GetAddressOf());
			context->CSSetSamplers(0, 1, sampler.GetAddressOf());
			context->CSSetShaderResources(9, 1, &noView);
			context->ClearUnorderedAccessViewUint(grid.uav.Get(), zero);
			context->CSSetUnorderedAccessViews(0, 1, grid.uav.GetAddressOf(), nullptr);
			context->CSSetShaderResources(3, 1, state.srv.GetAddressOf());
			context->CSSetShader(a_scatter, nullptr, 0);
			context->Dispatch((total + 63) / 64, 1, 1);
			context->CSSetShaderResources(3, 1, &noView);
			ID3D11UnorderedAccessView* outputs[] = { state.uav.Get(), joints.uav.Get() };
			context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
			context->CSSetShaderResources(9, 1, grid.srv.GetAddressOf());
			context->CSSetShader(a_simulate, nullptr, 0);
			context->Dispatch((guides + 31) / 32, 1, 1);
			if (frame % 20 != 0 && frame < frames - last)
				continue;
			const auto guideState = ReadBack<GuidePoint>(state, stateBack, total);
			for (uint32_t i = 0; i < total; ++i) {
				const auto& p = guideState[i].position;
				const Vec3 at = Vec3(p.x, p.y, p.z) + eye;
				if (i % n > 1 && hold[i] < 0.9f && ArmourDistance(pose.Apply(rest[i]) + eye) > 0.0f) {
					const float distance = ArmourDistance(at);
					touching += distance < 0.5f;
					inside += distance < -0.3f;
				}
				furthest = std::max(furthest, (at - eye - pose.Apply(rest[i])).Length());
				if (frame >= frames - last) {
					low[i] = Vec3(std::min(low[i].x, at.x), std::min(low[i].y, at.y), std::min(low[i].z, at.z));
					high[i] = Vec3(std::max(high[i].x, at.x), std::max(high[i].y, at.y), std::max(high[i].z, at.z));
				}
			}
		}
		uint32_t moving = 0;
		float worst = 0.0f;
		for (uint32_t g = 0; g < guides; ++g) {
			float moved = 0.0f;
			for (uint32_t i = 0; i < n; ++i)
				moved = std::max(moved, (high[g * n + i] - low[g * n + i]).Length());
			moving += moved > 0.1f;
			worst = std::max(worst, moved);
		}
		const bool ok = touching > 1000 && furthest > 5.0f && inside * 1000 < touching && moving <= guides / 100;
		std::printf("%s  at rest on armour            of %u guides %u still move, 5 s after shaking, furthest %.4f units in a second; %zu of %zu points on the body are in it; furthest swing %.2f units\n", ok ? "ok  " : "FAIL", guides, moving, worst, inside, touching, furthest);
		return ok;
	}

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
		Constants settings{};
		settings.simWeight = 1.0f;
		settings.pointCount = 3;
		settings.boneCount = settings.chainBoneBase = 1;
		settings.pointsPerStrand = 3;
		settings.guideCount = 1;
		settings.guidePoints = 3;
		settings.flags = 0;
		RestPoint points[3]{};
		for (auto& p : points)
			p.weights = 255;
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
			UINT nearGuides = 0, nearWeights = 0;
			float stiffness = 1.f;
		} info;
		static_assert(sizeof(info) == 40);
		Buffer rest(3, sizeof(RestPoint), read, points), palette(6, 16, read), strands(1, sizeof(info), read, &info);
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
	if (argc != 5) {
		std::fprintf(stderr, "usage: gpu_check GuideGrid.cso StrandSim.cso StrandSkin.cso StrandLighting.cso\n");
		return 2;
	}
	Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
	const auto scatter = Shader(argv[1]), simulate = Shader(argv[2]), skin = Shader(argv[3]);
	bool ok = true;
	StrandMotion plain;
	plain.cohesion = 0.0f;
	ok &= CheckMotion("on its own", scatter.Get(), simulate.Get(), skin.Get(), plain, false, {});
	ok &= CheckMotion("with contacts", scatter.Get(), simulate.Get(), skin.Get(), plain, true, {});
	StrandMotion all;
	ok &= CheckMotion("cohesion", scatter.Get(), simulate.Get(), skin.Get(), all, false, {});
	ok &= CheckMotion("cohesion, contacts and wind", scatter.Get(), simulate.Get(), skin.Get(), all, true, { 250.0f, -90.0f, 0.0f });
	ok &= CheckBody(scatter.Get(), simulate.Get(), all);
	const bool motion = CheckRibbon(argv[3], argv[4]);
	std::printf("%s  motion vectors of the drawn ribbons\n", motion ? "ok  " : "FAIL");
	ok &= motion;
	std::printf("%s\n", ok ? "all passed" : "FAILED");
	return ok ? 0 : 1;
}
