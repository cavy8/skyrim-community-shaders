// Hair Strands: the Lighting shader for strand ribbons.
//
// Compiled with the defines of the hair's own Lighting permutation (HairStrands::StrandRenderer),
// so the pixel shader is Lighting.hlsl's, reading the textures, samplers and constants the game
// bound for the hair cards: every lighting feature (Hair Specular, Hair Backlighting, shadows,
// deferred output, motion vectors) applies to strands unchanged. Lighting.hlsl reads HAIR_STRANDS
// to take the strand colour from the colour texture (t0) without its alpha and to ignore the
// card normal map. The vertex shader is this file's: it expands skinned strand control points into
// camera-facing ribbons and adds the procedural style (waves, curls, coils, frizz).

#define HAIR_STRANDS
// Strands sample their own colour texture (StrandColourImage, bound in place of the card
// texture): at most 512 texels across, with the transparent gaps between painted locks
// already filled. The hairs painted on it are as fine as a strand and seldom run just as it does,
// so it would turn light and dark along its length: it takes the colour of the hair about it, this
// mip at the finest, and is lighter or darker than that as a whole (HairStrandsVS::Shade).
#define HAIR_STRANDS_COLOR_LEVEL 4.0

// Strands have no texture alpha to test: their coverage is their geometry.
#undef DO_ALPHA_TEST

#if defined(VSHADER)
#	undef VSHADER
#	define HAIR_STRANDS_VSHADER
#endif

#include "HairStrands/Locks.hlsli"

#include "Lighting.hlsl"

#if defined(HAIR_STRANDS_VSHADER)

#	include "HairStrands/Common.hlsli"

// The game's Lighting VS constants, still bound for the hair's pass.
cbuffer StrandPerTechnique : register(b0)
{
	float4 HighDetailRange : packoffset(c0);
	float4 FogParam : packoffset(c1);
	float4 FogNearColor : packoffset(c2);
	float4 FogFarColor : packoffset(c3);
};

cbuffer StrandPerMaterial : register(b1)
{
	float4 LeftEyeCenter : packoffset(c0);
	float4 RightEyeCenter : packoffset(c1);
	float4 TexcoordOffset : packoffset(c2);
};

cbuffer StrandPerFrame : register(b12)
{
	row_major float3x3 ScreenProj : packoffset(c0);
	row_major float4x4 Proj : packoffset(c4);
	row_major float4x4 ViewProj : packoffset(c8);
};

// Mirrors HairStrands::StrandDrawCB (StrandRenderer.h).
cbuffer StrandDraw : register(b7)
{
	uint PointsPerStrand;
	uint Subdivisions;
	float WidthScale;
	float MinWidthPerDistance;  // minimum ribbon width per unit of distance (a pixel floor)

	float3 EyeDelta;  // skinning camera to this pass's camera
	float RootWidth;

	float3 PreviousEyeDelta;
	float TipWidth;

	float WaveAmplitude;
	float WaveLength;
	float CurlRadius;
	float CurlLength;

	float CurlStart;
	float Frizz;
	float Flyaways;
	float CurlCoherence;  // 0: every strand curls on its own phase, 1: whole clumps spiral together

	float PreviousWidthScale;
	float PreviousMinWidthPerDistance;
	uint CurlAsPainted;  // 1: waves and curls only where the cards are painted with them (StrandInfo::Curl)
	float Tucked;        // units: how far behind the hair's cards strands are drawn as they come loose

	uint Forward;  // 1: the hair's cards are blended, and so lit forward
};

StructuredBuffer<HairStrands::RestPoint> RestPoints : register(t0);
StructuredBuffer<HairStrands::StrandInfo> Strands : register(t1);
StructuredBuffer<HairStrands::SkinnedPoint> SkinnedPoints : register(t2);

namespace HairStrandsVS
{
	static const float TwoPi = 6.28318530718;
	static const float AllLoose = 0.3;     // how loose hair is when the strands under its cards have their width
	static const float DepthNudge = 0.02;  // units, about 0.3 mm
	static const float StrandShade = 0.7;
	static const float2 LockShade = float2(0.12, 0.5);  // of straight hair and of curls, whose locks are what is seen

	// Centripetal knots keep a long neighbouring edge from pulling a short
	// interval into a loop. Use the same cubic for position and derivative.
	void Curve(float3 p0, float3 p1, float3 p2, float3 p3, float t, out float3 position, out float3 tangent)
	{
		const float3 a = p1 - p0, b = p2 - p1, c = p3 - p2;
		const float3 h = sqrt(max(float3(length(a), length(b), length(c)), 1e-6));
		const float3 m0 = (a * (h.y * h.y / h.x) + b * h.x) / (h.x + h.y);
		const float3 m1 = (c * (h.y * h.y / h.z) + b * h.z) / (h.y + h.z);
		const float3 quadratic = 3.0 * b - 2.0 * m0 - m1;
		const float3 cubic = m0 + m1 - 2.0 * b;
		position = p1 + t * (m0 + t * (quadratic + t * cubic));
		tangent = m0 + t * (2.0 * quadratic + 3.0 * t * cubic);
		if (dot(tangent, tangent) < 1e-10)
			tangent = b;
		tangent = dot(tangent, tangent) > 1e-10 ? normalize(tangent) : float3(0, 0, -1);
	}

	float3 PreviousNormal(HairStrands::SkinnedPoint p)
	{
		return float3(p.PreviousNormalX, p.PreviousNormalY, p.PreviousNormalZ);
	}

	float3 Perpendicular(float3 direction, float3 preferred)
	{
		float3 n = preferred - direction * dot(preferred, direction);
		if (dot(n, n) < 1e-8)
			n = cross(direction, abs(direction.z) < 0.9 ? float3(0, 0, 1) : float3(0, 1, 0));
		return normalize(n);
	}

	float3 Hash3(float n)
	{
		return frac(sin(float3(n, n + 1.31, n + 2.77)) * 43758.5453);
	}

	// Smooth value noise along the strand, in [-1, 1].
	float3 Noise3(float x, float seed)
	{
		float i = floor(x);
		float f = frac(x);
		float u = f * f * (3.0 - 2.0 * f);
		return lerp(Hash3(i + seed), Hash3(i + 1.0 + seed), u) * 2.0 - 1.0;
	}

	// How much lighter or darker than the hair about it a strand is: itself, and the lock it is of.
	float Shade(HairStrands::StrandInfo info, float s)
	{
		const float own = frac(info.Random * 57.31) + 0.35 * Noise3(s * 0.25, info.Random * 53.0).x - 0.5;
		return max(1.0 + StrandShade * own + (CurlRadius > 0.0 ? LockShade.y : LockShade.x) * (frac(info.ClumpRandom * 23.17) - 0.5), 0.2);
	}

	// Control points past either end are extrapolated so the spline reaches the ends.
	void LoadSegment(uint base, uint seg, out HairStrands::SkinnedPoint s1, out HairStrands::SkinnedPoint s2, out float3 p0, out float3 p3, out float3 q0, out float3 q3)
	{
		s1 = SkinnedPoints[base + seg];
		s2 = SkinnedPoints[base + seg + 1];
		if (seg > 0) {
			HairStrands::SkinnedPoint s0 = SkinnedPoints[base + seg - 1];
			p0 = s0.Position;
			q0 = s0.PreviousPosition;
		} else {
			p0 = 2.0 * s1.Position - s2.Position;
			q0 = 2.0 * s1.PreviousPosition - s2.PreviousPosition;
		}
		if (seg + 2 < PointsPerStrand) {
			HairStrands::SkinnedPoint s3 = SkinnedPoints[base + seg + 2];
			p3 = s3.Position;
			q3 = s3.PreviousPosition;
		} else {
			p3 = 2.0 * s2.Position - s1.Position;
			q3 = 2.0 * s2.PreviousPosition - s1.PreviousPosition;
		}
	}
}

VS_OUTPUT main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
	VS_OUTPUT vsout = (VS_OUTPUT)0;

	// Triangle strip per strand: two vertices (ribbon sides) per render point.
	const uint renderPoints = (PointsPerStrand - 1) * Subdivisions + 1;
	const uint j = min(vertexID >> 1, renderPoints - 1);
	const float side = (vertexID & 1) ? 1.0 : -1.0;
	const uint seg = min(j / Subdivisions, PointsPerStrand - 2);
	const float f = saturate((j - seg * Subdivisions) / (float)Subdivisions);

	const uint base = instanceID * PointsPerStrand;
	HairStrands::SkinnedPoint s1, s2;
	float3 p0, p3, q0, q3;
	HairStrandsVS::LoadSegment(base, seg, s1, s2, p0, p3, q0, q3);
	const HairStrands::RestPoint r1 = RestPoints[base + seg];
	const HairStrands::RestPoint r2 = RestPoints[base + seg + 1];
	const HairStrands::StrandInfo info = Strands[instanceID];

	float3 position, tangent, previousPosition, prevT;
	HairStrandsVS::Curve(p0, s1.Position, s2.Position, p3, f, position, tangent);
	HairStrandsVS::Curve(q0, s1.PreviousPosition, s2.PreviousPosition, q3, f, previousPosition, prevT);
	position += EyeDelta;
	previousPosition += PreviousEyeDelta;

	float3 normal = HairStrandsVS::Perpendicular(tangent, lerp(s1.Normal, s2.Normal, f));
	const float3 binormal = cross(tangent, normal);
	const float3 prevN = HairStrandsVS::Perpendicular(prevT, lerp(HairStrandsVS::PreviousNormal(s1), HairStrandsVS::PreviousNormal(s2), f));
	const float3 prevB = cross(prevT, prevN);

	const float t = lerp(float(r1.Binding & 0xffff), float(r2.Binding & 0xffff), f) / 65535.0;
	const float s = t * info.Length;  // distance from the root

	// Evaluate style once in strand coordinates (normal, binormal, tangent).
	// Transform it through each frame separately, including the ribbon slope.
	float3 offset = 0;
	float2 slope = 0;
	{
		const float phase = HairStrandsVS::TwoPi * lerp(info.Random, info.ClumpRandom, CurlCoherence);
		const float curlRamp = smoothstep(0.0, max(CurlStart, 1e-3), t);
		// Each clump winds its own way round, a little tighter or wider than the next.
		const float hand = frac(info.ClumpRandom * 41.7) < 0.5 ? 1.0 : -1.0;
		const float size = lerp(0.8, 1.2, frac(info.ClumpRandom * 7.31));
		const float curlFrequency = hand * HairStrandsVS::TwoPi / (CurlLength * size);
		const float curlRadius = CurlRadius * size;
		const float curlAngle = curlFrequency * (s + info.CurlShift) + phase;
		const float2 radial = float2(cos(curlAngle), sin(curlAngle));
		offset.xy += curlRadius * curlRamp * radial;
		// Local derivative with respect to arc length, including both root ramps.
		// High frequency frizz only perturbs position to keep highlights stable.
		const float curlSpan = max(CurlStart, 1e-3);
		const float u = saturate(t / curlSpan);
		const float curlRate = 6.0 * u * (1.0 - u) / (curlSpan * max(info.Length, 1e-4));
		slope += curlRadius * (curlRate * radial + (curlRamp * curlFrequency) * float2(-radial.y, radial.x));

		const float wavePlane = info.ClumpRandom * 3.14159265;
		const float2 waveDir = float2(sin(wavePlane), cos(wavePlane));
		const float waveAngle = HairStrandsVS::TwoPi * (s + info.CurlShift) / WaveLength + info.ClumpRandom * 6.0;
		const float waveRamp = smoothstep(0.0, 0.2, t);
		const float v = saturate(5.0 * t);
		const float waveRate = 30.0 * v * (1.0 - v) / max(info.Length, 1e-4);
		offset.xy += WaveAmplitude * waveRamp * sin(waveAngle) * waveDir;
		slope += WaveAmplitude * (waveRate * sin(waveAngle) + waveRamp * (HairStrandsVS::TwoPi / WaveLength) * cos(waveAngle)) * waveDir;

		// How strongly the cards show them here; it changes too slowly to add to the slope.
		[branch] if (CurlAsPainted)
		{
			const float4 painted = float4(info.Curl & 0xFF, (info.Curl >> 8) & 0xFF, (info.Curl >> 16) & 0xFF, info.Curl >> 24) / 255.0;
			const float key = 3.0 * saturate(t);
			const float strength = key < 1.0 ? lerp(painted.x, painted.y, key) : key < 2.0 ? lerp(painted.y, painted.z, key - 1.0) :
			                                                                                 lerp(painted.z, painted.w, key - 2.0);
			offset *= strength;
			slope *= strength;
		}

		const bool flyaway = frac(info.Random * 13.37) < Flyaways;
		const float frizz = Frizz * t * t + (flyaway ? 0.25 * t : 0.0);
		const float3 noise = HairStrandsVS::Noise3(s * 1.5, info.Random * 97.0);
		offset += frizz * float3(noise.xy, 0.5 * noise.z);
		if (flyaway)
			offset.x += 0.35 * t * t;
	}
	position += normal * offset.x + binormal * offset.y + tangent * offset.z;
	previousPosition += prevN * offset.x + prevB * offset.y + prevT * offset.z;
	tangent = normalize(tangent + normal * slope.x + binormal * slope.y);
	prevT = normalize(prevT + prevN * slope.x + prevB * slope.y);
	normal = HairStrandsVS::Perpendicular(tangent, normal);

	// Camera-facing ribbon (the camera is at the origin of camera-relative space).
	const float distance = length(position);
	const float3 viewDir = position / max(distance, 1e-4);
	float3 sideDir = cross(tangent, viewDir);
	sideDir = dot(sideDir, sideDir) > 1e-8 ? normalize(sideDir) : cross(tangent, normal);
	const float begun = info.Width < 0.0 ? saturate((s - min(HairStrands::OpenStart, HairStrands::OpenShare * info.Length) * frac(info.Random * 31.7)) / HairStrands::OpenTaper) : 1.0;
	// Strands grown under cards are not seen till the hair moves: what its artist painted is, thin wisps and gaps included.
	// They thicken before the cards begin to go (CardGone in CardLighting.hlsl).
	const float loose = saturate(lerp(length(s1.Normal), length(s2.Normal), f) - 1.0);
	const float shown = begun * (Tucked > 0.0 ? smoothstep(0.0, HairStrandsVS::AllLoose, loose) : 1.0);
	const float width = shown * max(lerp(RootWidth, TipWidth, t) * abs(info.Width) * WidthScale, MinWidthPerDistance * distance);
	position += sideDir * (0.5 * width * side);
	// Reconstruct the previous ribbon edge for motion vectors. Reusing today's
	// side and projected width treats head rotation as a rigid translation.
	const float prevDistance = length(previousPosition);
	float3 prevSide = cross(prevT, previousPosition / max(prevDistance, 1e-4));
	prevSide = dot(prevSide, prevSide) > 1e-8 ? normalize(prevSide) : cross(prevT, HairStrandsVS::Perpendicular(prevT, prevN));
	const float prevWidth = shown * max(lerp(RootWidth, TipWidth, t) * abs(info.Width) * PreviousWidthScale, PreviousMinWidthPerDistance * prevDistance);
	previousPosition += prevSide * (0.5 * prevWidth * side);

	const float4 worldPosition = float4(position, 1.0);
	const float4 viewPos = mul(ViewProj, worldPosition);
	// Drawn slightly nearer along its own view ray: the same pixels, but a strand lying on the
	// hairline cap wins the depth test instead of z-fighting it. A fixed distance, not the
	// ribbon width: the width grows with distance and LOD, and would lift strands on cards
	// tucked under the scalp through the skin.
	// Strands grown under cards come out from behind those as the hair moves.
	vsout.Position = mul(ViewProj, float4(position + viewDir * (Tucked * (1.0 - loose) - HairStrandsVS::DepthNudge), 1.0));

	const float2 uv = lerp(float2(r1.U, r1.V), float2(r2.U, r2.V), f);
	vsout.TexCoord0.xy = uv * TexcoordOffset.zw + TexcoordOffset.xy;

#	if defined(SKINNED) || !defined(MODELSPACENORMALS)
	// Columns: tangent (across the ribbon), bitangent (along the strand, Hair Specular's
	// hair direction) and normal.
	vsout.TBN0.xyz = float3(sideDir.x, tangent.x, normal.x);
	vsout.TBN1.xyz = float3(sideDir.y, tangent.y, normal.y);
	vsout.TBN2.xyz = float3(sideDir.z, tangent.z, normal.z);
#	endif

	vsout.WorldPosition = worldPosition;
	vsout.PreviousWorldPosition = float4(previousPosition, 1.0);
	vsout.Color = 1.0.xxxx;
	// A strand stands for some hairs side by side: they are drawn on it as on the cards (Locks.hlsli).
	vsout.HairFibre = float3(HairStrandsVS::Shade(info, s), 0.5 * width * side + 16.0 * info.Random, s);

	vsout.HairForward = Forward;

	const bool reverseProjection = FrameBuffer::IsReverseProjection(Proj);
	float fogColorParam = min(FogParam.w,
		exp2(FogParam.z * log2(saturate(length(FrameBuffer::ToStandardClip(viewPos, reverseProjection)) * FogParam.y - FogParam.x))));
	vsout.FogParam.xyz = lerp(ColorManagement::SRGBToWorking(FogNearColor.xyz), ColorManagement::SRGBToWorking(FogFarColor.xyz), fogColorParam);
	vsout.FogParam.w = fogColorParam;

	vsout.ModelPosition = lerp(r1.Position, r2.Position, f);

	return vsout;
}

#endif  // HAIR_STRANDS_VSHADER
