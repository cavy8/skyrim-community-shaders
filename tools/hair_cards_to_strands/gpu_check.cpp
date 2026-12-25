// Checks the game's strand shaders against CardsToStrands::StrandSimulator (Motion.h), on Direct3D's
// software device (WARP), and the strands' motion vectors. Windows, from a Developer Command Prompt:
//
//   cl /std:c++20 /O2 /EHsc /I src\Features\HairStrands\CardsToStrands
//       tools\hair_cards_to_strands\gpu_check.cpp
//       src\Features\HairStrands\CardsToStrands\Motion.cpp d3d11.lib      (one command)
//   gpu_check.exe GuideGrid.cso StrandSim.cso StrandSkin.cso StrandLighting.cso CardSkin.cso
//
// The arguments are the compiled shaders: GuideGrid.cs.hlsl, StrandSim.cs.hlsl, StrandSkin.cs.hlsl and
// CardSkin.cs.hlsl (fxc /T cs_5_0 /D COMPUTESHADER), and StrandLighting.hlsl's vertex shader (/T vs_5_0 /D VSHADER),
// with package/Shaders and features/Hair Strands/Shaders as include directories.
//
// The guides and the hair following them go through the same frames in both: a head that turns (in one
// frame, too), nods, runs and stops, a camera that moves, uneven frame times, wind, shoulders and a head to collide
// with, hair held at its end, and hair pulling its neighbours along. They must stay together, but
// for the odd strand balanced on an edge: one that a second simulator, its targets a ten-thousandth of a
// unit off, parts from too. Then hair shaken over a lumpy body, in a distance field like the game's
// (which only the shader has), must stay out of it and come to rest on it. Last, hair styled inside
// what is worn must keep its shape there, but hair made for a physics mod must be out of it and bend
// round it evenly: the guides, the strands and the cards that follow them. And hair hanging beside a card it keeps must
// go through a quarter turn in one frame as through the little of it that hair can lag behind: the rest carries both along.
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
#include <functional>
#include <iterator>
#include <numbers>
#include <numeric>
#include <random>
#include <span>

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
		float simWeight, inertia;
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
		UINT colliderCount, historyPoints;
		float frameTime, stirred;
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
		kCardField = 32,
		kGrid = 64,
		kBodyMoves = 128,
		kKeptOut = 256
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

	constexpr UINT kGridCells = 16 * 16 * 24 * 5, kGridStride = 28, kJointStride = 48;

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

	/** a_t of the way from one transform to the other, as skinning blends its bones. */
	Affine Blend(const Affine& a_from, const Affine& a_to, float a_t)
	{
		Affine blend;
		for (int r = 0; r < 3; ++r)
			for (int k = 0; k < 4; ++k)
				blend.rows[r][k] = a_from.rows[r][k] + (a_to.rows[r][k] - a_from.rows[r][k]) * a_t;
		return blend;
	}

	// The spine's meanwhile: it goes where the head goes, but turns a third as far and does not nod.
	Affine SpinePose(float a_time)
	{
		const Affine head = HeadPose(a_time);
		const float yaw = std::atan2(head.rows[1][0], head.rows[0][0]) / 3.0f, cy = std::cos(yaw), sy = std::sin(yaw);
		Affine pose;
		pose.rows = { { { cy, -sy, 0.0f, 0.0f }, { sy, cy, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } } };
		const Vec3 translate = head.Apply(kNeck) - pose.ApplyLinear(kNeck);
		for (int r = 0; r < 3; ++r)
			pose.rows[r][3] = translate[r];
		return pose;
	}
	// How much of a point's weight the head has, of 255: all on the head, none from the shoulders down.
	uint32_t HeadWeight(const Vec3& a_rest)
	{
		const float t = std::clamp((a_rest.z - 104.0f) / 14.0f, 0.0f, 1.0f);
		return static_cast<uint32_t>(std::lround(255.0f * t * t * (3.0f - 2.0f * t)));
	}
	Affine Skin(const Affine& a_head, const Affine& a_spine, const Vec3& a_rest)
	{
		return Blend(a_spine, a_head, static_cast<float>(HeadWeight(a_rest)) / 255.0f);
	}
	// A rest point's weights: bone 0 is the head, the rest is bone 1's.
	constexpr uint32_t kHeadAndSpine = 0u | 1u << 16;
	uint32_t Weights(const Vec3& a_rest, float a_hold)
	{
		const uint32_t head = HeadWeight(a_rest);
		return head | (255u - head) << 8 | static_cast<uint32_t>(std::lround(a_hold * 255.0f)) << 24;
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
				p.bones[0] = kHeadAndSpine;
				p.weights = Weights(rest[s * n + i], hold[s * n + i]);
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
				guidePoints[i].bones[0] = kHeadAndSpine;
				guidePoints[i].weights = Weights(guideRest[i], guideHold[i]);
			}
		}
		Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER), grid(kGridCells, kGridStride, both);
		Buffer state(simulated, sizeof(GuidePoint), both), stateBack(simulated, sizeof(GuidePoint), 0), joints(simulated, kJointStride, both);
		Buffer guideBuffer(simulated, sizeof(RestPoint), read, guidePoints.data());
		Buffer skinned(total, sizeof(SkinnedPoint), both), skinnedBack(total, sizeof(SkinnedPoint), 0);
		Buffer restBuffer(total, sizeof(RestPoint), read, points.data()), palette(12, 16, read), strandInfo(strands, sizeof(StrandInfo), read, info.data());
		const std::vector<float> field(64 * 64, kSkullRadius);
		Buffer head(64 * 64, sizeof(float), read, field.data());
		ID3D11ShaderResourceView* views[] = { restBuffer.srv.Get(), palette.srv.Get(), strandInfo.srv.Get(), nullptr, head.srv.Get() };
		context->CSSetShaderResources(0, 5, views);
		context->CSSetConstantBuffers(0, 1, cb.resource.GetAddressOf());

		const HeadShape shape{ kSkull, [](const Vec3&) { return kSkullRadius; } };
		const std::array<Capsule, 3> body{ { { { -14.0f, -2.0f, 100.0f }, { 14.0f, -2.0f, 100.0f }, 4.0f }, { { 0.0f, -2.0f, 100.0f }, { 0.0f, -1.0f, 112.0f }, 3.0f }, { { 0.0f, -4.0f, 86.0f }, { 0.0f, -2.0f, 100.0f }, 6.0f } } };
		StrandSimulator reference, twin;
		SimClock clock;
		std::vector<Vec3> targets(rest.size()), guideTargets(simulated), guideUps(simulated), previous;
		Affine pose = HeadPose(0.0f), spine = SpinePose(0.0f);
		const auto skinAll = [&] {
			for (size_t i = 0; i < rest.size(); ++i)
				targets[i] = Skin(pose, spine, rest[i]).Apply(rest[i]);
			for (size_t i = 0; i < guideRest.size(); ++i) {
				const Affine skin = Skin(pose, spine, guideRest[i]);
				guideTargets[i] = skin.Apply(guideRest[i]);
				guideUps[i] = skin.ApplyLinear(Vec3(0.0f, 0.0f, 1.0f)).Normalized();
			}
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
			const Affine before = pose, spineBefore = spine;
			const Vec3 eyeBefore = eye;
			pose = HeadPose(time);
			spine = SpinePose(time);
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
			reach.ups = guideUps.data();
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
			c.boneCount = 2;
			c.pointsPerStrand = n;
			c.guideCount = guides;
			c.guidePoints = m;
			c.stepIndex = now.index;
			c.flags = kFollow | (frame == 0 ? kReset : 0u) | (a_collide ? kCollide | kHeadField : 0u) | (a_motion.cohesion > 0.0f ? kGrid : 0u);
			c.simWeight = 1.0f;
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
			float rows[12][4];
			for (int r = 0; r < 3; ++r)
				for (int k = 0; k < 4; ++k) {
					rows[r][k] = pose.rows[r][k] - (k == 3 ? eye[r] : 0.0f);
					rows[r + 3][k] = spine.rows[r][k] - (k == 3 ? eye[r] : 0.0f);
					rows[r + 6][k] = before.rows[r][k] - (k == 3 ? eyeBefore[r] : 0.0f);
					rows[r + 9][k] = spineBefore.rows[r][k] - (k == 3 ? eyeBefore[r] : 0.0f);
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

	const Vec3 kCorner(-30.0f, -32.0f, 76.0f);

	// A body's distance field as BodySdf.cs.hlsl leaves it: values out to two cells from the surface, none past
	// them (weight 0). The body stands still.
	struct BodyField
	{
		static constexpr float kCell = 1.25f;
		static constexpr UINT kSize[3] = { 48, 48, 48 };

		Volume surface, motion;
		ComPtr<ID3D11SamplerState> sampler;
		Vec3 eye;

		template <class Distance>
		BodyField(const Distance& a_distance, const Vec3& a_eye) :
			surface(kSize, DXGI_FORMAT_R32G32_FLOAT, 8, Fill(a_distance, false).data()), motion(kSize, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, Fill(a_distance, true).data()), eye(a_eye)
		{
			D3D11_SAMPLER_DESC linear{};
			linear.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			linear.AddressU = linear.AddressV = linear.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			linear.ComparisonFunc = D3D11_COMPARISON_NEVER;
			linear.MaxLOD = D3D11_FLOAT32_MAX;
			Check(device->CreateSamplerState(&linear, &sampler));
		}

		// (distance, weight) of each cell, or its (move, weight).
		template <class Distance>
		static std::vector<float> Fill(const Distance& a_distance, bool a_motion)
		{
			std::vector<float> values;
			for (UINT z = 0; z < kSize[2]; ++z)
				for (UINT y = 0; y < kSize[1]; ++y)
					for (UINT x = 0; x < kSize[0]; ++x) {
						const float distance = a_distance(kCorner + Vec3(x + 0.5f, y + 0.5f, z + 0.5f) * kCell);
						const float weight = distance < 2.0f * kCell ? 1.0f : 0.0f;
						if (a_motion)
							values.insert(values.end(), { 0.0f, 0.0f, 0.0f, weight });
						else
							values.insert(values.end(), { distance * weight, weight });
					}
			return values;
		}

		// As StrandRenderer sets it for an actor of scale 1.
		void Set(Constants& o_c, float a_minClearance, float a_maxClearance) const
		{
			o_c.bodyMinClearance = a_minClearance;
			for (int a = 0; a < 3; ++a) {
				o_c.body[a][a] = 1.0f / kCell;
				o_c.body[a][3] = (eye[a] - kCorner[a]) / kCell;
				o_c.body[3][a] = static_cast<float>(kSize[a]);
				o_c.body[4][a] = 1.0f / static_cast<float>(kSize[a]);
			}
			o_c.bodyMotionTexel = { o_c.body[4][0], o_c.body[4][1], o_c.body[4][2] };
			o_c.body[3][3] = a_maxClearance;  // BodyMaxClearance
			o_c.body[4][3] = 2.0f * kCell;    // BodyTrust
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

		const Vec3 eye(60.0f, 100.0f, 120.0f);
		const BodyField body(ArmourDistance, eye);

		constexpr UINT read = D3D11_BIND_SHADER_RESOURCE, both = read | D3D11_BIND_UNORDERED_ACCESS;
		Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER), grid(kGridCells, kGridStride, both);
		Buffer state(total, sizeof(GuidePoint), both), stateBack(total, sizeof(GuidePoint), 0), joints(total, kJointStride, both);
		Buffer restBuffer(total, sizeof(RestPoint), read, points.data()), palette(6, 16, read);
		const std::vector<float> field(64 * 64, kSkullRadius);
		Buffer head(64 * 64, sizeof(float), read, field.data());
		const std::vector<StrandInfo> info(guides);
		Buffer strandInfo(guides, sizeof(StrandInfo), read, info.data());
		ID3D11ShaderResourceView* views[] = { restBuffer.srv.Get(), palette.srv.Get(), strandInfo.srv.Get(), nullptr, head.srv.Get(), body.motion.srv.Get(), body.surface.srv.Get() };

		Constants c{};
		c.pointCount = total;
		c.boneCount = 1;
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
		body.Set(c, 0.14f, 0.35f);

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
		size_t touching = 0, inside = 0, left = 0;  // points styled off the armour: near it, in it, and in it at the end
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
			context->CSSetSamplers(0, 1, body.sampler.GetAddressOf());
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
					left += distance < -0.3f && frame >= frames - last;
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
		// The shaking takes styled places through the armour, and hair with them; it must come out again.
		const bool ok = touching > 1000 && furthest > 5.0f && inside * 200 < touching && left == 0 && moving <= guides / 100;
		std::printf("%s  at rest on armour            of %u guides %u still move, 5 s after shaking, furthest %.4f units in a second; %zu of %zu points on the body are in it, %zu at the end; furthest swing %.2f units\n", ok ? "ok  " : "FAIL", guides, moving, worst, inside, touching, left, furthest);
		return ok;
	}

	// Mirrors CardFieldCB in HairStrands/CardField.hlsli.
	struct CardConstants
	{
		float toGrid[3][4];
		Float3 gridSize;
		float minClearance, maxClearance, trust, cellSize;
		UINT moves;
		float rootMove[3][4];
	};
	static_assert(sizeof(CardConstants) == 128);

	// Hair that hangs beside a kept card, an upright one behind the head, and turns with the head in one frame: by a
	// quarter, and by just as much as hair lags behind (MeasureTurn). To the head, it must move the same.
	bool CheckSnap(ID3D11ComputeShader* a_simulate, StrandMotion a_motion)
	{
		context->ClearState();
		constexpr uint32_t grown = 32, n = 14, guides = 128, total = guides * n;
		constexpr UINT size[3] = { 48, 48, 48 };
		constexpr float cell = 1.25f, trust = 2.5f, side = 3.0f;
		a_motion.cohesion = 0.0f;
		std::mt19937 random(5);
		std::vector<Vec3> strands, rest(total);
		std::vector<float> strandHold, hold(total);
		GrowHair(guides, grown, random, strands, strandHold);
		std::vector<RestPoint> points(total);
		for (uint32_t g = 0; g < guides; ++g)
			GuideSampling::Sample(&strands[g * grown], &strandHold[g * grown], grown, n, &rest[g * n], &hold[g * n]);
		for (uint32_t i = 0; i < total; ++i) {
			points[i].position = F(rest[i]);
			points[i].normal = { 0.0f, -1.0f, 0.0f };
			points[i].weights = 255u | static_cast<uint32_t>(std::lround(hold[i] * 255.0f)) << 24;
		}
		std::vector<float> sheet;
		for (UINT z = 0; z < size[2]; ++z)
			for (UINT y = 0; y < size[1]; ++y)
				for (UINT x = 0; x < size[0]; ++x) {
					const Vec3 p = kCorner + Vec3(x + 0.5f, y + 0.5f, z + 0.5f) * cell;
					const bool known = std::abs(p.x - side) < trust && p.y < -5.0f && p.z > 88.0f && p.z < 118.0f;
					sheet.insert(sheet.end(), { known ? std::abs(p.x - side) : 0.0f, known ? (p.x < side ? -1.0f : 1.0f) : 0.0f, 0.0f, 0.0f });
				}
		const Volume card(size, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, sheet.data());

		constexpr UINT read = D3D11_BIND_SHADER_RESOURCE, both = read | D3D11_BIND_UNORDERED_ACCESS;
		Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER), cardBuffer(1, sizeof(CardConstants), D3D11_BIND_CONSTANT_BUFFER);
		Buffer state(total, sizeof(GuidePoint), both), stateBack(total, sizeof(GuidePoint), 0), joints(total, kJointStride, both), palette(6, 16, read);
		Buffer restBuffer(total, sizeof(RestPoint), read, points.data());
		const std::vector<float> field(64 * 64, kSkullRadius);
		Buffer head(64 * 64, sizeof(float), read, field.data());
		const std::vector<StrandInfo> info(guides);
		Buffer strandInfo(guides, sizeof(StrandInfo), read, info.data());
		ID3D11ShaderResourceView* views[] = { restBuffer.srv.Get(), palette.srv.Get(), strandInfo.srv.Get(), nullptr, head.srv.Get(), nullptr, nullptr, nullptr, card.srv.Get() };
		ID3D11Buffer* buffers[] = { cb.resource.Get(), cardBuffer.resource.Get() };
		context->CSSetShaderResources(0, 9, views);
		context->CSSetConstantBuffers(0, 2, buffers);
		context->CSSetShader(a_simulate, nullptr, 0);

		Constants c{};
		c.pointCount = total;
		c.boneCount = 1;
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
		c.friction = a_motion.friction;
		c.inertia = a_motion.inertia;
		c.headFieldCentre = F(kSkull);

		const auto poseAt = [](float a_yaw) {
			const float cosine = std::cos(a_yaw), sine = std::sin(a_yaw);
			Affine pose;
			pose.rows = { { { cosine, -sine, 0.0f, 0.0f }, { sine, cosine, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } } };
			const Vec3 translate = kNeck - pose.ApplyLinear(kNeck) - Vec3(60.0f, 100.0f, 120.0f);
			for (int k = 0; k < 3; ++k)
				pose.rows[k][3] = translate[k];
			return pose;
		};
		constexpr int frames = 90, snap = 60;
		const float quarter = 0.5f * std::numbers::pi_v<float>;
		const HeadTurn whole = MeasureTurn(poseAt(0.0f), poseAt(quarter), kSkull, SimClock().Advance(1.0f / 60.0f), a_motion.inertia);
		const float lagged = quarter - 2.0f * std::atan2(whole.excess[2], whole.excess[3]);
		std::vector<Vec3> reference;
		float swing = 0.0f, apart = 0.0f;
		size_t compared = 0;
		for (const float yaw : { lagged, quarter }) {
			SimClock clock;
			for (int frame = 0; frame < frames; ++frame) {
				const Affine before = poseAt(frame > snap ? yaw : 0.0f), pose = poseAt(frame >= snap ? yaw : 0.0f);
				const SimFrame now = clock.Advance(1.0f / 60.0f);
				c.stepIndex = now.index;
				c.flags = kFollow | kCollide | kHeadField | kCardField | (frame == 0 ? kReset : 0u);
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
				// As CardField::View sets it: into the grid, which goes with the head, and the move of what ends the frame at a point.
				CardConstants grid{};
				grid.gridSize = { 48.0f, 48.0f, 48.0f };
				grid.minClearance = 0.05f;
				grid.maxClearance = 0.3f;
				grid.trust = trust;
				grid.cellSize = cell;
				const auto axis = [](const Affine& a_pose, int a_k) { return Vec3(a_pose.rows[0][a_k], a_pose.rows[1][a_k], a_pose.rows[2][a_k]); };
				for (int r = 0; r < 3; ++r) {
					const Vec3 along = axis(pose, r) / cell, origin = axis(pose, 3);
					const Vec3 row = axis(pose, 0) * before.rows[r][0] + axis(pose, 1) * before.rows[r][1] + axis(pose, 2) * before.rows[r][2];
					for (int k = 0; k < 3; ++k) {
						grid.toGrid[r][k] = along[k];
						grid.rootMove[r][k] = (r == k ? 1.0f : 0.0f) - row[k];
					}
					grid.toGrid[r][3] = -along.Dot(origin) - kCorner[r] / cell;
					grid.rootMove[r][3] = row.Dot(origin) - before.rows[r][3];
				}
				context->UpdateSubresource(palette.resource.Get(), 0, nullptr, rows, 0, 0);
				context->UpdateSubresource(cb.resource.Get(), 0, nullptr, &c, 0, 0);
				context->UpdateSubresource(cardBuffer.resource.Get(), 0, nullptr, &grid, 0, 0);
				ID3D11UnorderedAccessView* outputs[] = { state.uav.Get(), joints.uav.Get() };
				context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
				context->Dispatch((guides + 31) / 32, 1, 1);
				if (frame < snap)
					continue;
				const auto guideState = ReadBack<GuidePoint>(state, stateBack, total);
				for (uint32_t i = 0; i < total; ++i) {
					const auto& p = guideState[i].position;
					const Vec3 off = Vec3(p.x, p.y, p.z) - pose.Apply(rest[i]);
					const Vec3 toHead(axis(pose, 0).Dot(off), axis(pose, 1).Dot(off), axis(pose, 2).Dot(off));
					if (yaw == lagged) {
						reference.push_back(toHead);
						swing = std::max(swing, toHead.Length());
					} else {
						const float difference = (toHead - reference[compared++]).Length();
						apart = std::max(apart, std::isfinite(difference) ? difference : 1e9f);
					}
				}
			}
		}
		const bool ok = lagged > 0.05f && lagged < 0.5f && swing > 1.0f && apart < 0.1f;
		std::printf("%s  a quarter turn in a frame    beside a kept card: %.2f units apart from a turn of %.0f degrees, which swings the hair %.2f\n", ok ? "ok  " : "FAIL", apart, lagged * 57.29578f, swing);
		return ok;
	}

	// Mirrors CardMover, MovedCard and GuideJoint in HairStrands/Common.hlsli.
	struct CardMover
	{
		Float3 position;
		UINT bones[2], weights;
		UINT guides[3], along[3], follow[2], clump;
	};
	struct MovedCard
	{
		float rows[3][4], previousRows[3][4];
		float parted, previousParted;
		Float3 trail, previousTrail, swing, swingVelocity;
	};
	static_assert(sizeof(CardMover) == 60 && sizeof(MovedCard) == 152);

	// Hair hanging straight down a back, against something worn there: a_worn is how far a point lies off it.
	// The head first swings a_shaken units from side to side for a second. a_keptOut: the hair is a physics mod's. What it does to the guides, to strands between them and to the middles of the locks carried by them.
	struct Overlap
	{
		float moved = 0.0f;     // furthest from where it is styled
		float bent = 0.0f;      // sharpest bend between one 1.2 units long piece and the next, degrees
		float inside = 0.0f;    // deepest in what is worn
		float restless = 0.0f;  // furthest anything moved in the last second
		float loose = 0.0f;     // how much of the strands counts as come loose, 0 to 1
	};
	template <class Distance>
	std::array<Overlap, 3> Rest(ID3D11ComputeShader* a_scatter, ID3D11ComputeShader* a_simulate, ID3D11ComputeShader* a_skin, ID3D11ComputeShader* a_cards, const StrandMotion& a_motion, const Distance& a_worn, float a_shaken, bool a_keptOut)
	{
		context->ClearState();
		constexpr uint32_t m = 14, guides = 24, n = 28, strands = 3 * guides, movers = 45;  // points of a guide, of a strand; movers of a lock
		constexpr float length = 36.0f, back = -0.6f;
		const Vec3 eye(60.0f, 100.0f, 120.0f);
		const auto styled = [&](float a_x, float a_down) { return Vec3(a_x, back, 122.0f - a_down); };
		std::vector<RestPoint> guideRest(guides * m), strandRest(strands * n);
		std::vector<StrandInfo> info(strands);
		std::vector<CardMover> cards(guides * movers);
		const auto point = [&](const Vec3& a_p, float a_down) {
			RestPoint p{};
			p.position = F(a_p);
			p.normal = { 0.0f, -1.0f, 0.0f };
			p.weights = 255u | static_cast<uint32_t>(std::lround(0.9f * std::exp(-a_down / 6.0f) * 255.0f)) << 24;
			p.binding = static_cast<uint32_t>(std::lround(a_down / length * 65535.0f));
			return p;
		};
		const auto alongOf = [&](float a_down) { return GuideSampling::Index(a_down / length, m); };
		for (uint32_t s = 0; s < strands; ++s) {
			const float x = -12.0f + 24.0f * static_cast<float>(s % guides) / (guides - 1) + 0.3f * static_cast<float>(s / guides);
			std::vector<Vec3> rest(n);
			std::vector<float> hold(n);
			for (uint32_t i = 0; i < n; ++i) {
				const float down = length * static_cast<float>(i) / (n - 1);
				rest[i] = styled(x, down);
				strandRest[s * n + i] = point(rest[i], down);
				hold[i] = 0.9f * std::exp(-down / 6.0f);
			}
			info[s] = { length, 0.5f, s % guides, 0.0f, 1.0f, 0, 0.0f, 0, 0, 1.0f };
			if (s >= guides)
				continue;
			std::array<Vec3, m> sampled;
			std::array<float, m> held;
			GuideSampling::Sample(rest.data(), hold.data(), n, m, sampled.data(), held.data());
			for (uint32_t i = 0; i < m; ++i) {
				guideRest[s * m + i] = point(sampled[i], 122.0f - sampled[i].z);
				guideRest[s * m + i].weights = 255u | static_cast<uint32_t>(std::lround(held[i] * 255.0f)) << 24;
			}
			for (uint32_t k = 0; k < movers; ++k) {
				const float down = 0.8f * static_cast<float>(k);
				auto& mover = cards[s * movers + k];
				const RestPoint p = point(styled(x, down), down);
				mover = { p.position, { 0, 0 }, 255u, { s, 0, 0 }, { static_cast<uint32_t>(alongOf(down) * 2048.0f), 0, 0 }, { 255u, 255u << 16 | (p.weights & 0xFF000000u) }, 0 };
			}
		}
		const BodyField body(a_worn, eye);
		constexpr UINT read = D3D11_BIND_SHADER_RESOURCE, both = read | D3D11_BIND_UNORDERED_ACCESS;
		const auto count = [](const auto& a_v) { return static_cast<UINT>(a_v.size()); };
		Buffer cb(1, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER), palette(6, 16, read), head(64 * 64, sizeof(float), read, std::vector<float>(64 * 64, 0.0f).data());
		Buffer guideBuffer(count(guideRest), sizeof(RestPoint), read, guideRest.data()), strandBuffer(count(strandRest), sizeof(RestPoint), read, strandRest.data());
		Buffer strandInfo(strands, sizeof(StrandInfo), read, info.data()), moverBuffer(count(cards), sizeof(CardMover), read, cards.data());
		Buffer state(count(guideRest), sizeof(GuidePoint), both), stateBack(count(guideRest), sizeof(GuidePoint), 0), joints(count(guideRest), kJointStride, both), grid(kGridCells, kGridStride, both);
		Buffer skinned(count(strandRest), sizeof(SkinnedPoint), both), skinnedBack(count(strandRest), sizeof(SkinnedPoint), 0);
		Buffer moved(count(cards), sizeof(MovedCard), both), movedBack(count(cards), sizeof(MovedCard), 0);
		const auto sway = [&](int a_frame) { return a_shaken * std::sin(12.5664f * std::clamp(static_cast<float>(a_frame) / 60.0f, 0.0f, 1.0f)); };

		Constants c{};
		c.boneCount = 1;
		c.guidePoints = m;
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
		c.carriedTurn[3] = c.excessTurn[3] = 1.0f;
		c.frameTime = 1.0f / 60.0f;
		body.Set(c, 0.4f, 0.9f);  // as for hair that carries cards

		ID3D11ShaderResourceView* noView = nullptr;
		ID3D11UnorderedAccessView* noTargets[2]{};
		const auto bind = [&](const Buffer& a_rest, UINT a_points, UINT a_perStrand) {
			c.pointCount = a_points;
			c.pointsPerStrand = a_perStrand;
			context->UpdateSubresource(cb.resource.Get(), 0, nullptr, &c, 0, 0);
			ID3D11ShaderResourceView* views[] = { a_rest.srv.Get(), palette.srv.Get(), strandInfo.srv.Get(), nullptr, head.srv.Get(), body.motion.srv.Get(), body.surface.srv.Get() };
			context->CSSetShaderResources(0, 7, views);
			context->CSSetConstantBuffers(0, 1, cb.resource.GetAddressOf());
			context->CSSetSamplers(0, 1, body.sampler.GetAddressOf());
		};
		std::array<std::vector<Vec3>, 3> low, high, drawn;
		std::vector<float> loose;
		constexpr int frames = 420, last = 60;
		SimClock clock;
		for (int frame = 0; frame < frames; ++frame) {
			const float x = sway(frame) - eye.x, before = sway(frame - 1) - eye.x;
			const float rows[6][4] = { { 1, 0, 0, x }, { 0, 1, 0, -eye.y }, { 0, 0, 1, -eye.z }, { 1, 0, 0, before }, { 0, 1, 0, -eye.y }, { 0, 0, 1, -eye.z } };
			context->UpdateSubresource(palette.resource.Get(), 0, nullptr, rows, 0, 0);
			c.stepIndex = clock.Advance(1.0f / 60.0f).index;
			c.flags = kFollow | kCollide | kBodyField | kBodyMoves | kGrid | (a_keptOut ? kKeptOut : 0u) | (frame == 0 ? kReset : 0u);
			c.historyPoints = 0;
			bind(guideBuffer, count(guideRest), m);
			constexpr UINT zero[4]{};
			context->CSSetShaderResources(9, 1, &noView);
			context->ClearUnorderedAccessViewUint(grid.uav.Get(), zero);
			context->CSSetUnorderedAccessViews(0, 1, grid.uav.GetAddressOf(), nullptr);
			context->CSSetShaderResources(3, 1, state.srv.GetAddressOf());
			context->CSSetShader(a_scatter, nullptr, 0);
			context->Dispatch((count(guideRest) + 63) / 64, 1, 1);
			context->CSSetShaderResources(3, 1, &noView);
			ID3D11UnorderedAccessView* outputs[] = { state.uav.Get(), joints.uav.Get() };
			context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
			context->CSSetShaderResources(9, 1, grid.srv.GetAddressOf());
			context->CSSetShader(a_simulate, nullptr, 0);
			context->Dispatch((guides + 31) / 32, 1, 1);
			context->CSSetUnorderedAccessViews(0, 2, noTargets, nullptr);
			if (frame < frames - last)
				continue;

			// Strands skinned before have last frame's looseness to settle from.
			c.historyPoints = frame > frames - last ? count(strandRest) : 0;
			bind(strandBuffer, count(strandRest), n);
			context->CSSetShaderResources(3, 1, state.srv.GetAddressOf());
			context->CSSetUnorderedAccessViews(0, 1, skinned.uav.GetAddressOf(), nullptr);
			context->CSSetShader(a_skin, nullptr, 0);
			context->Dispatch((strands + 63) / 64, 1, 1);
			bind(guideBuffer, count(cards), m);
			context->CSSetShaderResources(3, 1, joints.srv.GetAddressOf());
			context->CSSetShaderResources(10, 1, moverBuffer.srv.GetAddressOf());
			context->CSSetUnorderedAccessViews(0, 1, moved.uav.GetAddressOf(), nullptr);
			context->CSSetShader(a_cards, nullptr, 0);
			context->Dispatch((count(cards) + 63) / 64, 1, 1);
			context->CSSetUnorderedAccessViews(0, 2, noTargets, nullptr);
			context->CSSetShaderResources(3, 1, &noView);

			for (auto& set : drawn)
				set.clear();
			for (const auto& p : ReadBack<GuidePoint>(state, stateBack, guideRest.size()))
				drawn[0].push_back(Vec3(p.position.x, p.position.y, p.position.z) + eye);
			for (const auto& p : ReadBack<SkinnedPoint>(skinned, skinnedBack, strandRest.size()))
				drawn[1].push_back(Vec3(p.position.x, p.position.y, p.position.z) + eye);
			loose.clear();
			for (const auto& p : ReadBack<SkinnedPoint>(skinned, skinnedBack, strandRest.size()))
				loose.push_back(Vec3(p.normal.x, p.normal.y, p.normal.z).Length() - 1.0f);
			const auto moves = ReadBack<MovedCard>(moved, movedBack, cards.size());
			for (size_t i = 0; i < cards.size(); ++i) {
				float p[3];
				for (int r = 0; r < 3; ++r)
					p[r] = moves[i].rows[r][0] * cards[i].position.x + moves[i].rows[r][1] * cards[i].position.y + moves[i].rows[r][2] * cards[i].position.z + moves[i].rows[r][3] + eye[r];
				drawn[2].push_back(Vec3(p[0], p[1], p[2]));
			}
			for (size_t set = 0; set < 3; ++set) {
				if (low[set].empty())
					low[set] = high[set] = drawn[set];
				for (size_t i = 0; i < drawn[set].size(); ++i) {
					const Vec3 p = drawn[set][i];
					auto &lowest = low[set][i], &highest = high[set][i];
					lowest = Vec3(std::min(lowest.x, p.x), std::min(lowest.y, p.y), std::min(lowest.z, p.z));
					highest = Vec3(std::max(highest.x, p.x), std::max(highest.y, p.y), std::max(highest.z, p.z));
				}
			}
		}

		std::array<Overlap, 3> result;
		result[1].loose = std::reduce(loose.begin(), loose.end()) / static_cast<float>(loose.size());
		const uint32_t per[3] = { m, n, movers };
		for (size_t set = 0; set < 3; ++set) {
			auto& o = result[set];
			for (size_t first = 0; first < drawn[set].size(); first += per[set]) {
				// The piece of the curve about each place, 1.2 units to either side of it.
				const std::span<const Vec3> curve(&drawn[set][first], per[set]);
				std::vector<float> run(1, 0.0f);
				for (size_t i = 1; i < curve.size(); ++i)
					run.push_back(run.back() + (curve[i] - curve[i - 1]).Length());
				const auto at = [&](float a_run) {
					const size_t i = std::clamp<size_t>(std::ranges::lower_bound(run, a_run) - run.begin(), 1, run.size() - 1);
					return curve[i - 1] + (curve[i] - curve[i - 1]) * ((a_run - run[i - 1]) / std::max(run[i] - run[i - 1], 1e-6f));
				};
				for (float r = 4.0f; r < run.back() - 1.2f; r += 0.4f) {
					const Vec3 before = at(r) - at(r - 1.2f), after = at(r + 1.2f) - at(r);
					o.bent = std::max(o.bent, std::acos(std::clamp(before.Dot(after) / (before.Length() * after.Length()), -1.0f, 1.0f)) * 57.29578f);
				}
				for (size_t i = 2; i < curve.size(); ++i) {
					const auto& rest = set == 0 ? guideRest[first + i].position : set == 1 ? strandRest[first + i].position :
					                                                                         cards[first + i].position;
					o.moved = std::max(o.moved, (curve[i] - Vec3(rest.x, rest.y, rest.z)).Length());
					o.inside = std::max(o.inside, -a_worn(curve[i]));
					o.restless = std::max(o.restless, (high[set][first + i] - low[set][first + i]).Length());
				}
			}
		}
		return result;
	}

	bool CheckOverlap(ID3D11ComputeShader* a_scatter, ID3D11ComputeShader* a_simulate, ID3D11ComputeShader* a_skin, ID3D11ComputeShader* a_cards, const StrandMotion& a_motion)
	{
		// The back is flat, at y = 0; the hair hangs 0.6 units off it.
		const auto back = [](const Vec3& a_p) { return -a_p.y; };
		const auto bar = [](const Vec3& a_p, float a_y, float a_z, float a_radius) { return std::hypot(a_p.y - a_y, a_p.z - a_z - 0.25f * a_p.x) - a_radius; };
		const struct
		{
			const char* name;
			std::function<float(const Vec3&)> worn;
			float inside;  // units: as deep as it is styled
			bool keptOut = false;
		} cases[] = {
			{ "a strap it lies a little in", [&](const Vec3& a_p) { return std::min(back(a_p), bar(a_p, 0.2f, 100.0f, 1.5f)); }, 0.7f },
			{ "clothes laid over it", [&](const Vec3& a_p) { return back(a_p) - 1.6f * std::clamp((108.0f - a_p.z) / 4.0f, 0.0f, 1.0f); }, 1.0f },
			{ "a shoulder it is styled through", [&](const Vec3& a_p) { return std::min(back(a_p), bar(a_p, 0.5f, 100.0f, 4.5f)); }, 3.4f },
			{ "the same, for a physics mod", [&](const Vec3& a_p) { return std::min(back(a_p), bar(a_p, 0.5f, 100.0f, 4.5f)); }, 0.0f, true },
		};
		constexpr float kLaidOver = 45.0f, kSunk = 0.3f;  // degrees, units: hair laid on what it is styled through
		bool ok = true;
		for (const auto& test : cases)
			for (const float shaken : { 0.0f, 4.0f }) {
				const auto found = Rest(a_scatter, a_simulate, a_skin, a_cards, a_motion, test.worn, shaken, test.keptOut);
				for (size_t set = 0; set < 3; ++set) {
					const auto& o = found[set];
					const bool lies = test.keptOut ? o.bent < kLaidOver && o.inside < kSunk : o.moved < 0.05f && o.bent < 1.0f && std::abs(o.inside - test.inside) < 0.05f;
					const bool good = lies && o.restless < 0.05f && o.loose <= 0.05f;
					std::printf("%s  %-32s %-7s moved %.2f units, bent %.1f degrees, %.2f units in it, still moving %.4f, loose %.2f%s\n", good ? "ok  " : "FAIL", test.name, std::array{ "guides", "strands", "cards" }[set], o.moved, o.bent, o.inside, o.restless, o.loose, shaken > 0.0f ? ", after shaking" : "");
					ok &= good;
				}
			}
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
		settings.boneCount = 1;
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
	if (argc != 6) {
		std::fprintf(stderr, "usage: gpu_check GuideGrid.cso StrandSim.cso StrandSkin.cso StrandLighting.cso CardSkin.cso\n");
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
	ok &= CheckOverlap(scatter.Get(), simulate.Get(), skin.Get(), Shader(argv[5]).Get(), all);
	ok &= CheckSnap(simulate.Get(), all);
	const bool motion = CheckRibbon(argv[3], argv[4]);
	std::printf("%s  motion vectors of the drawn ribbons\n", motion ? "ok  " : "FAIL");
	ok &= motion;
	std::printf("%s\n", ok ? "all passed" : "FAILED");
	return ok ? 0 : 1;
}
