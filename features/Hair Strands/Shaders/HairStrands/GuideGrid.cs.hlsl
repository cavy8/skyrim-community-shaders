// Scatter the previous fixed step's guide samples. Only movable points participate.
// The simulation reads the completed grid in a separate dispatch.
#include "HairStrands/GuideGrid.hlsli"

StructuredBuffer<HairStrands::GuidePoint> Guides : register(t3);
RWStructuredBuffer<HairStrandsGrid::Cell> Grid : register(u0);

[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	if (id.x >= GuideCount * PointsPerStrand || id.x % PointsPerStrand < 2)
		return;
	const HairStrands::GuidePoint g = Guides[id.x];
	const float3 p = HairStrandsGrid::Coordinates(g.Position + EyeShift);
	if (!HairStrandsGrid::Inside(p))
		return;

	const float3 velocity = clamp(g.StepOffset - g.PreviousStepOffset, -8.0, 8.0);
	const float3 offset = clamp(g.StepOffset, -128.0, 128.0);
	[loop] for (uint corner = 0; corner < HairStrandsGrid::Corners; ++corner)
	{
		float3 delta;
		float weight;
		const uint cell = HairStrandsGrid::Address(p, corner, delta, weight);
		const int mass = int(round(weight * HairStrandsGrid::Scale));
		if (mass == 0)
			continue;
		InterlockedAdd(Grid[cell].Mass, mass);
		[unroll] for (uint i = 0; i < 3; ++i)
		{
			InterlockedAdd(Grid[cell].Centre[i], int(round(delta[i] * mass)));
			InterlockedAdd(Grid[cell].Offset[i], int(round(offset[i] * (mass / 64.0))));
			InterlockedAdd(Grid[cell].Velocity[i], int(round(velocity[i] * (mass / 4.0))));
		}
	}
}
