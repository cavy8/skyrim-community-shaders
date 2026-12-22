// Scatters where the guides were at the end of the last step into the grid (GuideGrid.hlsli).
// Only movable points take part. The simulation reads the completed grid in the next dispatch.
#include "HairStrands/GuideGrid.hlsli"

StructuredBuffer<HairStrands::GuidePoint> Guides : register(t3);
RWStructuredBuffer<HairStrandsGrid::Cell> Grid : register(u0);

[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	if (id.x >= GuideCount * PointsPerStrand || id.x % PointsPerStrand < 2)
		return;
	const float3 p = HairStrandsGrid::Coordinates(RestPoints[id.x].Position);
	if (!HairStrandsGrid::Inside(p))
		return;

	const HairStrands::GuidePoint g = Guides[id.x];
	// The frame's first step starts from the state as the simulation will turn it (HairStrandsSim::Simulate).
	const float4 turn = Step == 0 ? ExcessTurn : float4(0, 0, 0, 1);
	const float3 velocity = clamp(HairStrandsSkin::Rotate(turn, g.StepOffset - g.PreviousStepOffset), -HairStrandsGrid::MaxVelocity, HairStrandsGrid::MaxVelocity);
	const float3 offset = clamp(HairStrandsSkin::Rotate(turn, g.StepOffset), -HairStrandsGrid::MaxOffset, HairStrandsGrid::MaxOffset);
	[loop] for (uint corner = 0; corner < HairStrandsGrid::Corners; ++corner)
	{
		float weight;
		const uint cell = HairStrandsGrid::Address(p, corner, weight);
		const int mass = int(round(weight * HairStrandsGrid::Scale));
		if (mass == 0)
			continue;
		InterlockedAdd(Grid[cell].Mass, mass);
		[unroll] for (uint i = 0; i < 3; ++i)
		{
			InterlockedAdd(Grid[cell].Offset[i], int(round(offset[i] * weight * HairStrandsGrid::OffsetScale)));
			InterlockedAdd(Grid[cell].Velocity[i], int(round(velocity[i] * weight * HairStrandsGrid::VelocityScale)));
		}
	}
}
