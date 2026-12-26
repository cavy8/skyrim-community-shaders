#include "CardsToStrands.h"
#include "PaintedAxes.h"

#include <cfloat>
#include <functional>
#include <numeric>
#include <queue>
#include <random>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace CardsToStrands
{
	float CoverageImage::Sample(float a_u, float a_v) const
	{
		if (alpha.empty())
			return 1.0f;
		if (!std::isfinite(a_u) || !std::isfinite(a_v))
			return 0.0f;
		const float x = (a_u - std::floor(a_u)) * width - 0.5f;
		const float y = (a_v - std::floor(a_v)) * height - 0.5f;
		const float fx = std::floor(x), fy = std::floor(y);
		const float tx = x - fx, ty = y - fy;
		const auto wrap = [](int32_t a_index, uint32_t a_size) {
			const auto size = static_cast<int32_t>(a_size);
			return static_cast<uint32_t>(((a_index % size) + size) % size);
		};
		const uint32_t x0 = wrap(static_cast<int32_t>(fx), width), x1 = wrap(static_cast<int32_t>(fx) + 1, width);
		const uint32_t y0 = wrap(static_cast<int32_t>(fy), height), y1 = wrap(static_cast<int32_t>(fy) + 1, height);
		const auto at = [&](uint32_t a_x, uint32_t a_y) { return alpha[static_cast<size_t>(a_y) * width + a_x] / 255.0f; };
		return std::lerp(std::lerp(at(x0, y0), at(x1, y0), tx), std::lerp(at(x0, y1), at(x1, y1), tx), ty);
	}

	Vec2 FlowImage::Sample(float a_u, float a_v) const
	{
		if (rg.empty() || !std::isfinite(a_u) || !std::isfinite(a_v))
			return {};
		const auto x = std::min(static_cast<uint32_t>((a_u - std::floor(a_u)) * width), width - 1);
		const auto y = std::min(static_cast<uint32_t>((a_v - std::floor(a_v)) * height), height - 1);
		const uint8_t* texel = &rg[(static_cast<size_t>(y) * width + x) * 2];
		if (texel[0] <= 2 && texel[1] <= 2)
			return {};
		return { texel[0] / 127.5f - 1.0f, texel[1] / 127.5f - 1.0f };
	}

	namespace
	{
		constexpr float kPi = 3.14159265358979f;
		const Vec3 kZero{};
		const Vec3 kUnitZ{ 0.0f, 0.0f, 1.0f };
	}

	float Scalp::Radius(const Vec3& a_direction) const
	{
		if (!fitted)
			return sphereRadius;
		// Bilinear over bin centres; azimuth wraps, elevation clamps.
		const float azimuth = std::atan2(a_direction.y, a_direction.x);
		const float elevation = std::asin(std::clamp(a_direction.z, -1.0f, 1.0f));
		const float ax = (azimuth + kPi) / (2.0f * kPi) * kAzimuthBins - 0.5f;
		const float ey = std::clamp((elevation + 0.5f * kPi) / kPi * kElevationBins - 0.5f, 0.0f, kElevationBins - 1.0f);
		const float fx = std::floor(ax), fy = std::floor(ey);
		const float tx = ax - fx, ty = ey - fy;
		const auto a0 = ((static_cast<int>(fx) % kAzimuthBins) + kAzimuthBins) % kAzimuthBins;
		const auto a1 = (a0 + 1) % kAzimuthBins;
		const auto e0 = static_cast<int>(fy);
		const auto e1 = std::min(e0 + 1, kElevationBins - 1);
		const auto at = [&](int a_a, int a_e) { return radii[a_e * kAzimuthBins + a_a]; };
		return std::lerp(std::lerp(at(a0, e0), at(a1, e0), tx), std::lerp(at(a0, e1), at(a1, e1), tx), ty);
	}

	float Scalp::Height(const Vec3& a_point) const
	{
		const Vec3 d = a_point - centre;
		const float length = d.Length();
		if (length < 1e-6f)
			return -sphereRadius;
		return length - Radius(d / length);
	}

	Vec3 Scalp::Project(const Vec3& a_point) const
	{
		Vec3 d = a_point - centre;
		const float length = d.Length();
		d = length > 1e-6f ? d / length : kUnitZ;
		return centre + d * Radius(d);
	}

	namespace
	{
		constexpr float kWeldScale = 1000.0f;        // weld positions closer than 1/1000 unit
		constexpr float kSkullCentreOffset = 5.0f;   // head bone (skull base) to skull centre, up
		constexpr float kRootEntryThreshold = 0.3f;  // how squarely flow must enter a root edge
		constexpr float kFoldThreshold = -0.2f;      // neighbour normals this opposed end a strand
		constexpr float kFlowOpposed = -0.3f;        // and flow this opposed across an edge
		constexpr float kOnCard = 0.1f;              // a guide sample this close to its triangle's plane lies on the card
		constexpr float kShortHairLength = 1.0f;     // Auto seeding: short hair if half the traced length lies in card guides shorter than this
		constexpr uint32_t kMaxStepsPerStrand = 4096;
		constexpr uint32_t kMaxCrossingsPerStep = 64;  // triangles one step may cross (slivers)
		constexpr float kRootBudgetShare = 0.85f;      // of the card guide cap, the rest left for fill guides
		constexpr float kCoverageGap = 0.5f;           // a transparent stretch longer than this ends a strand
		constexpr uint32_t kCoverageProbeGrid = 4;     // barycentric grid probing a triangle's texels
		constexpr uint32_t kProbeCount = (kCoverageProbeGrid + 1) * (kCoverageProbeGrid + 2) / 2;
		constexpr float kIslandAxisRatio = 1.5f;       // Auto: a UV island flows along U only when this much longer that way
		constexpr float kIslandUVScale = 4096.0f;      // UVs closer than 1/4096 join one island
		constexpr float kFlowMapMinStrength = 0.3f;    // a shorter mean flow-map vector over a triangle gives no flow
		constexpr float kPaintedAxisCoherence = 0.2f;  // streaks less aligned than this leave a strip's axis to its shape
		constexpr uint32_t kFlowVoteCells = 64;        // texture cells a side, pooling the root-to-tip votes of every card sampling them
		constexpr float kSeamMinLength = 0.25f;        // welded seam length x agreement below which two islands turn independently
		constexpr float kSeamMinAgreement = 0.5f;      // and the share of it that must agree in sign
		constexpr float kConfidentVote = 0.3f;         // a piece's mean away-and-down preference (hanging free) that settles its direction by itself
		constexpr float kScalpShare = 0.1f;            // the innermost share of the hair's area, whose distance from the skull centre is the scalp's
		constexpr float kHangingFrom = 1.3f;           // hair hangs free from this many scalp radii out, fully from kHangingFull
		constexpr float kHangingFull = 1.8f;
		constexpr float kGuideSearchCell = 2.0f;  // grid cell for finding a strand's simulated guide
		constexpr float kHeldApart = 9.0f;        // units^2: how unlike a strand held at its end and one swinging free count
		constexpr float kGuideBlendReach = 2.0f;  // a strand also follows guides up to this many times as unlike it as the best one,
		constexpr float kGuideBlendRoom = 0.75f;  // plus this (units, the mean distance between them)
		constexpr int32_t kGuideSearchRings = 4;  // widest grid search before trying every guide
		// How firmly hair is held, as the bone weights of hand-made physics hairstyles have it: by how far
		// it lies off the scalp, and by where on the head (out.z of its direction from the skull's
		// centre), firmest over the crown and loosest at the nape.
		constexpr float kHoldHeight = 4.6f;  // units off the scalp where a hold has fallen to 1/e
		constexpr float kHoldPower = 1.5f;
		constexpr std::array<std::pair<float, float>, 5> kHoldBySide{ { { -1.0f, 0.35f }, { -0.7f, 0.57f }, { -0.5f, 0.78f }, { -0.3f, 0.88f }, { -0.1f, 1.0f } } };
		constexpr float kMostHold = 0.97f;              // of hair that is only lying on the head
		constexpr float kAnchorAhead = 0.6f;            // a strand runs into kept hair painted this far on from its tip,
		constexpr float kAnchorReach = 0.7f;            // within this of there,
		constexpr float kAnchorAlong = 0.75f;           // and running its way (cosine)
		constexpr float kAnchoredStrand = 2.0f;         // units: shorter strands are not looked at
		constexpr float kAnchorLength = 3.0f;           // over this much of its end the strand goes over to the kept hair's motion,
		constexpr float kAnchorShare = 0.3f;            // or this share of its length if less
		constexpr float kAnchorStep = 0.4f;             // the kept hair is looked up at points this far apart
		constexpr size_t kGuideCandidates = 64;         // of the guides found, the most compared (those nearest at the root)
		constexpr float kGuidesPerCell = 6.0f;          // denser than this a cell (on average), the grid's cells shrink
		constexpr float kHeadRadiusPercentile = 0.02f;  // share of strand points allowed inside the head collider
		constexpr float kMinHeadRadius = 2.0f;
		constexpr float kMaxHeadRadius = 10.0f;

		// Scalp fit (FitScalp).
		constexpr float kCapMinZ = -0.2f;            // directions this far below the skull centre's horizon do not shape the scalp
		constexpr float kScalpPercentile = 0.1f;     // the inner share of the hair in a direction that lies on the scalp
		constexpr float kScalpMinBinWeight = 0.02f;  // of a bin's share of the cap's area, below which the bin has no data
		constexpr float kScalpCentrePrior = 0.1f;    // pull of the sphere fit's centre towards the skull centre
		constexpr float kScalpMaxCentreShift = 4.0f;
		constexpr float kScalpBelowSphere = 0.8f;  // a direction's scalp radius stays within these multiples of the sphere's
		constexpr float kScalpAboveSphere = 1.15f;
		constexpr float kMinScalpRadius = 3.0f;
		constexpr float kMaxScalpRadius = 14.0f;

		// Binding card guides to the scalp (BindToScalp).
		constexpr float kFlipHeight = 2.0f;      // a guide ending this close above the scalp...
		constexpr float kFlipRise = 0.6f;        // ...having risen this share of its length from farther out is upside down
		constexpr float kStandHeight = 1.5f;     // so is one from this far off the scalp...
		constexpr float kStandUpright = 0.75f;   // ...straight down onto it: the cosine to the scalp's normal
		constexpr float kAttachHeight = 1.25f;   // a card guide starting this close above the scalp grows from it
		constexpr float kMergeRadius = 4.0f;     // how far from hair already rooted a card guide may start and still continue it
		constexpr float kMergeAlignment = 0.3f;  // and how closely the two must run alike (cosine)
		constexpr float kFoldedBack = -0.3f;     // a strand turning this sharply at one point (cosine) is rounded off there (Unfold)
		constexpr uint32_t kUnfoldPasses = 24;
		constexpr float kStillLength = 1.0f;      // strands shorter than this do not move; twice as long, they do as others
		constexpr float kBedReach = 0.8f;         // hair this near held hair running alike may lie under it, or among it
		constexpr float kBeddedShare = 0.7f;      // and is held with it if so much of what lies on the head does
		constexpr float kMergeStretch = 2.0f;     // and, over this far either side of where they join, turn less than square
		constexpr float kMergeTurnCost = 3.0f;    // units of distance a full turn away costs when choosing what to continue
		constexpr float kContinueRadius = 2.5f;   // rooted hair ending this close to where a card guide starts carries on into it
		constexpr uint32_t kMergePasses = 8;      // hair continuing hair continuing hair...
		constexpr float kUnderHead = -0.8f;       // direction z from the scalp's centre: no hair grows out of the head below this
		constexpr float kMaxBridgeHeight = 5.0f;  // a card guide left unattached this close to the scalp is joined to it directly
		constexpr float kMinMergedTail = 0.5f;    // a continuing card guide shorter than this adds nothing

		// Hair grown from guides keeping to the cards (GrowFromGuides).
		constexpr float kCardHairStep = 0.25f;  // CardHairPoints: points this far apart over the painted cards

		// Growing strands round card guides (BuildStrands).
		constexpr float kMinGuideSpacing = 0.4f;  // card width per card guide: clumpSize, clamped
		constexpr float kMaxGuideSpacing = 2.0f;
		constexpr float kRootBlend = 2.0f;          // arclength over which a strand's root offset blends into its clump offset
		constexpr float kMinCoverageShare = 0.35f;  // a sparsely painted card guide keeps at least this share of its strands
		constexpr float kFullCoverage = 0.6f;       // mean alpha along a card guide that counts as fully painted
		constexpr float kMaxUVOffset = 0.25f;
		// Making up for cards the hair grown from guides leaves bare (FillCards).
		constexpr float kFillStep = 0.5f;      // strands are looked for this often along them
		constexpr float kFillEvery = 1.0f;     // and the cards measured this often along their guides
		constexpr float kFillWindow = 0.8f;    // this wide a piece of the card at a time
		constexpr float kFillDepth = 0.5f;     // hair this far over the card covers it...
		constexpr float kFillUnder = 0.15f;    // ...and this far under it: any deeper it may lie in the skin
		constexpr float kFillDensity = 30.0f;  // strands per unit of card width that cover it
		constexpr float kFillThrough = 1.5f;   // counting all the hair lying this near above and below it (units)...
		constexpr float kFillDeep = 1.4f;      // ...it has this many times as much: a single layer needs more than each of several
		constexpr float kFillBare = 0.25f;     // a card guide with less than this share missing is left alone
		constexpr size_t kFillRows = 3;        // judged by its barest places, this many
		constexpr float kMinRoundness = 0.6f;  // a sleeve rounder than this is a loc or a braid (ProtectGeometry),
		// unless it is a volume that fills loose hair out beneath its cards:
		constexpr float kVolumeLength = 17.0f;   // units long at least,
		constexpr float kVolumeLongest = 53.0f;  // at most: longer ones are locs and plaits,
		constexpr float kVolumeGirth = 2.75f;    // units round, on average,
		constexpr float kVolumeCap = 0.85f;      // and less than this share of its length, or it is a cap of hair drawn back,
		constexpr float kVolumeBelow = 1.0f;     // it begins no further below the middle of the head than this,
		constexpr float kVolumeShare = 0.5f;     // and such sleeves are less than this of the hair
		// Which way undecided cards run (ChooseFlow).
		constexpr float kFlowBeside = 1.5f;        // cards this near lie beside each other
		constexpr float kFlowBesideShare = 0.3f;   // a card follows its neighbours once this share of it has some
		constexpr float kFlowBesideWeight = 2.0f;  // against its own shape and the texels it shares
		constexpr uint32_t kFlowPasses = 5;
		constexpr float kMaxShareReach = 2.0f;         // x spacing: a clump reaches this far across its card each way at most, to its share of it
		constexpr float kShareWidthPercentile = 0.8f;  // a clump's strand count is set by its width this far up its widths along the card
		constexpr uint32_t kShareSmoothing = 3;        // 1-2-1 passes over a clump's widths along its guide
		constexpr uint32_t kShareStride = 2;           // a clump's width is measured at every this many samples of its guide
		constexpr float kMaxFillReach = 3.0f;          // units: Settings::fill 1 lets a clump reach this far past its card's edge
		constexpr float kFillAlignment = 0.7f;         // a gap fills only between hair running this alike (cosine)
		constexpr float kFillLayerSlope = 0.5f;        // and lying beside it, not above or below (rise over distance)
		constexpr float kScalpRootShare = 0.5f;        // strands rooted where their card guide starts; the rest along the stretch it lies on the scalp
		constexpr float kMaxRootAlong = 0.6f;          // and no further along it than this share of its length, so none is a stub
		constexpr float kRedundantRadius = 0.5f;       // x spacing: a card guide running this close to a longer one...
		constexpr float kRedundantShare = 0.8f;        // ...over this share of its length repeats it
		constexpr float kFragmentLength = 0.35f;       // a card guide shorter than this share of its sheet's long hair...
		constexpr float kFragmentRadius = 1.0f;        // ...running within this x spacing of a longer one...
		constexpr float kFragmentShare = 0.5f;         // ...over this share of its length is a fragment of it

		// Hair that is not loose (FindWoven, BindToScalp, LabelTriangles). Spreads are twice the
		// standard deviation along a piece's principal axes.
		constexpr float kContactRadius = 0.75f;     // sheets this close touch
		constexpr uint32_t kSideBins = 6;           // directions a piece's surface faces round an axis, folded over (a card's two faces are one)
		constexpr float kSideShare = 0.08f;         // of its area, facing one way, for that way to count
		constexpr uint32_t kTubeSides = 5;          // a braid or twist built as a tube faces every way round its length...
		constexpr float kTubeMaxWidth = 2.75f;      // ...is this thin (a ponytail rolled into one sheet is thicker)...
		constexpr float kTubeElongation = 1.5f;     // ...this much longer than thick...
		constexpr float kTubeAlignment = 0.6f;      // ...and its hair runs along it (a curl's spiral runs round it)
		constexpr float kTubeClosed = 0.75f;        // a tube surrounds its axis: of its cross-sections' directions, this share holds hair
		constexpr float kOrnamentStreaks = 0.2f;    // a sheet whose painted streaks agree less than this may be no hair...
		constexpr float kOrnamentExtent = 10.0f;    // ...if it is smaller than this (units)...
		constexpr float kOrnamentHeight = 2.0f;     // ...or lies this close to the head all along
		constexpr uint8_t kPatchAlpha = 128;        // texels this opaque that touch form a patch of the texture
		constexpr uint8_t kPatchSolid = 230;        // less opaque ones are its soft rim
		constexpr float kPatchRound = 70.0f;        // a patch cut out cleanly has a rim no longer than this (squared, per area; strands fray)...
		constexpr float kPatchSoft = 1.05f;         // ...and this many soft texels per texel of it
		constexpr float kPatchOwn = 0.9f;           // a sheet lies on the patch holding this share of it
		constexpr float kPatchShare = 0.04f;        // ribbon covers less than this of the hair...
		constexpr float kPatchEven = 0.65f;         // ...and its shade varies less than this, of the hair's
		constexpr float kPatchDark = 0.4f;          // ribbon this much darker than the hair is told by that alone...
		constexpr float kPatchDull = 0.65f;         // ...and one this dark, by weak streaks (kPlaitStreaks)
		constexpr float kPatchExtent = 12.0f;       // like kOrnamentExtent...
		constexpr float kPatchHeight = 3.0f;        // ...and kOrnamentHeight
		constexpr float kBandPress = 1.25f;         // an ornament so near the head presses hair this near it (units)...
		constexpr float kBandOver = 0.3f;           // ...unless that lies this far above it
		constexpr float kPlaitStreaks = 0.4f;       // a texture whose painted streaks agree less than this shows a plait...
		constexpr float kPlaitTubeMaxWidth = 4.5f;  // ...and a tube textured so may be this thick
		constexpr float kSliceLength = 1.5f;        // cross-sections, this thick
		constexpr uint32_t kSliceBins = 12;         // directions round the axis in a cross-section
		constexpr float kLobeMaxLength = 4.0f;      // a plait's lobes are short, curved pieces...
		constexpr uint32_t kLobeSides = 3;
		constexpr uint32_t kMinLobes = 4;        // ...several of them...
		constexpr float kLocalRadius = 3.0f;     // the hair round a point, for how wide a bundle is there...
		constexpr float kBraidWidth = 2.0f;      // ...a braid or plait this narrow (a sheaf of cards, a mass of curls, is wider)
		constexpr float kPlaitHanging = 0.3f;    // lobes make a plait if this share of them hangs free
		constexpr float kRingMaxWidth = 4.0f;    // a tie or band is a short ring round a tail
		constexpr float kRingFlatness = 0.6f;    // its height, at most this share of its width
		constexpr float kRingFacing = 0.4f;      // its surface faces out round its axis (a flat card faces along it)
		constexpr float kAbsorbShare = 0.6f;     // a small piece this much in contact with a braid is part of it
		constexpr float kHangingHeight = 2.0f;   // woven hair this far off the scalp hangs free (pinned up to half of it)...
		constexpr float kBelowHead = -0.6f;      // ...and so does any below the skull, down the neck and back (direction z from its centre)
		constexpr float kMinChainLength = 3.0f;  // shorter hanging braids stay with the head
		constexpr float kChainSegment = 2.0f;    // a chain's joint spacing, at least
		constexpr float kChainBin = 1.0f;        // arclength per centre-line sample
		constexpr float kSeamBlend = 2.0f;       // a chain's cards blend into the head's skin over this distance from cards kept on the head...
		// Cards carried by strands (Generator::CarryCards).
		constexpr float kCarrierGap = 2.4f;  // no two strands that carry cards run closer than this, on average
		constexpr size_t kMaxCarriers = 768;
		constexpr float kCarryEdge = 1.5f;              // no card edge that can move is longer: finer than hair bends
		constexpr uint32_t kMaxCarryVertices = 200000;  // past this many, edges are left as they are
		constexpr float kCarrySearch = 1.0f;            // how far off a card its strands are looked for first,
		constexpr float kMaxCarrySearch = 6.0f;         // and at most
		constexpr size_t kCarryStrands = 6;             // strands a vertex takes its guides from
		constexpr size_t kCarryGuides = 14;             // guides kept while they are spread over the sheet
		constexpr float kCarryAgainst = 1.5f;           // units^2: what a strand running across the hair costs; against it, four times that
		constexpr float kCarryNear = 0.04f;             // units^2: strands nearer than this count alike
		constexpr float kCarryAstray = 0.25f;           // units^2 per unit^2: what going by another turn of a curl than its neighbours costs
		constexpr float kCarryPatch = 1.4f;             // the patches of hair guides are spread over reach this far
		constexpr int kCarrySpread = 220;               // rounds of spreading guides from patch to patch
		constexpr int kCarrySmooth = 30;                // rounds of spreading them from vertex to vertex after that
		constexpr float kCarryLayerReach = 1.0f;        // cards nearer than this, running the same way, lie on one another...
		constexpr size_t kCarryLayers = 6;              // ...and each of their vertices goes with this many of the others' about it...
		constexpr float kCarryLayerPull = 2.0f;         // ...this many times as much as with one beside it on its own card, if they touch
		constexpr float kCarryLayerWay = 0.4f;          // cosine between the ways two layers run, at least,
		constexpr float kCarryLayerCross = 0.7f;        // or they are nearer than this
		constexpr float kSheetScrap = 0.25f;            // held hair this much smaller than the loose hair of its sheet is a scrap of that
		constexpr float kLowShare = 0.2f;               // hair hangs low if this share of it hangs...
		constexpr float kLowBelow = 7.5f;               // ...down to this far below the middle of the head...
		constexpr float kLowLength = 8.0f;              // ...and it is this long
		constexpr int kCarryEven = 60;                  // rounds of evening out where along its guides each lies
		constexpr float kRopeBend = 1.0f;               // of its radius: how far to both sides a braid's hair goes by its strand
		constexpr float kLooseLock = 0.7f;              // radius of the lock of loose hair a braid is as stiff as when no thicker
		constexpr float kStiffestRope = 2.5f;           // of StrandMotion::stiffness
		constexpr float kRopeRoot = 1.0f;               // of its radius: a thick braid comes loose over this much more, and does not hinge at its root
		constexpr float kCarryBand = 2.0f;              // a tie or bead this near a strand...
		constexpr float kCarryBandHold = 0.3f;          // ...that swings there...
		constexpr float kCarryBandReach = 4.0f;         // ...and no larger than this, goes with it
		constexpr float kCarryBowGap = 0.5f;            // ornaments about this near each other (loops, tails and knot of a bow) go as one...
		constexpr float kCarryBowReach = 8.0f;          // ...if together no larger than this
		constexpr float kCarrySeam = 5.0f;              // units over which loose hair gives way to kept hair it grows from,
		constexpr float kCarryRim = 1.0f;               // the last of them wholly, however the hair further off moves
		constexpr float kCarryHeld = 0.6f;              // how much of a neighbour a kept card is, where the guides are spread
		constexpr float kOffAxisRadii = 4.0f;           // ...and from this many of its radii off its line (at least kMinOffAxis) outwards
		constexpr float kMinOffAxis = 4.0f;
		constexpr float kSealLength = 1.0f;     // where strands grow out of kept cards, this much of their own cards is drawn too...
		constexpr float kSealedHair = 5.0f;     // ...for hair at least this long...
		constexpr float kMaxSealShare = 0.35f;  // ...on a sheet it would not cover more of than this
		constexpr float kGatherReach = 1.5f;    // hair ending this close to a braid on the head, or a chain's root, is gathered into it
		constexpr float kTuftStart = 0.7f;      // hair starting past this share of a chain's length grows from it...
		constexpr float kMinTail = 3.0f;        // ...if shorter than this, only where it carries on no longer hair (part of a lock cut into pieces)
		constexpr float kMaxTieHeight = 3.0f;   // a ring this close to the scalp is a tie or a band

		// How hair is worn (StudyStyle), judged from streamlines over every sheet.
		constexpr float kStudyStep = 0.5f;   // the streamlines are sampled this far apart
		constexpr float kStudyReach = 1.5f;  // hair this close is worn alike...
		constexpr float kStudyPull = 0.15f;  // ...as strongly as this, against its own evidence
		constexpr uint32_t kStudyPasses = 40;
		constexpr float kMirrorFrom = 1.5f;   // hair this far off the middle of the head...
		constexpr float kMirrorReach = 1.0f;  // ...has its like on the other side if some runs the same way this near its mirror image
		constexpr float kMirrorPull = 0.35f;
		constexpr float kPastTip = 0.6f;          // hair ends in the open if none lies this far past its tip
		constexpr float kHairlineHeight = 1.5f;   // an end this near the scalp may lie at the hairline (OrientHair)
		constexpr float kHairlineFront = 0.6f;    // the hairline over the forehead reaches this far round to either side (radians)...
		constexpr float kHairlineSide = 1.1f;     // ...and says nothing past here
		constexpr float kHairlineFrontZ = 0.13f;  // its height there (direction z from the scalp's centre): roots above, a fringe's tips below
		constexpr float kHairlineSideZ = -0.25f;  // and at the side
		constexpr float kHairlineBand = 0.1f;     // unsure within this of it
		constexpr float kOrientPull = 1.5f;       // how far hair goes with the hair beside it, against its own evidence
		constexpr float kOrientAgree = 0.5f;      // a sheet whose locks agree less turns piece by piece

		constexpr float kLoopTurn = 2.6f;      // a roll or a loop turns this far one way (radians)
		constexpr float kUnderLength = 14.0f;  // hair this long, falling from above the middle of the head...
		constexpr float kUnderBelow = 8.0f;    // ...to this far below it before its end turns in, is a bob curled under
		constexpr float kTailHeight = 3.0f;    // hair ending this far off the head swings
		// Woven hair.
		constexpr float kWovenAbove = 0.0f;         // a streamline scoring more than this is woven...
		constexpr uint32_t kMinWovenLines = 4;      // ...with this many others...
		constexpr float kMinWovenSure = 0.3f;       // ...of which this share is shaped, looped or crossed by other hair
		constexpr float kStrayShare = 0.06f;        // hair crossing on the head, but less than this share of all of it, is no plait
		constexpr float kBraidGap = 2.5f;           // woven hair hanging this close to a braid carries it on
		constexpr uint32_t kMinPlaitLines = 40;     // a plait of short cards hides its crossings: so many streamlines,
		constexpr float kMinPlaitDrop = 14.0f;      // hanging this far down
		constexpr float kPlaitPiece = 0.4f;         // in pieces no longer than this share of that on average,
		constexpr float kPlaitTucked = 0.5f;        // this share of them with an end tucked under another,
		constexpr float kPlaitWidth = 2.3f;         // in a bundle this narrow
		constexpr float kPlaitTakes = 0.35f;        // hair hanging in such a bundle is part of it if this much of what it touches is
		constexpr float kAlongside = 3.0f;          // hair beside a braid this far back from its end lies along it, not into it
		constexpr float kPlaitedLength = 8.0f;      // hair this long may be plaited or loose:
		constexpr float kPlaitBelow = 5.0f;         // a plait hangs on this far below the hair that runs into it...
		constexpr float kPlaitedShare = 0.4f;       // ...which is this share of the long hair on its side of the head
		constexpr float kSolidPlaitedShare = 0.2f;  // ...or this, on both sides, into braids or locs built as solids
		constexpr float kPlaitHair = 4.0f;          // held hair this near a hanging braid, and this far from the head, is part of it
		constexpr float kPlaitHairHeight = 5.0f;
		// Gathers: where hair lying on the head runs together from all round.
		constexpr float kGatherRadius = 2.0f;
		constexpr size_t kMaxGathers = 24;
		constexpr float kMinGatheredRun = 2.0f;  // hair lying on the head for less than this arrives nowhere
		constexpr float kTailLength = 3.0f;      // hair running on this far off the head leaves it...
		constexpr float kLeaveRadius = 3.5f;     // ...from a gather this close...
		constexpr float kFanRadius = 5.0f;       // ...or this close, away from the head: a tail fans out from its tie
		// Hair drawn up into a tie from the nape.
		constexpr float kDrawnLength = 6.0f;  // at least this long, and ending this far below the tie
		constexpr float kTieReach = 4.0f;     // it comes this near the tie
		constexpr float kDrawnSkull = 3.0f;   // down to this far below the scalp's centre...
		constexpr float kDrawnOver = 1.8f;    // ...it lies this close to the head
		constexpr float kDrawnHeight = 4.5f;  // and further down stands off it no more than this
		constexpr float kDrawnNape = 11.0f;   // it ends no lower than this below the centre: about the hairline
		constexpr float kDrawnShare = 0.5f;   // most of the hair ending there is drawn up, or none is
		// Hair between held hair on both sides of it is held with it.
		constexpr float kFlankReach = 6.0f;     // looked for this far to either side...
		constexpr float kFlankStep = 0.7f;      // ...in steps of this
		constexpr float kFlankLayer = 1.0f;     // ...no further above or below it than this
		constexpr float kFlankedShare = 0.6f;   // over this share of a run of locks...
		constexpr float kFlankedAlone = 0.8f;   // ...or of a lock by itself
		constexpr float kEndsHeld = 0.6f;       // or this share of the hair ending beside its end is held there...
		constexpr uint32_t kMinEndsBeside = 4;  // ...of at least this many
		// Waists: where hanging hair is drawn in by a tie, off the head.
		constexpr float kWaistRadius = 2.0f;
		constexpr uint32_t kMinWaist = 10;      // streamlines through one, to look at it...
		constexpr uint32_t kMinWaistHair = 15;  // ...and to be one
		constexpr float kWaistSpan = 6.0f;      // the hair is compared with itself this far up and down...
		constexpr float kWaistRatio = 3.3f;     // ...where it is this many times wider...
		constexpr float kWaistShare = 0.55f;    // ...and this share of the hair about the waist runs through it...
		constexpr float kWaistScore = 2.1f;     // ...the two multiplied reaching this
		constexpr float kPastWaist = 0.25f;     // ...or a tail starting there, and no more than this many times as much hair going by as ends there
		constexpr float kPairedWaist = 0.5f;    // ...or this share of it, if a tie on the other side of the head is its like
		constexpr float kBesideWaist = 0.7f;    // ...or this share, right beside another
		constexpr float kWaistTakes = 0.15f;    // ties off the head take in this share of the long hair, at least
		constexpr float kMaxWaistHeight = 12.0f;
		constexpr float kPlaitReach = 10.0f;  // a plait hanging this close below ties it too
		// Layers.
		constexpr float kLayerReach = 1.2f;   // a lock's tip this near held hair running on is a layer of it
		constexpr float kShortOfTie = 4.5f;   // hair may end this far short of a tie off the head, or twice that if it runs towards it
		constexpr float kPulledShare = 4.0f;  // a sheet with this many times more held hair than loose is pulled into its tie
		// Hair that is still by itself: clipped short, painted on, or set standing.
		constexpr float kClippedHeight = 1.2f;   // hair this close to the scalp...
		constexpr float kClippedShare = 0.9f;    // ...over this share of its sheet...
		constexpr float kClippedLength = 4.5f;   // ...and this short on average is clipped...
		constexpr float kClippedNape = 3.5f;     // ...as is short hair no further off than this among it
		constexpr float kClippedSheet = 0.05f;   // a sheet with this share of all the hair may be clipped by itself
		constexpr float kSetHair = 0.1f;         // hair clipped or standing is at least this share of a style that has any
		constexpr float kStubbleStreaks = 0.2f;  // painted streaks agreeing less than this show no hair running any way
		constexpr float kStandStraight = 0.8f;   // hair standing off the head is this straight: its chord over its length
		constexpr float kStandShare = 0.4f;      // this much of a sheet's hair standing, all of it is a crest

		// Solids, scraps and pieces of woven hair (KeepOrnaments, HangSolids, AbsorbPatches, BundleHanging).
		constexpr float kMinHairArea = 300.0f;  // surface of a mesh: less is a ribbon, a clip or a feather, not a hairstyle
		constexpr float kMinSolidHair = 4.0f;   // a closed body smaller than this is a clip or a bead
		constexpr float kLocRadius = 0.8f;      // one no thicker than this is a loc, not a braid that takes in hair on its way
		constexpr float kSolidReach = 1.5f;     // a solid mostly this near hanging woven hair hangs on it
		constexpr float kLobeReach = 1.2f;      // tubes meeting this closely follow one another down a braid
		constexpr float kPatchArea = 6.0f;      // loose hair no bigger than this is a scrap
		constexpr float kPatchSize = 5.0f;
		constexpr float kOneBraid = 2.6f;      // hair further than this from the middle of a hanging part, over its lower half, is no one braid
		constexpr float kLongCards = 1.6f;     // nor is one of cards as long as itself, this wide
		constexpr float kHangsClear = 6.0f;    // such hair is loose, not a bun, if its lower half is this far off the scalp
		constexpr float kLongSheet = 0.6f;     // a sheet reaching over this share of a mass of locs is one of them
		constexpr float kFlaredTop = 1.7f;     // a braid's top this many times as wide as its lower half is still the hair drawn into it...
		constexpr float kFlaredWidth = 1.8f;   // ...if this wide at all (units)...
		constexpr float kFlaredHeight = 5.0f;  // ...and this near the scalp: further out a thick braid swings
		constexpr float kBranchLength = 5.0f;  // two parts of a braid this long, joined near the head, swing by themselves
		constexpr float kAdriftReach = 2.5f;   // loose hair that cannot grow from the head is part of the hair growing this near most of it
		constexpr float kKnotRatio = 3.0f;     // a piece shorter than this many of its radii is a knot, and does not swing
		constexpr float kLeadHeight = 4.0f;    // a braid whose top is this far off the scalp hangs from loose hair,
		constexpr float kLeadReach = 2.0f;     // which runs this close to the braid's surface there
		constexpr float kKnotRoll = 0.85f;     // or whose centre line runs less straight than this,
		constexpr float kKnotDrop = 4.0f;      // comes down less than this many of its radii,
		constexpr float kKnotTall = 1.15f;     // and is no taller than this many times its width
		constexpr float kKnotExtent = 9.0f;    // hanging hair no bigger than this may be a bun or a knot
		constexpr float kWoundWay = 0.3f;      // hair whose ways add up to less than this share of them runs round itself, as in a bun
		constexpr float kScrapReach = 2.0f;    // a hanging piece mostly this near one much bigger...
		constexpr double kScrapShare = 0.2;    // ...so that it has less than this share of its area, is part of it
		constexpr double kSameBraid = 2.0;     // tubes whose ends are this close together (summed) are the strands of one braid

		// Strands laid along the locks painted on the cards (FollowPaint).
		constexpr float kPaintRow = 0.4f;        // the paint is read this often along a card guide...
		constexpr float kPaintColumn = 0.25f;    // ...and across the card...
		constexpr float kPaintPast = 3.0f;       // ...this far past the guide's share of it
		constexpr float kPaintBeyond = 8.0f;     // a lock may run on this far past where its guide ends
		constexpr float kPaintSmooth = 1.5f;     // turns shorter than this either way are curls (MeasureCurl), not the way a lock runs
		constexpr int32_t kPaintBeside = 2;      // columns to either side it is smoothed over
		constexpr float kPaintSteepest = 1.2f;   // sideways per unit along
		constexpr float kPaintSpring = 0.2f;     // a strand is drawn back to its own place on the card by this share a unit, where that is painted...
		constexpr float kPaintLoose = 0.05f;     // ...and by this where it is not
		constexpr float kPaintSettle = 2.5f;     // and leaves it over this length from its root
		constexpr float kPaintReach = 0.75f;     // a strand running off the paint turns to paint up to this close, each by its own share of it...
		constexpr float kPaintTurn = 0.6f;       // ...by this much a unit...
		constexpr float kPaintGap = 0.4f;        // ...and ends where it finds none for this long
		constexpr float kPaintEnds = 0.6f;       // ...once it is this share of its length along
		constexpr float kPaintTipDepth = 0.12f;  // of the depth a lock has at its root, left at its tip
		constexpr float kPaintDeep = 0.35f;      // it keeps it all over this share of its length
		constexpr float kPaintOverlap = 0.45f;   // strands spread this far into the lock beside theirs, so no gap shows between
		constexpr float kPaintLift = 1.5f;       // a strand further off its card than this is not laid along it

		// Sheets lying flat on the head (HoldFlat).
		constexpr float kFlatHeight = 1.0f;       // units off the innermost hair there...
		constexpr float kFlatShare = 0.85f;       // ...at most, over this much of the painted sheet
		constexpr float kFlatHighest = 4.0f;      // units off the fitted scalp: further out hair hangs, whatever is under it
		constexpr float kFlatLowest = -0.7f;      // sine of the angle up from the skull's centre, at the jaw: hair below it hangs
		constexpr uint32_t kFlatAzimuths = 48;    // directions round the head...
		constexpr uint32_t kFlatElevations = 24;  // ...and up it, the innermost hair is known in

		// Waves and curls painted on the cards (MeasureCurl).
		constexpr float kCurlStep = 0.1f;              // the painted direction is read this often along a card guide
		constexpr int kCurlTrend = 30;                 // steps to either side whose mean direction is the lock's own, not its curl
		constexpr int kCurlLags = 80;                  // the longest wave looked for, in steps
		constexpr uint32_t kCurlMinSteps = 25;         // a guide shorter than this shows no wave
		constexpr float kCurlMinSwing = 0.3f;          // sine of the angle painted hair swings through (rms) to be wavy...
		constexpr float kCurlMinShare = 0.2f;          // ...over this share of the hair
		constexpr float kCurlMinHair = 50.0f;          // summed length of card guides to tell by
		constexpr float kCurlMinLength = 1.1f;         // a shorter period is the weave of a painted braid
		constexpr float kCurlFade = 0.12f;             // paint swinging no more than this is straight
		constexpr float kCurlRegularity = 0.18f;       // paint is this unlike itself half a wave on, against its swing...
		constexpr float kCurlLongRegularity = 0.085f;  // ...and this much more per unit its waves are longer than 2.2
		constexpr float kCurlApart = 0.5f;             // paint this far across a card...
		constexpr float kCrimpShared = 0.58f;          // ...swinging this much alike is a crimp, else coils...
		constexpr float kCrimpRegularity = 0.5f;       // ...helped by this share of how regularly it repeats...
		constexpr float kCoilSwing = 0.6f;             // ...unless it swings further than any crimp
		constexpr float kCoilMaxLength = 3.5f;         // longer than this, each going its own way, are locks laid over one another
		constexpr uint32_t kCurlMap = 64;              // cells across the texture
		constexpr float kCoilSpacing = 3.0f;           // coiled locks lie this many curl radii apart...
		constexpr float kWaveReach = 2.0f;             // crimped strands this close, halfway down, wave in step...
		constexpr float kWaveSpread = 0.12f;           // ...but for this share of the difference two clumps' waves may have
		constexpr float kCoilPull = 0.5f;              // ...their strands drawn this far together

		struct Triangle
		{
			std::array<uint32_t, 3> v{};                    // source vertex indices
			std::array<uint32_t, 3> w{};                    // welded vertex ids
			std::array<int32_t, 3> neighbor{ -1, -1, -1 };  // across edge i = (v[i], v[i+1])
			Vec3 normal;
			Vec3 flow;
			Vec3 dPdu;  // surface change per unit of U, and of V
			Vec3 dPdv;
			float area = 0.0f;
			uint64_t positionKey = 0;  // the same for a triangle and its back face
			int32_t component = -1;
			int32_t sameAs = -1;   // an earlier triangle on the same welded vertices (dropped as its copy)
			float streaks = 1.0f;  // how clearly the painted strands its UV island samples run one way (PaintedAxes coherence)
			bool fromFlowMap = false;
			bool preserve = false;    // solid or unmappable island, retains its original skin
			bool strandTube = false;  // preserved, but hair: a braid or a loc built as a tube
			bool filler = false;      // of a volume beneath the cards that fills out loose hair
			bool ornament = false;    // preserved, and no hair at all (KeepOrnaments)
			bool valid = false;       // converted: flow, tracing, strands
		};

		/** A braid, twist, tie or bun: woven hair that stays cards, swinging on a chain when it hangs free. */
		struct WovenPiece
		{
			std::vector<uint32_t> tris;
			// Found without choices, the triangles of it chosen as something else: no longer its
			// own, but still where it lies (its chain runs through them, hair ending there is gathered).
			std::vector<uint32_t> chosenAway;
			Region region = Region::Cards;  // Cards or Chain
			int32_t chain = -1;
			int32_t line = -1;      // its centre line in lines when it hangs as a braid, chain or not (all of it chosen away)
			bool forced = false;    // chosen by hand
			bool bundle = false;    // locks hanging side by side, sharing a chain
			bool gathered = false;  // lies flat on the head, drawn to where it is tied or woven
		};

		struct TraceSample
		{
			Vec3 position;
			uint32_t tri;
			float length;
		};

		/** One point of a card guide's path: on a card triangle, or (scalp connections) off it, taking that triangle's attributes. */
		struct PathSample
		{
			Vec3 position;
			uint32_t tri;
			float s;  // arclength from the path's start
		};

		/** A streamline traced along the cards, later extended to start on the scalp. Strands grow round it as a clump. */
		struct CardGuide
		{
			std::vector<PathSample> path;
			float coverage = 1.0f;  // mean texture alpha along the card part
			int32_t component = -1;
			GuideKind kind = GuideKind::Free;
			int32_t ancestor = -1;  // the rooted guide whose scalp root it shares
			int32_t tie = -1;       // Tied: the tie it grows from
		};

		/** @brief Blends a_share of another skin (bones, weights) into one, keeping the four strongest bones. */
		void MixSkin(std::array<uint16_t, 4>& io_bones, std::array<float, 4>& io_weights, const std::array<uint16_t, 4>& a_bones, const std::array<float, 4>& a_weights, float a_share)
		{
			std::array<std::pair<uint16_t, float>, 8> mixed{};
			size_t count = 0;
			const auto add = [&](uint16_t a_bone, float a_weight) {
				if (!(a_weight > 0.0f))
					return;
				const auto it = std::find_if(mixed.begin(), mixed.begin() + count, [&](const auto& a_e) { return a_e.first == a_bone; });
				if (it != mixed.begin() + count)
					it->second += a_weight;
				else
					mixed[count++] = { a_bone, a_weight };
			};
			for (size_t k = 0; k < 4; ++k) {
				add(io_bones[k], io_weights[k] * (1.0f - a_share));
				add(a_bones[k], a_weights[k] * a_share);
			}
			if (count == 0)
				return;
			std::sort(mixed.begin(), mixed.begin() + count, [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
			count = std::min<size_t>(count, 4);
			float total = 0.0f;
			for (size_t k = 0; k < count; ++k)
				total += mixed[k].second;
			for (size_t k = 0; k < 4; ++k) {
				io_bones[k] = k < count ? mixed[k].first : 0;
				io_weights[k] = k < count ? mixed[k].second / total : 0.0f;
			}
		}

		/** A direction carried from one tangent to the next without twist (the shortest turn). */
		Vec3 Turned(const Vec3& a_v, const Vec3& a_from, const Vec3& a_to)
		{
			const Vec3 axis = a_from.Cross(a_to);
			const float c = a_from.Dot(a_to);
			if (c < -0.9999f)
				return a_v;
			return a_v * c + axis.Cross(a_v) + axis * (axis.Dot(a_v) / (1.0f + c));
		}

		struct PointAttributes
		{
			Vec2 uv;
			Vec3 normal;
			std::array<uint16_t, 4> bones{};
			std::array<float, 4> weights{};
		};

		Vec3 Barycentric(const Vec3& a_p, const Vec3& a_a, const Vec3& a_b, const Vec3& a_c)
		{
			const Vec3 v0 = a_b - a_a, v1 = a_c - a_a, v2 = a_p - a_a;
			const float d00 = v0.Dot(v0), d01 = v0.Dot(v1), d11 = v1.Dot(v1);
			const float d20 = v2.Dot(v0), d21 = v2.Dot(v1);
			const float denom = d00 * d11 - d01 * d01;
			if (std::abs(denom) < 1e-12f)
				return { 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f };
			const float v = (d11 * d20 - d01 * d21) / denom;
			const float w = (d00 * d21 - d01 * d20) / denom;
			return { 1.0f - v - w, v, w };
		}

		Vec3 ClampBarycentric(Vec3 a_b)
		{
			a_b.x = std::max(a_b.x, 0.0f);
			a_b.y = std::max(a_b.y, 0.0f);
			a_b.z = std::max(a_b.z, 0.0f);
			const float sum = a_b.x + a_b.y + a_b.z;
			return sum > 1e-6f ? a_b / sum : Vec3{ 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f };
		}

		uint32_t Mix(uint32_t a_x)
		{
			a_x ^= a_x >> 16;
			a_x *= 0x7FEB352Du;
			a_x ^= a_x >> 15;
			a_x *= 0x846CA68Bu;
			a_x ^= a_x >> 16;
			return a_x;
		}

		float Hash01(uint32_t a_x) { return (Mix(a_x) >> 8) * (1.0f / 16777216.0f); }

		/**
		 * Uniform numbers in [0, 1) drawn for one thing (a triangle, a root edge, a card guide) from
		 * its own key, not from a stream shared by the whole mesh: a region chosen elsewhere, which
		 * changes how many numbers other things draw, does not change these.
		 */
		class KeyedRandom
		{
		public:
			KeyedRandom(uint32_t a_stream, uint32_t a_key, uint32_t a_seed) :
				state(Mix(Mix(a_key ^ Mix(a_stream * 0x9E3779B9u)) ^ a_seed)) {}
			float operator()()
			{
				state = Mix(state + 0x9E3779B9u);
				return (state >> 8) * (1.0f / 16777216.0f);
			}

		private:
			uint32_t state;
		};

		float Smoothstep(float a_x)
		{
			a_x = std::clamp(a_x, 0.0f, 1.0f);
			return a_x * a_x * (3.0f - 2.0f * a_x);
		}

		uint64_t CellKey(int32_t a_x, int32_t a_y, int32_t a_z)
		{
			return (static_cast<uint64_t>(a_x) & 0x1FFFFF) | ((static_cast<uint64_t>(a_y) & 0x1FFFFF) << 21) | ((static_cast<uint64_t>(a_z) & 0x1FFFFF) << 42);
		}

		/** Points in a hashed grid, for neighbourhood queries. */
		template <class T>
		class PointGrid
		{
		public:
			explicit PointGrid(float a_cell) :
				cell(a_cell) {}

			void Insert(const Vec3& a_p, const T& a_value)
			{
				if (2 * (entries.size() + 1) > slots.size())
					Grow();
				const uint64_t key = CellKey(Coord(a_p.x), Coord(a_p.y), Coord(a_p.z));
				uint32_t& slot = slots[Find(key)];
				if (slot == kEmpty) {
					slot = static_cast<uint32_t>(entries.size());
					entries.push_back({ key, {} });
				}
				entries[slot].values.push_back(a_value);
			}

			/** @brief Calls a_f(value) for every entry in the cells within a_radius of a_p. */
			template <class F>
			void Query(const Vec3& a_p, float a_radius, F&& a_f) const
			{
				if (entries.empty())
					return;
				const int32_t x1 = Coord(a_p.x + a_radius), y1 = Coord(a_p.y + a_radius), z1 = Coord(a_p.z + a_radius);
				for (int32_t z = Coord(a_p.z - a_radius); z <= z1; ++z)
					for (int32_t y = Coord(a_p.y - a_radius); y <= y1; ++y)
						for (int32_t x = Coord(a_p.x - a_radius); x <= x1; ++x)
							if (const uint32_t slot = slots[Find(CellKey(x, y, z))]; slot != kEmpty)
								for (const T& value : entries[slot].values)
									a_f(value);
			}

			/** @brief True if a_test(value) holds for any entry in the cells within a_radius of a_p. */
			template <class F>
			bool Any(const Vec3& a_p, float a_radius, F&& a_test) const
			{
				if (entries.empty())
					return false;
				const int32_t x1 = Coord(a_p.x + a_radius), y1 = Coord(a_p.y + a_radius), z1 = Coord(a_p.z + a_radius);
				for (int32_t z = Coord(a_p.z - a_radius); z <= z1; ++z)
					for (int32_t y = Coord(a_p.y - a_radius); y <= y1; ++y)
						for (int32_t x = Coord(a_p.x - a_radius); x <= x1; ++x)
							if (const uint32_t slot = slots[Find(CellKey(x, y, z))]; slot != kEmpty)
								if (std::ranges::any_of(entries[slot].values, a_test))
									return true;
				return false;
			}

		private:
			int32_t Coord(float a_v) const { return static_cast<int32_t>(std::floor(a_v / cell)); }
			/** @brief The slot holding a_key, or the empty one it would take. */
			size_t Find(uint64_t a_key) const
			{
				size_t slot = static_cast<size_t>((a_key * 0x9E3779B97F4A7C15ull) >> 32) & (slots.size() - 1);
				while (slots[slot] != kEmpty && entries[slots[slot]].key != a_key)
					slot = (slot + 1) & (slots.size() - 1);
				return slot;
			}
			void Grow()
			{
				slots.assign(std::max<size_t>(2 * slots.size(), 64), kEmpty);
				for (uint32_t i = 0; i < entries.size(); ++i)
					slots[Find(entries[i].key)] = i;
			}

			struct Cell
			{
				uint64_t key;
				std::vector<T> values;
			};
			static constexpr uint32_t kEmpty = UINT32_MAX;
			float cell;
			std::vector<Cell> entries;
			std::vector<uint32_t> slots;  // open addressing into entries, a power of two and at most half full
		};

		/** @brief True if a point of a_grid lies within a_radius of a_p. */
		bool Near(const PointGrid<Vec3>& a_grid, const Vec3& a_p, float a_radius)
		{
			return a_grid.Any(a_p, a_radius, [&](const Vec3& a_q) { return (a_q - a_p).LengthSquared() <= a_radius * a_radius; });
		}

		/** Eigenvalues (largest first) and unit eigenvectors of a symmetric 3x3 matrix, by Jacobi rotations. */
		void SymmetricEigen(std::array<std::array<double, 3>, 3> a_m, std::array<double, 3>& o_values, std::array<Vec3, 3>& o_vectors)
		{
			std::array<std::array<double, 3>, 3> v{ { { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 }, { 0.0, 0.0, 1.0 } } };
			for (int sweep = 0; sweep < 32; ++sweep) {
				if (std::abs(a_m[0][1]) + std::abs(a_m[0][2]) + std::abs(a_m[1][2]) < 1e-14)
					break;
				for (int p = 0; p < 2; ++p) {
					for (int q = p + 1; q < 3; ++q) {
						if (std::abs(a_m[p][q]) < 1e-18)
							continue;
						// Numerical Recipes' rotation: A' = J^T A J zeroes A'[p][q].
						const double theta = (a_m[q][q] - a_m[p][p]) / (2.0 * a_m[p][q]);
						const double t = (theta >= 0.0 ? 1.0 : -1.0) / (std::abs(theta) + std::sqrt(theta * theta + 1.0));
						const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
						for (int k = 0; k < 3; ++k) {
							const double kp = a_m[k][p], kq = a_m[k][q];
							a_m[k][p] = c * kp - s * kq;
							a_m[k][q] = s * kp + c * kq;
						}
						for (int k = 0; k < 3; ++k) {
							const double pk = a_m[p][k], qk = a_m[q][k];
							a_m[p][k] = c * pk - s * qk;
							a_m[q][k] = s * pk + c * qk;
						}
						for (int k = 0; k < 3; ++k) {
							const double kp = v[k][p], kq = v[k][q];
							v[k][p] = c * kp - s * kq;
							v[k][q] = s * kp + c * kq;
						}
					}
				}
			}
			std::array<int, 3> order{ 0, 1, 2 };
			std::ranges::sort(order, [&](int a, int b) { return a_m[a][a] > a_m[b][b]; });
			for (int i = 0; i < 3; ++i) {
				const int k = order[i];
				o_values[i] = a_m[k][k];
				o_vectors[i] = Vec3(static_cast<float>(v[0][k]), static_cast<float>(v[1][k]), static_cast<float>(v[2][k])).Normalized();
			}
		}

		/** True where hair hangs free of the head: well off the scalp, or below the skull (down the neck and back). */
		bool Hangs(const Scalp& a_scalp, const Vec3& a_p)
		{
			if (a_scalp.Height(a_p) >= kHangingHeight)
				return true;
			const Vec3 d = a_p - a_scalp.centre;
			const float length = d.Length();
			return length > 1e-6f && d.z / length < kBelowHead;
		}

		/** Union-find over indices. */
		class DisjointSets
		{
		public:
			explicit DisjointSets(size_t a_count) :
				parent(a_count)
			{
				std::iota(parent.begin(), parent.end(), 0u);
			}
			uint32_t Find(uint32_t a_x)
			{
				while (parent[a_x] != a_x)
					a_x = parent[a_x] = parent[parent[a_x]];
				return a_x;
			}
			void Unite(uint32_t a_a, uint32_t a_b) { parent[Find(a_a)] = Find(a_b); }

		private:
			std::vector<uint32_t> parent;
		};

		/** Solves a small dense linear system in place (Gaussian elimination, partial pivoting). */
		template <int N>
		bool Solve(std::array<std::array<double, N + 1>, N>& a_m, std::array<double, N>& o_x)
		{
			for (int c = 0; c < N; ++c) {
				int pivot = c;
				for (int r = c + 1; r < N; ++r)
					if (std::abs(a_m[r][c]) > std::abs(a_m[pivot][c]))
						pivot = r;
				if (std::abs(a_m[pivot][c]) < 1e-12)
					return false;
				std::swap(a_m[c], a_m[pivot]);
				for (int r = 0; r < N; ++r) {
					if (r == c)
						continue;
					const double f = a_m[r][c] / a_m[c][c];
					for (int k = c; k <= N; ++k)
						a_m[r][k] -= f * a_m[c][k];
				}
			}
			for (int r = 0; r < N; ++r)
				o_x[r] = a_m[r][N] / a_m[r][r];
			return true;
		}

		class Generator
		{
		public:
			Generator(const CardMesh& a_mesh, const Settings& a_settings) :
				mesh(a_mesh), settings(a_settings), rng(a_settings.seed * 0x9E3779B9u + static_cast<uint32_t>(a_mesh.positions.size())),
				useCoverage(!a_mesh.coverage.Empty() && a_settings.coverageThreshold > 0.0f),
				// Trace at least two source paths per groom pitch before reducing
				// them to guides. A wide clump can span several distinct locks.
				spacing(std::clamp(std::min(a_settings.clumpSize, 0.5f * a_settings.groom.guideSpacing), kMinGuideSpacing, kMaxGuideSpacing))
			{}

			bool Run(Result& o_result, std::string& o_error);

		private:
			// Card analysis.
			void Weld();
			void BuildTriangles();
			void ProtectGeometry();
			void BuildAdjacency();
			void BuildComponents();
			void DropBackFaces();
			int32_t FindHeadBone() const;
			Vec3 FindHeadCentre() const;
			/**
			 * With FlowAxis::Auto, sets each triangle's root-to-tip flow: from the flow map where
			 * it has a direction, elsewhere from the part of the texture each card samples. Returns
			 * the share of the card area the flow map set.
			 */
			float ChooseFlow();
			/**
			 * @brief Turns the cards whose flow ChooseFlow set from tip to root. Traces streamlines over every sheet
			 * and weighs, for each, which end grows from the head: hair starts on the skin at the hairline and
			 * ends in the open, hair beside it runs the same way. Each sheet then turns as one.
			 * Returns whether any did.
			 */
			bool OrientHair(const Scalp& a_scalp);
			/** @brief How round a closed sleeve of triangles is across: 1 for a tube, near 0 for a flat ribbon. */
			float Roundness(const std::vector<uint32_t>& a_tris, float& o_length) const;
			void BuildVertexFields();

			template <class F>
			void ForEachProbe(const Triangle& a_tri, F&& a_f) const;
			Vec3 SurfaceDirection(const Triangle& a_tri, const Vec2& a_uv) const;
			Vec3 FlowAt(const Triangle& a_tri, const Vec3& a_bary) const;
			Vec3 Position(uint32_t a_vertex) const { return mesh.positions[a_vertex]; }

			/**
			 * Follows the flow (sign +1) or against it (-1) from a point on a triangle. Calls
			 * a_onSample(position, triangle, length) at the start, after every step and at the
			 * end. Returns the length travelled; o_end* receive where it stopped. a_way: the way it
			 * runs already, for a trace going on from one that ended.
			 */
			template <class F>
			float Trace(uint32_t a_tri, Vec3 a_pos, float a_sign, float a_maxLength, F&& a_onSample, uint32_t* o_endTri = nullptr, Vec3* o_endPos = nullptr, const Vec3& a_way = {}) const;

			// Card guides.
			void SeedRoots();
			/**
			 * @brief Traces card guides through the triangles SeedRoots missed.
			 * a_fans also keeps the way up to a point hair fans out from, where the way down from it misses
			 * a triangle: hair must grow there, but to StudyStyle hair running up to a crown would look tied.
			 */
			void SeedFill(bool a_fans);
			void SeedArea(const Scalp& a_scalp);
			/**
			 * Traces a card guide from a point and keeps it if long enough. With a coverage mask
			 * the guide is cut to the painted part of its streamline; a_findCoverage lets that part
			 * start downstream of the seed (roots on a transparent card edge), otherwise the seed
			 * itself must be painted. a_through traces upstream too and keeps the whole path through
			 * the point, not only the part below it: for hair that no guide from a root reaches.
			 */
			bool TryAddGuide(uint32_t a_tri, const Vec3& a_pos, float a_maxLength, bool a_countVisits, bool a_findCoverage, bool a_through = false);
			float Coverage(uint32_t a_tri, const Vec3& a_pos) const;
			/**
			 * @brief How far the painted card reaches from a_pos (on a_tri) along a_dir, over the surface, up to a_max.
			 * o_open, if given, says whether the walk ended at an open edge of the card or where its paint ends (not at a
			 * fold, a triangle not converted, or a_max): where hair beside it may fill the gap.
			 */
			float CardExtent(uint32_t a_tri, Vec3 a_pos, const Vec3& a_dir, float a_max, bool* o_open = nullptr) const;
			/**
			 * @brief Walks straight over the surface from a_pos (on a_tri) along a_dir, up to a_max, and returns how far it came.
			 * Calls a_onStep(tri, position) every a_step until it returns false; o_open: whether it stopped there or at an open edge.
			 */
			template <class F>
			float WalkSurface(uint32_t a_tri, Vec3 a_pos, const Vec3& a_dir, float a_max, float a_step, F&& a_onStep, bool* o_open = nullptr) const;
			bool Covered(uint32_t a_tri, const Vec3& a_pos) const { return !useCoverage || Coverage(a_tri, a_pos) >= settings.coverageThreshold; }
			bool HasCoverage(uint32_t a_tri) const;

			/**
			 * Drops card guides that run alongside a longer one on the same sheet, within half a spacing, for most of
			 * their length: fill streamlines between two root guides, fragments starting on a
			 * card's side edge. Each kept guide then stands for `spacing` of card width.
			 */
			void PruneRedundant(Stats& o_stats);

			// The scalp, and binding card guides to it.
			void FitScalp(Scalp& o_scalp) const;
			/** @brief Keeps small sheets whose paint is no hair (flowers, clips, beads) as they are: they grow no strands. */
			std::vector<uint8_t> FindTrimmings(size_t a_sheets) const;
			void KeepOrnaments(const Scalp& a_scalp);
			/** @brief Parts hair draped over the head, hanging down both sides of it, where it lies on top: it grows from there both ways. */
			void PartDraped(const Scalp& a_scalp);
			void BindToScalp(const Scalp& a_scalp, Stats& o_stats);
			/**
			 * Before binding: card guides ending at woven hair on the head (or at a chain's root) are
			 * gathered into it, and floating guides starting at woven hair grow from it (a braid's tuft).
			 * Short ones stay in io_floating, to carry on longer hair if they can: with a_short, after that,
			 * only the floating guides left are bound, short or not.
			 */
			void BindToWoven(const Scalp& a_scalp, std::vector<uint32_t>& io_floating, bool a_short);
			/**
			 * Finds ponytail ties: a floating card guide that bound hair from across the scalp ends
			 * at, close to the scalp. That hair is gathered into the tie and stays cards; the tail
			 * grows strands from the tie.
			 */
			void FindTies(const Scalp& a_scalp);
			/**
			 * Card guides with an end within reach of an attach point (Settings::attachPoints) grow
			 * from it, by that end: Tied, their path reversed if need be and starting at the point.
			 * o_pointOf gets each guide's point, -1 for none.
			 */
			void AttachGuides(std::vector<int32_t>& o_pointOf);
			/** @brief A tie for each attach point that has hair, holding that hair. */
			void TieAttached(const std::vector<int32_t>& a_pointOf);
			/** @brief True if most of a card guide's own path lies over triangles chosen as Strands: it is never gathered. */
			bool ChosenAsStrands(uint32_t a_guide) const;

			// Hair that is not loose.
			/** @brief Each triangle's region as chosen by hand: Settings::triangleRegions, excludeUV, chainUV. */
			void ResolveChoices();
			/**
			 * Finds woven hair: braids and twists built as tubes or as stacked lobes, ties and bands,
			 * buns, and the triangles chosen by hand. Each connected piece of it stays cards, on a
			 * chain when it hangs free of the scalp. Its triangles take no further part in the
			 * conversion (no flow tracing, no strands).
			 */
			void FindWoven(const Scalp& a_scalp);
			/**
			 * @brief How each triangle's hair is worn (worn): loose, held on the head, or woven; and where it is gathered (gathers).
			 * Traces streamlines over every sheet and labels each by its shape, how it ends and what crosses it, then
			 * smooths the labels over the hair that touches, so a braid or a cap is one thing from end to end.
			 * a_wovenTri marks the triangles FindWoven has already recognised by their shape.
			 */
			void StudyStyle(const Scalp& a_scalp, const std::vector<uint8_t>& a_wovenTri);
			/** @brief Splits triangles into sets in contact with one another. */
			std::vector<std::vector<uint32_t>> Connected(const std::vector<uint32_t>& a_tris) const;
			/**
			 * @brief Distance from the scalp through a piece, for each of its triangles (FLT_MAX where nothing joins it to the start).
			 * o_links gets each triangle's neighbours along the piece, as indices into a_tris.
			 */
			std::vector<float> DistanceAlong(const std::vector<uint32_t>& a_tris, std::vector<std::vector<uint32_t>>& o_links, uint32_t& o_root, const PointGrid<Vec3>* a_top = nullptr) const;
			/**
			 * @brief The parts of a hanging piece that swing by themselves: two braids meeting at the nape, locks side by side.
			 * What joins them near the head is added to io_onHead.
			 */
			std::vector<std::vector<uint32_t>> Branches(std::vector<uint32_t> a_tris, const PointGrid<Vec3>& a_still, std::vector<uint32_t>& io_onHead) const;
			bool IsWide(const std::vector<uint32_t>& a_tris, const PointGrid<Vec3>& a_still) const;
			std::vector<std::vector<uint32_t>> LongSheets(const std::vector<uint32_t>& a_tris) const;
			/** @brief Closed bodies hanging free (locs, solid braids), and what hangs on woven hair (bands, beads), are woven. */
			void HangSolids();
			/** @brief Gives scraps of loose hair lying in held or woven hair to it, and held hair hanging on a braid to the braid. */
			void AbsorbPatches();
			/** @brief Lets go of held hair that hangs clear of the head and of the hair kept on it, and of held scraps of loose sheets that hang. */
			void ReleaseAdrift();
			/** @brief Holds the loose sheets lying flat on the head from end to end (Settings::keepFlat). */
			void HoldFlat(const std::vector<std::vector<uint32_t>>& a_sheets, const Scalp& a_scalp);
			/** @brief Whether much of a piece hangs, and well below the head: longer than any bun. */
			bool HangsLow(const std::vector<uint32_t>& a_tris) const;
			/** @brief Joins the hanging pieces nearest one another until each can have a chain. */
			void BundleHanging(std::vector<WovenPiece>& io_pieces) const;
			/** @brief How far the paint fades out past the end of a streamline, 0 (cut off square) to 1; a_sign: along its flow, or against it. */
			float PaintFade(const PathSample& a_end, float a_sign) const;
			/** @brief What hair no chain can run through is: worn on the head, a knot, or loose cards wider than any braid. */
			enum class Chainless : uint8_t
			{
				Worn,
				Knot,
				Loose,
			};
			/** @brief A hanging piece's centre line as a chain; false if it cannot swing as one, o_chainless then says what it is. */
			bool BuildChain(const WovenPiece& a_piece, const Scalp& a_scalp, ChainCurve& o_chain, Chainless& o_chainless) const;
			/** @brief Arclength from a chain's root to its point nearest a_p; o_length is the chain's length, o_pinned its pinned part's. */
			float ChainPosition(const ChainCurve& a_chain, const Vec3& a_p, float& o_length, float& o_pinned) const;
			/** @brief The bones (chain joints, by bone number) and weights a point hanging from a chain follows. */
			void ChainSkin(uint32_t a_chain, const Vec3& a_p, std::array<uint16_t, 4>& o_bones, std::array<float, 4>& o_weights) const;
			/** @brief Blends a ChainSkin result for mesh vertex a_vertex into its own skin (a_chainShare of the chain kept), its own skin standing in for the pinned joints. */
			void SeamSkin(const ChainCurve& a_chain, uint32_t a_vertex, float a_chainShare, std::array<uint16_t, 4>& io_bones, std::array<float, 4>& io_weights) const;
			/** @brief Each mesh triangle's region, from the woven pieces and the card guides as bound. */
			void LabelTriangles(Result& o_result);
			/** @brief The triangles kept as cards, as a mesh to draw. */
			void BuildCards(Result& o_result) const;
			/**
			 * @brief Settings::carryCards: each hanging braid becomes one simulated strand down its middle, with the
			 * hair growing from its end, so braids and loose hair move by one simulation. Strands grown from braids go.
			 */
			void RopeChains(Result& io_result) const;
			/** @brief Settings::carryCards: the whole hair as finely divided cards, each vertex told which strands move it. */
			void CarryCards(Result& io_result) const;
			uint16_t DominantBone(uint32_t a_tri) const;
			bool IsWoven(uint32_t a_tri) const { return a_tri < wovenOf.size() && wovenOf[a_tri] >= 0; }
			Vec3 InitialTangent(const CardGuide& a_guide) const;
			void Recompute(std::vector<PathSample>& io_path) const;

			// Strands.
			PointAttributes Attributes(uint32_t a_tri, const Vec3& a_pos) const;
			Vec3 LiftNormal(uint32_t a_tri, const Vec3& a_pos) const;
			/** @brief The point count every strand gets: enough for all but the longest. 0 if no card guide grows hair. */
			uint32_t PointCount() const;
			/** @brief Whether a path sample lies on its triangle (not joined to the scalp, or carried on past the cards). */
			bool OnCard(const PathSample& a_sample) const;
			/** @brief The frames along every guide that grows hair, and how far its share of the card reaches either side of it. */
			void MeasureCards(bool a_area);
			/** @brief A card guide's own number, from where it starts on the cards: its random numbers do not depend on the other guides. */
			uint32_t GuideKey(uint32_t a_guide) const;
			/** @brief Strands grown round card guides as clumps: tied hair (a tail, a tuft), and with area seeding every strand. */
			void BuildStrands(const Scalp& a_scalp, Result& o_result);
			/** @brief Strands round card guides, a_counts of them per guide, spread over its share of the card. */
			void GrowClumps(const Scalp& a_scalp, const std::vector<uint32_t>& a_counts, Result& o_result);
			/** @brief Strands round the card guides whose cards the hair grown so far leaves bare. */
			void FillCards(const Scalp& a_scalp, Result& o_result);
			/** @brief Hair rooted on the scalp: guides made from its card guides (MakeGuides), the hair grown from them as one field (Grower). */
			void GrowFromGuides(const Scalp& a_scalp, Result& o_result);
			/** @brief Points over the painted triangles converted to strands, about kCardHairStep apart (CardHair). */
			std::vector<Vec3> CardHairPoints(Region a_region = Region::Strands) const;
			void Shuffle(Result& o_result);
			/** @brief The hair painted either side of a card guide, on rows along it and on past its end. */
			struct PaintMap
			{
				struct Cell
				{
					Vec3 position;
					Vec2 uv;
					float slope = 0.0f;   // sideways (towards +across) per unit along, as painted...
					float weight = 0.0f;  // ...and how clearly
					float alpha = 0.0f;
				};
				struct Row
				{
					Vec3 position, tangent, across;
					bool onCard = false;
					int32_t left = 0, right = 0;  // columns to either side
					size_t first = 0;             // its leftmost cell
				};
				std::vector<Row> rows;
				std::vector<Cell> cells;
				float guideEnd = 0.0f;  // where the card guide ends, in rows
				bool made = false;

				/** @brief The paint at a place across a row; its edge's past the edge. */
				Cell At(uint32_t a_row, float a_across) const;
			};
			void MakePaintMap(const PaintedAxes& a_painted, uint32_t a_guide, PaintMap& o_map) const;
			/**
			 * @brief Lays the strands from a_first on along the locks painted on their cards: they gather, part and curve
			 * as the paint does, and end where it ends, so a lock tapers to its painted tip.
			 */
			void FollowPaint(uint32_t a_first, Result& o_result);
			/**
			 * @brief Reads the waves and curls painted on the cards: how far and how often the painted
			 * strands swing to either side of the card guides, and how much of it each strand shows.
			 */
			void MeasureCurl(Result& o_result) const;
			/**
			 * @brief Gathers coiled strands into the locks they curl in: neighbours drawn together away
			 * from their roots, and sharing one clump, whose curl is theirs.
			 */
			void GatherCoils(Result& o_result) const;
			/** @brief Sets crimped strands in step with those beside them, so that waves run across the hair as painted. */
			void AlignWaves(Result& o_result) const;
			/** @brief The Strand::curlShift that sets a strand in step with another, where its middle lies beside it. */
			static float CurlShift(const Result& a_result, uint32_t a_strand, uint32_t a_other);
			/** @brief Picks the simulated guide strands (a prefix of the shuffled list) and the guide each strand follows. */
			void AssignGuides(Result& o_result) const;
			/** @brief Fits the head collider: a sphere round the skull centre, just inside the strands. */
			void HoldHair(Result& o_result) const;
			/** @brief Finds for each braid that begins off the head the strand it grows out of (leads). */
			void FindLeads(const Result& a_result);
			/** @brief Rounds off what sharp reversals strands have left: on the inside of a curl tighter than its lock is wide. */
			void Unfold(Result& o_result) const;
			void FitHeadCollider(Result& o_result) const;

			const CardMesh& mesh;
			const Settings& settings;
			std::mt19937 rng;
			const bool useCoverage;
			const float spacing;

			std::vector<uint32_t> weldId;      // per source vertex
			std::vector<uint32_t> positionId;  // per source vertex, ignoring normals
			uint32_t weldedCount = 0;
			std::vector<Triangle> tris;
			std::vector<Vec3> weldedFlow;
			std::vector<Vec3> weldedNormal;   // geometric, area weighted
			std::vector<Vec3> shadingNormal;  // per source vertex: authored, else geometric
			Vec3 headCentre;
			float step = 0.5f;

			std::vector<uint16_t> visits;      // card guides through each triangle
			std::vector<uint32_t> visitStamp;  // last guide counted per triangle
			std::vector<uint32_t> islandOf;    // per triangle: the UV island it belongs to (ChooseFlow)
			uint32_t currentStamp = 0;
			std::vector<uint32_t> crossed;
			std::vector<TraceSample> samples;          // the last traced streamline
			mutable std::vector<uint32_t> traceStamp;  // last trace that entered each triangle
			mutable uint32_t traceId = 0;

			enum class Worn : uint8_t
			{
				Loose,
				Gathered,
				Woven
			};
			struct Gather
			{
				Vec3 centre;
				float radius = 0.0f, weight = 0.0f, spread = 0.0f;
				uint32_t fringe = 0;  // arriving from over the face
				uint32_t arriving = 0, byTip = 0, leaving = 0, knot = 0, tails = 0, wide = 0, wideTips = 0;
				float tailSpread = 0.0f, tailRise = 0.0f;
				float reach = 0.0f;  // how far apart the hair arriving by its tips comes from
				bool waist = false;  // off the head: hair narrows to it
			};
			std::vector<Worn> worn;
			std::vector<Gather> gathers;

			std::vector<CardGuide> guides;
			uint32_t guideBudget = Limits::kMaxCardGuides;

			// Hair that is not loose.
			std::vector<RegionChoice> choice;  // per triangle
			std::vector<Vec3> triCentre;
			std::vector<float> triHeight;  // above the scalp
			std::vector<bool> triHangs;    // hangs free of the head (Hangs)
			std::vector<int32_t> wovenOf;  // per triangle: its woven piece, -1 for none
			std::vector<WovenPiece> woven;
			std::vector<ChainCurve> chains;
			/** @brief The loose strand a braid hangs from, up to a_point: with the braid's line it is one strand from the scalp. */
			struct Lead
			{
				uint32_t strand = Strand::kNone, point = 0;
				uint32_t joint = 0;  // the braid's line is its own from here on
			};
			std::vector<Lead> leads;        // per chain
			std::vector<ChainCurve> lines;  // hanging pieces' centre lines: every chain's, and those of pieces chosen away
			std::vector<Tie> ties;
			uint32_t chainBoneBase = 0;
			struct Frame
			{
				Vec3 tangent, lift, across;
			};
			std::vector<std::vector<Frame>> frames;         // per card guide, per path sample (MeasureCards)
			std::vector<PaintMap> paintMaps;                // per card guide, made when first needed (FollowPaint)
			std::vector<std::vector<float>> extents;        // per card guide, two per path sample: its share of the card towards -across and +across
			std::vector<std::vector<PathSample>> ownPaths;  // each card guide's own path, before binding extends it
			std::vector<Region> regionOf;                   // per triangle (LabelTriangles)
			std::vector<int32_t> chainOf;
		};

		void Generator::Weld()
		{
			const auto count = static_cast<uint32_t>(mesh.positions.size());
			weldId.resize(count);
			positionId.resize(count);
			std::unordered_map<uint64_t, uint32_t> positions;
			positions.reserve(count);
			std::vector<std::vector<uint32_t>> sides;  // per position, the first vertex of each side
			uint32_t positionCount = 0;
			for (uint32_t v = 0; v < count; ++v) {
				const auto& p = mesh.positions[v];
				const auto qx = static_cast<int64_t>(std::lround(p.x * kWeldScale)) & 0x1FFFFF;
				const auto qy = static_cast<int64_t>(std::lround(p.y * kWeldScale)) & 0x1FFFFF;
				const auto qz = static_cast<int64_t>(std::lround(p.z * kWeldScale)) & 0x1FFFFF;
				const uint64_t positionKey = static_cast<uint64_t>(qx) | (static_cast<uint64_t>(qy) << 21) | (static_cast<uint64_t>(qz) << 42);
				positionId[v] = positions.try_emplace(positionKey, positionCount).first->second;
				if (positionId[v] == positionCount)
					++positionCount;

				// Back faces of double-sided cards share positions but face the other way; keep
				// them apart so each side stays a manifold sheet. A vertex joins the side at its
				// position that faces its way: comparing normals with each other, not with fixed
				// axes, so a card that curves round the head stays one sheet.
				if (positionId[v] >= sides.size())
					sides.resize(positionId[v] + 1);
				auto& positionSides = sides[positionId[v]];
				const auto side = std::ranges::find_if(positionSides, [&](uint32_t a_first) { return mesh.normals.empty() || mesh.normals[a_first].Dot(mesh.normals[v]) > 0.0f; });
				if (side != positionSides.end()) {
					weldId[v] = weldId[*side];
				} else {
					weldId[v] = weldedCount++;
					positionSides.push_back(v);
				}
			}
		}

		void Generator::BuildTriangles()
		{
			const uint32_t triCount = mesh.TriangleCount();
			tris.resize(triCount);
			std::unordered_map<uint64_t, uint32_t> seen;
			seen.reserve(triCount);

			for (uint32_t t = 0; t < triCount; ++t) {
				auto& tri = tris[t];
				bool inRange = true;
				for (int i = 0; i < 3; ++i) {
					tri.v[i] = mesh.indices[t * 3 + i];
					inRange = inRange && tri.v[i] < mesh.positions.size();
				}
				if (!inRange)
					continue;
				for (int i = 0; i < 3; ++i)
					tri.w[i] = weldId[tri.v[i]];
				const Vec3 a = Position(tri.v[0]), b = Position(tri.v[1]), c = Position(tri.v[2]);
				Vec3 n = (b - a).Cross(c - a);
				const float twiceArea = n.Length();
				if (twiceArea < 1e-8f)
					continue;
				tri.normal = n / twiceArea;
				tri.area = 0.5f * twiceArea;

				// A back face is converted once. One on the front's own welded vertices is the same
				// sheet: keep its first copy. One on vertices of its own is a sheet of its own,
				// dropped a whole side at a time (DropBackFaces).
				const auto tripleKey = [](std::array<uint32_t, 3> a_ids) {
					std::ranges::sort(a_ids);
					return (static_cast<uint64_t>(a_ids[0]) * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(a_ids[1]) * 0xC2B2AE3D27D4EB4Full) ^ (static_cast<uint64_t>(a_ids[2]) * 0x165667B19E3779F9ull);
				};
				tri.positionKey = tripleKey({ positionId[tri.v[0]], positionId[tri.v[1]], positionId[tri.v[2]] });
				if (const auto [it, inserted] = seen.try_emplace(tripleKey(tri.w), t); !inserted) {
					tri.sameAs = static_cast<int32_t>(it->second);
					continue;
				}

				const auto& ua = mesh.uvs[tri.v[0]];
				const auto& ub = mesh.uvs[tri.v[1]];
				const auto& uc = mesh.uvs[tri.v[2]];

				// Solve dP = dPdu du + dPdv dv over the triangle's two edges.
				const Vec3 e1 = b - a, e2 = c - a;
				const float du1 = ub.x - ua.x, dv1 = ub.y - ua.y, du2 = uc.x - ua.x, dv2 = uc.y - ua.y;
				const float det = du1 * dv2 - du2 * dv1;
				if (std::abs(det) < 1e-10f)
					continue;
				const Vec3 dPdu = (e1 * dv2 - e2 * dv1) / det;
				const Vec3 dPdv = (e2 * du1 - e1 * du2) / det;
				Vec3 flow;
				switch (settings.flowAxis) {
				case FlowAxis::NegV:
					flow = -dPdv;
					break;
				case FlowAxis::U:
					flow = dPdu;
					break;
				case FlowAxis::NegU:
					flow = -dPdu;
					break;
				default:
					flow = dPdv;
					break;
				}
				flow -= tri.normal * flow.Dot(tri.normal);
				const float length = flow.Length();
				if (length < 1e-6f)
					continue;
				tri.flow = flow / length;
				tri.dPdu = dPdu;
				tri.dPdv = dPdv;
				tri.valid = true;
			}
		}

		template <class F>
		void Generator::ForEachProbe(const Triangle& a_tri, F&& a_f) const
		{
			const Vec2 a = mesh.uvs[a_tri.v[0]], b = mesh.uvs[a_tri.v[1]], c = mesh.uvs[a_tri.v[2]];
			for (uint32_t i = 0; i <= kCoverageProbeGrid; ++i) {
				for (uint32_t j = 0; i + j <= kCoverageProbeGrid; ++j) {
					const float u = static_cast<float>(i) / kCoverageProbeGrid, v = static_cast<float>(j) / kCoverageProbeGrid;
					a_f(a * (1.0f - u - v) + b * u + c * v);
				}
			}
		}

		Vec3 Generator::SurfaceDirection(const Triangle& a_tri, const Vec2& a_uv) const
		{
			Vec3 dir = a_tri.dPdu * a_uv.x + a_tri.dPdv * a_uv.y;
			dir -= a_tri.normal * dir.Dot(a_tri.normal);
			const float length = dir.Length();
			return length > 1e-6f ? dir / length : kZero;
		}

		float Generator::ChooseFlow()
		{
			if (settings.flowAxis != FlowAxis::Auto)
				return 0.0f;

			// A flow map points from tip to root in texture space (as Hair Specular reads it).
			// Where its mean over a triangle has a clear direction, that is the flow.
			float mapArea = 0.0f, totalArea = 0.0f;
			for (auto& tri : tris) {
				if (!tri.valid)
					continue;
				totalArea += tri.area;
				if (mesh.flow.Empty())
					continue;
				Vec2 sum;
				ForEachProbe(tri, [&](const Vec2& a_uv) { sum += mesh.flow.Sample(a_uv.x, a_uv.y); });
				const Vec2 mean = sum / static_cast<float>(kProbeCount);
				const Vec3 dir = SurfaceDirection(tri, -mean);
				if (mean.Length() < kFlowMapMinStrength || dir == kZero)
					continue;
				tri.flow = dir;
				tri.fromFlowMap = true;
				mapArea += tri.area;
			}

			// Everywhere else the flow comes from the part of the texture a card samples. Each UV
			// island is one card's strip of the atlas; vertices sharing a position and a UV are
			// one island vertex.
			const auto count = static_cast<uint32_t>(mesh.positions.size());
			std::vector<uint32_t> parent(count);
			std::iota(parent.begin(), parent.end(), 0u);
			const auto find = [&](uint32_t a_x) {
				while (parent[a_x] != a_x)
					a_x = parent[a_x] = parent[parent[a_x]];
				return a_x;
			};
			const auto unite = [&](uint32_t a_a, uint32_t a_b) { parent[find(a_a)] = find(a_b); };
			std::unordered_map<uint64_t, uint32_t> firstVertex;
			firstVertex.reserve(count);
			for (uint32_t v = 0; v < count; ++v) {
				const auto qu = static_cast<uint64_t>(std::lround(mesh.uvs[v].x * kIslandUVScale)) & 0xFFFFF;
				const auto qv = static_cast<uint64_t>(std::lround(mesh.uvs[v].y * kIslandUVScale)) & 0xFFFFF;
				const auto [it, inserted] = firstVertex.try_emplace((static_cast<uint64_t>(positionId[v]) << 40) | (qu << 20) | qv, v);
				if (!inserted)
					unite(v, it->second);
			}
			for (const auto& tri : tris) {
				if (tri.valid) {
					unite(tri.v[0], tri.v[1]);
					unite(tri.v[1], tri.v[2]);
				}
			}

			struct Island
			{
				float unitsPerU = 0.0f;  // area weighted sums
				float unitsPerV = 0.0f;
				float uMin = FLT_MAX, uMax = -FLT_MAX, vMin = FLT_MAX, vMax = -FLT_MAX;
				Vec3 tensor;  // the painted streaks it samples, area weighted
				Vec2 axis;    // root to tip in texture space, once chosen
				float streaks = 1.0f;
			};
			std::unordered_map<uint32_t, uint32_t> islandIds;
			std::vector<Island> islands;
			islandOf.assign(tris.size(), 0);
			const PaintedAxes painted(mesh.coverage.width, mesh.coverage.height, mesh.coverage.shade, PaintedAxes::kLock);
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (!tri.valid)
					continue;
				const auto [it, inserted] = islandIds.try_emplace(find(tri.v[0]), static_cast<uint32_t>(islands.size()));
				if (inserted)
					islands.emplace_back();
				islandOf[t] = it->second;
				auto& island = islands[it->second];
				island.unitsPerU += tri.dPdu.Length() * tri.area;
				island.unitsPerV += tri.dPdv.Length() * tri.area;
				for (uint32_t v : tri.v) {
					island.uMin = std::min(island.uMin, mesh.uvs[v].x);
					island.uMax = std::max(island.uMax, mesh.uvs[v].x);
					island.vMin = std::min(island.vMin, mesh.uvs[v].y);
					island.vMax = std::max(island.vMax, mesh.uvs[v].y);
				}
				if (!painted.Empty())
					ForEachProbe(tri, [&](const Vec2& a_uv) { painted.Accumulate(a_uv, tri.area / kProbeCount, island.tensor); });
			}

			// The axis is the way the painted strands run in the island's part of the texture.
			// Without clear streaks (or a texture to read), atlases lay most strips along V, but
			// not all (vanilla Skyrim's long strip runs along U): the island follows whichever
			// axis it is clearly longer along on the surface.
			for (auto& island : islands) {
				float coherence = 0.0f;
				const Vec2 axis = painted.Empty() ? Vec2{} : painted.Axis(island.tensor, coherence);
				island.streaks = painted.Empty() ? 1.0f : coherence;
				if (coherence >= kPaintedAxisCoherence) {
					island.axis = axis;
				} else {
					const float lengthU = (island.uMax - island.uMin) * island.unitsPerU;
					const float lengthV = (island.vMax - island.vMin) * island.unitsPerV;
					island.axis = lengthU > kIslandAxisRatio * lengthV ? Vec2(1.0f, 0.0f) : Vec2(0.0f, 1.0f);
				}
			}

			// Which way along the axis is root to tip. Across a welded seam hair continues, or
			// runs beside its neighbour, the same way (or away from a parting), so islands joined
			// by seams form pieces that turn together. Per pair of islands: seam length x the
			// agreement of their axes across it, and length x its size.
			std::unordered_map<uint64_t, Vec2> seams;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (!tri.valid)
					continue;
				for (int i = 0; i < 3; ++i) {
					const int32_t n = tri.neighbor[i];
					if (n <= static_cast<int32_t>(t) || !tris[n].valid || islandOf[n] == islandOf[t])
						continue;
					const float agreement = SurfaceDirection(tri, islands[islandOf[t]].axis).Dot(SurfaceDirection(tris[n], islands[islandOf[n]].axis));
					const float length = (Position(tri.v[i]) - Position(tri.v[(i + 1) % 3])).Length();
					const uint64_t key = (static_cast<uint64_t>(std::min(islandOf[t], islandOf[n])) << 32) | std::max(islandOf[t], islandOf[n]);
					seams[key] += Vec2(length * agreement, length * std::abs(agreement));
				}
			}
			// Strongest seams first, each island with its sign relative to its parent. Seams
			// where the flow mostly crosses (or the sign keeps changing) join nothing.
			std::vector<uint32_t> pieceParent(islands.size());
			std::iota(pieceParent.begin(), pieceParent.end(), 0u);
			std::vector<float> parity(islands.size(), 1.0f);
			const auto root = [&](uint32_t a_island) {
				float sign = 1.0f;
				while (pieceParent[a_island] != a_island) {
					sign *= parity[a_island];
					a_island = pieceParent[a_island];
				}
				return std::pair{ a_island, sign };
			};
			std::vector<std::pair<float, uint64_t>> joins;
			for (const auto& [key, seam] : seams) {
				if (std::abs(seam.x) >= kSeamMinLength && std::abs(seam.x) >= kSeamMinAgreement * seam.y)
					joins.emplace_back(std::abs(seam.x), key);
			}
			std::ranges::sort(joins, std::greater{});
			for (const auto& [strength, key] : joins) {
				const auto [a, aSign] = root(static_cast<uint32_t>(key >> 32));
				const auto [b, bSign] = root(static_cast<uint32_t>(key & 0xFFFFFFFFu));
				if (a == b)
					continue;
				pieceParent[b] = a;
				parity[b] = (seams[key].x < 0.0f ? -1.0f : 1.0f) * aSign * bSign;
			}
			std::vector<uint32_t> pieceOf(islands.size());
			std::vector<float> islandSign(islands.size());  // relative to its piece
			for (uint32_t i = 0; i < islands.size(); ++i)
				std::tie(pieceOf[i], islandSign[i]) = root(i);

			// Hair runs away from the head and, on balance, downwards. That is only sure where it
			// hangs free, clear of the scalp: on the scalp and the nape it runs either way (combed
			// down from the crown, or up into a tie). A piece on the flow map follows the map, and
			// one that clearly hangs free one way keeps that way.
			std::vector<std::pair<float, float>> distances;  // skull centre to each triangle, and its area
			for (const auto& tri : tris) {
				if (tri.valid)
					distances.emplace_back(((Position(tri.v[0]) + Position(tri.v[1]) + Position(tri.v[2])) / 3.0f - headCentre).Length(), tri.area);
			}
			std::ranges::sort(distances);
			float scalpRadius = 0.0f, innerArea = 0.0f;
			for (const auto& [distance, area] : distances) {
				scalpRadius = distance;
				if ((innerArea += area) >= kScalpShare * totalArea)
					break;
			}
			struct Piece
			{
				float mapVote = 0.0f;
				float ownVote = 0.0f;      // area weighted preference for the piece's sense of its axes
				float hangingVote = 0.0f;  // the same where it hangs free
				float area = 0.0f;
				float cellVote = 0.0f;  // the same from decided pieces sampling its texels, and its scale
				float cellWeight = 0.0f;
				float sign = 0.0f;  // +1 or -1 once decided
			};
			std::vector<Piece> pieces(islands.size());
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (!tri.valid)
					continue;
				auto& piece = pieces[pieceOf[islandOf[t]]];
				const Vec3 dir = SurfaceDirection(tri, islands[islandOf[t]].axis * islandSign[islandOf[t]]);
				piece.area += tri.area;
				if (tri.fromFlowMap) {
					piece.mapVote += tri.area * tri.flow.Dot(dir);
					continue;
				}
				const Vec3 centre = (Position(tri.v[0]) + Position(tri.v[1]) + Position(tri.v[2])) / 3.0f;
				Vec3 radial = centre - headCentre;
				const float distance = radial.Length();
				radial.Normalize();
				const float vote = tri.area * (dir.Dot(radial) - 0.5f * dir.z);
				const float hanging = scalpRadius > 0.0f ? std::clamp((distance / scalpRadius - kHangingFrom) / (kHangingFull - kHangingFrom), 0.0f, 1.0f) : 1.0f;
				piece.ownVote += vote;
				piece.hangingVote += vote * hanging;
			}
			for (auto& piece : pieces) {
				if (piece.mapVote != 0.0f)
					piece.sign = piece.mapVote < 0.0f ? -1.0f : 1.0f;
				else if (std::abs(piece.hangingVote) >= kConfidentVote * piece.area && piece.area > 0.0f)
					piece.sign = piece.hangingVote < 0.0f ? -1.0f : 1.0f;
			}

			// A piece whose shape says little (lying on the crown, rising from the hairline)
			// follows the decided pieces that sample the same texels, which show the same painted
			// strands: each votes in the texture cells it samples. Only decided pieces vote: a
			// dense scalp texture with no visible root or tip gets mapped either way up, and
			// weak votes from its cards are noise. With nobody to follow, the weak vote stands.
			std::vector<Vec2> cells(kFlowVoteCells * kFlowVoteCells);
			const auto cellOf = [&](const Triangle& a_tri) {
				const Vec2 uv = (mesh.uvs[a_tri.v[0]] + mesh.uvs[a_tri.v[1]] + mesh.uvs[a_tri.v[2]]) / 3.0f;
				if (!std::isfinite(uv.x) || !std::isfinite(uv.y))
					return size_t{ 0 };
				const auto x = std::min(static_cast<uint32_t>((uv.x - std::floor(uv.x)) * kFlowVoteCells), kFlowVoteCells - 1);
				const auto y = std::min(static_cast<uint32_t>((uv.y - std::floor(uv.y)) * kFlowVoteCells), kFlowVoteCells - 1);
				return static_cast<size_t>(y) * kFlowVoteCells + x;
			};
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (!tris[t].valid)
					continue;
				const uint32_t i = islandOf[t];
				if (pieces[pieceOf[i]].sign != 0.0f)
					cells[cellOf(tris[t])] += islands[i].axis * (islandSign[i] * pieces[pieceOf[i]].sign * tris[t].area);
			}
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (!tris[t].valid)
					continue;
				const uint32_t i = islandOf[t];
				auto& piece = pieces[pieceOf[i]];
				if (piece.sign != 0.0f)
					continue;
				const Vec2& cell = cells[cellOf(tris[t])];
				piece.cellVote += tris[t].area * islandSign[i] * islands[i].axis.Dot(cell);
				piece.cellWeight += tris[t].area * cell.Length();
			}
			// Hair also runs the way the hair beside it does. A card lying flat on the head (tucked
			// behind an ear, combed over the temple) takes after the decided cards it lies along;
			// those next to them follow in the next pass, and whatever touches none comes last.
			struct Beside
			{
				Vec3 position, direction;
				float area;
			};
			PointGrid<Beside> decided(kFlowBeside);
			std::vector<std::vector<uint32_t>> open(pieces.size());  // the triangles of the pieces still to decide
			const auto direction = [&](uint32_t a_t) { return SurfaceDirection(tris[a_t], islands[islandOf[a_t]].axis * islandSign[islandOf[a_t]]); };
			const auto centreOf = [&](uint32_t a_t) { return (Position(tris[a_t].v[0]) + Position(tris[a_t].v[1]) + Position(tris[a_t].v[2])) / 3.0f; };
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (!tris[t].valid)
					continue;
				const uint32_t p = pieceOf[islandOf[t]];
				if (pieces[p].sign == 0.0f)
					open[p].push_back(t);
				else
					decided.Insert(centreOf(t), { centreOf(t), direction(t) * pieces[p].sign, tris[t].area });
			}
			for (uint32_t pass = 0; pass < kFlowPasses; ++pass) {
				const bool last = pass + 1 == kFlowPasses;
				std::vector<uint32_t> now;
				for (uint32_t p = 0; p < pieces.size(); ++p) {
					auto& piece = pieces[p];
					if (piece.sign != 0.0f || open[p].empty())
						continue;
					float besideVote = 0.0f, besideArea = 0.0f;
					for (uint32_t t : open[p]) {
						const Vec3 at = centreOf(t), dir = direction(t);
						float agree = 0.0f, weight = 0.0f;
						decided.Query(at, kFlowBeside, [&](const Beside& a_other) {
							if ((a_other.position - at).LengthSquared() > kFlowBeside * kFlowBeside)
								return;
							const float along = a_other.direction.Dot(dir);
							agree += a_other.area * along * std::abs(along);
							weight += a_other.area;
						});
						if (weight > 0.0f) {
							besideVote += tris[t].area * agree / weight;
							besideArea += tris[t].area;
						}
					}
					if (!last && besideArea < kFlowBesideShare * piece.area)
						continue;
					// Own shape: the mean preference, under kConfidentVote here. Texels and hair beside it: -1 to 1.
					const float vote = piece.ownVote / piece.area + (piece.cellWeight > 0.0f ? piece.cellVote / piece.cellWeight : 0.0f) + (besideArea > 0.0f ? kFlowBesideWeight * besideVote / besideArea : 0.0f);
					piece.cellVote = vote;  // applied after the pass, so its order does not matter
					now.push_back(p);
				}
				for (uint32_t p : now) {
					pieces[p].sign = pieces[p].cellVote < 0.0f ? -1.0f : 1.0f;
					for (uint32_t t : open[p])
						decided.Insert(centreOf(t), { centreOf(t), direction(t) * pieces[p].sign, tris[t].area });
				}
			}
			for (auto& piece : pieces)
				if (piece.sign == 0.0f)
					piece.sign = 1.0f;
			for (uint32_t i = 0; i < islands.size(); ++i) {
				if (islandSign[i] * pieces[pieceOf[i]].sign < 0.0f)
					islands[i].axis = -islands[i].axis;
			}

			for (uint32_t t = 0; t < tris.size(); ++t) {
				auto& tri = tris[t];
				if (!tri.valid)
					continue;
				tri.streaks = islands[islandOf[t]].streaks;
				if (tri.fromFlowMap)
					continue;
				if (const Vec3 dir = SurfaceDirection(tri, islands[islandOf[t]].axis); dir != kZero)
					tri.flow = dir;
			}
			return totalArea > 0.0f ? mapArea / totalArea : 0.0f;
		}

		bool Generator::OrientHair(const Scalp& a_scalp)
		{
			if (settings.flowAxis != FlowAxis::Auto)
				return false;
			SeedRoots();
			SeedFill(false);
			Stats unused;
			PruneRedundant(unused);
			const std::vector<CardGuide> locks = std::move(guides);
			guides.clear();
			std::ranges::fill(visits, uint16_t{ 0 });
			if (locks.empty())
				return false;

			struct Sample
			{
				Vec3 p, tangent;
				uint32_t lock = 0;
			};
			std::vector<Sample> at;
			std::vector<std::pair<uint32_t, uint32_t>> range(locks.size());
			PointGrid<uint32_t> grid(kStudyReach);
			for (uint32_t l = 0; l < locks.size(); ++l) {
				const auto& path = locks[l].path;
				range[l].first = static_cast<uint32_t>(at.size());
				float next = 0.0f;
				for (size_t i = 0; i < path.size(); ++i) {
					if (path[i].s < next - 1e-4f && i + 1 < path.size())
						continue;
					next = path[i].s + kStudyStep;
					grid.Insert(path[i].position, static_cast<uint32_t>(at.size()));
					at.push_back({ path[i].position, (path[std::min(i + 1, path.size() - 1)].position - path[i > 0 ? i - 1 : 0].position).Normalized(), l });
				}
				range[l].second = static_cast<uint32_t>(at.size());
			}

			// What each end shows. On the skin over the forehead, an end at the hairline is a root (hair
			// combed back, or up and over to the side) and one below it the tip of a fringe: 1 to -1.
			const auto hairline = [&](const Vec3& a_end, const Vec3& a_other) {
				const Vec3 d = (a_end - a_scalp.centre).Normalized();
				const float height = a_scalp.Height(a_end);
				if (d.y <= 0.0f || height > 2.0f * kHairlineHeight)
					return 0.0f;
				// Hair with volume leaves the hairline well above the skin.
				const float touching = 1.0f - Smoothstep(height / kHairlineHeight - 1.0f);
				const float azimuth = std::atan2(std::abs(d.x), d.y);
				const float side = 1.0f - Smoothstep((azimuth - kHairlineFront) / (kHairlineSide - kHairlineFront));
				const float line = std::lerp(kHairlineFrontZ, kHairlineSideZ, std::min(azimuth / kHairlineSide, 1.0f));
				const float past = std::clamp((d.z - line) / kHairlineBand, -1.0f, 1.0f);
				// Hair on the crown ends well above the hairline whichever way it runs.
				const float close = 1.0f - Smoothstep((d.z - line - 3.0f * kHairlineBand) / (2.0f * kHairlineBand));
				const Vec3 o = (a_other - a_scalp.centre).Normalized();
				return o.z > d.z || o.y < d.y - 0.3f ? past * side * close * touching : 0.0f;
			};
			std::vector<float> own(locks.size()), weight(locks.size());
			for (uint32_t l = 0; l < locks.size(); ++l) {
				const auto& path = locks[l].path;
				const Vec3 a = path.front().position, b = path.back().position;
				const float length = path.back().s;
				const float ha = a_scalp.Height(a), hb = a_scalp.Height(b);
				// Hair leaves the head: the end further out is its tip, and so is the lower one once it hangs.
				// Hair combed over the head with volume is as far from it at either end.
				const float hanging = Smoothstep((std::max(ha, hb) - 1.5f) / 3.0f);
				const float out = std::clamp((hb - ha) / 3.0f, -1.0f, 1.0f) + 0.5f * std::clamp((a.z - b.z) / std::max(length, 1.0f), -1.0f, 1.0f);
				const float paint = PaintFade(path.back(), 1.0f) - PaintFade(path.front(), -1.0f);
				const float share = std::min(length, 12.0f) / 12.0f;
				const float skin = hairline(a, b) - hairline(b, a);
				// On the head it mostly runs down, or back from the face.
				const Vec3 run = (b - a).Normalized();
				const float down = std::clamp(-1.5f * run.z - 0.7f * run.y, -1.0f, 1.0f);
				const std::array<std::pair<float, float>, 5> evidence{ { { out, 3.0f * hanging }, { down, 0.5f * (1.0f - hanging) }, { skin, 3.0f * std::abs(skin) }, { paint, 0.4f }, { 1.0f, 0.3f } } };
				for (const auto& [vote, w] : evidence) {
					own[l] += vote * w * share;
					weight[l] += w * share;
				}
				weight[l] = std::max(weight[l], 1e-4f);
			}

			// Hair beside other hair runs the same way: its own sheet's above all. Ends meeting head on
			// (at a parting, at a tie) say nothing.
			std::vector<std::vector<std::pair<uint32_t, float>>> beside(locks.size());
			std::unordered_map<uint32_t, Vec2> row;
			for (uint32_t l = 0; l < locks.size(); ++l) {
				row.clear();
				for (uint32_t i = range[l].first; i < range[l].second; ++i)
					grid.Query(at[i].p, kStudyReach, [&](const uint32_t& a_q) {
						const Sample& other = at[a_q];
						if (other.lock == l)
							return;
						const Vec3 d = other.p - at[i].p;
						const float distance = d.Length();
						const float along = other.tangent.Dot(at[i].tangent);
						if (distance > kStudyReach || std::abs(along) < 0.6f || std::abs(d.Dot(at[i].tangent)) > 0.7f * distance + 0.1f)
							return;
						const float w = (1.0f - distance / kStudyReach) * (locks[other.lock].component == locks[l].component ? 3.0f : 1.0f);
						row[other.lock] += Vec2(w * along, w * std::abs(along));
					});
				const float share = kOrientPull / static_cast<float>(range[l].second - range[l].first);
				for (const auto& [m, w] : row)
					if (std::abs(w.x) > 0.5f * w.y)
						beside[l].emplace_back(m, w.x * share);
				std::ranges::sort(beside[l]);
			}
			std::vector<float> way(locks.size());
			for (uint32_t l = 0; l < locks.size(); ++l)
				way[l] = own[l] / weight[l];
			for (uint32_t pass = 0; pass < kStudyPasses; ++pass)
				for (uint32_t i = 0; i < locks.size(); ++i) {
					const uint32_t l = pass % 2 ? static_cast<uint32_t>(locks.size()) - 1 - i : i;
					float sum = own[l], total = weight[l];
					for (const auto& [m, w] : beside[l]) {
						sum += w * way[m];
						total += std::abs(w);
					}
					way[l] = sum / total;
				}

			// Each sheet turns as one; where its locks disagree, each part of the texture it shows does.
			std::unordered_map<int32_t, Vec2> sheets;
			std::unordered_map<uint32_t, Vec2> islands;
			for (uint32_t l = 0; l < locks.size(); ++l) {
				sheets[locks[l].component] += Vec2(way[l] * locks[l].path.back().s, std::abs(way[l]) * locks[l].path.back().s);
				for (uint32_t i = 0; i + 1 < locks[l].path.size(); ++i) {
					const float s = locks[l].path[i + 1].s - locks[l].path[i].s;
					islands[islandOf[locks[l].path[i].tri]] += Vec2(way[l] * s, std::abs(way[l]) * s);
				}
			}
			bool turned = false;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				auto& tri = tris[t];
				if (!tri.valid || tri.fromFlowMap)
					continue;
				const auto sheet = sheets.find(tri.component);
				if (sheet == sheets.end())
					continue;
				Vec2 vote = sheet->second;
				if (std::abs(vote.x) < kOrientAgree * vote.y)
					if (const auto island = islands.find(islandOf[t]); island != islands.end())
						vote = island->second;
				if (vote.x < 0.0f) {
					tri.flow = -tri.flow;
					turned = true;
				}
			}
			return turned;
		}

		float Generator::Roundness(const std::vector<uint32_t>& a_tris, float& o_length) const
		{
			// Its volume from its faces (open ends left out: a third of a straight tube's), and its
			// length: from the point furthest from any one point of it, to the furthest from that.
			Vec3 centre;
			float area = 0.0f, volume = 0.0f;
			std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, float>>> edges;
			for (uint32_t t : a_tris) {
				centre += (Position(tris[t].v[0]) + Position(tris[t].v[1]) + Position(tris[t].v[2])) * (tris[t].area / 3.0f);
				area += tris[t].area;
				for (int i = 0; i < 3; ++i) {
					const uint32_t a = tris[t].v[i], b = tris[t].v[(i + 1) % 3];
					const float length = (Position(a) - Position(b)).Length();
					edges[positionId[a]].emplace_back(positionId[b], length);
					edges[positionId[b]].emplace_back(positionId[a], length);
				}
			}
			if (area <= 0.0f)
				return 0.0f;
			centre = centre / area;
			for (uint32_t t : a_tris)
				volume += (Position(tris[t].v[0]) - centre).Dot((Position(tris[t].v[1]) - centre).Cross(Position(tris[t].v[2]) - centre)) / 6.0f;
			const auto furthest = [&](uint32_t a_from, float& o_distance) {
				std::unordered_map<uint32_t, float> reached;
				std::priority_queue<std::pair<float, uint32_t>, std::vector<std::pair<float, uint32_t>>, std::greater<>> next;
				next.emplace(0.0f, a_from);
				uint32_t last = a_from;
				while (!next.empty()) {
					const auto [d, v] = next.top();
					next.pop();
					if (!reached.try_emplace(v, d).second)
						continue;
					last = v;
					o_distance = d;
					for (const auto& [other, length] : edges.at(v))
						if (!reached.contains(other))
							next.emplace(d + length, other);
				}
				return last;
			};
			furthest(furthest(positionId[tris[a_tris.front()].v[0]], o_length), o_length);
			return 4.0f * kPi * 1.5f * std::abs(volume) * o_length / (area * area);
		}

		// Read topology before UV flow, on positions alone. Hard normals and atlas seams
		// split a bead into apparent cards. Conversely, counting both sides of a ribbon
		// makes it look watertight. Collapse coincident faces before measuring the boundary.
		void Generator::ProtectGeometry()
		{
			// Holds its two positions rather than leaving them to be unpacked from the map's key: MSVC 14.52
			// indexes with the whole 64-bit key when both its halves go into an inlined DisjointSets::Find.
			struct Edge
			{
				uint32_t a, b;
				uint32_t face;
				uint32_t count;
				float length;
			};
			struct Island
			{
				float area = 0;
				float perimeter = 0;
				uint32_t rims = 0;
				float roundness = 0;
				float length = 0;
				bool manifold = true;
				bool mapped = false;
				bool filler = false;

				/** A tube open at both ends, or at one, by the size of its rims. */
				bool Tube() const
				{
					// An open-ended loc has two short rims even when its centreline
					// curls back on itself. A flat card (including one with a hole)
					// has 4*pi*area/perimeter^2 <= 1. Allow curvature in ordinary caps.
					return roundness >= kMinRoundness && (rims == 1 || rims == 2) && 4.0f * kPi * area > (rims == 2 ? 1.5f : 4.0f) * perimeter * perimeter;
				}
			};
			DisjointSets islands(tris.size()), boundary(mesh.positions.size());
			std::unordered_map<uint64_t, uint32_t> faces;
			std::unordered_map<uint64_t, Edge> edges;
			faces.reserve(tris.size());
			edges.reserve(2 * tris.size());
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (tri.area <= 0.0f)
					continue;
				if (auto [it, fresh] = faces.try_emplace(tri.positionKey, t); !fresh) {
					islands.Unite(t, it->second);
					continue;
				}
				for (int i = 0; i < 3; ++i) {
					const auto a = tri.v[i], b = tri.v[(i + 1) % 3];
					const auto [lo, hi] = std::minmax(positionId[a], positionId[b]);
					const uint64_t key = (static_cast<uint64_t>(lo) << 32) | hi;
					auto [edge, fresh] = edges.try_emplace(key, Edge{ lo, hi, t, 1, (Position(a) - Position(b)).Length() });
					if (!fresh) {
						++edge->second.count;
						islands.Unite(t, edge->second.face);
					}
				}
			}
			std::vector<Island> stats(tris.size());
			std::vector<uint32_t> degree(mesh.positions.size());
			for (const auto& [key, edge] : edges) {
				auto& island = stats[islands.Find(edge.face)];
				if (edge.count == 1) {
					boundary.Unite(edge.a, edge.b);
					++degree[edge.a];
					++degree[edge.b];
					island.perimeter += edge.length;
				} else if (edge.count > 2)
					island.manifold = false;
			}
			// A boundary shared at a vertex is ambiguous. Reject the topology
			// classification for both surfaces if the rim branches there.
			std::vector<bool> counted(mesh.positions.size());
			for (const auto& [key, t] : faces) {
				auto& island = stats[islands.Find(t)];
				island.area += tris[t].area;
				for (auto v : tris[t].v) {
					const auto p = positionId[v];
					if (!degree[p])
						continue;
					if (degree[p] != 2)
						island.manifold = false;
					const auto rim = boundary.Find(p);
					if (!counted[rim]) {
						++island.rims;
						counted[rim] = true;
					}
				}
			}
			for (uint32_t t = 0; t < tris.size(); ++t)
				if (tris[t].valid)
					stats[islands.Find(t)].mapped = true;
			// A loc is round. A thick lock of loose hair may be modelled as a closed sleeve too, but a
			// flat one: 4 pi x cross-section / girth^2 is 1 for a round tube and near 0 for a ribbon.
			std::unordered_map<uint32_t, std::vector<uint32_t>> sleeves;
			for (const auto& [key, t] : faces) {
				const auto& island = stats[islands.Find(t)];
				if (island.manifold && island.mapped && (island.rims == 1 || island.rims == 2))
					sleeves[islands.Find(t)].push_back(t);
			}
			float hair = 0.0f, tubes = 0.0f;
			for (const auto& [key, t] : faces)
				hair += tris[t].area;
			for (auto& [id, members] : sleeves) {
				auto& island = stats[id];
				island.roundness = Roundness(members, island.length);
				tubes += island.Tube() ? island.area : 0.0f;
			}
			// Nor is a body long and thick among other hair one: hairstyles are filled out with such, beneath their cards, from the
			// crown down. Locs that thick are most of their hair, a braid is painted with its plait, and the strands of one
			// modelled strand by strand, a bound tail or a bun begin below the middle of the head.
			if (tubes < kVolumeShare * hair) {
				const PaintedAxes painted(mesh.coverage.width, mesh.coverage.height, mesh.coverage.shade, PaintedAxes::kLock);
				const float middle = FindHeadCentre().z - kVolumeBelow;
				for (auto& [id, members] : sleeves) {
					auto& island = stats[id];
					const float girth = island.area / std::max(island.length, 1e-6f);
					if (!island.Tube() || island.length < kVolumeLength || island.length > kVolumeLongest || girth < kVolumeGirth || girth > kVolumeCap * island.length)
						continue;
					if (std::ranges::none_of(members, [&](uint32_t t) { return std::max({ Position(tris[t].v[0]).z, Position(tris[t].v[1]).z, Position(tris[t].v[2]).z }) > middle; }))
						continue;
					float coherence = 1.0f;
					if (!painted.Empty()) {
						Vec3 tensor;
						for (uint32_t t : members)
							ForEachProbe(tris[t], [&](const Vec2& a_uv) { painted.Accumulate(a_uv, tris[t].area, tensor); });
						painted.Axis(tensor, coherence);
					}
					if (coherence < kPlaitStreaks)
						continue;
					island.roundness = 0.0f;
					island.filler = true;
				}
			}
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& island = stats[islands.Find(t)];
				tris[t].filler = island.filler;
				if (choice[t] != RegionChoice::Auto || island.area == 0)
					continue;
				if (!island.mapped || (settings.keepWoven && island.manifold && (!island.rims || island.Tube()))) {
					tris[t].valid = false;
					tris[t].preserve = true;
					tris[t].strandTube = island.mapped && island.Tube();
				}
			}
		}

		void Generator::BuildAdjacency()
		{
			std::unordered_map<uint64_t, std::pair<uint32_t, int>> edges;
			edges.reserve(tris.size() * 2);
			for (uint32_t t = 0; t < tris.size(); ++t) {
				auto& tri = tris[t];
				if (!tri.valid)
					continue;
				for (int i = 0; i < 3; ++i) {
					const uint32_t a = tri.w[i], b = tri.w[(i + 1) % 3];
					if (a == b)
						continue;
					const uint64_t key = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
					auto [it, inserted] = edges.try_emplace(key, t, i);
					if (inserted)
						continue;
					auto& [other, otherEdge] = it->second;
					if (other == UINT32_MAX)
						continue;  // non-manifold: keep the first pair only
					if (tris[other].neighbor[otherEdge] < 0 && tri.neighbor[i] < 0) {
						tris[other].neighbor[otherEdge] = static_cast<int32_t>(t);
						tri.neighbor[i] = static_cast<int32_t>(other);
					}
					other = UINT32_MAX;
				}
			}
		}

		void Generator::BuildComponents()
		{
			int32_t next = 0;
			std::vector<uint32_t> stack;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (!tris[t].valid || tris[t].component >= 0)
					continue;
				stack.push_back(t);
				tris[t].component = next;
				while (!stack.empty()) {
					const uint32_t cur = stack.back();
					stack.pop_back();
					for (int32_t n : tris[cur].neighbor) {
						if (n >= 0 && tris[n].valid && tris[n].component < 0) {
							tris[n].component = next;
							stack.push_back(static_cast<uint32_t>(n));
						}
					}
				}
				++next;
			}
		}

		void Generator::DropBackFaces()
		{
			// Double-sided cards list every triangle twice, facing both ways, and the weld keeps
			// the two sides apart as separate sheets. Decide per sheet: drop a sheet that mostly
			// repeats earlier kept ones, keep any other whole, overlap included. Dropping copy by
			// copy leaves holes wherever a mesh interleaves the sides or a sheet shares a band with
			// another's back, and every strand crossing a hole stops there.
			int32_t componentCount = 0;
			for (const auto& tri : tris)
				componentCount = std::max(componentCount, tri.component + 1);
			std::vector<std::vector<uint32_t>> members(componentCount);
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (tris[t].valid)
					members[tris[t].component].push_back(t);
			}

			std::unordered_set<uint64_t> kept;
			kept.reserve(tris.size());
			for (const auto& sheet : members) {
				float area = 0.0f, repeated = 0.0f;
				for (uint32_t t : sheet) {
					area += tris[t].area;
					repeated += kept.contains(tris[t].positionKey) ? tris[t].area : 0.0f;
				}
				const bool dropSheet = repeated > 0.5f * area;
				for (uint32_t t : sheet) {
					if (dropSheet)
						tris[t].valid = false;
					else
						kept.insert(tris[t].positionKey);
				}
			}
		}

		int32_t Generator::FindHeadBone() const
		{
			for (size_t b = 0; b < mesh.boneNames.size() && b < mesh.boneBindPositions.size(); ++b) {
				std::string name = mesh.boneNames[b];
				std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (name.find("npc head") != std::string::npos)
					return static_cast<int32_t>(b);
			}
			return -1;
		}

		Vec3 Generator::FindHeadCentre() const
		{
			if (const int32_t bone = FindHeadBone(); bone >= 0)
				return mesh.boneBindPositions[bone] + Vec3(0.0f, 0.0f, kSkullCentreOffset);
			// No head bone (wigs on odd skeletons): a point just under the top of the mesh.
			Vec3 lo(FLT_MAX), hi(-FLT_MAX);
			for (const auto& tri : tris) {
				if (tri.valid)
					for (const auto v : tri.v) {
						lo = Vec3::Min(lo, Position(v));
						hi = Vec3::Max(hi, Position(v));
					}
			}
			return { 0.5f * (lo.x + hi.x), 0.5f * (lo.y + hi.y), hi.z - 8.0f };
		}

		void Generator::BuildVertexFields()
		{
			weldedFlow.assign(weldedCount, kZero);
			weldedNormal.assign(weldedCount, kZero);
			for (const auto& tri : tris) {
				if (!tri.valid)
					continue;
				for (uint32_t w : tri.w) {
					weldedFlow[w] += tri.flow * tri.area;
					weldedNormal[w] += tri.normal * tri.area;
				}
			}
			for (auto& n : weldedNormal)
				n.Normalize();

			shadingNormal.resize(mesh.positions.size());
			for (size_t v = 0; v < mesh.positions.size(); ++v) {
				shadingNormal[v] = mesh.normals.size() == mesh.positions.size() ? mesh.normals[v] : weldedNormal[weldId[v]];
				if (shadingNormal[v].LengthSquared() < 1e-8f)
					shadingNormal[v] = kUnitZ;
			}
		}

		Vec3 Generator::FlowAt(const Triangle& a_tri, const Vec3& a_bary) const
		{
			Vec3 flow = weldedFlow[a_tri.w[0]] * a_bary.x + weldedFlow[a_tri.w[1]] * a_bary.y + weldedFlow[a_tri.w[2]] * a_bary.z;
			flow -= a_tri.normal * flow.Dot(a_tri.normal);
			// Where neighbouring flows disagree the average cancels; fall back to the face.
			if (flow.LengthSquared() < 1e-8f || flow.Dot(a_tri.flow) < 0.0f)
				return a_tri.flow;
			flow.Normalize();
			return flow;
		}

		template <class F>
		float Generator::Trace(uint32_t a_tri, Vec3 a_pos, float a_sign, float a_maxLength, F&& a_onSample, uint32_t* o_endTri, Vec3* o_endPos, const Vec3& a_way) const
		{
			uint32_t tri = a_tri;
			Vec3 pos = a_pos;
			float length = 0.0f;
			Vec3 previousDir = a_way;
			uint32_t zeroCrossings = 0;
			const uint32_t id = ++traceId;
			uint32_t cameFrom = UINT32_MAX;
			traceStamp[tri] = id;
			a_onSample(pos, tri, 0.0f);

			for (uint32_t stepIndex = 0; stepIndex < kMaxStepsPerStrand && length < a_maxLength; ++stepIndex) {
				float remaining = std::min(step, a_maxLength - length);
				bool stop = false;
				for (uint32_t crossing = 0; remaining > 1e-5f; ++crossing) {
					if (crossing >= kMaxCrossingsPerStep) {
						stop = true;
						break;
					}
					const Triangle& t = tris[tri];
					const Vec3 a = Position(t.v[0]), b = Position(t.v[1]), c = Position(t.v[2]);
					const Vec3 bp = ClampBarycentric(Barycentric(pos, a, b, c));
					const Vec3 dir = FlowAt(t, bp) * a_sign;
					if (previousDir.LengthSquared() > 0.0f && dir.Dot(previousDir) < -0.2f) {
						stop = true;  // the flow turned back on itself
						break;
					}
					const Vec3 target = pos + dir * remaining;
					const Vec3 bq = Barycentric(target, a, b, c);
					if (bq.x >= 0.0f && bq.y >= 0.0f && bq.z >= 0.0f) {
						pos = a * bq.x + b * bq.y + c * bq.z;
						length += remaining;
						remaining = 0.0f;
						previousDir = dir;
						break;
					}

					// Leave through the edge whose barycentric coordinate reaches zero first.
					float s = 1.0f;
					int exitVertex = -1;
					for (int i = 0; i < 3; ++i) {
						const float from = bp[i], to = bq[i];
						if (to < 0.0f && from - to > 1e-9f) {
							const float si = from / (from - to);
							if (si < s) {
								s = si;
								exitVertex = i;
							}
						}
					}
					if (exitVertex < 0) {
						stop = true;
						break;
					}
					s = std::clamp(s, 0.0f, 1.0f);
					const float moved = remaining * s;
					pos += dir * moved;
					length += moved;
					remaining -= moved;
					previousDir = dir;

					zeroCrossings = moved < 1e-5f ? zeroCrossings + 1 : 0;
					const int32_t next = t.neighbor[(exitVertex + 1) % 3];
					if (next < 0 || !tris[next].valid || tris[next].normal.Dot(t.normal) < kFoldThreshold || zeroCrossings > 8) {
						stop = true;  // a boundary: the tip (or root, tracing backwards)
						break;
					}
					// Hair running the other way beyond the edge (two tips or two roots welded together):
					// the field between them turns round, and a strand would follow it and run back.
					if (Turned(t.flow, t.normal, tris[next].normal).Dot(tris[next].flow) < kFlowOpposed) {
						stop = true;
						break;
					}
					// A streamline re-entering a triangle circles (a bun, a closed lock): it would
					// wind round until the length cap.
					if (traceStamp[next] == id && static_cast<uint32_t>(next) != cameFrom) {
						stop = true;
						break;
					}
					traceStamp[next] = id;
					cameFrom = tri;
					tri = static_cast<uint32_t>(next);
				}
				a_onSample(pos, tri, length);
				if (stop)
					break;
			}
			if (o_endTri)
				*o_endTri = tri;
			if (o_endPos)
				*o_endPos = pos;
			return length;
		}

		template <class F>
		float Generator::WalkSurface(uint32_t a_tri, Vec3 a_pos, const Vec3& a_dir, float a_max, float a_step, F&& a_onStep, bool* o_open) const
		{
			// Turned into each triangle's plane, until the card ends (an open edge, a fold, a triangle
			// not converted).
			uint32_t tri = a_tri;
			float travelled = 0.0f;
			const auto end = [&](bool a_open) {
				if (o_open)
					*o_open = a_open;
				return std::min(travelled, a_max);
			};
			for (uint32_t stepIndex = 0; travelled < a_max && stepIndex < 64; ++stepIndex) {
				float remaining = std::min(a_step, a_max - travelled);
				for (uint32_t crossing = 0; remaining > 1e-5f; ++crossing) {
					if (crossing >= kMaxCrossingsPerStep)
						return end(false);
					const Triangle& t = tris[tri];
					Vec3 dir = a_dir - t.normal * a_dir.Dot(t.normal);
					if (dir.LengthSquared() < 1e-8f)
						return end(false);
					dir.Normalize();
					const Vec3 a = Position(t.v[0]), b = Position(t.v[1]), c = Position(t.v[2]);
					const Vec3 bp = ClampBarycentric(Barycentric(a_pos, a, b, c));
					a_pos = a * bp.x + b * bp.y + c * bp.z;
					const Vec3 bq = Barycentric(a_pos + dir * remaining, a, b, c);
					if (bq.x >= 0.0f && bq.y >= 0.0f && bq.z >= 0.0f) {
						a_pos += dir * remaining;
						travelled += remaining;
						break;
					}
					float s = 1.0f;
					int exitVertex = -1;
					for (int i = 0; i < 3; ++i) {
						const float from = bp[i], to = bq[i];
						if (to < 0.0f && from - to > 1e-9f) {
							const float si = from / (from - to);
							if (si < s) {
								s = si;
								exitVertex = i;
							}
						}
					}
					if (exitVertex < 0)
						return end(false);
					const float moved = remaining * std::clamp(s, 0.0f, 1.0f);
					a_pos += dir * moved;
					travelled += moved;
					remaining -= moved;
					const int32_t next = t.neighbor[(exitVertex + 1) % 3];
					if (next < 0 || !tris[next].valid || tris[next].normal.Dot(t.normal) < kFoldThreshold)
						return end(next < 0);  // the card's edge (or a fold, or cards kept as cards: no hair across those)
					tri = static_cast<uint32_t>(next);
				}
				if (!a_onStep(tri, a_pos))
					return end(true);
			}
			return end(false);
		}

		float Generator::CardExtent(uint32_t a_tri, Vec3 a_pos, const Vec3& a_dir, float a_max, bool* o_open) const
		{
			// To where the card ends or, if it started on painted hair, the paint does.
			const bool painted = useCoverage && Covered(a_tri, a_pos);
			return WalkSurface(a_tri, a_pos, a_dir, a_max, 0.1f, [&](uint32_t a_t, const Vec3& a_p) { return !painted || Covered(a_t, a_p); }, o_open);
		}

		float Generator::Coverage(uint32_t a_tri, const Vec3& a_pos) const
		{
			const auto& tri = tris[a_tri];
			const Vec3 bary = ClampBarycentric(Barycentric(a_pos, Position(tri.v[0]), Position(tri.v[1]), Position(tri.v[2])));
			const Vec2 uv = mesh.uvs[tri.v[0]] * bary.x + mesh.uvs[tri.v[1]] * bary.y + mesh.uvs[tri.v[2]] * bary.z;
			return mesh.coverage.Sample(uv.x, uv.y);
		}

		float Generator::PaintFade(const PathSample& a_end, float a_sign) const
		{
			if (!useCoverage)
				return 0.5f;
			const Triangle& t = tris[a_end.tri];
			const Vec3 bary = ClampBarycentric(Barycentric(a_end.position, Position(t.v[0]), Position(t.v[1]), Position(t.v[2])));
			const Vec2 uv = mesh.uvs[t.v[0]] * bary.x + mesh.uvs[t.v[1]] * bary.y + mesh.uvs[t.v[2]] * bary.z;
			const float uu = t.dPdu.Dot(t.dPdu), uvDot = t.dPdu.Dot(t.dPdv), vv = t.dPdv.Dot(t.dPdv), det = uu * vv - uvDot * uvDot;
			if (std::abs(det) < 1e-12f)
				return 0.5f;
			const auto toUV = [&](const Vec3& a_d) { return Vec2((vv * t.dPdu.Dot(a_d) - uvDot * t.dPdv.Dot(a_d)) / det, (uu * t.dPdv.Dot(a_d) - uvDot * t.dPdu.Dot(a_d)) / det); };
			const Vec2 along = toUV(t.flow) * a_sign, side = toUV(t.flow.Cross(t.normal));
			float sum = 0.0f;
			for (int i = 1; i <= 5; ++i) {
				for (int j = -2; j <= 2; ++j) {
					const Vec2 q = uv + along * (0.3f * static_cast<float>(i)) + side * (0.15f * static_cast<float>(j));
					sum += mesh.coverage.Sample(q.x, q.y);
				}
			}
			return 1.0f - sum / 25.0f;
		}

		bool Generator::HasCoverage(uint32_t a_tri) const
		{
			if (!useCoverage)
				return true;
			const auto& tri = tris[a_tri];
			const Vec3 a = Position(tri.v[0]), b = Position(tri.v[1]), c = Position(tri.v[2]);
			for (uint32_t i = 0; i <= kCoverageProbeGrid; ++i) {
				for (uint32_t j = 0; i + j <= kCoverageProbeGrid; ++j) {
					const float u = static_cast<float>(i) / kCoverageProbeGrid, v = static_cast<float>(j) / kCoverageProbeGrid;
					if (Covered(a_tri, a * (1.0f - u - v) + b * u + c * v))
						return true;
				}
			}
			return false;
		}

		bool Generator::TryAddGuide(uint32_t a_tri, const Vec3& a_pos, float a_maxLength, bool a_countVisits, bool a_findCoverage, bool a_through)
		{
			if (guides.size() >= guideBudget)
				return false;
			samples.clear();
			float before = 0.0f;
			if (a_through) {
				Trace(a_tri, a_pos, -1.0f, a_maxLength, [&](const Vec3& a_p, uint32_t a_t, float a_length) { samples.push_back({ a_p, a_t, a_length }); });
				before = samples.empty() ? 0.0f : samples.back().length;
				std::ranges::reverse(samples);
				for (auto& sample : samples)
					sample.length = before - sample.length;
				if (!samples.empty())
					samples.pop_back();  // the point itself, where the way down starts
			}
			Trace(a_tri, a_pos, 1.0f, a_maxLength - before, [&](const Vec3& a_p, uint32_t a_t, float a_length) { samples.push_back({ a_p, a_t, before + a_length }); });
			// Each triangle the streamline crosses, once.
			++currentStamp;
			crossed.clear();
			for (const auto& sample : samples) {
				if (visitStamp[sample.tri] != currentStamp) {
					visitStamp[sample.tri] = currentStamp;
					crossed.push_back(sample.tri);
				}
			}

			// With a coverage mask: from the first painted sample to the last one before a
			// transparent gap longer than kCoverageGap. Where the card's texture ends, the hair ends.
			size_t first = 0, last = samples.empty() ? 0 : samples.size() - 1;
			bool keep = !samples.empty();
			if (keep && useCoverage) {
				if (a_findCoverage) {
					while (first < samples.size() && !Covered(samples[first].tri, samples[first].position))
						++first;
				} else if (!Covered(samples[0].tri, samples[0].position)) {
					keep = false;
				}
				if (first >= samples.size())
					keep = false;
				if (keep) {
					last = first;
					for (size_t i = first + 1; i < samples.size(); ++i) {
						if (Covered(samples[i].tri, samples[i].position))
							last = i;
						else if (samples[i].length - samples[last].length > kCoverageGap)
							break;
					}
				}
			}
			keep = keep && samples[last].length - samples[first].length >= Limits::kMinStrandLength;

			// With a mask the whole streamline counts as visited, painted or not: its transparent
			// stretches need no fill guides either.
			if (a_countVisits && (keep || useCoverage)) {
				for (uint32_t t : crossed)
					visits[t] = static_cast<uint16_t>(std::min<uint32_t>(visits[t] + 1u, UINT16_MAX));
			}
			if (!keep)
				return false;

			CardGuide guide;
			guide.path.reserve(last - first + 1);
			float alpha = 0.0f;
			for (size_t i = first; i <= last; ++i) {
				guide.path.push_back({ samples[i].position, samples[i].tri, samples[i].length - samples[first].length });
				alpha += useCoverage ? Coverage(samples[i].tri, samples[i].position) : 1.0f;
			}
			guide.coverage = alpha / static_cast<float>(last - first + 1);
			guide.component = tris[samples[first].tri].component;
			guides.push_back(std::move(guide));
			return true;
		}

		void Generator::SeedRoots()
		{
			// One card guide per `spacing` of width across the flow, along the boundary edges the
			// flow enters: the card's upstream edge.
			struct RootEdge
			{
				uint32_t tri;
				int edge;
				float expected;
			};
			std::vector<RootEdge> roots;
			float total = 0.0f;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (!tri.valid)
					continue;
				for (int i = 0; i < 3; ++i) {
					const int32_t n = tri.neighbor[i];
					if (n >= 0 && tris[n].valid)
						continue;
					const Vec3 a = Position(tri.v[i]), b = Position(tri.v[(i + 1) % 3]);
					const Vec3 edge = b - a;
					const float edgeLength = edge.Length();
					if (edgeLength < 1e-5f)
						continue;
					Vec3 outward = edge.Cross(tri.normal);
					outward.Normalize();
					float mid[3]{};
					mid[i] = 0.5f;
					mid[(i + 1) % 3] = 0.5f;
					const float entry = -FlowAt(tri, Vec3(mid[0], mid[1], mid[2])).Dot(outward);
					if (entry < kRootEntryThreshold)
						continue;
					const float expected = edgeLength * entry / spacing;
					roots.push_back({ t, i, expected });
					total += expected;
				}
			}

			const float budget = Limits::kMaxCardGuides * kRootBudgetShare;
			const float acceptance = total > budget ? budget / total : 1.0f;
			// Carry the fractional pitch across subdivided edges of the same sheet.
			// Independent stochastic rounding can miss a whole lock even when its
			// upstream boundary is several pitches wide.
			std::vector<float> phase(tris.size(), 0.5f);
			for (const auto& root : roots) {
				const auto& tri = tris[root.tri];
				const float width = root.expected * acceptance;
				auto& next = phase[tri.component];
				const Vec3 a = Position(tri.v[root.edge]), b = Position(tri.v[(root.edge + 1) % 3]);
				const Vec3 centre = (Position(tri.v[0]) + Position(tri.v[1]) + Position(tri.v[2])) / 3.0f;
				for (; next < width; next += 1.0f) {
					const float s = next / width;
					// Just inside the edge, so the first step starts in this triangle.
					const Vec3 p = Vec3::Lerp(Vec3::Lerp(a, b, s), centre, 0.002f);
					TryAddGuide(root.tri, p, Limits::kMaxStrandLength, true, true);
				}
				next -= width;
			}
		}

		void Generator::SeedFill(bool a_fans)
		{
			// Streamlines through triangles the roots missed (cards whose upstream edge is
			// shared with the scalp cap, sheets with no clean top edge): walk back to where
			// the flow starts, then keep the whole streamline.
			// In a random order, the same whichever triangles are converted.
			std::vector<uint32_t> order(tris.size());
			std::iota(order.begin(), order.end(), 0u);
			std::vector<uint32_t> rank(tris.size());
			for (uint32_t t = 0; t < tris.size(); ++t)
				rank[t] = Mix(t ^ Mix(settings.seed + 0x2545F491u));
			std::ranges::stable_sort(order, {}, [&](uint32_t a_t) { return rank[a_t]; });
			for (uint32_t t : order) {
				const auto& tri = tris[t];
				if (!tri.valid || !HasCoverage(t))
					continue;
				KeyedRandom random(2, t, settings.seed);
				const auto target = static_cast<uint32_t>(std::max(1.0f, std::round(std::sqrt(tri.area) / spacing * 0.5f)));
				for (uint32_t attempt = 0; visits[t] < target && attempt < target * 2; ++attempt) {
					float r1 = std::sqrt(random()), r2 = random();
					const Vec3 p = Position(tri.v[0]) * (1.0f - r1) + Position(tri.v[1]) * (r1 * (1.0f - r2)) + Position(tri.v[2]) * (r1 * r2);
					uint32_t rootTri = t;
					Vec3 rootPos = p;
					Trace(t, p, -1.0f, Limits::kMaxStrandLength, [](const Vec3&, uint32_t, float) {}, &rootTri, &rootPos);
					if (!TryAddGuide(rootTri, rootPos, Limits::kMaxStrandLength, true, true) && guides.size() >= guideBudget)
						return;
				}
				// Where hair fans out from a point (the crown, a parting's end), the way down from it
				// may slip past the triangle the way up came from: keep the way up itself.
				if (a_fans && visits[t] == 0)
					TryAddGuide(t, (Position(tri.v[0]) + Position(tri.v[1]) + Position(tri.v[2])) / 3.0f, Limits::kMaxStrandLength, true, true, true);
			}
		}

		void Generator::SeedArea(const Scalp& a_scalp)
		{
			// Short strands scattered over the cards on the scalp: each is its own one-strand
			// guide. Short hair grows on the scalp too, so none on cards standing off it.
			std::vector<bool> onScalp(tris.size(), false);
			float totalArea = 0.0f;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (!tri.valid)
					continue;
				for (uint32_t v : tri.v)
					onScalp[t] = onScalp[t] || a_scalp.Height(Position(v)) <= kAttachHeight;
				totalArea += onScalp[t] ? tri.area : 0.0f;
			}
			const float perArea = settings.density * 4.0f;
			const float budget = static_cast<float>(Limits::kMaxStrands);
			const float acceptance = totalArea * perArea > budget ? budget / (totalArea * perArea) : 1.0f;
			guideBudget = Limits::kMaxStrands;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (!onScalp[t])
					continue;
				KeyedRandom random(3, t, settings.seed);
				const auto count = static_cast<uint32_t>(tri.area * perArea * acceptance + random());
				for (uint32_t j = 0; j < count; ++j) {
					float r1 = std::sqrt(random()), r2 = random();
					const Vec3 p = Position(tri.v[0]) * (1.0f - r1) + Position(tri.v[1]) * (r1 * (1.0f - r2)) + Position(tri.v[2]) * (r1 * r2);
					if (a_scalp.Height(p) > kAttachHeight)
						continue;
					if (!TryAddGuide(t, p, settings.shortLength, false, false) && guides.size() >= guideBudget)
						return;
				}
			}
		}

		// Ribbons, bands and ties, per sheet. The texture holds each as a patch of its own, cut out
		// cleanly where hair frays, and used by little of the mesh. What sets it apart from a solid
		// patch of hair is even shade all over, where hair has light and dark strands side by side, or
		// a shade far darker than the hair's, or a dark one with weak streaks.
		std::vector<uint8_t> Generator::FindTrimmings(size_t a_sheets) const
		{
			std::vector<uint8_t> trimming(a_sheets, 0);
			const auto& image = mesh.coverage;
			const int width = static_cast<int>(image.width), height = static_cast<int>(image.height);
			const size_t texels = static_cast<size_t>(width) * height;
			if (texels == 0 || image.alpha.size() < texels || image.shade.size() < texels)
				return trimming;

			struct Tone
			{
				double weight = 0.0, sum = 0.0, squares = 0.0;

				void Add(double a_shade, double a_weight)
				{
					weight += a_weight;
					sum += a_shade * a_weight;
					squares += a_shade * a_shade * a_weight;
				}
				double Mean() const { return sum / std::max(weight, 1e-9); }
				double Contrast() const { return std::sqrt(std::max(0.0, squares / std::max(weight, 1e-9) - Mean() * Mean())) / std::max(Mean(), 1.0); }
			};
			struct Patch
			{
				Tone tone;
				double rim = 0.0, soft = 0.0, used = 0.0;
			};
			std::vector<Patch> patches;
			std::vector<int32_t> patchOf(texels, -1);
			std::vector<size_t> open;
			for (size_t first = 0; first < texels; ++first) {
				if (patchOf[first] >= 0 || image.alpha[first] < kPatchAlpha)
					continue;
				const auto id = static_cast<int32_t>(patches.size());
				auto& patch = patches.emplace_back();
				patchOf[first] = id;
				open.assign(1, first);
				while (!open.empty()) {
					const size_t i = open.back();
					open.pop_back();
					patch.tone.Add(image.shade[i], 1.0);
					patch.soft += image.alpha[i] < kPatchSolid;
					const int x = static_cast<int>(i % width), y = static_cast<int>(i / width);
					bool rim = false;
					for (const auto [nx, ny] : { std::pair{ x + 1, y }, std::pair{ x - 1, y }, std::pair{ x, y + 1 }, std::pair{ x, y - 1 } }) {
						if (nx < 0 || ny < 0 || nx >= width || ny >= height) {
							rim = true;
							continue;
						}
						const size_t next = static_cast<size_t>(ny) * width + nx;
						if (image.alpha[next] < kPatchAlpha) {
							rim = true;
						} else if (patchOf[next] < 0) {
							patchOf[next] = id;
							open.push_back(next);
						}
					}
					patch.rim += rim;
				}
			}

			struct Sheet
			{
				Tone tone;
				double all = 0.0, solid = 0.0, area = 0.0, streaks = 0.0;
				std::unordered_map<int32_t, double> on;  // patch, and how much of the sheet lies there
			};
			std::vector<Sheet> sheets(a_sheets);
			double meshArea = 0.0;
			for (const auto& tri : tris) {
				if (!tri.valid || tri.component < 0)
					continue;
				auto& sheet = sheets[tri.component];
				sheet.area += tri.area;
				sheet.streaks += tri.streaks * tri.area;
				meshArea += tri.area;
				ForEachProbe(tri, [&](const Vec2& a_uv) {
					const int x = std::min(static_cast<int>((a_uv.x - std::floor(a_uv.x)) * width), width - 1);
					const int y = std::min(static_cast<int>((a_uv.y - std::floor(a_uv.y)) * height), height - 1);
					const size_t i = static_cast<size_t>(y) * width + x;
					const double weight = tri.area / kProbeCount;
					sheet.all += weight;
					sheet.solid += image.alpha[i] >= kPatchSolid ? weight : 0.0;
					if (patchOf[i] < 0)
						return;
					sheet.tone.Add(image.shade[i], weight);
					sheet.on[patchOf[i]] += weight;
					patches[patchOf[i]].used += weight;
				});
			}
			double hairShade = 0.0, hairContrast = 0.0, hairWeight = 0.0;
			for (const auto& sheet : sheets) {
				hairShade += sheet.tone.sum;
				hairContrast += sheet.tone.Contrast() * sheet.tone.weight;
				hairWeight += sheet.tone.weight;
			}
			hairShade /= std::max(hairWeight, 1e-9);
			hairContrast /= std::max(hairWeight, 1e-9);

			for (size_t s = 0; s < a_sheets; ++s) {
				const auto& sheet = sheets[s];
				const auto own = std::ranges::max_element(sheet.on, {}, [](const auto& a_on) { return a_on.second; });
				if (own == sheet.on.end() || own->second < kPatchOwn * sheet.all)
					continue;
				const auto& patch = patches[own->first];
				if (patch.rim * patch.rim > kPatchRound * patch.tone.weight)
					continue;
				const double shade = sheet.tone.Mean() / std::max(hairShade, 1e-9);
				const bool clean = patch.soft < kPatchSoft * patch.rim;
				const bool even = clean && patch.used < kPatchShare * meshArea && patch.tone.Contrast() < kPatchEven * hairContrast;
				const bool dark = sheet.solid > kPatchOwn * sheet.all && shade < kPatchDark;
				const bool dull = clean && shade < kPatchDull && sheet.streaks < kPlaitStreaks * sheet.area;
				trimming[s] = even || dark || dull;
			}
			return trimming;
		}

		// Flowers, lace, jewels and headbands come in hair meshes too. Hair is painted as streaks; a
		// sheet painted without any is an ornament if it is small or worn flat round the head. (Tight
		// curls and plaits have weak streaks as well, but in long sheets that hang.) Ribbon has a weave
		// or grain that passes for streaks; FindTrimmings tells it by its patch of the texture.
		void Generator::KeepOrnaments(const Scalp& a_scalp)
		{
			struct Sheet
			{
				Vec3 lo{ FLT_MAX, FLT_MAX, FLT_MAX }, hi{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
				float area = 0.0f, streaks = 0.0f, highest = 0.0f;
				bool ornament = false;
			};
			if (!settings.keepWoven)
				return;
			std::vector<Sheet> sheets;
			for (const auto& tri : tris) {
				if (!tri.valid || tri.component < 0)
					continue;
				if (sheets.size() <= static_cast<size_t>(tri.component))
					sheets.resize(tri.component + 1);
				auto& sheet = sheets[tri.component];
				sheet.area += tri.area;
				sheet.streaks += tri.streaks * tri.area;
				for (uint32_t v : tri.v) {
					const Vec3 p = Position(v);
					sheet.lo = Vec3(std::min(sheet.lo.x, p.x), std::min(sheet.lo.y, p.y), std::min(sheet.lo.z, p.z));
					sheet.hi = Vec3(std::max(sheet.hi.x, p.x), std::max(sheet.hi.y, p.y), std::max(sheet.hi.z, p.z));
					sheet.highest = std::max(sheet.highest, a_scalp.Height(p));
				}
			}
			float ornamentArea = 0.0f, hairArea = 0.0f, hairStreaks = 0.0f;
			for (auto& sheet : sheets) {
				sheet.ornament = sheet.area > 0.0f && sheet.streaks < kOrnamentStreaks * sheet.area && ((sheet.hi - sheet.lo).Length() < kOrnamentExtent || sheet.highest < kOrnamentHeight);
				(sheet.ornament ? ornamentArea : hairArea) += sheet.area;
				hairStreaks += sheet.ornament ? 0.0f : sheet.streaks;
			}
			// A mesh of mostly ornaments is a headpiece, all of it. Among hair painted without clear
			// streaks, their lack tells nothing.
			const bool headpiece = ornamentArea > hairArea;
			if (!headpiece && hairStreaks < kPlaitStreaks * hairArea)
				for (auto& sheet : sheets)
					sheet.ornament = false;
			if (!headpiece) {
				const auto trimming = FindTrimmings(sheets.size());
				for (size_t s = 0; s < sheets.size(); ++s)
					sheets[s].ornament |= trimming[s] && ((sheets[s].hi - sheets[s].lo).Length() < kPatchExtent || sheets[s].highest < kPatchHeight);
			}
			for (uint32_t t = 0; t < tris.size(); ++t) {
				auto& tri = tris[t];
				if (!tri.valid || tri.component < 0 || !(headpiece || sheets[tri.component].ornament) || choice[t] != RegionChoice::Auto)
					continue;
				tri.valid = false;
				tri.preserve = tri.ornament = true;
			}
		}

		void Generator::FitScalp(Scalp& o_scalp) const
		{
			// Samples of the painted hair, weighted by area.
			struct Sample
			{
				Vec3 p;
				float w;
			};
			std::vector<Sample> hair;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				const auto& tri = tris[t];
				if (!tri.valid)
					continue;
				const Vec3 a = Position(tri.v[0]), b = Position(tri.v[1]), c = Position(tri.v[2]);
				for (uint32_t i = 0; i <= kCoverageProbeGrid; ++i) {
					for (uint32_t j = 0; i + j <= kCoverageProbeGrid; ++j) {
						const float u = static_cast<float>(i) / kCoverageProbeGrid, v = static_cast<float>(j) / kCoverageProbeGrid;
						const Vec3 p = a * (1.0f - u - v) + b * u + c * v;
						if (Covered(t, p))
							hair.push_back({ p, tri.area / kProbeCount });
					}
				}
			}

			o_scalp = {};
			o_scalp.centre = headCentre;
			constexpr int kBins = Scalp::kAzimuthBins * Scalp::kElevationBins;
			const auto binOf = [](const Vec3& a_direction) {
				const float azimuth = std::atan2(a_direction.y, a_direction.x);
				const float elevation = std::asin(std::clamp(a_direction.z, -1.0f, 1.0f));
				const int a = std::clamp(static_cast<int>((azimuth + kPi) / (2.0f * kPi) * Scalp::kAzimuthBins), 0, Scalp::kAzimuthBins - 1);
				const int e = std::clamp(static_cast<int>((elevation + 0.5f * kPi) / kPi * Scalp::kElevationBins), 0, Scalp::kElevationBins - 1);
				return e * Scalp::kAzimuthBins + a;
			};

			// Per direction from the centre, the innermost hair (kScalpPercentile of it) lies on
			// the scalp: the scalp cap's cards, or the cards nearest the skin. Only the top of the
			// head counts; below it hair hangs free (a ponytail, a curtain down the back).
			std::array<float, kBins> inner{};
			std::array<float, kBins> innerWeight{};
			std::array<Vec3, kBins> innerPoint{};
			const auto measure = [&](const Vec3& a_centre) {
				std::vector<std::vector<std::pair<float, uint32_t>>> bins(kBins);
				float capWeight = 0.0f;
				for (uint32_t i = 0; i < hair.size(); ++i) {
					Vec3 d = hair[i].p - a_centre;
					const float length = d.Length();
					if (length < 1e-4f)
						continue;
					d = d / length;
					if (d.z < kCapMinZ)
						continue;
					bins[binOf(d)].emplace_back(length, i);
					capWeight += hair[i].w;
				}
				for (int b = 0; b < kBins; ++b) {
					auto& bin = bins[b];
					inner[b] = 0.0f;
					innerWeight[b] = 0.0f;
					float weight = 0.0f;
					for (const auto& [d, i] : bin)
						weight += hair[i].w;
					if (bin.empty() || weight < kScalpMinBinWeight * capWeight / kBins)
						continue;
					std::ranges::sort(bin);
					float below = 0.0f;
					Vec3 point;
					for (const auto& [d, i] : bin) {
						below += hair[i].w;
						point += hair[i].p * hair[i].w;
						inner[b] = d;
						if (below >= kScalpPercentile * weight)
							break;
					}
					innerWeight[b] = weight;
					innerPoint[b] = point / below;
				}
			};

			// A sphere through the inner points, its centre held near the skull centre, refitted
			// once without the points far off it.
			Vec3 centre = headCentre;
			float radius = 0.0f;
			std::array<bool, kBins> use{};
			for (int pass = 0; pass < 3; ++pass) {
				if (pass < 2)
					measure(centre);
				std::array<std::array<double, 5>, 4> m{};
				int used = 0;
				double total = 0.0;
				for (int b = 0; b < kBins; ++b) {
					if (pass < 2)
						use[b] = innerWeight[b] > 0.0f;
					else if (use[b])
						use[b] = std::abs((innerPoint[b] - centre).Length() - radius) < 0.15f * radius;
					if (!use[b])
						continue;
					const Vec3& p = innerPoint[b];
					const double w = std::sqrt(innerWeight[b]);
					const std::array<double, 5> row{ 2.0 * p.x, 2.0 * p.y, 2.0 * p.z, 1.0, p.LengthSquared() };
					for (int r = 0; r < 4; ++r)
						for (int k = 0; k < 5; ++k)
							m[r][k] += w * row[r] * row[k];
					total += w;
					++used;
				}
				if (used < 6)
					break;
				// Prior: centre = skull centre, weighted against the data.
				const double prior = kScalpCentrePrior * total;
				for (int r = 0; r < 3; ++r) {
					m[r][r] += prior;
					m[r][4] += prior * headCentre[r];
				}
				std::array<double, 4> x{};
				if (!Solve<4>(m, x))
					break;
				Vec3 fitted(static_cast<float>(x[0]), static_cast<float>(x[1]), static_cast<float>(x[2]));
				Vec3 shift = fitted - headCentre;
				if (shift.Length() > kScalpMaxCentreShift)
					shift = shift.Normalized() * kScalpMaxCentreShift;
				const Vec3 c = headCentre + shift;
				const double r2 = x[3] + c.LengthSquared();
				if (!(r2 > 0.0))
					break;
				centre = c;
				radius = std::clamp(static_cast<float>(std::sqrt(r2)), kMinScalpRadius, kMaxScalpRadius);
				o_scalp.fitted = true;
			}

			if (!o_scalp.fitted) {
				// Too little hair over the head to fit: a sphere through the innermost hair.
				std::vector<float> distances;
				for (const auto& s : hair)
					distances.push_back((s.p - headCentre).Length());
				float r = 8.0f;
				if (!distances.empty()) {
					const size_t k = distances.size() / 10;
					std::nth_element(distances.begin(), distances.begin() + k, distances.end());
					r = distances[k];
				}
				o_scalp.centre = headCentre;
				o_scalp.sphereRadius = std::clamp(r, kMinScalpRadius, kMaxScalpRadius);
				o_scalp.radii.fill(o_scalp.sphereRadius);
				return;
			}

			// Per direction: the inner hair, held near the sphere; the sphere where there is none.
			measure(centre);
			o_scalp.centre = centre;
			o_scalp.sphereRadius = radius;
			for (int b = 0; b < kBins; ++b)
				o_scalp.radii[b] = innerWeight[b] > 0.0f ? std::clamp(inner[b], kScalpBelowSphere * radius, kScalpAboveSphere * radius) : radius;
			for (int pass = 0; pass < 2; ++pass) {
				auto smoothed = o_scalp.radii;
				for (int e = 0; e < Scalp::kElevationBins; ++e) {
					for (int a = 0; a < Scalp::kAzimuthBins; ++a) {
						float sum = 0.0f;
						int n = 0;
						for (int de = -1; de <= 1; ++de) {
							const int ee = e + de;
							if (ee < 0 || ee >= Scalp::kElevationBins)
								continue;
							for (int da = -1; da <= 1; ++da) {
								sum += o_scalp.radii[ee * Scalp::kAzimuthBins + (a + da + Scalp::kAzimuthBins) % Scalp::kAzimuthBins];
								++n;
							}
						}
						smoothed[e * Scalp::kAzimuthBins + a] = sum / static_cast<float>(n);
					}
				}
				o_scalp.radii = smoothed;
			}
		}

		void Generator::PruneRedundant(Stats& o_stats)
		{
			const float close = kRedundantRadius * spacing;
			const float fragmentRadius = kFragmentRadius * spacing;
			std::vector<uint32_t> order(guides.size());
			std::iota(order.begin(), order.end(), 0u);
			std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) { return guides[a].path.back().s > guides[b].path.back().s; });

			// A sheet's long hair: its 90th percentile guide length.
			std::unordered_map<int32_t, std::vector<float>> sheetLengths;
			for (const auto& guide : guides)
				sheetLengths[guide.component].push_back(guide.path.back().s);
			std::unordered_map<int32_t, float> sheetLong;
			for (auto& [component, lengths] : sheetLengths) {
				const size_t k = lengths.size() * 9 / 10;
				std::nth_element(lengths.begin(), lengths.begin() + k, lengths.end());
				sheetLong[component] = lengths[k];
			}

			// Per sheet: overlapping cards are layers of hair, each carrying its own.
			struct Kept
			{
				Vec3 position;
				int32_t component;
			};
			PointGrid<Kept> kept(fragmentRadius);
			std::vector<CardGuide> survivors;
			survivors.reserve(guides.size());
			for (uint32_t g : order) {
				auto& guide = guides[g];
				uint32_t closeCount = 0, nearCount = 0;
				for (const auto& sample : guide.path) {
					float best = FLT_MAX;
					kept.Query(sample.position, fragmentRadius, [&](const Kept& a_q) {
						if (a_q.component == guide.component)
							best = std::min(best, (a_q.position - sample.position).LengthSquared());
					});
					closeCount += best <= close * close;
					nearCount += best <= fragmentRadius * fragmentRadius;
				}
				const auto sampleCount = static_cast<float>(guide.path.size());
				// Running alongside a longer guide, or a short fragment beside the sheet's long hair
				// (a streamline from a side edge, or the end of a lock past a transparent gap).
				const bool repeats = closeCount > kRedundantShare * sampleCount;
				const bool fragment = guide.path.back().s < kFragmentLength * sheetLong[guide.component] && nearCount > kFragmentShare * sampleCount;
				if (repeats || fragment) {
					++o_stats.redundantGuides;
					continue;
				}
				for (const auto& sample : guide.path)
					kept.Insert(sample.position, { sample.position, guide.component });
				survivors.push_back(std::move(guide));
			}
			guides = std::move(survivors);
		}

		Vec3 Generator::InitialTangent(const CardGuide& a_guide) const
		{
			const auto& path = a_guide.path;
			for (size_t i = 1; i < path.size(); ++i) {
				if (path[i].s >= std::min(1.0f, path.back().s)) {
					const Vec3 d = path[i].position - path[0].position;
					if (d.LengthSquared() > 1e-10f)
						return d.Normalized();
				}
			}
			return path.size() > 1 ? (path.back().position - path[0].position).Normalized() : kUnitZ;
		}

		void Generator::Recompute(std::vector<PathSample>& io_path) const
		{
			float s = 0.0f;
			for (size_t i = 0; i < io_path.size(); ++i) {
				if (i > 0)
					s += (io_path[i].position - io_path[i - 1].position).Length();
				io_path[i].s = s;
			}
		}

		void Generator::AttachGuides(std::vector<int32_t>& o_pointOf)
		{
			o_pointOf.assign(guides.size(), -1);
			const auto& points = settings.attachPoints;
			if (points.empty())
				return;
			for (uint32_t g = 0; g < guides.size(); ++g) {
				auto& guide = guides[g];
				float best = FLT_MAX;
				int32_t point = -1;
				bool byTip = false;
				for (uint32_t i = 0; i < points.size(); ++i) {
					const float start = (guide.path.front().position - points[i].position).Length();
					const float tip = (guide.path.back().position - points[i].position).Length();
					if (start <= points[i].radius && start < best) {
						best = start;
						point = static_cast<int32_t>(i);
						byTip = false;
					}
					if (tip <= points[i].radius && tip < best) {
						best = tip;
						point = static_cast<int32_t>(i);
						byTip = true;
					}
				}
				if (point < 0)
					continue;
				// By its tip: the guide was traced the wrong way round.
				if (byTip)
					std::ranges::reverse(guide.path);
				const Vec3 at = points[point].position;
				if ((guide.path[0].position - at).LengthSquared() > 1e-6f)
					guide.path.insert(guide.path.begin(), { at, guide.path[0].tri, 0.0f });
				Recompute(guide.path);
				guide.kind = GuideKind::Tied;
				guide.ancestor = static_cast<int32_t>(g);
				o_pointOf[g] = point;
			}
		}

		void Generator::TieAttached(const std::vector<int32_t>& a_pointOf)
		{
			// A tie per attach point, on the chain of a braid it lies on (its hair swings with it).
			std::vector<int32_t> tieOf(settings.attachPoints.size(), -1);
			for (uint32_t g = 0; g < guides.size() && g < a_pointOf.size(); ++g) {
				const int32_t point = a_pointOf[g];
				if (point < 0)
					continue;
				const Vec3 at = settings.attachPoints[point].position;
				if (tieOf[point] < 0) {
					tieOf[point] = static_cast<int32_t>(ties.size());
					Tie tie;
					tie.centre = at;
					float best = kGatherReach * kGatherReach;
					for (const auto& piece : woven) {
						if (piece.chain < 0)
							continue;
						for (uint32_t t : piece.tris) {
							if (const float d = (triCentre[t] - at).LengthSquared(); d <= best) {
								best = d;
								tie.chain = piece.chain;
							}
						}
					}
					ties.push_back(tie);
				}
				auto& guide = guides[g];
				auto& tie = ties[tieOf[point]];
				guide.tie = tieOf[point];
				++tie.tails;
				tie.radius = std::max(tie.radius, (guide.path[std::min<size_t>(1, guide.path.size() - 1)].position - at).Length());
			}
		}

		void Generator::PartDraped(const Scalp& a_scalp)
		{
			const size_t count = guides.size();
			for (size_t g = 0; g < count; ++g) {
				auto& path = guides[g].path;
				if (path.size() < 6 || std::min(a_scalp.Height(path.front().position), a_scalp.Height(path.back().position)) < kTailHeight)
					continue;
				size_t top = 0;
				for (size_t i = 2; i + 2 < path.size(); ++i)
					if (a_scalp.Height(path[i].position) < kAttachHeight && (top == 0 || path[i].position.z > path[top].position.z))
						top = i;
				if (top == 0 || std::min(path[top].s, path.back().s - path[top].s) < kTailHeight || path[top].position.z < std::max(path.front().position.z, path.back().position.z) + kTailHeight)
					continue;
				CardGuide other = guides[g];
				other.path.erase(other.path.begin() + static_cast<ptrdiff_t>(top) + 1, other.path.end());
				std::ranges::reverse(other.path);
				Recompute(other.path);
				path.erase(path.begin(), path.begin() + static_cast<ptrdiff_t>(top));
				Recompute(path);
				guides.push_back(std::move(other));
			}
		}

		void Generator::BindToScalp(const Scalp& a_scalp, Stats& o_stats)
		{
			// HairCS (2026) binds each card's guide to a root on the scalp. Here a card guide that
			// starts on the scalp grows from it. Hair gathered into woven hair (a braid, a tie) or
			// into a ponytail's tie is pulled tight to the head and stays cards; hair starting at
			// either grows from there. Any other guide that starts away from the scalp (a lower
			// layer) continues the rooted hair it starts on: the nearest hair running the same way,
			// already bound, within kMergeRadius. Chains bind over several passes (a layer under a
			// layer). What is left joins the scalp directly if close, and is dropped if not: hair
			// has to come from the head (or a tie). Hair attached by hand grows from where it was
			// attached, and takes no part in the rest.
			std::vector<int32_t> attachedTo;
			AttachGuides(attachedTo);
			FindTies(a_scalp);
			std::vector<uint32_t> floating;
			for (uint32_t g = 0; g < guides.size(); ++g) {
				auto& guide = guides[g];
				if (guide.kind == GuideKind::Tied)
					continue;
				const Vec3 start = guide.path.front().position, end = guide.path.back().position;
				const float startHeight = a_scalp.Height(start), endHeight = a_scalp.Height(end);
				const bool below = startHeight > kAttachHeight && endHeight < std::min(kFlipHeight, startHeight - 0.2f) && end.z - start.z > kFlipRise * guide.path.back().s;
				const bool standing = startHeight > kStandHeight && endHeight < kAttachHeight && (start - end).Normalized().Dot((end - a_scalp.centre).Normalized()) > kStandUpright;
				if (below || standing) {
					// Hair grows from the head: this was traced from its tip, out in the air below its
					// root, or straight up from it (a crest).
					std::ranges::reverse(guide.path);
					Recompute(guide.path);
				}
				const Vec3 root = guide.path[0].position;
				const float height = a_scalp.Height(root);
				if (height > kAttachHeight) {
					floating.push_back(g);
					continue;
				}
				guide.kind = GuideKind::Rooted;
				guide.ancestor = static_cast<int32_t>(g);
				if (height > 0.02f) {
					// Rise from the scalp a little upstream, so the hair leaves it at a slant.
					const Vec3 scalpRoot = a_scalp.Project(root - InitialTangent(guide) * height);
					guide.path.insert(guide.path.begin(), { scalpRoot, guide.path[0].tri, 0.0f });
					Recompute(guide.path);
				}
			}
			// (Strands that only carry cards are not seen: every piece of card goes by its own.)
			BindToWoven(a_scalp, floating, settings.carryCards);
			TieAttached(attachedTo);

			struct Anchor
			{
				uint32_t guide;
				uint32_t sample;
			};
			PointGrid<Anchor> grid(kMergeRadius);
			const auto tangentAt = [&](const CardGuide& a_guide, uint32_t a_i) {
				const auto& p = a_guide.path;
				const uint32_t lo = a_i > 0 ? a_i - 1 : 0, hi = std::min<uint32_t>(a_i + 1, static_cast<uint32_t>(p.size()) - 1);
				const Vec3 d = p[hi].position - p[lo].position;
				return d.LengthSquared() > 1e-12f ? d.Normalized() : kZero;
			};
			// The way a path runs over the stretch up to a sample, or on from it: at a card's very end
			// it may curl round, and hair joined to that would turn back.
			const auto stretchAt = [&](const std::vector<PathSample>& a_path, uint32_t a_i, float a_reach) {
				uint32_t j = a_i;
				if (a_reach < 0.0f)
					while (j > 0 && a_path[a_i].s - a_path[j].s < -a_reach)
						--j;
				else
					while (j + 1 < a_path.size() && a_path[j].s - a_path[a_i].s < a_reach)
						++j;
				const Vec3 d = (a_path[j].position - a_path[a_i].position) * (a_reach < 0.0f ? -1.0f : 1.0f);
				return d.LengthSquared() > 1e-12f ? d.Normalized() : kZero;
			};
			const auto insert = [&](uint32_t a_g, uint32_t a_from) {
				const auto& path = guides[a_g].path;
				for (uint32_t i = a_from; i < path.size(); ++i)
					grid.Insert(path[i].position, { a_g, i });
			};
			const auto bound = [](const CardGuide& a_guide) { return a_guide.kind == GuideKind::Rooted || a_guide.kind == GuideKind::Merged || a_guide.kind == GuideKind::Bridged; };
			// Eases the end of a path (over a few units) so that it arrives at a_target.
			const auto easeEnd = [](std::vector<PathSample>& io_path, const Vec3& a_target) {
				const float endS = io_path.back().s;
				const Vec3 offset = a_target - io_path.back().position;
				const float blend = std::min(std::max(2.0f * offset.Length(), 1.0f), endS);
				for (auto& sample : io_path)
					sample.position += blend > 1e-4f ? offset * Smoothstep((sample.s - (endS - blend)) / blend) : offset;
			};
			// Gathered hair is bound too: a layer under it is gathered with it.
			// So is hair growing from a tie: a tail's lower layers carry it on.
			const auto anchors = [&](const CardGuide& a_guide) { return bound(a_guide) || a_guide.kind == GuideKind::Gathered || a_guide.kind == GuideKind::Tied; };
			for (uint32_t g = 0; g < guides.size(); ++g)
				if (anchors(guides[g]) && attachedTo[g] < 0)
					insert(g, 0);

			for (uint32_t pass = 0; pass < kMergePasses && !floating.empty(); ++pass) {
				// Where bound hair ends, this pass.
				PointGrid<uint32_t> tips(kContinueRadius);
				for (uint32_t g = 0; g < guides.size(); ++g)
					if (bound(guides[g]))
						tips.Insert(guides[g].path.back().position, g);
				std::vector<bool> extended(guides.size(), false);

				std::vector<uint32_t> boundNow, left;
				std::vector<std::pair<uint32_t, uint32_t>> grown;  // guide, first new sample
				for (uint32_t g : floating) {
					auto& guide = guides[g];
					const Vec3 p0 = guide.path[0].position;
					const Vec3 t0 = InitialTangent(guide), onward = stretchAt(guide.path, 0, kMergeStretch);

					// Bound hair ending where this guide starts carries on into it: every lock that
					// gathers into a tie continues down the tail, not just the nearest one.
					std::vector<uint32_t> feeding;
					tips.Query(p0, kContinueRadius, [&](const uint32_t& a_h) {
						const auto& other = guides[a_h];
						if (extended[a_h] || !bound(other))
							return;
						const uint32_t last = static_cast<uint32_t>(other.path.size()) - 1;
						const Vec3 tip = other.path[last].position;
						const Vec3 tq = tangentAt(other, last);
						if ((p0 - tip).Length() <= kContinueRadius && tq.Dot(t0) >= kMergeAlignment && (p0 - tip).Dot(tq) >= -1.0f && stretchAt(other.path, last, -kMergeStretch).Dot(onward) >= 0.0f)
							feeding.push_back(a_h);
					});
					if (!feeding.empty()) {
						for (uint32_t h : feeding) {
							auto& other = guides[h];
							const auto first = static_cast<uint32_t>(other.path.size()) - 1;
							easeEnd(other.path, p0);
							other.path.pop_back();  // now at p0, which this guide's path starts with
							other.path.insert(other.path.end(), guide.path.begin(), guide.path.end());
							Recompute(other.path);
							extended[h] = true;
							grown.emplace_back(h, first);
						}
						guide.kind = GuideKind::Continued;
						continue;
					}

					float bestCost = FLT_MAX;
					Anchor best{};
					grid.Query(p0, kMergeRadius, [&](const Anchor& a_anchor) {
						const auto& other = guides[a_anchor.guide];
						if (!anchors(other) || a_anchor.sample >= other.path.size())
							return;
						const Vec3 q = other.path[a_anchor.sample].position;
						const Vec3 tq = tangentAt(other, a_anchor.sample);
						const float distance = (p0 - q).Length();
						const float agreement = tq.Dot(t0);
						if (distance > kMergeRadius || agreement < kMergeAlignment || (p0 - q).Dot(tq) < -0.5f || stretchAt(other.path, a_anchor.sample, -kMergeStretch).Dot(onward) < 0.0f)
							return;
						const float cost = distance + kMergeTurnCost * (1.0f - agreement);
						if (cost < bestCost) {
							bestCost = cost;
							best = a_anchor;
						}
					});
					if (bestCost == FLT_MAX) {
						left.push_back(g);
						continue;
					}

					// The bound hair up to the anchor, eased over to this guide's start, then this guide.
					const auto& upstream = guides[best.guide];
					std::vector<PathSample> path(upstream.path.begin(), upstream.path.begin() + best.sample + 1);
					easeEnd(path, p0);
					path.pop_back();  // now at p0, which the guide's own path starts with
					path.insert(path.end(), guide.path.begin(), guide.path.end());
					Recompute(path);
					guide.kind = upstream.kind == GuideKind::Tied                            ? GuideKind::Tied :
					             upstream.kind == GuideKind::Gathered && !ChosenAsStrands(g) ? GuideKind::Gathered :
					                                                                           GuideKind::Merged;
					guide.tie = upstream.tie;
					guide.ancestor = upstream.ancestor;
					guide.path = std::move(path);
					boundNow.push_back(g);
				}
				for (uint32_t g : boundNow)
					insert(g, 0);
				for (const auto& [g, first] : grown)
					insert(g, first);
				const bool progress = left.size() < floating.size();
				floating = std::move(left);
				if (!progress)
					break;
			}

			// Short hair at woven hair that carries on no other is a tail of its own: a braid's tuft.
			BindToWoven(a_scalp, floating, true);

			for (uint32_t g : floating) {
				auto& guide = guides[g];
				const Vec3 root = guide.path[0].position;
				const float height = a_scalp.Height(root);
				if (height > kMaxBridgeHeight || guide.path.back().s < kMinMergedTail) {
					guide.kind = GuideKind::Dropped;
					continue;
				}
				// A Hermite curve up from the scalp, arriving along the guide.
				const Vec3 t0 = InitialTangent(guide);
				const Vec3 scalpRoot = a_scalp.Project(root - t0 * height);
				const float span = (root - scalpRoot).Length();
				const Vec3 normal = (scalpRoot - a_scalp.centre).Normalized();
				if (normal.z < kUnderHead) {
					// The neck is there: a wisp below the hairline grows from where its card starts, as a tail does.
					guide.kind = GuideKind::Tied;
					guide.tie = static_cast<int32_t>(ties.size());
					guide.ancestor = static_cast<int32_t>(g);
					Tie tie;
					tie.centre = root;
					tie.tails = 1;
					ties.push_back(tie);
					continue;
				}
				const Vec3 startTangent = (t0 - normal * t0.Dot(normal) + normal * 0.5f).Normalized() * span;
				const Vec3 endTangent = t0 * span;
				const auto count = static_cast<uint32_t>(std::max(2.0f, std::ceil(span / step)));
				std::vector<PathSample> bridge;
				for (uint32_t i = 0; i < count; ++i) {
					const float u = static_cast<float>(i) / count;
					const float u2 = u * u, u3 = u2 * u;
					const Vec3 p = scalpRoot * (2 * u3 - 3 * u2 + 1) + startTangent * (u3 - 2 * u2 + u) + root * (-2 * u3 + 3 * u2) + endTangent * (u3 - u2);
					bridge.push_back({ p, guide.path[0].tri, 0.0f });
				}
				guide.path.insert(guide.path.begin(), bridge.begin(), bridge.end());
				Recompute(guide.path);
				guide.kind = GuideKind::Bridged;
				guide.ancestor = static_cast<int32_t>(g);
			}

			for (const auto& guide : guides) {
				o_stats.rootedGuides += guide.kind == GuideKind::Rooted;
				o_stats.mergedGuides += guide.kind == GuideKind::Merged;
				o_stats.bridgedGuides += guide.kind == GuideKind::Bridged;
				o_stats.continuedGuides += guide.kind == GuideKind::Continued;
				o_stats.droppedGuides += guide.kind == GuideKind::Dropped;
				o_stats.gatheredGuides += guide.kind == GuideKind::Gathered;
				o_stats.tiedGuides += guide.kind == GuideKind::Tied;
			}
		}

		void Generator::ResolveChoices()
		{
			choice.assign(tris.size(), RegionChoice::Auto);
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (t < settings.triangleRegions.size() && settings.triangleRegions[t] != RegionChoice::Auto) {
					choice[t] = settings.triangleRegions[t];
					continue;
				}
				if (settings.excludeUV.empty() && settings.chainUV.empty())
					continue;
				const auto& v = tris[t].v;
				if (v[0] >= mesh.uvs.size() || v[1] >= mesh.uvs.size() || v[2] >= mesh.uvs.size())
					continue;
				const Vec2 uv = (mesh.uvs[v[0]] + mesh.uvs[v[1]] + mesh.uvs[v[2]]) / 3.0f;
				const auto inside = [&](const std::vector<UVRect>& a_rects) { return std::ranges::any_of(a_rects, [&](const UVRect& r) { return r.Contains(uv.x, uv.y); }); };
				if (inside(settings.chainUV))
					choice[t] = RegionChoice::Chain;
				else if (inside(settings.excludeUV))
					choice[t] = RegionChoice::Cards;
			}
		}

		uint16_t Generator::DominantBone(uint32_t a_tri) const
		{
			const bool skinned = mesh.boneIndices.size() == mesh.positions.size() && mesh.boneWeights.size() == mesh.positions.size();
			const int32_t head = FindHeadBone();
			if (!skinned)
				return static_cast<uint16_t>(std::max(head, 0));
			std::array<std::pair<uint16_t, float>, 12> influences{};
			size_t count = 0;
			for (uint32_t v : tris[a_tri].v) {
				for (int j = 0; j < 4; ++j) {
					const float w = mesh.boneWeights[v][j];
					if (!(w > 0.0f))
						continue;
					const uint16_t bone = mesh.boneIndices[v][j];
					auto it = std::find_if(influences.begin(), influences.begin() + count, [&](const auto& e) { return e.first == bone; });
					if (it != influences.begin() + count)
						it->second += w;
					else
						influences[count++] = { bone, w };
				}
			}
			if (count == 0)
				return static_cast<uint16_t>(std::max(head, 0));
			return std::max_element(influences.begin(), influences.begin() + count, [](const auto& l, const auto& r) { return l.second < r.second; })->first;
		}

		void Generator::StudyStyle(const Scalp& a_scalp, const std::vector<uint8_t>& a_wovenTri)
		{
			const auto triCount = static_cast<uint32_t>(tris.size());
			worn.assign(triCount, Worn::Loose);
			gathers.clear();

			// Streamlines over every sheet, whatever it turns out to be.
			SeedRoots();
			SeedFill(false);
			// Not the hair filling out others: it is loose, and waves lying across it are not plaited for that.
			std::erase_if(guides, [&](const CardGuide& a_guide) { return a_guide.path.empty() || tris[a_guide.path.front().tri].filler; });
			Stats unused;
			PruneRedundant(unused);
			std::vector<CardGuide> studyGuides = std::move(guides);
			guides.clear();
			std::ranges::fill(visits, uint16_t{ 0 });
			if (studyGuides.empty())
				return;

			// Each streamline thinned to samples kStudyStep apart, with the hair's height there.
			struct Sample
			{
				Vec3 p, tangent, normal;
				uint32_t tri = 0;
				float s = 0.0f, height = 0.0f;
				bool hangs = false;
			};
			struct Line
			{
				uint32_t first = 0, count = 0;
				float length = 0.0f;
				float fade[2]{};  // how far the paint fades out past its start and its end
				bool open[2]{};   // no other hair lies past its start, or its end
				float crossing = 0.0f;
				bool flowing = false;  // long, and side by side with all it touches
			};
			std::vector<Sample> at;
			std::vector<uint32_t> lineOf;
			std::vector<Line> all(studyGuides.size());
			for (uint32_t l = 0; l < studyGuides.size(); ++l) {
				const auto& path = studyGuides[l].path;
				Line& line = all[l];
				line.first = static_cast<uint32_t>(at.size());
				line.length = path.back().s;
				float next = 0.0f;
				for (size_t i = 0; i < path.size(); ++i) {
					if (path[i].s < next - 1e-4f && i + 1 < path.size())
						continue;
					next = path[i].s + kStudyStep;
					Sample sample;
					sample.p = path[i].position;
					sample.tri = path[i].tri;
					sample.s = path[i].s;
					sample.normal = tris[path[i].tri].normal;
					sample.tangent = (path[std::min(i + 1, path.size() - 1)].position - path[i > 0 ? i - 1 : 0].position).Normalized();
					sample.height = a_scalp.Height(sample.p);
					// Off the head, or down the neck: the nape's own hair, below the skull but close, is on it.
					sample.hangs = sample.height >= kHangingHeight || (Hangs(a_scalp, sample.p) && sample.height >= 0.75f * kHangingHeight);
					at.push_back(sample);
					lineOf.push_back(l);
				}
				line.count = static_cast<uint32_t>(at.size()) - line.first;
				line.fade[0] = PaintFade(path.front(), -1.0f);
				line.fade[1] = PaintFade(path.back(), 1.0f);
			}
			PointGrid<uint32_t> grid(kContactRadius);
			for (uint32_t i = 0; i < at.size(); ++i)
				grid.Insert(at[i].p, i);

			// Whether hair ends in the open, and how much of it lies against hair running across it.
			for (uint32_t l = 0; l < all.size(); ++l) {
				Line& line = all[l];
				const int32_t component = studyGuides[l].component;
				for (int end = 0; end < 2; ++end) {
					const Sample& tip = at[line.first + (end ? line.count - 1 : 0)];
					const Vec3 past = tip.p + tip.tangent * (end ? kPastTip : -kPastTip);
					bool other = false;
					grid.Query(past, kContactRadius, [&](const uint32_t& a_q) {
						other = other || (lineOf[a_q] != l && (tris[at[a_q].tri].component != component) && (at[a_q].p - past).LengthSquared() <= kContactRadius * kContactRadius);
					});
					line.open[end] = !other;
				}
				uint32_t across = 0;
				for (uint32_t i = line.first; i < line.first + line.count; ++i) {
					uint32_t touching = 0, turned = 0;
					grid.Query(at[i].p, kContactRadius, [&](const uint32_t& a_q) {
						if (tris[at[a_q].tri].component == component || (at[a_q].p - at[i].p).LengthSquared() > kContactRadius * kContactRadius)
							return;
						++touching;
						turned += std::abs(at[a_q].tangent.Dot(at[i].tangent)) < 0.8f;
					});
					across += touching > 0 && 3 * turned >= touching;
				}
				line.crossing = static_cast<float>(across) / static_cast<float>(line.count);
			}

			// Woven or loose, first by itself: hair painted to a tip, or ending in the open, is loose; hair
			// cut off square at both ends, tucked under hair crossing it, is a lobe of a braid or a bun.
			std::vector<float> label(all.size()), weight(all.size());
			enum class Why : uint8_t
			{
				None,
				Shaped,
				Looped,
				Tucked,
				Lobe,
				Interlaced,
				Bent
			};
			std::vector<Why> why(all.size(), Why::None);
			for (uint32_t l = 0; l < all.size(); ++l) {
				Line& line = all[l];
				uint32_t shaped = 0, hugging = 0;
				float turn = 0.0f;
				for (uint32_t i = line.first; i < line.first + line.count; ++i) {
					shaped += a_wovenTri[at[i].tri];
					hugging += !at[i].hangs;
				}
				if (line.count > 2)
					for (uint32_t i = line.first + 1; i < line.first + line.count; ++i)
						turn += std::acos(std::clamp(at[i].tangent.Dot(at[i - 1].tangent), -1.0f, 1.0f));
				const bool onHead = hugging == line.count;
				const float size = std::min(line.length, 6.0f);
				float freeEnd = 0.0f;
				for (int end = 0; end < 2; ++end)
					freeEnd = std::max(freeEnd, std::max(line.fade[end], line.open[end] ? 0.8f : 0.0f));
				// A roll or a loop: off the head and back to it, tucked in, whatever its paint does.
				const Sample& start = at[line.first];
				const Sample& finish = at[line.first + line.count - 1];
				const Vec3 chord = finish.p - start.p;
				float bulge = 0.0f, highest = 0.0f, lowest = FLT_MAX;
				for (uint32_t i = line.first; i < line.first + line.count; ++i) {
					const Vec3 d = at[i].p - start.p;
					const float t = std::clamp(d.Dot(chord) / std::max(chord.LengthSquared(), 1e-6f), 0.0f, 1.0f);
					bulge = std::max(bulge, (d - chord * t).Length());
					highest = std::max(highest, at[i].height);
					lowest = std::min(lowest, at[i].p.z);
				}
				const bool under = line.length >= kUnderLength && line.crossing < 0.12f && std::max(start.p.z, finish.p.z) > headCentre.z && lowest < headCentre.z - kUnderBelow;
				Vec3 turned;
				for (uint32_t i = line.first + 1; i < line.first + line.count; ++i)
					turned += at[i - 1].tangent.Cross(at[i].tangent);
				const bool looped = !under && line.length >= 4.0f && chord.Length() < 0.62f * line.length && bulge >= 1.5f && turned.Length() >= kLoopTurn && highest >= 1.5f && std::max(start.height, finish.height) < std::min(0.8f * highest, 3.5f);
				// Tucked: an end turning in towards the head under other hair.
				bool tucked[2]{};
				for (int end = 0; end < 2; ++end) {
					const uint32_t tip = line.first + (end ? line.count - 1 : 0), back = end ? tip - std::min(line.count - 1, 4u) : tip + std::min(line.count - 1, 4u);
					const float run = std::abs(at[tip].s - at[back].s);
					if (run < 1.0f || at[back].height - at[tip].height < 0.3f * run || at[back].height < 1.0f)
						continue;
					const Vec3 out = (at[tip].p - a_scalp.centre).Normalized();
					grid.Query(at[tip].p, 2.5f, [&](const uint32_t& a_q) {
						const Vec3 d = at[a_q].p - at[tip].p;
						const float rise = d.Dot(out);
						tucked[end] = tucked[end] || (lineOf[a_q] != l && rise > 0.4f && rise < 2.5f && (d - out * rise).Length() < 0.6f);
					});
				}
				const auto hangsFree = [&](int a_end) { return (a_end ? finish : start).hangs && (a_end ? finish : start).height >= 2.0f; };
				const bool tuckedIn = line.length >= 4.0f && ((tucked[0] && (!hangsFree(1) || line.length < 14.0f)) || (tucked[1] && (!hangsFree(0) || line.length < 14.0f)));
				// Long hair running side by side with all it touches: a tail or a curtain, never a lobe.
				const bool flowing = ((line.length >= 14.0f && line.crossing < 0.12f) || (line.length >= 20.0f && line.crossing < 0.35f)) && (under || hangsFree(0) || hangsFree(1));
				const float farthest = std::max(start.hangs && line.fade[0] > 0.5f ? start.height : 0.0f, finish.hangs && line.fade[1] > 0.5f ? finish.height : 0.0f);
				if (looped) {
					why[l] = Why::Looped;
					label[l] = 1.0f;
					weight[l] = 1.5f * size;
				} else if (2 * shaped > line.count) {
					why[l] = Why::Shaped;
					label[l] = 1.0f;
					weight[l] = 2.0f * size;
				} else if (flowing) {
					line.flowing = true;
					label[l] = -1.0f;
					weight[l] = std::min(line.length, 20.0f);
				} else if (freeEnd > 0.5f) {
					// Short hair crossing its neighbours all along is a lobe however its ends are painted.
					const bool lobe = line.crossing > 0.5f && line.length < 8.0f && !(line.open[0] && line.fade[0] > 0.5f) && !(line.open[1] && line.fade[1] > 0.5f);
					label[l] = lobe || tuckedIn ? 1.0f : -1.0f;
					why[l] = lobe ? Why::Lobe : tuckedIn ? Why::Tucked :
					                                       Why::None;
					weight[l] = tuckedIn ? 0.5f * size :
					            lobe     ? 0.4f * size * line.crossing :
					                       std::min(line.length, 20.0f) * (onHead ? 0.4f : 1.0f) * freeEnd * (1.0f - 0.7f * line.crossing) * (farthest >= 2.5f && line.length > 8.0f ? 3.0f : 1.0f);
				} else {
					const float bent = std::clamp((turn - 0.5f) / 1.0f, 0.0f, 1.0f);
					const float interlaced = std::clamp(line.crossing * 2.0f - 0.2f, 0.0f, 1.0f);
					const float evidence = std::max(interlaced, onHead ? 0.0f : 0.5f * bent);
					label[l] = evidence > 0.05f ? 1.0f : 0.0f;
					why[l] = interlaced >= 0.3f ? Why::Interlaced : evidence > 0.05f ? Why::Bent :
					                                                                   Why::None;
					weight[l] = size * std::max(evidence, 0.05f) * (1.0f - freeEnd);
				}
			}

			// Then together: hair goes with the hair it touches, its own sheet's most of all, so a
			// braid or a cap is one thing from end to end.
			std::vector<std::vector<std::pair<uint32_t, float>>> touching(all.size());
			{
				std::unordered_map<uint32_t, float> row;
				for (uint32_t l = 0; l < all.size(); ++l) {
					row.clear();
					for (uint32_t i = all[l].first; i < all[l].first + all[l].count; ++i) {
						grid.Query(at[i].p, kStudyReach, [&](const uint32_t& a_q) {
							const uint32_t m = lineOf[a_q];
							const float d2 = (at[a_q].p - at[i].p).LengthSquared();
							if (m == l || d2 > kStudyReach * kStudyReach)
								return;
							const bool same = studyGuides[m].component == studyGuides[l].component;
							row[m] += (same ? 1.0f : 0.35f) * (1.0f - std::sqrt(d2) / kStudyReach);
						});
						// Hair with its like on the other side of the head is worn as that is.
						const Vec3 mirrored(2.0f * headCentre.x - at[i].p.x, at[i].p.y, at[i].p.z), way(-at[i].tangent.x, at[i].tangent.y, at[i].tangent.z);
						if (std::abs(at[i].p.x - headCentre.x) > kMirrorFrom)
							grid.Query(mirrored, kMirrorReach, [&](const uint32_t& a_q) {
								const float d2 = (at[a_q].p - mirrored).LengthSquared();
								if (lineOf[a_q] != l && d2 <= kMirrorReach * kMirrorReach && std::abs(at[a_q].tangent.Dot(way)) > 0.8f)
									row[lineOf[a_q]] += kMirrorPull * (1.0f - std::sqrt(d2) / kMirrorReach);
							});
					}
					touching[l].assign(row.begin(), row.end());
					std::ranges::sort(touching[l]);
				}
			}
			const auto smooth = [&](const std::vector<float>& a_label, const std::vector<float>& a_weight, float a_pull, std::vector<float>& io_x) {
				for (uint32_t pass = 0; pass < kStudyPasses; ++pass) {
					for (uint32_t l = 0; l < all.size(); ++l) {
						float sum = a_weight[l] * a_label[l], total = a_weight[l] + 1e-6f;
						for (const auto& [m, w] : touching[l]) {
							sum += a_pull * w * io_x[m];
							total += a_pull * w;
						}
						io_x[l] = sum / total;
					}
				}
			};
			PointGrid<Vec3> solidAt(kStudyReach);
			for (uint32_t t = 0; t < triCount; ++t)
				if (tris[t].strandTube)
					solidAt.Insert(triCentre[t], triCentre[t]);
			for (uint32_t l = 0; l < all.size(); ++l) {
				uint32_t beside = 0;
				for (uint32_t i = all[l].first; i < all[l].first + all[l].count; ++i) {
					beside += Near(solidAt, at[i].p, kContactRadius);
				}
				const float share = static_cast<float>(beside) / static_cast<float>(all[l].count);
				const float touch = share > 0.4f ? share * std::min(all[l].length, 6.0f) : 0.0f;
				label[l] = (label[l] * weight[l] + touch) / std::max(weight[l] + touch, 1e-6f);
				weight[l] += touch;
			}
			std::vector<float> wovenScores = label;
			smooth(label, weight, kStudyPull, wovenScores);
			for (uint32_t l = 0; l < all.size(); ++l)
				if (all[l].flowing)
					wovenScores[l] = std::min(wovenScores[l], -0.1f);
			// A braid or a bun shows itself in more than hair ending under other hair, as a layered cut's
			// does everywhere: woven hair in one place is only so if enough of it is shaped like a plait's
			// lobes, looped, or crossed by other hair. The end of a braid too loose to tell goes with the
			// rest of it.
			{
				DisjointSets sets(all.size());
				for (uint32_t l = 0; l < all.size(); ++l)
					for (const auto& [m, w] : touching[l])
						if (wovenScores[l] > kWovenAbove && wovenScores[m] > kWovenAbove && w > 1.0f)
							sets.Unite(l, m);
				struct Bunch
				{
					uint32_t count = 0;
					float length = 0.0f, sure = 0.0f, hanging = 0.0f, crossed = 0.0f;
					bool kept = false;
				};
				std::unordered_map<uint32_t, Bunch> bunches;
				for (uint32_t l = 0; l < all.size(); ++l) {
					if (wovenScores[l] <= kWovenAbove)
						continue;
					Bunch& bunch = bunches[sets.Find(l)];
					++bunch.count;
					bunch.length += all[l].length;
					bunch.sure += why[l] == Why::Shaped || why[l] == Why::Looped || why[l] == Why::Lobe || why[l] == Why::Interlaced ? all[l].length : 0.0f;
					bunch.crossed += why[l] == Why::Shaped || why[l] == Why::Looped ? 0.0f : all[l].length;
					for (uint32_t i = all[l].first; i < all[l].first + all[l].count; ++i)
						bunch.hanging += at[i].hangs ? all[l].length / static_cast<float>(all[l].count) : 0.0f;
				}
				const auto hangs = [](const Bunch& a_b) { return a_b.hanging > 0.6f * a_b.length; };
				// How wide the hair round a point is, across the way it spreads most.
				const auto widthAt = [&](const Vec3& a_p) {
					std::array<double, 3> mean{};
					std::array<std::array<double, 3>, 3> moment{};
					double count = 0.0;
					grid.Query(a_p, kLocalRadius, [&](const uint32_t& a_q) {
						if ((at[a_q].p - a_p).LengthSquared() > kLocalRadius * kLocalRadius)
							return;
						count += 1.0;
						for (int r = 0; r < 3; ++r) {
							mean[r] += at[a_q].p[r];
							for (int c = 0; c < 3; ++c)
								moment[r][c] += static_cast<double>(at[a_q].p[r]) * at[a_q].p[c];
						}
					});
					for (int r = 0; r < 3; ++r)
						for (int c = 0; c < 3; ++c)
							moment[r][c] = moment[r][c] / count - mean[r] / count * (mean[c] / count);
					std::array<double, 3> values{};
					std::array<Vec3, 3> axes{};
					SymmetricEigen(moment, values, axes);
					return 2.0f * std::sqrt(static_cast<float>(std::max(values[1], 0.0)));
				};
				const auto middle = [&](uint32_t a_l) -> const Vec3& { return at[all[a_l].first + all[a_l].count / 2].p; };
				// A long narrow bundle of short pieces, each tucked under the next, is a plait.
				const auto plait = [&](uint32_t a_root, const Bunch& a_b) {
					if (a_b.count < kMinPlaitLines || !hangs(a_b))
						return false;
					float low = FLT_MAX, high = -FLT_MAX;
					uint32_t tuckedIn = 0;
					std::vector<float> widths;
					for (uint32_t l = 0; l < all.size(); ++l) {
						if (wovenScores[l] <= kWovenAbove || sets.Find(l) != a_root)
							continue;
						for (uint32_t i = all[l].first; i < all[l].first + all[l].count; ++i) {
							low = std::min(low, at[i].p.z);
							high = std::max(high, at[i].p.z);
						}
						tuckedIn += why[l] != Why::None && why[l] != Why::Bent;
						widths.push_back(widthAt(middle(l)));
					}
					std::ranges::nth_element(widths, widths.begin() + widths.size() / 2);
					return high - low >= kMinPlaitDrop && a_b.length <= kPlaitPiece * (high - low) * static_cast<float>(a_b.count) &&
					       static_cast<float>(tuckedIn) >= kPlaitTucked * static_cast<float>(a_b.count) && widths[widths.size() / 2] <= kPlaitWidth;
				};
				float whole = 0.0f;
				for (const Line& line : all)
					whole += line.length;
				// A few locks lying across each other on the head are a layered cut, not a plait.
				const auto stray = [&](const Bunch& a_b) { return a_b.crossed > 0.85f * a_b.length && a_b.hanging < 0.4f * a_b.length && a_b.length < kStrayShare * whole; };
				std::vector<uint32_t> plaits;
				for (auto& [root, bunch] : bunches) {
					bunch.kept = bunch.count >= kMinWovenLines && bunch.sure >= kMinWovenSure * bunch.length && !stray(bunch);
					if (!bunch.kept && plait(root, bunch)) {
						bunch.kept = true;
						plaits.push_back(root);
					}
				}
				// The rest of such a plait: hair hanging in the same narrow bundle, between its pieces.
				for (bool grown = !plaits.empty(); grown;) {
					grown = false;
					for (uint32_t l = 0; l < all.size(); ++l) {
						if (wovenScores[l] > kWovenAbove)
							continue;
						float total = 1e-6f, among = 0.0f;
						uint32_t into = UINT32_MAX, hanging = 0;
						for (const auto& [m, w] : touching[l]) {
							total += w;
							if (wovenScores[m] > kWovenAbove && std::ranges::find(plaits, sets.Find(m)) != plaits.end()) {
								among += w;
								into = m;
							}
						}
						if (among < kPlaitTakes * total)
							continue;
						for (uint32_t i = all[l].first; i < all[l].first + all[l].count; ++i)
							hanging += at[i].hangs;
						if (10 * hanging < 8 * all[l].count || widthAt(middle(l)) > kPlaitWidth)
							continue;
						wovenScores[l] = 0.1f;
						sets.Unite(l, into);
						std::ranges::for_each(plaits, [&](uint32_t& io_root) { io_root = sets.Find(io_root); });
						Bunch& bunch = bunches[sets.Find(l)];
						bunch.kept = grown = true;
					}
				}
				for (bool grown = true; grown;) {
					grown = false;
					PointGrid<uint32_t> braids(kBraidGap);
					for (uint32_t i = 0; i < at.size(); ++i) {
						if (wovenScores[lineOf[i]] <= kWovenAbove)
							continue;
						if (const Bunch& bunch = bunches[sets.Find(lineOf[i])]; bunch.kept && hangs(bunch))
							braids.Insert(at[i].p, i);
					}
					for (uint32_t i = 0; i < at.size(); ++i) {
						if (wovenScores[lineOf[i]] <= kWovenAbove)
							continue;
						Bunch& bunch = bunches[sets.Find(lineOf[i])];
						if (bunch.kept || !hangs(bunch))
							continue;
						braids.Query(at[i].p, kBraidGap, [&](const uint32_t& a_q) { bunch.kept = bunch.kept || (at[a_q].p - at[i].p).LengthSquared() <= kBraidGap * kBraidGap; });
						grown = grown || bunch.kept;
					}
				}
				for (uint32_t l = 0; l < all.size(); ++l) {
					if (wovenScores[l] > kWovenAbove && !bunches[sets.Find(l)].kept)
						wovenScores[l] = -1.0f;
				}
			}
			// Where hair is gathered: the places hair lying on the head runs to from all round (by either
			// end: a tight cap's cards run either way), and hair leaves the head from, or is knotted. Hair
			// hanging down runs off the head side by side instead, and hair starting at a crown leaves
			// the head elsewhere.
			struct Arrival
			{
				Vec3 p, from;
				float weight = 0.0f;
				uint32_t line = 0;
				bool byTip = false;  // the way the hair runs, so far as that is known
			};
			std::vector<Arrival> arrivals;
			struct Leaving
			{
				Vec3 p;
				uint32_t line = 0;
			};
			std::vector<Leaving> leaving;
			std::vector<std::pair<uint32_t, uint32_t>> lying(all.size(), { 0, 0 });  // each line's longest stretch on the head, [first, end)
			for (uint32_t l = 0; l < all.size(); ++l) {
				if (wovenScores[l] > kWovenAbove)
					continue;
				const uint32_t first = all[l].first, end = first + all[l].count;
				uint32_t a = first, best = 0;
				while (a < end) {
					if (at[a].hangs) {
						++a;
						continue;
					}
					uint32_t b = a;
					while (b < end && !at[b].hangs)
						++b;
					if (b - a > best) {
						best = b - a;
						lying[l] = { a, b };
					}
					a = b;
				}
				const auto [from, to] = lying[l];
				if (to == from) {
					// All of it off the head: it leaves from its end nearer the scalp.
					const Sample& s = at[first].height < at[end - 1].height ? at[first] : at[end - 1];
					if (all[l].length >= kTailLength)
						leaving.push_back({ s.p, l });
					continue;
				}
				const float before = at[from].s - at[first].s, after = at[end - 1].s - at[to - 1].s;
				if (after >= kTailLength)
					leaving.push_back({ at[to - 1].p, l });
				if (before >= kTailLength)
					leaving.push_back({ at[from].p, l });
				const float run = at[to - 1].s - at[from].s;
				if (run < kMinGatheredRun)
					continue;
				const float w = std::min(run, 6.0f);
				if (to == end || after > before || (before < 1.0f && after < 1.0f))
					if (!(to == end && before >= kTailLength))
						arrivals.push_back({ at[to - 1].p, at[from].p, w, l, true });
				if (from == first || before > after || (before < 1.0f && after < 1.0f))
					if (!(from == first && after >= kTailLength))
						arrivals.push_back({ at[from].p, at[to - 1].p, w, l, false });
			}
			PointGrid<uint32_t> arrivalGrid(kGatherRadius), leavingGrid(kGatherRadius);
			for (uint32_t i = 0; i < arrivals.size(); ++i)
				arrivalGrid.Insert(arrivals[i].p, i);
			for (uint32_t i = 0; i < leaving.size(); ++i)
				leavingGrid.Insert(leaving[i].p, i);
			const auto judge = [&](Vec3 a_p) {
				Gather g;
				std::vector<uint32_t> within;
				for (int pass = 0; pass < 4; ++pass) {
					within.clear();
					Vec3 mean;
					float total = 0.0f;
					arrivalGrid.Query(a_p, kGatherRadius, [&](const uint32_t& a_i) {
						if ((arrivals[a_i].p - a_p).LengthSquared() > kGatherRadius * kGatherRadius)
							return;
						within.push_back(a_i);
						mean += arrivals[a_i].p * arrivals[a_i].weight;
						total += arrivals[a_i].weight;
					});
					if (within.empty())
						return g;
					a_p = mean / total;
				}
				g.centre = a_p;
				const Vec3 up = (a_p - a_scalp.centre).Normalized();
				Vec3 sum;
				for (uint32_t i : within) {
					const Arrival& a = arrivals[i];
					Vec3 d = a.from - a_p;
					d -= up * d.Dot(up);
					if (d.Length() < 1.0f)
						continue;
					sum += d.Normalized() * a.weight;
					g.weight += a.weight;
					++g.arriving;
					g.byTip += a.byTip;
					g.fringe += a.from.y - a_scalp.centre.y > 0.6f * a_scalp.sphereRadius && a.from.z < a_scalp.centre.z + 0.45f * a_scalp.sphereRadius;
				}
				g.spread = g.weight > 0.0f ? 1.0f - sum.Length() / g.weight : 0.0f;
				Vec3 source;
				for (uint32_t i : within)
					source += arrivals[i].byTip ? arrivals[i].from / static_cast<float>(std::max(g.byTip, 1u)) : kZero;
				for (uint32_t i : within)
					g.reach += arrivals[i].byTip ? (arrivals[i].from - source).LengthSquared() / static_cast<float>(std::max(g.byTip, 1u)) : 0.0f;
				g.reach = std::sqrt(g.reach);
				arrivalGrid.Query(a_p, 2.0f * kGatherRadius, [&](const uint32_t& a_i) {
					const bool within2 = (arrivals[a_i].p - a_p).LengthSquared() <= 4.0f * kGatherRadius * kGatherRadius;
					g.wide += within2;
					g.wideTips += within2 && arrivals[a_i].byTip;
				});
				return g;
			};
			// What stands off the head there: hair leaving it (a tail), or a knot (a bun, a braid).
			const auto standing = [&](Gather& io_g) {
				std::unordered_set<uint32_t> seen;
				grid.Query(io_g.centre, kLeaveRadius, [&](const uint32_t& a_q) {
					if ((at[a_q].p - io_g.centre).LengthSquared() > kLeaveRadius * kLeaveRadius)
						return;
					io_g.knot += wovenScores[lineOf[a_q]] > kWovenAbove && at[a_q].height > 1.0f;
					if (at[a_q].height < kHangingHeight || !seen.insert(lineOf[a_q]).second)
						return;
					const Line& line = all[lineOf[a_q]];
					uint32_t a = a_q, b = a_q;
					while (a > line.first && at[a - 1].hangs)
						--a;
					while (b + 1 < line.first + line.count && at[b + 1].hangs)
						++b;
					io_g.leaving += at[b].s - at[a].s >= kTailLength && std::min((at[a].p - io_g.centre).Length(), (at[b].p - io_g.centre).Length()) <= kLeaveRadius;
				});
				solidAt.Query(io_g.centre, kLeaveRadius, [&](const Vec3& a_q) { io_g.knot += (a_q - io_g.centre).LengthSquared() <= kLeaveRadius * kLeaveRadius && a_scalp.Height(a_q) > 1.0f; });
				Vec3 tailSum;
				for (uint32_t l = 0; l < all.size(); ++l) {
					const uint32_t a = all[l].first, b = a + all[l].count - 1;
					const bool startsHere = (at[a].p - io_g.centre).Length() < 2.5f, endsHere = (at[b].p - io_g.centre).Length() < 2.5f;
					if (startsHere == endsHere || wovenScores[l] > kWovenAbove || all[l].length < 5.0f || !at[startsHere ? b : a].hangs)
						continue;
					const uint32_t mid = startsHere ? std::min(a + 6, b) : std::max(b - 6, a);
					++io_g.tails;
					tailSum += (at[mid].p - at[startsHere ? a : b].p).Normalized();
					io_g.tailRise += at[mid].height;
				}
				io_g.tailRise /= std::max(1.0f, static_cast<float>(io_g.tails));
				io_g.tailSpread = io_g.tails ? 1.0f - tailSum.Length() / static_cast<float>(io_g.tails) : 0.0f;
			};
			const auto isGather = [&](const Gather& a_g) {
				const bool front = a_g.centre.y - a_scalp.centre.y > 0.45f * a_scalp.sphereRadius;
				// Tips meet on the head, and few end round about: hair drawn back into a clip or a bow. They come
				// from far apart, or the hair hanging below starts there too. (Loose tips end side by side; at
				// a crown only roots meet.)
				const bool tipsMeet = !front && a_g.byTip >= 12 && 10 * a_g.byTip >= 7 * a_g.wideTips && a_scalp.Height(a_g.centre) < 1.2f && !Hangs(a_scalp, a_g.centre);
				if (tipsMeet && ((4 * a_g.byTip >= 3 * a_g.arriving && 4 * a_g.arriving >= 3 * a_g.wide && a_g.reach >= 2.2f) || a_g.tails >= 20))
					return true;
				// Hair running from the forehead to the back of the head and ending there together is tied there.
				if (!front && a_g.byTip >= 20 && 10 * a_g.byTip >= 9 * a_g.arriving && 10 * a_g.arriving >= 6 * a_g.wide && 10 * a_g.fringe >= 7 * a_g.arriving && a_scalp.Height(a_g.centre) < 1.2f)
					return true;
				if (front && 10 * a_g.fringe >= 3 * a_g.arriving)
					return false;
				// Nearly all the hair about runs to one point, and some leaves it: tied, however small the
				// tail. A crown has the first without the second.
				if (!front && a_g.arriving >= 12 && a_g.spread >= 0.5f && a_g.leaving >= 8 && a_g.arriving >= 0.7f * a_g.wide && a_scalp.Height(a_g.centre) < 1.4f)
					return true;
				// A great many tips meet from all round: a high ponytail, however little of its tail runs on
				// from the hair on the head. (At a crown they are roots.)
				if (!front && a_g.arriving >= 40 && 2 * a_g.byTip >= a_g.arriving && a_g.spread >= 0.6f && a_g.arriving >= 0.6f * a_g.wide && a_g.tails >= 5 && a_g.tailSpread < 0.2f && a_scalp.Height(a_g.centre) < 1.4f)
					return true;
				return a_g.arriving >= (a_g.knot >= 20 || 10 * a_g.arriving >= 6 * a_g.wide ? 8u : 12u) && a_g.spread >= (a_g.knot >= 20 ? 0.2f : 0.3f) && a_g.arriving >= (a_g.leaving >= 0.4f * a_g.arriving ? 0.35f : 0.5f) * a_g.wide && a_scalp.Height(a_g.centre) < 1.4f &&
				       (a_g.leaving >= std::max(8.0f, (front ? 1.5f : 0.15f) * a_g.arriving) || a_g.knot >= 20 || (a_g.tails >= 12 && a_g.tailSpread < 0.2f && !front && (a_g.tailRise >= 1.0f || (a_g.arriving >= 0.75f * a_g.wide && a_scalp.Height(a_g.centre) > 0.3f))));
			};
			std::vector<Gather> places(arrivals.size());
			for (uint32_t i = 0; i < arrivals.size(); ++i)
				places[i] = judge(arrivals[i].p);
			std::vector<uint32_t> order(places.size());
			std::iota(order.begin(), order.end(), 0u);
			const auto score = [&](const Gather& a_g) { return a_g.weight * a_g.spread; };
			std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) { return score(places[a]) > score(places[b]); });
			std::vector<Gather> tops;
			for (uint32_t i : order) {
				if (std::ranges::any_of(tops, [&](const Gather& a_g) { return (a_g.centre - places[i].centre).Length() < 1.5f * kGatherRadius; }))
					continue;
				tops.push_back(places[i]);
				standing(tops.back());
				if (isGather(tops.back()))
					gathers.push_back(tops.back());
				if (tops.size() >= kMaxGathers)
					break;
			}

			// Hair tied off the head, below the nape or over a shoulder, narrows to a waist there: all the
			// hair round about passes through it, spread much wider towards the head.
			struct Waist
			{
				Vec3 centre;
				uint32_t through = 0, around = 0;
				uint32_t ending = 0, tails = 0;  // of the hair around: ending at the waist, and hanging from it
				float narrow = 0.0f, before = 0.0f, after = 0.0f;
				float Ratio() const { return before / std::max(narrow, 0.2f); }
				float Share() const { return static_cast<float>(through) / std::max(1.0f, static_cast<float>(around)); }
			};
			std::vector<Waist> waists;
			{
				// Per streamline, its sample nearest the place looked at (valid for the current stamp).
				std::vector<std::pair<uint32_t, float>> best(all.size());
				std::vector<uint32_t> stamp(all.size(), 0), nearest;
				uint32_t now = 0;
				PointGrid<uint32_t> unwoven(kWaistRadius);
				for (uint32_t i = 0; i < at.size(); ++i)
					if (wovenScores[lineOf[i]] <= kWovenAbove)
						unwoven.Insert(at[i].p, i);
				const auto waistAt = [&](Vec3 a_p) {
					Waist waist;
					for (int pass = 0; pass < 3; ++pass) {
						nearest.clear();
						++now;
						unwoven.Query(a_p, kWaistRadius, [&](const uint32_t& a_q) {
							const float d = (at[a_q].p - a_p).LengthSquared();
							const uint32_t l = lineOf[a_q];
							if (d > kWaistRadius * kWaistRadius)
								return;
							if (stamp[l] != now) {
								stamp[l] = now;
								best[l] = { a_q, d };
								nearest.push_back(l);
							} else if (d < best[l].second)
								best[l] = { a_q, d };
						});
						if (nearest.size() < kMinWaist)
							return waist;
						Vec3 mean;
						for (uint32_t l : nearest)
							mean += at[best[l].first].p;
						a_p = mean / static_cast<float>(nearest.size());
					}
					waist.centre = a_p;
					waist.through = static_cast<uint32_t>(nearest.size());
					const uint32_t within = now++;
					unwoven.Query(a_p, 2.5f * kWaistRadius, [&](const uint32_t& a_q) {
						const uint32_t l = lineOf[a_q];
						if (stamp[l] == now || (at[a_q].p - a_p).LengthSquared() > 6.25f * kWaistRadius * kWaistRadius)
							return;
						const bool passes = stamp[l] == within;
						stamp[l] = now;
						++waist.around;
						const Sample *nearEnd = &at[all[l].first], *farEnd = &at[all[l].first + all[l].count - 1];
						if ((farEnd->p - a_p).LengthSquared() < (nearEnd->p - a_p).LengthSquared())
							std::swap(nearEnd, farEnd);
						const float gap = (nearEnd->p - a_p).Length();
						if (gap < kShortOfTie && (farEnd->p - a_p).Length() > 2.5f * kWaistRadius && farEnd->hangs && farEnd->height > std::max(nearEnd->height + 1.0f, kTailHeight) && farEnd->p.z < nearEnd->p.z)
							++waist.tails;
						else
							waist.ending += gap < (passes ? 1.25f * kWaistRadius : kShortOfTie);
					});
					// Spread of the hair passing here, and kWaistSpan along it either way; its start is
					// the end nearer the head's top.
					std::vector<Vec3> here, up, down;
					for (uint32_t l : nearest) {
						const uint32_t q = best[l].first;
						const uint32_t first = all[l].first, last = first + all[l].count - 1, span = static_cast<uint32_t>(kWaistSpan / kStudyStep);
						const bool forward = at[first].p.z >= at[last].p.z;
						here.push_back(at[q].p);
						if (q >= first + span)
							(forward ? up : down).push_back(at[q - span].p);
						if (q + span <= last)
							(forward ? down : up).push_back(at[q + span].p);
					}
					const auto spreadOf = [](const std::vector<Vec3>& a_points) {
						Vec3 mean;
						for (const Vec3& p : a_points)
							mean += p;
						mean = mean / std::max(1.0f, static_cast<float>(a_points.size()));
						float sum = 0.0f;
						for (const Vec3& p : a_points)
							sum += (p - mean).LengthSquared();
						return std::sqrt(sum / std::max(1.0f, static_cast<float>(a_points.size())));
					};
					waist.narrow = spreadOf(here);
					waist.before = up.size() >= kMinWaist ? spreadOf(up) : 0.0f;
					waist.after = down.size() >= kMinWaist ? spreadOf(down) : 0.0f;
					return waist;
				};
				// Each search settles on the middle of the hair about it: one from every unit of space finds
				// them all.
				std::unordered_set<uint64_t> searched;
				const auto unit = [](float a_v) { return static_cast<int32_t>(std::floor(a_v)); };
				for (uint32_t i = 0; i < at.size(); ++i)
					if (at[i].hangs && wovenScores[lineOf[i]] <= kWovenAbove && searched.insert(CellKey(unit(at[i].p.x), unit(at[i].p.y), unit(at[i].p.z))).second)
						if (const Waist waist = waistAt(at[i].p); waist.through >= kMinWaist && waist.before > 0.0f)
							waists.push_back(waist);
				std::ranges::stable_sort(waists, [](const Waist& a, const Waist& b) { return a.Ratio() * a.Share() > b.Ratio() * b.Share(); });
			}
			// Loose hair draws together over a shoulder too. A tie takes most of the hair about it, and
			// what leaves it stays together unless the tie is close to the head; a plait hanging from the
			// waist settles it. So does a tail of its own cards, starting where the rest ends, with hardly any
			// hair going by: a tie built as a ring, which the cards of neither run through. (Not over the
			// forehead, where a quiff starts.)
			const auto isTied = [&](const Waist& a_waist) {
				if (a_waist.through < kMinWaistHair || a_waist.Ratio() < kWaistRatio)
					return false;
				const float height = a_scalp.Height(a_waist.centre);
				if (height >= kMaxWaistHeight)
					return false;
				if (a_waist.centre.y - a_scalp.centre.y < 0.45f * a_scalp.sphereRadius && a_waist.tails >= kMinWaist && a_waist.ending >= kMinWaistHair && static_cast<float>(a_waist.around - a_waist.tails - a_waist.ending) <= kPastWaist * static_cast<float>(a_waist.ending))
					return true;
				if (a_waist.Share() < kWaistShare)
					return false;
				uint32_t plait = 0;
				for (uint32_t i = 0; i < at.size() && plait < kMinWaist; ++i)
					plait += wovenScores[lineOf[i]] > kWovenAbove && at[i].hangs && at[i].p.z < a_waist.centre.z && (at[i].p - a_waist.centre).LengthSquared() < kPlaitReach * kPlaitReach;
				if (plait >= kMinWaist)
					return true;
				return a_waist.Ratio() * a_waist.Share() >= kWaistScore &&
				       (a_waist.after < 0.8f * a_waist.before || height < 1.5f || (height < 3.0f && a_waist.Share() >= 0.75f));
			};
			std::vector<Vec3> tied;
			for (const Waist& waist : waists)
				if (isTied(waist))
					tied.push_back(waist.centre);
			// Of a pair of tails, one shows its tie less well: the like of one on the other side is a tie too.
			// So is what draws in beside a tie: hair coming to it from the other side of the neck.
			const auto paired = [&](const Waist& a_waist) {
				if (a_waist.through < kMinWaistHair || std::abs(a_waist.centre.x - headCentre.x) < kMirrorFrom || a_scalp.Height(a_waist.centre) >= kMaxWaistHeight)
					return false;
				const float score = a_waist.Ratio() * a_waist.Share();
				if (score >= kBesideWaist * kWaistScore && std::ranges::any_of(tied, [&](const Vec3& a_p) { return (a_p - a_waist.centre).Length() < 3.0f * kGatherRadius; }))
					return true;
				return std::ranges::any_of(tied, [&](const Vec3& a_p) {
					// One may be thrown forward over a shoulder: then only its height and side are alike.
					const Vec3 off = Vec3(2.0f * headCentre.x - a_p.x, a_p.y, a_p.z) - a_waist.centre;
					return score >= kWaistScore ? std::max(std::abs(off.x), std::abs(off.z)) < 1.5f * kGatherRadius : score >= kPairedWaist * kWaistScore && off.Length() < kGatherRadius;
				});
			};
			for (const Waist& waist : waists) {
				if (!isTied(waist) && !paired(waist))
					continue;
				if (gathers.size() >= kMaxGathers || std::ranges::any_of(gathers, [&](const Gather& a_g) { return (a_g.centre - waist.centre).Length() < 2.0f * kGatherRadius; }))
					continue;
				Gather gather;
				gather.centre = waist.centre;
				gather.arriving = waist.through;
				gather.waist = true;
				gathers.push_back(gather);
			}
			// Locks curling together over a shoulder narrow like a tie, but take in little of the long hair.
			{
				const auto offHead = [&](const Gather& a_g) { return a_g.waist && a_scalp.Height(a_g.centre) >= kTailHeight; };
				float hair = 0.0f, hanging = 0.0f, taken = 0.0f;
				for (uint32_t l = 0; l < all.size(); ++l) {
					if (wovenScores[l] > kWovenAbove)
						continue;
					const uint32_t first = all[l].first, last = first + all[l].count - 1;
					hair += all[l].length;
					if (all[l].length < kLowLength || std::max(at[first].hangs ? at[first].height : 0.0f, at[last].hangs ? at[last].height : 0.0f) < kTailHeight)
						continue;
					hanging += all[l].length;
					bool tie = false;
					for (uint32_t i = first; i <= last && !tie; ++i)
						tie = std::ranges::any_of(gathers, [&](const Gather& a_g) { return offHead(a_g) && (at[i].p - a_g.centre).LengthSquared() < kGatherRadius * kGatherRadius; });
					taken += tie ? all[l].length : 0.0f;
				}
				if (2.0f * hanging > hair && taken < kWaistTakes * hanging)
					std::erase_if(gathers, offHead);
			}

			// Hair lying on the head that runs into a gather, or into woven hair, is held flat; hair that
			// leaves the head anywhere else is loose; the rest of the hair on the head goes with the hair
			// beside it. A streamline through a gather is held up to it and loose past it.
			PointGrid<Vec3> wovenAt(kGatherReach);
			for (uint32_t i = 0; i < at.size(); ++i)
				if (wovenScores[lineOf[i]] > kWovenAbove)
					wovenAt.Insert(at[i].p, at[i].p);
			PointGrid<Vec3> solidTails(kGatherReach);  // the tops of those that hang
			// Solid hair too: braids and buns built closed. Smaller solids are clips and beads, worn on
			// loose hair as often as not. A loc, slim and hanging free at
			// its lower end, takes in hair at its top only.
			{
				std::vector<uint32_t> solid;
				for (uint32_t t = 0; t < triCount; ++t)
					if (tris[t].preserve && !tris[t].ornament)
						solid.push_back(t);
				for (const auto& body : Connected(solid)) {
					Vec3 lo(FLT_MAX), hi(-FLT_MAX);
					float area = 0.0f;
					for (uint32_t t : body) {
						lo = Vec3::Min(lo, triCentre[t]);
						hi = Vec3::Max(hi, triCentre[t]);
						area += tris[t].area;
					}
					const float extent = (hi - lo).Length();
					if (extent < kMinSolidHair)
						continue;
					const uint32_t lowest = *std::ranges::min_element(body, {}, [&](uint32_t t) { return triCentre[t].z; });
					const bool loc = triHangs[lowest] && area < 2.0f * kPi * kLocRadius * extent;
					if (triHangs[lowest] && hi.z - lo.z >= kPlaitBelow)
						for (uint32_t t : body)
							if (triCentre[t].z >= hi.z - kGatherReach)
								solidTails.Insert(triCentre[t], triCentre[t]);
					const float from = loc ? hi.z - kGatherReach : -FLT_MAX;
					for (uint32_t t : body)
						if (triCentre[t].z >= from)
							wovenAt.Insert(triCentre[t], triCentre[t]);
				}
			}
			const auto atWoven = [&](const Vec3& a_p) {
				return Near(wovenAt, a_p, kGatherReach);
			};
			// Hair long enough to hang is held by a braid at its end only if most of the long hair on that
			// side of the head runs into braids that hang on below it: a cap plaited into tails. A thin
			// braid lying among loose hair takes in none of it.
			std::vector<bool> plaited(all.size(), false), amongPlaited(all.size(), false);
			{
				DisjointSets sets(all.size());
				for (uint32_t l = 0; l < all.size(); ++l)
					for (const auto& [m, w] : touching[l])
						if (wovenScores[l] > kWovenAbove && wovenScores[m] > kWovenAbove && w > 1.0f)
							sets.Unite(l, m);
				std::unordered_map<uint32_t, float> lowest;
				for (uint32_t i = 0; i < at.size(); ++i)
					if (const uint32_t l = lineOf[i]; wovenScores[l] > kWovenAbove) {
						const auto [it, inserted] = lowest.try_emplace(sets.Find(l), at[i].p.z);
						it->second = std::min(it->second, at[i].p.z);
					}
				std::vector<int8_t> sideOf(all.size(), -1);
				std::array<float, 2> into{}, solidInto{}, whole{};
				for (uint32_t l = 0; l < all.size(); ++l) {
					const Sample &a = at[all[l].first], &b = at[all[l].first + all[l].count - 1];
					const Sample &root = a.p.z > b.p.z ? a : b, &tip = a.p.z > b.p.z ? b : a;
					if (wovenScores[l] > kWovenAbove || root.height >= 1.3f || root.hangs || all[l].length < kPlaitedLength)
						continue;
					grid.Query(tip.p, kGatherReach, [&](const uint32_t& a_q) {
						const uint32_t m = lineOf[a_q];
						plaited[l] = plaited[l] || (wovenScores[m] > kWovenAbove && (at[a_q].p - tip.p).LengthSquared() <= kGatherReach * kGatherReach && lowest[sets.Find(m)] <= tip.p.z - kPlaitBelow);
					});
					const bool intoSolid = Near(solidTails, tip.p, 2.0f * kGatherReach);
					plaited[l] = plaited[l] || intoSolid;
					sideOf[l] = tip.p.x > a_scalp.centre.x;
					whole[sideOf[l]] += all[l].length;
					into[sideOf[l]] += plaited[l] ? all[l].length : 0.0f;
					solidInto[sideOf[l]] += intoSolid ? all[l].length : 0.0f;
				}
				for (uint32_t l = 0; l < all.size(); ++l) {
					amongPlaited[l] = sideOf[l] >= 0 && (into[sideOf[l]] >= kPlaitedShare * whole[sideOf[l]] || std::min(solidInto[0] / std::max(whole[0], 1.0f), solidInto[1] / std::max(whole[1], 1.0f)) >= kSolidPlaitedShare);
					plaited[l] = plaited[l] && amongPlaited[l];
				}
			}
			// Hair clipped short lies on the scalp all over, and there is nothing to swing. So does short
			// hair among it that stands off a little further, as down the nape, and stubble painted on
			// the head, whose paint shows no hair running any way. A few short pieces are layers of longer
			// hair instead, and hair no longer than fuzz all over is grown as such (Seeding::Area).
			struct Sheet
			{
				float area = 0.0f, lying = 0.0f, atNape = 0.0f;                                     // its area, and how much of it lies on the scalp, or not far off it
				float streaks = 0.0f;                                                               // Triangle::streaks, times area
				float standing = 0.0f, raised = 0.0f;                                               // length of its hair standing straight off the head, and ending off it but not hanging
				float length = 0.0f, lengths = 0.0f;                                                // of its hair: summed, and squared
				float beside = 0.0f, besideShort = 0.0f, besideClipped = 0.0f, besideCrest = 0.0f;  // how much other hair touches it, how much of that is short, clipped, or a crest's
				bool isShort = false, stubble = false, clipped = false, crest = false;
			};
			std::unordered_map<int32_t, Sheet> sheets;
			float surface = 0.0f;
			for (uint32_t t = 0; t < triCount; ++t)
				if (tris[t].valid) {
					Sheet& sheet = sheets[tris[t].component];
					const float height = a_scalp.Height(triCentre[t]);
					sheet.area += tris[t].area;
					sheet.lying += height < kClippedHeight ? tris[t].area : 0.0f;
					sheet.atNape += height < kClippedNape ? tris[t].area : 0.0f;
					sheet.streaks += tris[t].streaks * tris[t].area;
					surface += tris[t].area;
				}
			float hair = 0.0f, fuzz = 0.0f;
			for (uint32_t l = 0; l < all.size(); ++l) {
				hair += all[l].length;
				fuzz += all[l].length < kShortHairLength ? all[l].length : 0.0f;
				Sheet& sheet = sheets[studyGuides[l].component];
				sheet.length += all[l].length;
				sheet.lengths += all[l].length * all[l].length;
			}
			for (auto& [component, sheet] : sheets)
				sheet.isShort = sheet.lengths < kClippedLength * sheet.length;
			const auto measureBeside = [&] {
				for (auto& [component, sheet] : sheets)
					sheet.beside = sheet.besideShort = sheet.besideClipped = 0.0f;
				for (uint32_t l = 0; l < all.size(); ++l) {
					Sheet& sheet = sheets[studyGuides[l].component];
					for (const auto& [m, w] : touching[l])
						if (studyGuides[m].component != studyGuides[l].component) {
							const Sheet& other = sheets[studyGuides[m].component];
							sheet.beside += w;
							sheet.besideShort += other.isShort ? w : 0.0f;
							sheet.besideClipped += other.clipped ? w : 0.0f;
						}
				}
			};
			measureBeside();
			for (auto& [component, sheet] : sheets) {
				sheet.stubble = sheet.streaks < kStubbleStreaks * sheet.area && sheet.lying > 0.6f * sheet.area && sheet.atNape > kClippedShare * sheet.area;
				// A scrap lying on the scalp among longer hair is a layer of it.
				const bool amongShort = sheet.area > kClippedSheet * surface || sheet.besideShort >= 0.5f * sheet.beside;
				const float lies = sheet.lengths < 0.5f * kClippedLength * sheet.length ? sheet.atNape : sheet.lying;
				sheet.clipped = sheet.stubble || (sheet.lengths < kClippedLength * sheet.length && amongShort && lies > kClippedShare * sheet.area);
			}
			for (bool grown = true; grown;) {
				grown = false;
				measureBeside();
				for (auto& [component, sheet] : sheets)
					if (!sheet.clipped && sheet.isShort && sheet.atNape > kClippedShare * sheet.area && sheet.besideClipped >= 0.25f * sheet.besideShort && sheet.besideClipped > 0.1f * sheet.beside)
						sheet.clipped = grown = true;
			}
			// Hair standing straight off the head, a crest or spikes, is set that way: it holds, with the
			// rest of its sheet if much of that stands.
			std::vector<bool> stands(all.size(), false);
			for (uint32_t l = 0; l < all.size(); ++l) {
				const Sample &a = at[all[l].first], &b = at[all[l].first + all[l].count - 1];
				const Sample &inner = a.height < b.height ? a : b, &outer = a.height < b.height ? b : a;
				const Vec3 rise = outer.p - inner.p;
				stands[l] = inner.height < kAttachHeight && outer.height > kStandHeight && rise.z > -0.5f * rise.Length() && rise.Length() > kStandStraight * all[l].length &&
				            rise.Normalized().Dot((inner.p - a_scalp.centre).Normalized()) > kStandUpright;
				Sheet& sheet = sheets[studyGuides[l].component];
				sheet.standing += stands[l] ? all[l].length : 0.0f;
				sheet.raised += outer.height > kStandHeight && rise.z > -0.5f * rise.Length() ? all[l].length : 0.0f;
			}
			for (auto& [component, sheet] : sheets)
				sheet.crest = sheet.standing > kStandShare * sheet.length;
			for (bool grown = true; grown;) {
				// Hair of a crest that curves on its way out stands with the hair beside it.
				grown = false;
				for (auto& [component, sheet] : sheets)
					sheet.beside = sheet.besideCrest = 0.0f;
				for (uint32_t l = 0; l < all.size(); ++l)
					for (const auto& [m, w] : touching[l])
						if (studyGuides[m].component != studyGuides[l].component) {
							Sheet& sheet = sheets[studyGuides[l].component];
							sheet.beside += w;
							sheet.besideCrest += sheets[studyGuides[m].component].crest ? w : 0.0f;
						}
				for (auto& [component, sheet] : sheets)
					if (!sheet.crest && sheet.raised > 0.8f * sheet.length && sheet.besideCrest > 0.5f * sheet.beside)
						sheet.crest = grown = true;
			}
			float set = 0.0f;
			for (const auto& [component, sheet] : sheets)
				set += sheet.clipped || sheet.crest ? sheet.area : 0.0f;
			for (auto& [component, sheet] : sheets)
				sheet.clipped = sheet.stubble || (sheet.clipped && set >= kSetHair * surface && 2.0f * fuzz < hair);
			// Hair drawn up into a tie from the nape lies on the head all the way, but its cards end in the air
			// under the curve of the skull. A tail falling back over the head stands off it from the tie on,
			// and the lower layers of half-tied hair do not reach the tie.
			std::vector<bool> drawnUp(all.size(), false);
			{
				float reaching = 0.0f, hem = 0.0f;
				for (uint32_t l = 0; l < all.size(); ++l) {
					const uint32_t first = all[l].first, end = first + all[l].count;
					const Sample &a = at[first], &b = at[end - 1], &tip = a.p.z < b.p.z ? a : b;
					if (wovenScores[l] > kWovenAbove || all[l].length < kDrawnLength || tip.p.y > a_scalp.centre.y + 0.3f * a_scalp.sphereRadius || tip.p.z > a_scalp.centre.z)
						continue;
					float nearest = FLT_MAX, highest = 0.0f, over = 0.0f;
					for (uint32_t i = first; i < end; ++i) {
						highest = std::max(highest, at[i].height);
						if (at[i].p.z > a_scalp.centre.z - kDrawnSkull)
							over = std::max(over, at[i].height);
						for (const auto& g : gathers)
							if (!g.waist && g.centre.z > tip.p.z + kDrawnLength)
								nearest = std::min(nearest, (at[i].p - g.centre).Length());
					}
					hem += all[l].length;
					if (nearest > kTieReach || highest > kDrawnHeight || over > kDrawnOver || tip.p.z < a_scalp.centre.z - kDrawnNape)
						continue;
					reaching += all[l].length;
					drawnUp[l] = true;
				}
				if (reaching < kDrawnShare * hem)
					drawnUp.assign(all.size(), false);
			}
			std::vector<bool> still(all.size(), false);                                 // held by itself, whatever the hair beside it does
			std::vector<std::pair<uint32_t, uint32_t>> heldPart(all.size(), { 0, 0 });  // samples held if the line is
			for (uint32_t l = 0; l < all.size(); ++l) {
				label[l] = weight[l] = 0.0f;
				if (wovenScores[l] > kWovenAbove)
					continue;
				const uint32_t first = all[l].first, end = first + all[l].count;
				const float size = std::min(all[l].length, 6.0f);
				const auto [from, to] = lying[l];
				const float off = all[l].length - (to > from ? at[to - 1].s - at[from].s : 0.0f);
				heldPart[l] = { from, to };
				if (stands[l] || sheets[studyGuides[l].component].clipped || sheets[studyGuides[l].component].crest) {
					heldPart[l] = { first, end };
					still[l] = true;
					continue;
				}
				// A band round the head closes on itself.
				const bool band = to - from == all[l].count && all[l].length > 2.0f * a_scalp.sphereRadius && (at[first].p - at[end - 1].p).Length() < kGatherRadius;
				if (drawnUp[l] || band) {
					heldPart[l] = { first, end };
					label[l] = 1.0f;
					weight[l] = 3.0f * size;
					continue;
				}
				// Where it passes a gather.
				uint32_t through = UINT32_MAX;
				float nearest = kGatherRadius;
				bool waist = false;
				for (const auto& g : gathers)
					for (uint32_t i = first; i < end; ++i)
						if (const float d = (at[i].p - g.centre).Length(); d < nearest) {
							nearest = d;
							through = i;
							waist = g.waist;
						}
				if (through != UINT32_MAX) {
					// Held on a side that comes back to the head (the hairline) or stays on it; the side
					// that ends off it is a tail.
					const uint32_t nBefore = through - first, nAfter = end - 1 - through;
					const auto tail = [&](uint32_t a_end, uint32_t a_count) { return a_count >= 4 && at[a_end].hangs && at[a_end].height >= kTailHeight; };
					bool leavesBefore = tail(first, nBefore), leavesAfter = tail(end - 1, nAfter);
					if (why[l] == Why::Looped && !waist)
						leavesBefore = leavesAfter = false;  // rolled and tucked in again: no end is free
					if (leavesBefore && leavesAfter && waist) {
						// Off the head both ways: the tail is the end further from it.
						leavesBefore = at[first].height > at[end - 1].height;
						leavesAfter = !leavesBefore;
					}
					if (leavesBefore && leavesAfter) {
						label[l] = -1.0f;
						weight[l] = size;
						continue;
					}
					if (leavesAfter)
						heldPart[l] = { first, nBefore >= 3 ? through + 1 : first };
					else if (leavesBefore)
						heldPart[l] = { nAfter >= 3 ? through : end, end };
					else
						heldPart[l] = { first, end };
					label[l] = heldPart[l].second > heldPart[l].first ? 1.0f : -1.0f;
					weight[l] = 3.0f * size;
					continue;
				}
				// Held at both ends: from the scalp into woven hair, or from woven hair to woven hair.
				const Sample &start = at[first], &finish = at[end - 1];
				// Hair that merely lies along a braid does not run into it: the braid is beside it further
				// back as well as where it ends.
				const auto runsInto = [&](const Sample& a_end, const Sample& a_back) { return atWoven(a_end.p) && !(all[l].length > 2.0f * kAlongside && atWoven(a_back.p)); };
				const uint32_t back = std::min(all[l].count - 1, static_cast<uint32_t>(kAlongside / kStudyStep));
				const bool startWoven = runsInto(start, at[first + back]), finishWoven = runsInto(finish, at[end - 1 - back]);
				const auto anchored = [&](const Sample& a_s, bool a_woven, int a_end) { return a_woven || (a_s.height < 1.3f && !a_s.hangs) || (a_s.height < 1.3f && all[l].fade[a_end] > 0.5f); };
				if (plaited[l] || (!all[l].flowing && (startWoven || finishWoven) && anchored(start, startWoven, 0) && anchored(finish, finishWoven, 1))) {
					heldPart[l] = { first, end };
					label[l] = 1.0f;
					weight[l] = 1.5f * size;
					continue;
				}
				float highest = 0.0f;
				for (uint32_t i = first; i < end; ++i)
					highest = std::max(highest, at[i].height);
				if (off > 2.0f && highest >= kTailHeight) {
					// Among plaited hair, a lock that stops short of the braid goes as the hair beside it.
					label[l] = -1.0f;
					weight[l] = (amongPlaited[l] ? 1.0f : 2.0f) * size;
					if (amongPlaited[l])
						heldPart[l] = { first, end };
					continue;
				}
				// Lying on the head without reaching either: held if it points at one not far off, else free.
				bool aimed = false, reaches = false;
				for (int e = 0; e < 2; ++e) {
					const Sample& tip = e ? finish : start;
					const Vec3 out = e ? tip.tangent : -tip.tangent;
					for (const auto& g : gathers) {
						const Vec3 towards = g.centre - tip.p;
						aimed = aimed || (towards.Length() < 7.0f && out.Dot(towards.Normalized()) > 0.8f);
					}
					reaches = reaches || atWoven(tip.p + out * 1.5f);
					aimed = aimed || reaches || atWoven(tip.p + out * 3.0f);
				}
				// A fringe ends in the open over the face; wisps at the temples and the nape lie as the
				// hair beside them does.
				bool fringe = false;
				for (int e = 0; e < 2; ++e) {
					const Sample &tip = e ? finish : start, &root = e ? start : finish;
					fringe = fringe || (all[l].fade[e] > 0.5f && tip.p.y - a_scalp.centre.y > 0.55f * a_scalp.sphereRadius && tip.p.z < root.p.z - 0.4f * all[l].length && tip.p.z < a_scalp.centre.z + 0.4f * a_scalp.sphereRadius);
				}
				fringe = fringe && all[l].length >= 3.0f;
				label[l] = aimed && !fringe ? 1.0f : -1.0f;
				weight[l] = (fringe ? 1.5f : reaches ? 1.0f :
										 aimed       ? 0.3f :
													   0.1f) *
				            size;
			}
			// Hair off the head is loose if its tip is. A lock that ends among held hair running on past it
			// is a layer of that hair, and goes with it. So does one that ends on the rim of a sheet that
			// is pulled into a tie nearly everywhere else, no lower than the tie.
			std::vector<uint32_t> layered;
			std::unordered_map<int32_t, Vec2> pulled;  // per sheet: how much of its hair is held, and loose
			for (uint32_t l = 0; l < all.size(); ++l)
				if (wovenScores[l] <= kWovenAbove && weight[l] >= std::min(all[l].length, 6.0f))
					(label[l] > 0.0f ? pulled[studyGuides[l].component].x : pulled[studyGuides[l].component].y) += weight[l];
			float lowest = FLT_MAX;
			for (const auto& g : gathers)
				lowest = std::min(lowest, g.centre.z);
			for (uint32_t l = 0; l < all.size(); ++l) {
				if (wovenScores[l] > kWovenAbove || label[l] >= 0.0f || weight[l] < 1.9f * std::min(all[l].length, 6.0f))
					continue;
				const uint32_t first = all[l].first, last = first + all[l].count - 1;
				const Sample& tip = at[first].p.z < at[last].p.z ? at[first] : at[last];
				if (const Vec2 sheet = pulled[studyGuides[l].component]; sheet.x > kPulledShare * sheet.y && tip.p.z > lowest - 1.0f && tip.p.y - a_scalp.centre.y < 0.45f * a_scalp.sphereRadius) {
					layered.push_back(l);
					continue;
				}
				// Nor does hair that ends just short of a tie off the head, on its way there, hang free.
				const Vec3 onward = tip.p.z == at[first].p.z ? -at[first].tangent : at[last].tangent;
				if (lying[l].second > lying[l].first && std::ranges::any_of(gathers, [&](const Gather& a_g) {
						const Vec3 towards = a_g.centre - tip.p;
						const float d = towards.Length();
						return a_g.waist && tip.p.z > a_g.centre.z - 1.0f && (d < kShortOfTie || (d < 2.0f * kShortOfTie && onward.Dot(towards) > 0.5f * d));
					})) {
					layered.push_back(l);
					continue;
				}
				uint32_t beside = 0, held = 0, seen = UINT32_MAX;
				grid.Query(tip.p, kLayerReach, [&](const uint32_t& a_q) {
					const uint32_t m = lineOf[a_q];
					if (m == l || m == seen || wovenScores[m] > kWovenAbove || (at[a_q].p - tip.p).LengthSquared() > kLayerReach * kLayerReach || std::abs(at[a_q].tangent.Dot(tip.tangent)) < 0.7f)
						return;
					// Running on past the tip.
					const uint32_t mFirst = all[m].first, mLast = mFirst + all[m].count - 1;
					if (tip.p.z - std::min(at[mFirst].p.z, at[mLast].p.z) < 0.5f)
						return;
					seen = m;
					++beside;
					held += label[m] > 0.0f && weight[m] >= std::min(all[m].length, 6.0f) && a_q >= heldPart[m].first && a_q < heldPart[m].second;
				});
				if (held >= 3 && 2 * held > beside)
					layered.push_back(l);
			}
			for (uint32_t l : layered) {
				label[l] = 1.0f;
				weight[l] = std::min(all[l].length, 6.0f);
				heldPart[l] = { all[l].first, all[l].first + all[l].count };
			}
			std::vector<float> besideWoven(all.size(), 0.0f);
			for (uint32_t l = 0; l < all.size(); ++l) {
				float total = 1e-6f;
				for (const auto& [m, w] : touching[l]) {
					total += w;
					besideWoven[l] += wovenScores[m] > kWovenAbove ? w : 0.0f;
				}
				besideWoven[l] /= total;
				std::erase_if(touching[l], [&](const auto& a_e) { return wovenScores[a_e.first] > kWovenAbove; });
			}
			std::vector<float> heldScores = label;
			smooth(label, weight, kStudyPull, heldScores);
			for (uint32_t l = 0; l < all.size(); ++l)
				if (still[l])
					heldScores[l] = 1.0f;
			// Hair lying under held hair, or between locks of it, cannot stir there: it is held as far as it
			// lies on the head, and loose from where it leaves it.
			{
				std::vector<uint32_t> bedded;
				for (uint32_t l = 0; l < all.size(); ++l) {
					const auto [from, to] = lying[l];
					if (wovenScores[l] > kWovenAbove || heldScores[l] > 0.0f || to < from + 3)
						continue;
					uint32_t within = 0;
					for (uint32_t i = from; i < to; ++i) {
						const Vec3 out = (at[i].p - a_scalp.centre).Normalized(), across = out.Cross(at[i].tangent).Normalized();
						bool over = false, left = false, right = false;
						grid.Query(at[i].p, kBedReach, [&](const uint32_t& a_q) {
							const uint32_t m = lineOf[a_q];
							const Vec3 d = at[a_q].p - at[i].p;
							if (m == l || wovenScores[m] > kWovenAbove || heldScores[m] <= 0.0f || a_q < heldPart[m].first || a_q >= heldPart[m].second || d.LengthSquared() > kBedReach * kBedReach || std::abs(at[a_q].tangent.Dot(at[i].tangent)) < 0.7f)
								return;
							const float rise = d.Dot(out), side = d.Dot(across);
							over = over || (rise > 0.05f && std::abs(side) < 0.5f * kBedReach);
							left = left || side < -0.1f;
							right = right || side > 0.1f;
						});
						within += over || (left && right);
					}
					if (static_cast<float>(within) >= kBeddedShare * static_cast<float>(to - from))
						bedded.push_back(l);
				}
				for (uint32_t l : bedded) {
					heldScores[l] = 1.0f;
					heldPart[l] = lying[l];
				}
			}
			// Locks side by side in one layer are worn alike: a run of loose ones with held hair on both sides
			// of it is held with it. So is the loose end of one held only up to its tie.
			{
				DisjointSets runs(all.size());
				const auto isLoose = [&](uint32_t a_l) { return wovenScores[a_l] <= kWovenAbove && heldScores[a_l] <= 0.0f; };
				for (uint32_t l = 0; l < all.size(); ++l)
					if (isLoose(l))
						for (const auto& [m, w] : touching[l])
							if (isLoose(m) && w > 1.0f)
								runs.Unite(l, m);
				struct Run
				{
					uint32_t samples = 0, flanked = 0;
					float highest = 0.0f;
				};
				std::unordered_map<uint32_t, Run> found;
				std::vector<Run> alone(all.size());
				for (uint32_t l = 0; l < all.size(); ++l) {
					if (wovenScores[l] > kWovenAbove)
						continue;
					Run& run = alone[l];
					for (uint32_t i = all[l].first; i < all[l].first + all[l].count; i += 2) {
						if (heldScores[l] > 0.0f && i >= heldPart[l].first && i < heldPart[l].second)
							continue;
						++run.samples;
						run.highest = std::max(run.highest, at[i].height);
						const Vec3 out = (at[i].p - a_scalp.centre).Normalized();
						bool sides[2]{};
						for (int side = 0; side < 2; ++side) {
							// Along the layer: round the head at the height of the hair last met.
							Vec3 p = at[i].p, way = at[i].tangent, across = out.Cross(way).Normalized() * (side ? 1.0f : -1.0f);
							for (float walked = kFlankStep; walked < kFlankReach && !sides[side]; walked += kFlankStep) {
								p += across * kFlankStep;
								float best = kFlankReach;
								uint32_t next = UINT32_MAX;
								grid.Query(p, 1.5f * kFlankStep, [&](const uint32_t& a_q) {
									const float d = (at[a_q].p - p).Length();
									if (d >= std::min(best, 1.5f * kFlankStep) || std::abs(at[a_q].tangent.Dot(way)) < 0.75f || (at[a_q].p - at[i].p).Dot(across) <= 0.0f || std::abs(at[a_q].height - at[i].height) > kFlankLayer)
										return;
									best = d;
									next = a_q;
								});
								if (next == UINT32_MAX)
									break;
								const uint32_t m = lineOf[next];
								if (wovenScores[m] <= kWovenAbove && heldScores[m] > 0.0f) {
									sides[side] = next >= heldPart[m].first && next < heldPart[m].second;
									break;
								}
								p = at[next].p;
								way = at[next].tangent * (at[next].tangent.Dot(way) < 0.0f ? -1.0f : 1.0f);
								across = (p - a_scalp.centre).Normalized().Cross(way).Normalized() * (side ? 1.0f : -1.0f);
							}
						}
						run.flanked += sides[0] && sides[1];
					}
					if (!isLoose(l))
						continue;
					Run& whole = found[runs.Find(l)];
					whole.samples += run.samples;
					whole.flanked += run.flanked;
					whole.highest = std::max(whole.highest, run.highest);
				}
				const auto flanked = [](const Run& a_run, float a_share) {
					return a_run.highest <= kDrawnHeight + 1.0f && static_cast<float>(a_run.flanked) >= a_share * static_cast<float>(a_run.samples);
				};
				for (uint32_t l = 0; l < all.size(); ++l)
					if (alone[l].samples > 0 && ((isLoose(l) && flanked(found[runs.Find(l)], kFlankedShare)) || flanked(alone[l], kFlankedAlone))) {
						heldScores[l] = std::max(heldScores[l], 1e-3f);
						heldPart[l] = { all[l].first, all[l].first + all[l].count };
					}
			}
			// A lock held as far as it lies on the head is held to its end, close to the head, if the hair ending
			// beside it is: hair drawn up from the nape, whose cards run down from the tie.
			{
				PointGrid<uint32_t> ends(kGatherRadius);
				const auto lowEnd = [&](uint32_t a_l) {
					const uint32_t first = all[a_l].first, last = first + all[a_l].count - 1;
					return at[first].p.z < at[last].p.z ? first : last;
				};
				const auto heldAt = [&](uint32_t a_i) {
					const uint32_t l = lineOf[a_i];
					return heldScores[l] > 0.0f && a_i >= heldPart[l].first && a_i < heldPart[l].second;
				};
				for (uint32_t l = 0; l < all.size(); ++l)
					if (wovenScores[l] <= kWovenAbove)
						ends.Insert(at[lowEnd(l)].p, lowEnd(l));
				std::vector<uint32_t> drawn;
				for (uint32_t l = 0; l < all.size(); ++l) {
					const uint32_t end = lowEnd(l);
					if (wovenScores[l] > kWovenAbove || heldScores[l] <= 0.0f || heldAt(end) || at[end].height > kDrawnHeight || 2 * (heldPart[l].second - heldPart[l].first) < all[l].count)
						continue;
					uint32_t beside = 0, held = 0;
					ends.Query(at[end].p, 2.0f * kGatherRadius, [&](const uint32_t& a_i) {
						if (lineOf[a_i] == l || (at[a_i].p - at[end].p).LengthSquared() > 4.0f * kGatherRadius * kGatherRadius || std::abs(at[a_i].height - at[end].height) > kGatherRadius)
							return;
						++beside;
						held += heldAt(a_i);
					});
					if (beside >= kMinEndsBeside && static_cast<float>(held) >= kEndsHeld * static_cast<float>(beside))
						drawn.push_back(l);
				}
				for (uint32_t l : drawn)
					heldPart[l] = { all[l].first, all[l].first + all[l].count };
			}
			// Hair hanging among a braid's strands is part of it, not of the hair held on the head.
			for (uint32_t l = 0; l < all.size(); ++l) {
				if (wovenScores[l] > kWovenAbove || besideWoven[l] < 0.25f)
					continue;
				uint32_t hanging = 0;
				for (uint32_t i = all[l].first; i < all[l].first + all[l].count; ++i)
					hanging += at[i].hangs;
				if (hanging > 0.6f * all[l].count && (heldScores[l] > 0.0f || besideWoven[l] > 0.6f))
					wovenScores[l] = 1.0f;
			}

			// Each triangle is worn as the streamline nearest it on its sheet is there.
			const auto wornAt = [&](uint32_t a_i) {
				const uint32_t l = lineOf[a_i];
				if (wovenScores[l] > kWovenAbove)
					return Worn::Woven;
				return heldScores[l] > 0.0f && a_i >= heldPart[l].first && a_i < heldPart[l].second ? Worn::Gathered : Worn::Loose;
			};
			for (uint32_t t = 0; t < triCount; ++t) {
				if (tris[t].strandTube)
					worn[t] = Worn::Woven;
				if (!tris[t].valid)
					continue;
				float best = FLT_MAX;
				for (const float reach : { kStudyReach, 2.0f * kStudyReach }) {
					for (const bool own : { true, false }) {
						if (best < FLT_MAX)
							break;
						grid.Query(triCentre[t], reach, [&](const uint32_t& a_q) {
							const float d = (at[a_q].p - triCentre[t]).LengthSquared();
							if (d < best && d <= reach * reach && (!own || studyGuides[lineOf[a_q]].component == tris[t].component)) {
								best = d;
								worn[t] = wornAt(a_q);
							}
						});
					}
				}
				if (tris[t].filler && worn[t] == Worn::Woven)
					worn[t] = Worn::Loose;
			}
		}

		bool Generator::HangsLow(const std::vector<uint32_t>& a_tris) const
		{
			float area = 0.0f, hanging = 0.0f, lowest = FLT_MAX, highest = -FLT_MAX;
			for (uint32_t t : a_tris) {
				area += tris[t].area;
				hanging += triHangs[t] ? tris[t].area : 0.0f;
				lowest = std::min(lowest, triCentre[t].z);
				highest = std::max(highest, triCentre[t].z);
			}
			return hanging >= kLowShare * area && lowest < headCentre.z - kLowBelow && highest - lowest > kLowLength;
		}

		void Generator::HoldFlat(const std::vector<std::vector<uint32_t>>& a_sheets, const Scalp& a_scalp)
		{
			// Off the innermost hair in each direction: the fitted scalp is only a sphere over the forehead,
			// well inside the head there.
			const auto binOf = [&](uint32_t a_tri) {
				const Vec3 d = (triCentre[a_tri] - a_scalp.centre).Normalized();
				const auto around = static_cast<uint32_t>(std::clamp((std::atan2(d.y, d.x) / (2.0f * kPi) + 0.5f) * kFlatAzimuths, 0.0f, kFlatAzimuths - 1.0f));
				const auto up = static_cast<uint32_t>(std::clamp((d.z * 0.5f + 0.5f) * kFlatElevations, 0.0f, kFlatElevations - 1.0f));
				return static_cast<size_t>(up) * kFlatAzimuths + around;
			};
			std::vector<float> innermost(static_cast<size_t>(kFlatAzimuths) * kFlatElevations, FLT_MAX);
			for (const auto& sheet : a_sheets)
				for (uint32_t t : sheet)
					if (HasCoverage(t))
						innermost[binOf(t)] = std::min(innermost[binOf(t)], triHeight[t]);
			for (const auto& sheet : a_sheets) {
				// Judged by its painted part; hair as faint as the finest at the hairline by all of it.
				const bool painted = std::ranges::any_of(sheet, [&](uint32_t t) { return HasCoverage(t); });
				float area = 0.0f, flat = 0.0f;
				for (uint32_t t : sheet) {
					if (painted && !HasCoverage(t))
						continue;
					const Vec3 d = triCentre[t] - a_scalp.centre;
					area += tris[t].area;
					flat += triHeight[t] < std::min(innermost[binOf(t)] + kFlatHeight, kFlatHighest) && d.z > kFlatLowest * d.Length() ? tris[t].area : 0.0f;
				}
				if (area <= 0.0f || flat < kFlatShare * area)
					continue;
				for (uint32_t t : sheet)
					if (worn[t] == Worn::Loose)
						worn[t] = Worn::Gathered;
			}
		}

		void Generator::FindWoven(const Scalp& a_scalp)
		{
			const auto triCount = static_cast<uint32_t>(tris.size());
			wovenOf.assign(triCount, -1);
			woven.clear();
			chains.clear();
			lines.clear();
			triCentre.assign(triCount, kZero);
			triHeight.assign(triCount, 0.0f);
			triHangs.assign(triCount, false);
			std::vector<bool> inMesh(triCount, false);
			for (uint32_t t = 0; t < triCount; ++t) {
				const auto& v = tris[t].v;
				if (v[0] >= mesh.positions.size() || v[1] >= mesh.positions.size() || v[2] >= mesh.positions.size())
					continue;
				inMesh[t] = true;
				triCentre[t] = (Position(v[0]) + Position(v[1]) + Position(v[2])) / 3.0f;
				triHeight[t] = a_scalp.Height(triCentre[t]);
				triHangs[t] = Hangs(a_scalp, triCentre[t]);
			}
			const bool anyForced = std::ranges::any_of(choice, [](RegionChoice c) { return c == RegionChoice::Cards || c == RegionChoice::Chain; });
			if (!settings.keepWoven && !anyForced)
				return;

			// Points for contact tests: a triangle's centre and corners.
			struct Sample
			{
				Vec3 p;
				uint32_t id;
			};
			const auto forSamples = [&](uint32_t a_tri, auto&& a_f) {
				a_f(triCentre[a_tri]);
				for (uint32_t v : tris[a_tri].v)
					a_f(Position(v));
			};

			int32_t componentCount = 0;
			for (const auto& tri : tris)
				componentCount = std::max(componentCount, tri.component + 1);
			// Woven hair is found as if nothing were chosen by hand, so a choice changes only its own
			// triangles: a braid partly chosen as cards is still a braid, and the hair gathered into it
			// is still gathered. The chosen triangles leave their pieces at the end.
			std::vector<std::vector<uint32_t>> members(componentCount);
			for (uint32_t t = 0; t < triCount; ++t) {
				if (tris[t].valid && !tris[t].filler)
					members[tris[t].component].push_back(t);
			}

			// Each sheet's shape, from its painted part: its principal axes (spreads along them), which
			// ways its surface faces round them, and how its hair runs.
			enum class Shape : uint8_t
			{
				Loose,
				Tube,   // a braid or twist built as a tube
				Twist,  // a strip rolled or twisted round its length: a plait's strand, or a curl
				Ring,   // a tie or band round a tail
				Lobe    // a short curved piece: one of a plait's lobes, or of a bun
			};
			std::vector<Shape> shape(componentCount, Shape::Loose);
			std::vector<float> paintedArea(componentCount, 0.0f);
			std::vector<float> spreadAlong(componentCount, 0.0f);
			if (settings.keepWoven) {
				std::vector<uint32_t> painted;
				for (int32_t k = 0; k < componentCount; ++k) {
					painted.clear();
					double weight = 0.0;
					std::array<double, 3> mean{};
					for (uint32_t t : members[k]) {
						if (!HasCoverage(t))
							continue;
						painted.push_back(t);
						weight += tris[t].area;
						for (int i = 0; i < 3; ++i)
							mean[i] += tris[t].area * static_cast<double>(triCentre[t][i]);
					}
					paintedArea[k] = static_cast<float>(weight);
					if (painted.size() < 3 || !(weight > 0.0))
						continue;
					for (auto& m : mean)
						m /= weight;
					std::array<std::array<double, 3>, 3> covariance{};
					for (uint32_t t : painted) {
						const double d[3] = { triCentre[t].x - mean[0], triCentre[t].y - mean[1], triCentre[t].z - mean[2] };
						for (int r = 0; r < 3; ++r)
							for (int c = 0; c < 3; ++c)
								covariance[r][c] += tris[t].area * d[r] * d[c] / weight;
					}
					std::array<double, 3> values{};
					std::array<Vec3, 3> axes{};
					SymmetricEigen(covariance, values, axes);
					std::array<float, 3> spread{};
					for (int i = 0; i < 3; ++i)
						spread[i] = 2.0f * std::sqrt(static_cast<float>(std::max(values[i], 0.0)));
					spreadAlong[k] = spread[0];

					// Of kSideBins directions round an axis, how many the surface faces (n and -n alike).
					const auto sides = [&](const Vec3& a_axis) {
						const Vec3 a = a_axis.Cross(std::abs(a_axis.z) < 0.9f ? kUnitZ : Vec3(1.0f, 0.0f, 0.0f)).Normalized();
						const Vec3 b = a_axis.Cross(a);
						std::array<float, kSideBins> bins{};
						float total = 0.0f;
						for (uint32_t t : painted) {
							const float x = tris[t].normal.Dot(a), y = tris[t].normal.Dot(b);
							float angle = std::atan2(y, x);
							if (angle < 0.0f)
								angle += kPi;
							const float w = tris[t].area * std::sqrt(x * x + y * y);
							bins[std::min(static_cast<uint32_t>(angle / kPi * kSideBins), kSideBins - 1)] += w;
							total += w;
						}
						return static_cast<uint32_t>(std::ranges::count_if(bins, [&](float w) { return w > kSideShare * total; }));
					};
					// A ring faces out round its axis; a flat card faces along it.
					float ringFacing = 0.0f;
					for (uint32_t t : painted)
						ringFacing += tris[t].area * std::abs(tris[t].normal.Dot(axes[2]));
					ringFacing /= static_cast<float>(weight);
					float alignment = 0.0f;
					for (uint32_t t : painted)
						alignment += tris[t].area * std::abs(tris[t].flow.Dot(axes[0]));
					alignment /= static_cast<float>(weight);

					// How much of each cross-section's circle round the axis holds hair: a tube's all of it, a
					// rolled strip's or a curl's ribbon only an arc.
					const auto closed = [&](int a_axis) {
						const Vec3 axis = axes[a_axis], a = axes[(a_axis + 1) % 3], b = axes[(a_axis + 2) % 3];
						std::unordered_map<int32_t, std::vector<uint32_t>> slices;
						const Vec3 origin(static_cast<float>(mean[0]), static_cast<float>(mean[1]), static_cast<float>(mean[2]));
						for (uint32_t t : painted)
							slices[static_cast<int32_t>(std::floor((triCentre[t] - origin).Dot(axis) / kSliceLength))].push_back(t);
						float covered = 0.0f, total = 0.0f;
						for (const auto& [index, slice] : slices) {
							Vec3 centre;
							float area = 0.0f;
							for (uint32_t t : slice) {
								centre += triCentre[t] * tris[t].area;
								area += tris[t].area;
							}
							centre = centre / area;
							std::array<float, kSliceBins> bins{};
							for (uint32_t t : slice) {
								const Vec3 d = triCentre[t] - centre;
								const float angle = std::atan2(d.Dot(b), d.Dot(a)) + kPi;
								bins[std::min(static_cast<uint32_t>(angle / (2.0f * kPi) * kSliceBins), kSliceBins - 1)] += tris[t].area;
							}
							const auto filled = std::ranges::count_if(bins, [&](float w) { return w > 0.03f * area; });
							covered += area * static_cast<float>(filled) / kSliceBins;
							total += area;
						}
						return total > 0.0f ? covered / total : 0.0f;
					};

					// A thicker tube is a braid only if its texture shows a plait (crossing streaks, not
					// strands running one way): a ponytail rolled into one sheet looks the same otherwise.
					float streaks = 0.0f;
					for (uint32_t t : painted)
						streaks += tris[t].streaks * tris[t].area;
					streaks /= static_cast<float>(weight);
					const bool thin = spread[1] < kTubeMaxWidth;
					const bool plaitWidth = streaks < kPlaitStreaks && spread[1] < kPlaitTubeMaxWidth;
					if ((thin || plaitWidth) && spread[0] >= kTubeElongation * spread[1] && alignment >= kTubeAlignment && sides(axes[0]) >= kTubeSides) {
						if (closed(0) >= kTubeClosed)
							shape[k] = Shape::Tube;
						else if (thin)
							shape[k] = Shape::Twist;
					} else if (spread[0] < kRingMaxWidth && spread[2] < kRingFlatness * spread[1] && ringFacing < kRingFacing && closed(2) >= kTubeClosed)
						shape[k] = Shape::Ring;  // closed round its axis: an arc of a layered cut is not
					else if (spread[0] < kLobeMaxLength && sides(axes[0]) >= kLobeSides)
						shape[k] = Shape::Lobe;
				}
			}

			// Woven sheets in contact form groups. A group with a tube is a braid; enough lobes in a slim
			// bundle are a plait or a bun; twisted strips (a plait's strands) go with either, but alone
			// are curls, which stay loose hair. A ring near the scalp is a tie in any case.
			PointGrid<Sample> candidates(kContactRadius);
			for (int32_t k = 0; k < componentCount; ++k) {
				if (shape[k] != Shape::Loose) {
					for (uint32_t t : members[k])
						forSamples(t, [&](const Vec3& a_p) { candidates.Insert(a_p, { a_p, static_cast<uint32_t>(k) }); });
				}
			}
			DisjointSets groups(componentCount);
			for (int32_t k = 0; k < componentCount; ++k) {
				if (shape[k] == Shape::Loose)
					continue;
				for (uint32_t t : members[k]) {
					forSamples(t, [&](const Vec3& a_p) {
						candidates.Query(a_p, kContactRadius, [&](const Sample& a_q) {
							if (a_q.id != static_cast<uint32_t>(k) && (a_q.p - a_p).LengthSquared() <= kContactRadius * kContactRadius)
								groups.Unite(static_cast<uint32_t>(k), a_q.id);
						});
					});
				}
			}
			struct Group
			{
				uint32_t tubes = 0, lobes = 0;
				std::vector<int32_t> components;
				double weight = 0.0;
			};
			std::unordered_map<uint32_t, Group> found;
			for (int32_t k = 0; k < componentCount; ++k) {
				if (shape[k] == Shape::Loose)
					continue;
				auto& group = found[groups.Find(static_cast<uint32_t>(k))];
				group.components.push_back(k);
				group.tubes += shape[k] == Shape::Tube;
				group.lobes += shape[k] == Shape::Lobe;
				for (uint32_t t : members[k])
					group.weight += tris[t].area;
			}
			std::vector<int32_t> groupOf(componentCount, -1);  // accepted groups only
			std::vector<float> groupArea;
			// A braid, a plait or a bun is slim wherever you look at it, even curving round the head: the
			// hair within kLocalRadius of a point spreads along it, not across. A sheaf of short cards
			// across the head, or a curtain of dreadlocks, is wide.
			const auto slim = [&](const std::vector<uint32_t>& groupTris) {
				PointGrid<uint32_t> grid(kLocalRadius);
				for (uint32_t t : groupTris)
					grid.Insert(triCentre[t], t);
				std::vector<float> widths;
				const size_t stride = std::max<size_t>(1, groupTris.size() / 256);
				for (size_t i = 0; i < groupTris.size(); i += stride) {
					const Vec3& p = triCentre[groupTris[i]];
					double weight = 0.0;
					std::array<double, 3> mean{};
					std::array<std::array<double, 3>, 3> moment{};
					uint32_t count = 0;
					grid.Query(p, kLocalRadius, [&](const uint32_t& a_t) {
						if ((triCentre[a_t] - p).LengthSquared() > kLocalRadius * kLocalRadius)
							return;
						const double w = tris[a_t].area;
						++count;
						weight += w;
						for (int r = 0; r < 3; ++r) {
							mean[r] += w * triCentre[a_t][r];
							for (int col = 0; col < 3; ++col)
								moment[r][col] += w * triCentre[a_t][r] * triCentre[a_t][col];
						}
					});
					if (count < 4 || !(weight > 0.0))
						continue;
					std::array<std::array<double, 3>, 3> covariance{};
					for (int r = 0; r < 3; ++r)
						for (int col = 0; col < 3; ++col)
							covariance[r][col] = moment[r][col] / weight - (mean[r] / weight) * (mean[col] / weight);
					std::array<double, 3> values{};
					std::array<Vec3, 3> axes{};
					SymmetricEigen(covariance, values, axes);
					widths.push_back(2.0f * std::sqrt(static_cast<float>(std::max(values[1], 0.0))));
				}
				if (widths.empty())
					return false;
				std::nth_element(widths.begin(), widths.begin() + widths.size() / 2, widths.end());
				return widths[widths.size() / 2] < kBraidWidth;
			};
			for (auto& [root, group] : found) {
				// Short curved cards lying on the head are as often a layered cut as a braid, and
				// keeping a layered cut as cards would lose all its strands: lobes make a plait only
				// where it hangs. Tubes are braids anywhere; twisted strips go with either.
				float hangingArea = 0.0f;
				for (int32_t k : group.components)
					for (uint32_t t : members[k])
						hangingArea += triHangs[t] ? tris[t].area : 0.0f;
				const bool plait = group.lobes >= kMinLobes && hangingArea >= kPlaitHanging * static_cast<float>(group.weight);
				std::vector<uint32_t> groupTris;
				for (int32_t k : group.components)
					groupTris.insert(groupTris.end(), members[k].begin(), members[k].end());
				if ((group.tubes > 0 || plait) && slim(groupTris)) {
					for (int32_t k : group.components)
						groupOf[k] = static_cast<int32_t>(groupArea.size());
					groupArea.push_back(static_cast<float>(group.weight));
					continue;
				}
				for (int32_t k : group.components) {
					// In a wide group, a tube on its own is a braid or a dreadlock only if it is long and
					// hangs: short rolled clumps fill a mass of curls.
					float hanging = 0.0f, area = 0.0f;
					for (uint32_t t : members[k]) {
						area += tris[t].area;
						hanging += triHangs[t] ? tris[t].area : 0.0f;
					}
					if (shape[k] == Shape::Tube && spreadAlong[k] >= kMinChainLength && hanging >= kPlaitHanging * area) {
						groupOf[k] = static_cast<int32_t>(groupArea.size());
						groupArea.push_back(paintedArea[k]);
						continue;
					}
					if (shape[k] != Shape::Ring || std::ranges::none_of(members[k], [&](uint32_t t) { return triHeight[t] < kMaxTieHeight; }))
						continue;
					groupOf[k] = static_cast<int32_t>(groupArea.size());
					groupArea.push_back(paintedArea[k]);
				}
			}

			// Small sheets held in a group (a plait's lobes built as flat strips, the knot of a tie) are part of it.
			PointGrid<Sample> held(kContactRadius);
			for (int32_t k = 0; k < componentCount; ++k) {
				if (groupOf[k] >= 0) {
					for (uint32_t t : members[k])
						forSamples(t, [&](const Vec3& a_p) { held.Insert(a_p, { a_p, static_cast<uint32_t>(groupOf[k]) }); });
				}
			}
			std::vector<int32_t> absorbed(componentCount, -1);
			for (int32_t k = 0; k < componentCount; ++k) {
				if (groupOf[k] >= 0 || members[k].empty())
					continue;
				std::unordered_map<uint32_t, uint32_t> touching;
				uint32_t total = 0;
				for (uint32_t t : members[k]) {
					forSamples(t, [&](const Vec3& a_p) {
						++total;
						int32_t nearest = -1;
						held.Query(a_p, kContactRadius, [&](const Sample& a_q) {
							if ((a_q.p - a_p).LengthSquared() <= kContactRadius * kContactRadius)
								nearest = static_cast<int32_t>(a_q.id);
						});
						if (nearest >= 0)
							++touching[static_cast<uint32_t>(nearest)];
					});
				}
				for (const auto& [group, count] : touching) {
					if (count >= kAbsorbShare * total && paintedArea[k] < 0.5f * groupArea[group])
						absorbed[k] = static_cast<int32_t>(group);
				}
			}
			for (int32_t k = 0; k < componentCount; ++k) {
				if (absorbed[k] >= 0)
					groupOf[k] = absorbed[k];
			}
			woven.resize(groupArea.size());
			for (int32_t k = 0; k < componentCount; ++k) {
				if (groupOf[k] >= 0)
					woven[groupOf[k]].tris.insert(woven[groupOf[k]].tris.end(), members[k].begin(), members[k].end());
			}

			if (settings.keepWoven) {
				std::vector<uint8_t> shaped(triCount, 0);
				for (const auto& piece : woven)
					for (uint32_t t : piece.tris)
						shaped[t] = 1;
				StudyStyle(a_scalp, shaped);
				woven.clear();
				HangSolids();
				AbsorbPatches();
				ReleaseAdrift();
				if (settings.keepFlat)
					HoldFlat(members, a_scalp);
				WovenPiece gathered;
				gathered.gathered = true;
				std::vector<uint32_t> tight;
				for (uint32_t t = 0; t < triCount; ++t) {
					if (inMesh[t] && worn[t] == Worn::Woven)
						tight.push_back(t);
					else if (inMesh[t] && worn[t] == Worn::Gathered)
						gathered.tris.push_back(t);
				}
				if (!gathered.tris.empty())
					woven.push_back(std::move(gathered));
				for (auto& set : Connected(tight)) {
					woven.emplace_back();
					woven.back().tris = std::move(set);
				}
			}

			// Triangles chosen by hand as cards or chains: each connected set is a piece of its own.
			for (const RegionChoice forced : { RegionChoice::Cards, RegionChoice::Chain }) {
				std::vector<uint32_t> chosen;
				for (uint32_t t = 0; t < triCount; ++t) {
					if (inMesh[t] && choice[t] == forced)
						chosen.push_back(t);
				}
				if (chosen.empty())
					continue;
				for (auto& set : Connected(chosen)) {
					woven.emplace_back();
					woven.back().forced = true;
					woven.back().region = forced == RegionChoice::Chain ? Region::Chain : Region::Cards;
					woven.back().tris = std::move(set);
				}
			}

			// Woven hair lying on the head stays with it. Where it hangs free (off the scalp, or
			// below the skull), each connected hanging part swings on a chain: a braid below a crown of braids,
			// or below a French braid, each on its own. A piece chosen by hand as a chain is one whole.
			std::vector<WovenPiece> parts;
			PointGrid<Vec3> still(kContactRadius);
			for (const auto& piece : woven)
				if (!piece.forced)
					for (uint32_t t : piece.tris)
						if (piece.gathered || !triHangs[t])
							still.Insert(triCentre[t], triCentre[t]);
			for (auto& piece : woven) {
				if (piece.forced || piece.gathered) {
					parts.push_back(std::move(piece));
					continue;
				}
				WovenPiece onHead;
				std::vector<uint32_t> hanging;
				for (uint32_t t : piece.tris)
					(triHangs[t] ? hanging : onHead.tris).push_back(t);
				// Braids and locs built as tubes swing each on its own, even touching.
				std::vector<uint32_t> tubes;
				std::erase_if(hanging, [&](uint32_t t) { return tris[t].strandTube && (tubes.push_back(t), true); });
				DisjointSets sheets(positionId.size());
				for (uint32_t t : tubes)
					for (int i = 1; i < 3; ++i)
						sheets.Unite(positionId[tris[t].v[0]], positionId[tris[t].v[i]]);
				// But one whose top, clear of the head, meets a tube running on above it is the next
				// lobe of the same braid.
				{
					PointGrid<std::pair<Vec3, uint32_t>> grid(kLobeReach);
					std::unordered_map<uint32_t, uint32_t> tops;  // the highest triangle of each tube
					for (uint32_t t : tubes) {
						const uint32_t tube = sheets.Find(positionId[tris[t].v[0]]);
						grid.Insert(triCentre[t], { triCentre[t], tube });
						const auto [it, inserted] = tops.try_emplace(tube, t);
						if (triCentre[t].z > triCentre[it->second].z)
							it->second = t;
					}
					std::vector<std::pair<uint32_t, uint32_t>> joined;
					for (const auto& [tube, top] : tops) {
						if (triHeight[top] < kTailHeight)
							continue;
						const Vec3& p = triCentre[top];
						grid.Query(p, kLobeReach, [&](const std::pair<Vec3, uint32_t>& a_q) {
							if (a_q.second != tube && (a_q.first - p).LengthSquared() <= kLobeReach * kLobeReach && triCentre[tops.at(a_q.second)].z > p.z + 0.5f)
								joined.push_back({ tube, a_q.second });
						});
					}
					for (const auto& [a, b] : joined)
						sheets.Unite(a, b);
				}
				std::unordered_map<uint32_t, size_t> tubeOf;
				for (uint32_t t : tubes) {
					const auto [it, inserted] = tubeOf.try_emplace(sheets.Find(positionId[tris[t].v[0]]), parts.size());
					if (inserted) {
						parts.emplace_back();
						parts.back().region = Region::Chain;
					}
					parts[it->second].tris.push_back(t);
				}
				for (auto& set : Connected(hanging)) {
					// A bun mostly among hair held on the head, or a small knot partly so, is as still as
					// that hair.
					uint32_t among = 0;
					Vec3 lo(FLT_MAX), hi(-FLT_MAX);
					for (uint32_t t : set) {
						const Vec3& p = triCentre[t];
						const bool touches = Near(still, p, kContactRadius);
						among += touches;
						lo = Vec3::Min(lo, p);
						hi = Vec3::Max(hi, p);
					}
					if (among > ((hi - lo).Length() < kKnotExtent ? 0.25f : 0.5f) * static_cast<float>(set.size())) {
						onHead.tris.insert(onHead.tris.end(), set.begin(), set.end());
						continue;
					}
					for (auto& branch : Branches(std::move(set), still, onHead.tris)) {
						// A mass of locs, too wide to be one braid: each swings on its own.
						const auto closed = static_cast<size_t>(std::ranges::count_if(branch, [&](uint32_t t) { return tris[t].preserve; }));
						if (2 * closed >= branch.size() && IsWide(branch, still)) {
							if (auto locs = LongSheets(branch); !locs.empty()) {
								for (auto& loc : locs) {
									parts.emplace_back();
									parts.back().region = Region::Chain;
									parts.back().tris = std::move(loc);
								}
								continue;
							}
						}
						parts.emplace_back();
						parts.back().region = Region::Chain;
						parts.back().tris = std::move(branch);
					}
				}
				if (!onHead.tris.empty())
					parts.push_back(std::move(onHead));
			}
			BundleHanging(parts);
			woven = std::move(parts);

			// The biggest hanging parts first, while chains are left; any other stays with the head.
			// Pieces found get theirs before pieces chosen by hand, which take none from them.
			std::vector<uint32_t> order(woven.size());
			std::iota(order.begin(), order.end(), 0u);
			std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) {
				if (woven[a].forced != woven[b].forced)
					return !woven[a].forced;
				return woven[a].tris.size() > woven[b].tris.size();
			});
			uint32_t bones = 0;
			std::vector<uint32_t> unchained;
			std::unordered_set<uint32_t> traced;  // triangles of unchained pieces that streamlines could cross
			for (uint32_t i : order) {
				auto& piece = woven[i];
				const bool wanted = piece.region == Region::Chain;
				piece.region = Region::Cards;
				// A piece found keeps its centre line through the triangles chosen away from it, a
				// chain while any of it is left: hair is gathered into it, or grows from its end, as
				// if nothing were chosen.
				std::vector<uint32_t> own;
				if (!piece.forced)
					for (uint32_t t : piece.tris)
						(choice[t] == RegionChoice::Auto ? own : piece.chosenAway).push_back(t);
				ChainCurve chain;
				Chainless chainless = Chainless::Worn;
				if (wanted && lines.size() < Limits::kMaxChains && BuildChain(piece, a_scalp, chain, chainless)) {
					piece.line = static_cast<int32_t>(lines.size());
					lines.push_back(chain);
					if (piece.forced || !own.empty()) {
						chain.firstBone = chainBoneBase + bones;
						bones += static_cast<uint32_t>(chain.joints.size());
						piece.region = Region::Chain;
						piece.chain = static_cast<int32_t>(chains.size());
						chains.push_back(std::move(chain));
					}
				}
				if (!piece.forced)
					piece.tris = std::move(own);
				// Carried hair keeps its cards whatever moves them: a mass of locs or tangled cards no chain
				// runs through still swings where it hangs well below the head.
				if (settings.carryCards && chainless == Chainless::Worn && !piece.forced && !piece.gathered && piece.region == Region::Cards && HangsLow(piece.tris))
					chainless = Chainless::Loose;
				if (chainless == Chainless::Loose) {
					// Cards hanging wider than any braid are loose hair.
					for (uint32_t t : piece.tris)
						worn[t] = Worn::Loose;
					piece.tris.clear();
					continue;
				}
				const bool alone = wanted && !piece.forced && piece.chain < 0;
				for (uint32_t t : piece.tris) {
					wovenOf[t] = static_cast<int32_t>(i);
					if (alone && tris[t].valid)
						traced.insert(t);
					tris[t].valid = false;  // no flow tracing, no strands
				}
				if (alone)
					unchained.push_back(i);
			}

			// A hanging piece too short for a chain of its own (a lobe of a braid, a roll of a bun)
			// swings with the chain it lies against.
			PointGrid<std::pair<Vec3, uint32_t>> swinging(kSolidReach);
			for (uint32_t i = 0; !unchained.empty() && i < woven.size(); ++i)
				if (woven[i].chain >= 0 && !woven[i].forced)
					for (uint32_t t : woven[i].tris)
						swinging.Insert(triCentre[t], { triCentre[t], i });
			for (uint32_t i : unchained) {
				std::unordered_map<uint32_t, uint32_t> beside;
				for (uint32_t t : woven[i].tris) {
					float best = kSolidReach * kSolidReach;
					int32_t nearest = -1;
					swinging.Query(triCentre[t], kSolidReach, [&](const std::pair<Vec3, uint32_t>& a_q) {
						if (const float d = (a_q.first - triCentre[t]).LengthSquared(); d < best || (d == best && static_cast<int32_t>(a_q.second) < nearest)) {
							best = d;
							nearest = static_cast<int32_t>(a_q.second);
						}
					});
					if (nearest >= 0)
						++beside[static_cast<uint32_t>(nearest)];
				}
				for (const auto& [onto, count] : beside)
					if (2 * count > woven[i].tris.size()) {
						woven[i].region = Region::Chain;
						woven[i].chain = woven[onto].chain;
						woven[i].line = woven[onto].line;
					}
				// Carried hair: hanging clear of all hair kept on the head, it lies in loose hair, and goes with it.
				// Not hair wound round itself, whose ways cancel out: that is a knot.
				auto& own = woven[i].tris;
				Vec3 way;
				float area = 0.0f;
				for (uint32_t t : own) {
					way += tris[t].flow.Normalized() * tris[t].area;
					area += tris[t].area;
				}
				if (settings.carryCards && woven[i].chain < 0 && way.Length() >= kWoundWay * area &&
					std::ranges::all_of(own, [&](uint32_t t) { return !tris[t].ornament && triCentre[t].z < headCentre.z && !Near(still, triCentre[t], kContactRadius); })) {
					for (uint32_t t : own) {
						worn[t] = Worn::Loose;
						wovenOf[t] = -1;
						tris[t].valid = traced.contains(t);
					}
					own.clear();
				}
			}
		}

		std::vector<std::vector<uint32_t>> Generator::Connected(const std::vector<uint32_t>& a_tris) const
		{
			// A triangle's centre and corners stand for it. Points in one cell always touch (its
			// diagonal is the contact radius), so only cells not yet joined are compared.
			const auto count = static_cast<uint32_t>(a_tris.size());
			const float cell = kContactRadius / 1.7321f;
			const auto coord = [&](float a_v) { return static_cast<int32_t>(std::floor(a_v / cell)); };
			struct Cell
			{
				int32_t x, y, z;
				uint32_t first;  // a triangle in it
				std::vector<Vec3> points;
			};
			std::vector<Cell> cells;
			std::unordered_map<uint64_t, uint32_t> cellAt;
			DisjointSets sets(count);
			for (uint32_t i = 0; i < count; ++i) {
				const auto add = [&](const Vec3& a_p) {
					const int32_t x = coord(a_p.x), y = coord(a_p.y), z = coord(a_p.z);
					const auto [it, inserted] = cellAt.try_emplace(CellKey(x, y, z), static_cast<uint32_t>(cells.size()));
					if (inserted)
						cells.push_back({ x, y, z, i, {} });
					cells[it->second].points.push_back(a_p);
					sets.Unite(i, cells[it->second].first);
				};
				add(triCentre[a_tris[i]]);
				for (uint32_t v : tris[a_tris[i]].v)
					add(Position(v));
			}
			const auto touch = [](const Cell& a_a, const Cell& a_b) {
				for (const Vec3& p : a_a.points)
					for (const Vec3& q : a_b.points)
						if ((p - q).LengthSquared() <= kContactRadius * kContactRadius)
							return true;
				return false;
			};
			for (const Cell& from : cells)
				for (int32_t z = 0; z <= 2; ++z)
					for (int32_t y = z > 0 ? -2 : 0; y <= 2; ++y)
						for (int32_t x = z > 0 || y > 0 ? -2 : 1; x <= 2; ++x)
							if (const auto it = cellAt.find(CellKey(from.x + x, from.y + y, from.z + z)); it != cellAt.end())
								if (const Cell& to = cells[it->second]; sets.Find(from.first) != sets.Find(to.first) && touch(from, to))
									sets.Unite(from.first, to.first);
			std::vector<std::vector<uint32_t>> found;
			std::unordered_map<uint32_t, size_t> indexOf;
			for (uint32_t i = 0; i < count; ++i) {
				const auto [it, inserted] = indexOf.try_emplace(sets.Find(i), found.size());
				if (inserted)
					found.emplace_back();
				found[it->second].push_back(a_tris[i]);
			}
			return found;
		}

		std::vector<float> Generator::DistanceAlong(const std::vector<uint32_t>& a_tris, std::vector<std::vector<uint32_t>>& o_links, uint32_t& o_root, const PointGrid<Vec3>* a_top) const
		{
			constexpr float kLink = 1.5f;  // triangle centres this close are neighbours along the piece
			const auto count = static_cast<uint32_t>(a_tris.size());
			o_links.assign(count, {});
			PointGrid<uint32_t> grid(kLink);
			std::unordered_map<uint32_t, uint32_t> atVertex;
			DisjointSets sheets(count);
			for (uint32_t i = 0; i < count; ++i) {
				grid.Insert(triCentre[a_tris[i]], i);
				for (uint32_t v : tris[a_tris[i]].v) {
					const auto [it, inserted] = atVertex.try_emplace(positionId[v], i);
					if (!inserted) {
						// Long triangles sharing a corner are neighbours however far apart their centres lie.
						o_links[i].push_back(it->second);
						o_links[it->second].push_back(i);
						sheets.Unite(i, it->second);
					}
				}
			}
			for (uint32_t i = 0; i < count; ++i) {
				grid.Query(triCentre[a_tris[i]], kLink, [&](const uint32_t& a_j) {
					if (a_j != i && (triCentre[a_tris[a_j]] - triCentre[a_tris[i]]).LengthSquared() <= kLink * kLink)
						o_links[i].push_back(a_j);
				});
			}
			std::vector<float> distance(count, FLT_MAX);
			using Entry = std::pair<float, uint32_t>;
			std::priority_queue<Entry, std::vector<Entry>, std::greater<>> queue;
			float lowest = FLT_MAX;
			for (uint32_t i = 0; i < count; ++i) {
				if (triHeight[a_tris[i]] < lowest) {
					lowest = triHeight[a_tris[i]];
					o_root = a_tris[i];
				}
			}
			for (uint32_t i = 0; i < count; ++i) {
				if (triHeight[a_tris[i]] <= lowest + 0.5f || (a_top && Near(*a_top, triCentre[a_tris[i]], kContactRadius))) {
					distance[i] = 0.0f;
					queue.push({ 0.0f, i });
				}
			}
			while (!queue.empty()) {
				const auto [d, i] = queue.top();
				queue.pop();
				if (d > distance[i])
					continue;
				for (uint32_t j : o_links[i]) {
					const float along = d + (triCentre[a_tris[j]] - triCentre[a_tris[i]]).Length();
					if (along < distance[j]) {
						distance[j] = along;
						queue.push({ along, j });
					}
				}
			}
			return distance;
		}

		std::vector<std::vector<uint32_t>> Generator::Branches(std::vector<uint32_t> a_tris, const PointGrid<Vec3>& a_still, std::vector<uint32_t>& io_onHead) const
		{
			// Measured from all of the hair on the head it hangs from: from one end of that alone, the
			// second of two pigtails would seem to carry on the first.
			const auto count = static_cast<uint32_t>(a_tris.size());
			std::vector<std::vector<uint32_t>> links;
			uint32_t root = 0;
			const std::vector<float> distance = DistanceAlong(a_tris, links, root, &a_still);
			std::vector<uint32_t> order;
			for (uint32_t i = 0; i < count; ++i)
				if (distance[i] < FLT_MAX)
					order.push_back(i);
			std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) { return distance[a] > distance[b]; });

			// From the tips back to the root: where two long parts first touch, near the head, they
			// part. Further down they are one braid whose end has come apart.
			struct Part
			{
				float tip = 0.0f;
				bool forked = false;
			};
			DisjointSets sets(count);
			std::vector<Part> part(count);
			std::vector<bool> seen(count, false);
			std::vector<int32_t> branchOf(count, -1);
			int32_t branchCount = 0;
			std::unordered_map<uint32_t, std::vector<uint32_t>> membersOf;
			for (uint32_t i : order) {
				seen[i] = true;
				part[i].tip = distance[i];
				membersOf[i] = { i };
				for (uint32_t j : links[i]) {
					if (!seen[j])
						continue;
					const uint32_t a = sets.Find(i), b = sets.Find(j);
					if (a == b)
						continue;
					const auto isLong = [&](const Part& a_p) { return a_p.forked || a_p.tip - distance[i] >= kBranchLength; };
					const bool fork = isLong(part[a]) && isLong(part[b]) && distance[i] <= std::max(4.0f, 0.25f * std::min(part[a].tip, part[b].tip));
					Part joined{ std::max(part[a].tip, part[b].tip), part[a].forked || part[b].forked || fork };
					if (fork) {
						for (uint32_t side : { a, b }) {
							if (part[side].forked)
								continue;
							for (uint32_t m : membersOf[side])
								branchOf[m] = branchCount;
							++branchCount;
						}
					}
					auto from = std::move(membersOf[a]);
					membersOf.erase(a);
					auto& into = membersOf[b];
					if (from.size() > into.size())
						std::swap(from, into);
					into.insert(into.end(), from.begin(), from.end());
					auto all = std::move(into);
					membersOf.erase(b);
					sets.Unite(a, b);
					const uint32_t now = sets.Find(a);
					part[now] = joined;
					membersOf[now] = std::move(all);
				}
			}
			if (branchCount == 0)
				return { std::move(a_tris) };
			std::vector<std::vector<uint32_t>> branches(branchCount);
			for (uint32_t i = 0; i < count; ++i)
				(branchOf[i] >= 0 ? branches[branchOf[i]] : io_onHead).push_back(a_tris[i]);
			return branches;
		}

		void Generator::HangSolids()
		{
			// Closed bodies that hang (locs, the lobes of a braid modelled as solids) swing as woven hair
			// does. What hangs on such hair (a band round a braid, a bead) swings with it.
			std::vector<uint32_t> solid;
			for (uint32_t t = 0; t < tris.size(); ++t)
				if (tris[t].preserve && !tris[t].ornament && choice[t] == RegionChoice::Auto)
					solid.push_back(t);
			const auto wear = [&](const std::vector<uint32_t>& a_body) {
				for (uint32_t t : a_body)
					worn[t] = Worn::Woven;
			};
			for (const auto& body : Connected(solid)) {
				float area = 0.0f, hanging = 0.0f;
				Vec3 lo(FLT_MAX), hi(-FLT_MAX);
				for (uint32_t t : body) {
					area += tris[t].area;
					hanging += triHangs[t] ? tris[t].area : 0.0f;
					lo = Vec3::Min(lo, triCentre[t]);
					hi = Vec3::Max(hi, triCentre[t]);
				}
				if ((hi - lo).Length() >= kMinSolidHair && 2.0f * hanging >= area)
					wear(body);
			}
			PointGrid<Vec3> hangs(kSolidReach);
			for (uint32_t t = 0; t < tris.size(); ++t)
				if (worn[t] == Worn::Woven && triHangs[t])
					hangs.Insert(triCentre[t], triCentre[t]);
			std::vector<uint32_t> rest;
			for (uint32_t t = 0; t < tris.size(); ++t)
				if (tris[t].preserve && worn[t] != Worn::Woven && choice[t] == RegionChoice::Auto)
					rest.push_back(t);
			for (const auto& body : Connected(rest)) {
				uint32_t beside = 0;
				for (uint32_t t : body) {
					beside += triHangs[t] && Near(hangs, triCentre[t], kSolidReach);
				}
				if (2 * beside >= body.size())
					wear(body);
			}
		}

		void Generator::ReleaseAdrift()
		{
			// Held hair is held by the head: a patch of it hanging below, reaching neither the head nor other
			// hair kept on it, has nothing to hold it.
			std::vector<uint32_t> held;
			PointGrid<Vec3> onHead(kContactRadius);
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (worn[t] == Worn::Gathered)
					held.push_back(t);
				if (worn[t] != Worn::Loose && !triHangs[t])
					onHead.Insert(triCentre[t], triCentre[t]);
			}
			for (const auto& patch : Connected(held)) {
				const bool below = std::ranges::all_of(patch, [&](uint32_t t) { return triCentre[t].z < headCentre.z; });
				if (below && std::ranges::none_of(patch, [&](uint32_t t) { return !triHangs[t] || Near(onHead, triCentre[t], kContactRadius); }))
					for (uint32_t t : patch)
						worn[t] = Worn::Loose;
			}
			// Nor does a scrap of a loose sheet, below the head, whatever kept hair it lies against.
			std::unordered_map<int32_t, float> looseArea;  // per sheet
			DisjointSets joined(positionId.size());
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (tris[t].valid && worn[t] == Worn::Loose)
					looseArea[tris[t].component] += tris[t].area;
				if (tris[t].valid && worn[t] == Worn::Gathered)
					for (int k = 1; k < 3; ++k)
						joined.Unite(positionId[tris[t].v[0]], positionId[tris[t].v[k]]);
			}
			struct Scrap
			{
				float area = 0.0f;
				bool hangs = true;
			};
			std::unordered_map<uint32_t, Scrap> scraps;
			const auto scrapOf = [&](uint32_t a_t) -> Scrap& { return scraps[joined.Find(positionId[tris[a_t].v[0]])]; };
			for (uint32_t t : held)
				if (tris[t].valid && worn[t] == Worn::Gathered) {
					Scrap& scrap = scrapOf(t);
					scrap.area += tris[t].area;
					scrap.hangs = scrap.hangs && triHangs[t] && triCentre[t].z < headCentre.z;
				}
			for (uint32_t t : held)
				if (tris[t].valid && worn[t] == Worn::Gathered)
					if (const Scrap& scrap = scrapOf(t); scrap.hangs && scrap.area < kSheetScrap * looseArea[tris[t].component])
						worn[t] = Worn::Loose;
		}

		void Generator::AbsorbPatches()
		{
			// Held hair hanging against a braid is some of its strands; so is what hangs near one well
			// clear of the head, where the braid it runs into swings.
			PointGrid<Vec3> braid(kPlaitHair);
			for (uint32_t t = 0; t < tris.size(); ++t)
				if (worn[t] == Worn::Woven && triHangs[t])
					braid.Insert(triCentre[t], triCentre[t]);
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (worn[t] != Worn::Gathered || triHeight[t] < kTailHeight)
					continue;
				const float reach = triHangs[t] && triHeight[t] >= kPlaitHairHeight ? kPlaitHair : 1.0f;
				if (Near(braid, triCentre[t], reach))
					worn[t] = Worn::Woven;
			}

			// The edges of kept hair: a loose patch's border that runs along them is enclosed.
			const auto edgeKey = [&](uint32_t a_t, int a_i) {
				const auto [lo, hi] = std::minmax(positionId[tris[a_t].v[a_i]], positionId[tris[a_t].v[(a_i + 1) % 3]]);
				return (static_cast<uint64_t>(lo) << 32) | hi;
			};
			std::unordered_set<uint64_t> keptEdges;
			std::vector<uint32_t> loose;
			PointGrid<uint32_t> kept(kContactRadius);
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (worn[t] == Worn::Loose && tris[t].valid)
					loose.push_back(t);
				else if (worn[t] != Worn::Loose) {
					kept.Insert(triCentre[t], t);
					for (int i = 0; i < 3; ++i)
						keptEdges.insert(edgeKey(t, i));
				}
			}
			for (const auto& patch : Connected(loose)) {
				float area = 0.0f, hanging = 0.0f;
				Vec3 lo(FLT_MAX), hi(-FLT_MAX);
				uint32_t beside = 0, wovenBeside = 0;
				for (uint32_t t : patch) {
					area += tris[t].area;
					hanging += triHangs[t] ? tris[t].area : 0.0f;
					lo = Vec3::Min(lo, triCentre[t]);
					hi = Vec3::Max(hi, triCentre[t]);
				}
				const float size = (hi - lo).Length();
				const bool lies = hanging < 0.1f * area;
				if (size > 2.5f * kPatchSize && !lies)
					continue;
				const bool scrap = area <= kPatchArea && size <= kPatchSize;
				bool enclosed = false;
				if (lies) {
					std::unordered_map<uint64_t, std::pair<uint32_t, float>> edges;
					for (uint32_t t : patch)
						for (int i = 0; i < 3; ++i) {
							auto& edge = edges[edgeKey(t, i)];
							++edge.first;
							edge.second = (Position(tris[t].v[i]) - Position(tris[t].v[(i + 1) % 3])).Length();
						}
					float border = 0.0f, along = 0.0f;
					for (const auto& [key, edge] : edges) {
						const bool shared = keptEdges.contains(key);
						border += shared || edge.first == 1 ? edge.second : 0.0f;
						along += shared ? edge.second : 0.0f;
					}
					enclosed = along >= 0.6f * border;
				}
				for (uint32_t t : patch) {
					float best = 4.0f * kContactRadius * kContactRadius;
					Worn nearestWorn = Worn::Loose;
					kept.Query(triCentre[t], 2.0f * kContactRadius, [&](const uint32_t& a_q) {
						if (const float d = (triCentre[a_q] - triCentre[t]).LengthSquared(); d <= best) {
							best = d;
							nearestWorn = worn[a_q];
						}
					});
					beside += nearestWorn != Worn::Loose;
					wovenBeside += nearestWorn == Worn::Woven;
				}
				// A scrap, a lobe of a braid with the rest of it all round, or a stripe on the head among
				// held hair: hair cannot blow about between locks that are pulled tight.
				if (!enclosed && (scrap ? 2 * beside < patch.size() : 4 * wovenBeside < 3 * patch.size() && !(lies && 5 * beside >= 3 * patch.size())))
					continue;
				for (uint32_t t : patch)
					worn[t] = 2 * wovenBeside > beside ? Worn::Woven : Worn::Gathered;
			}
		}

		/** Whether a part hanging from hair on the head (a_still) is wider over its lower half than one braid is. */
		bool Generator::IsWide(const std::vector<uint32_t>& a_tris, const PointGrid<Vec3>& a_still) const
		{
			std::vector<std::vector<uint32_t>> links;
			uint32_t root = 0;
			const std::vector<float> distance = DistanceAlong(a_tris, links, root, &a_still);
			float furthest = 0.0f;
			for (float d : distance)
				furthest = d < FLT_MAX ? std::max(furthest, d) : furthest;
			// How far the hair lies from the middle of what is as far along.
			std::vector<Vec3> centre(static_cast<size_t>(furthest / kChainBin) + 1);
			std::vector<float> area(centre.size(), 0.0f), off;
			for (size_t i = 0; i < a_tris.size(); ++i) {
				if (distance[i] == FLT_MAX)
					continue;
				const auto bin = static_cast<size_t>(distance[i] / kChainBin);
				centre[bin] += triCentre[a_tris[i]] * tris[a_tris[i]].area;
				area[bin] += tris[a_tris[i]].area;
			}
			for (size_t i = 0; i < a_tris.size(); ++i) {
				if (distance[i] == FLT_MAX || distance[i] < 0.5f * furthest)
					continue;
				if (const auto bin = static_cast<size_t>(distance[i] / kChainBin); area[bin] > 0.0f)
					off.push_back((triCentre[a_tris[i]] - centre[bin] / area[bin]).Length());
			}
			if (off.empty())
				return false;
			std::nth_element(off.begin(), off.begin() + off.size() / 2, off.end());
			return off[off.size() / 2] >= kOneBraid;
		}

		/**
		 * The welded sheets of a hanging part, if most of it is sheets nearly as long as the whole; else none.
		 * A short sheet goes with the nearest long one.
		 */
		std::vector<std::vector<uint32_t>> Generator::LongSheets(const std::vector<uint32_t>& a_tris) const
		{
			float low = FLT_MAX, high = -FLT_MAX;
			for (uint32_t t : a_tris) {
				low = std::min(low, triCentre[t].z);
				high = std::max(high, triCentre[t].z);
			}
			struct Sheet
			{
				float low = FLT_MAX, high = -FLT_MAX, area = 0.0f;
				int32_t piece = -1;
			};
			DisjointSets welded(positionId.size());
			for (uint32_t t : a_tris)
				for (int i = 1; i < 3; ++i)
					welded.Unite(positionId[tris[t].v[0]], positionId[tris[t].v[i]]);
			const auto sheetOf = [&](uint32_t a_t) { return welded.Find(positionId[tris[a_t].v[0]]); };
			std::unordered_map<uint32_t, Sheet> sheets;
			float area = 0.0f;
			for (uint32_t t : a_tris) {
				auto& sheet = sheets[sheetOf(t)];
				sheet.low = std::min(sheet.low, triCentre[t].z);
				sheet.high = std::max(sheet.high, triCentre[t].z);
				sheet.area += tris[t].area;
				area += tris[t].area;
			}
			const auto isLong = [&](const Sheet& a_s) { return a_s.high - a_s.low >= kLongSheet * (high - low); };
			float longArea = 0.0f;
			for (const auto& [id, sheet] : sheets)
				longArea += isLong(sheet) ? sheet.area : 0.0f;
			if (longArea < 0.5f * area)
				return {};

			std::vector<std::vector<uint32_t>> pieces;
			std::vector<uint32_t> scraps;
			PointGrid<std::pair<Vec3, int32_t>> grid(kSolidReach);
			for (uint32_t t : a_tris) {
				auto& sheet = sheets[sheetOf(t)];
				if (!isLong(sheet)) {
					scraps.push_back(t);
					continue;
				}
				if (sheet.piece < 0) {
					sheet.piece = static_cast<int32_t>(pieces.size());
					pieces.emplace_back();
				}
				pieces[sheet.piece].push_back(t);
				grid.Insert(triCentre[t], { triCentre[t], sheet.piece });
			}
			for (uint32_t t : scraps) {
				float best = FLT_MAX;
				int32_t nearest = 0;
				grid.Query(triCentre[t], kSolidReach, [&](const std::pair<Vec3, int32_t>& a_q) {
					if (const float d = (a_q.first - triCentre[t]).LengthSquared(); d < best || (d == best && a_q.second < nearest)) {
						best = d;
						nearest = a_q.second;
					}
				});
				pieces[nearest].push_back(t);
			}
			return pieces;
		}

		void Generator::BundleHanging(std::vector<WovenPiece>& io_pieces) const
		{
			// A scrap hanging along a much bigger piece is part of it: a braid's stray strands, its band.
			{
				std::vector<double> area(io_pieces.size(), 0.0);
				PointGrid<std::pair<Vec3, uint32_t>> grid(kScrapReach);
				std::vector<uint32_t> order;
				for (uint32_t i = 0; i < io_pieces.size(); ++i) {
					if (io_pieces[i].region != Region::Chain || io_pieces[i].forced)
						continue;
					order.push_back(i);
					for (uint32_t t : io_pieces[i].tris) {
						area[i] += tris[t].area;
						grid.Insert(triCentre[t], { triCentre[t], i });
					}
				}
				std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) { return area[a] < area[b]; });
				std::vector<uint32_t> into(io_pieces.size());
				std::iota(into.begin(), into.end(), 0u);
				std::unordered_map<uint32_t, uint32_t> beside;
				for (uint32_t i : order) {
					beside.clear();
					const bool tube = tris[io_pieces[i].tris.front()].strandTube;
					for (uint32_t t : io_pieces[i].tris) {
						std::array<uint32_t, 4> seen{ i, i, i, i };
						uint32_t count = 0;
						grid.Query(triCentre[t], kScrapReach, [&](const std::pair<Vec3, uint32_t>& a_q) {
							if (count < seen.size() && (area[i] < kScrapShare * area[a_q.second] || (!tube && (area[i] < area[a_q.second] || (area[i] == area[a_q.second] && i < a_q.second)))) && std::ranges::find(seen, a_q.second) == seen.end() && (a_q.first - triCentre[t]).LengthSquared() <= kScrapReach * kScrapReach) {
								seen[count++] = a_q.second;
								++beside[a_q.second];
							}
						});
					}
					uint32_t best = 0;
					for (const auto& [piece, count] : beside) {
						if (count > best || (count == best && piece < into[i])) {
							best = count;
							into[i] = piece;
						}
					}
					if (2 * best < io_pieces[i].tris.size())
						into[i] = i;
				}
				for (uint32_t i : order) {
					uint32_t last = i;
					while (into[last] != last)
						last = into[last];
					if (last == i)
						continue;
					auto& target = io_pieces[last].tris;
					target.insert(target.end(), io_pieces[i].tris.begin(), io_pieces[i].tris.end());
					io_pieces[i].tris.clear();
				}
				std::erase_if(io_pieces, [](const WovenPiece& a_p) { return a_p.tris.empty(); });
			}

			// Where a piece hangs from, and where it ends.
			struct Ends
			{
				Vec3 top, bottom;
				double area = 0.0;
			};
			std::vector<uint32_t> hanging;
			std::vector<Ends> ends;
			uint32_t forced = 0;
			for (uint32_t i = 0; i < io_pieces.size(); ++i) {
				const auto& piece = io_pieces[i];
				if (piece.region != Region::Chain)
					continue;
				if (piece.forced) {
					++forced;
					continue;
				}
				Ends e;
				float high = -FLT_MAX, low = FLT_MAX;
				for (uint32_t t : piece.tris) {
					e.area += tris[t].area;
					if (triCentre[t].z > high) {
						high = triCentre[t].z;
						e.top = triCentre[t];
					}
					if (triCentre[t].z < low) {
						low = triCentre[t].z;
						e.bottom = triCentre[t];
					}
				}
				if (high - low < kMinChainLength)
					continue;
				hanging.push_back(i);
				ends.push_back(e);
			}
			const uint32_t room = Limits::kMaxChains - std::min(forced, Limits::kMaxChains / 2);
			while (hanging.size() > 1) {
				size_t a = 0, b = 1;
				double best = DBL_MAX, closest = DBL_MAX;
				for (size_t i = 0; i < hanging.size(); ++i) {
					for (size_t j = i + 1; j < hanging.size(); ++j) {
						const double apart = (ends[i].top - ends[j].top).Length() + (ends[i].bottom - ends[j].bottom).Length();
						// Tubes ending together at both ends are the strands of one braid.
						const double cost = apart < kSameBraid ? 0.0 : apart * std::min(ends[i].area, ends[j].area);
						if (cost < best) {
							closest = apart;
							best = cost;
							a = i;
							b = j;
						}
					}
				}
				if (hanging.size() <= room && closest >= kSameBraid)
					break;
				auto& into = io_pieces[hanging[a]];
				auto& from = io_pieces[hanging[b]];
				into.tris.insert(into.tris.end(), from.tris.begin(), from.tris.end());
				into.bundle = true;
				from.tris.clear();
				const auto share = static_cast<float>(ends[b].area / (ends[a].area + ends[b].area));
				ends[a].top = Vec3::Lerp(ends[a].top, ends[b].top, share);
				ends[a].bottom = Vec3::Lerp(ends[a].bottom, ends[b].bottom, share);
				ends[a].area += ends[b].area;
				hanging.erase(hanging.begin() + static_cast<ptrdiff_t>(b));
				ends.erase(ends.begin() + static_cast<ptrdiff_t>(b));
			}
			std::erase_if(io_pieces, [](const WovenPiece& a_p) { return a_p.tris.empty(); });
		}

		bool Generator::BuildChain(const WovenPiece& a_piece, const Scalp& a_scalp, ChainCurve& o_chain, Chainless& o_chainless) const
		{
			// The centre line runs from the piece's end nearest the scalp: the centre of its hair at
			// each distance from there, measured through the piece.
			const auto& pieceTris = a_piece.tris;
			const auto count = static_cast<uint32_t>(pieceTris.size());
			if (count < 4)
				return false;
			uint32_t rootTri = pieceTris[0];
			std::vector<std::vector<uint32_t>> links;
			const std::vector<float> distance = DistanceAlong(pieceTris, links, rootTri);
			float furthest = 0.0f;
			for (float d : distance)
				furthest = d < FLT_MAX ? std::max(furthest, d) : furthest;
			const auto bins = static_cast<uint32_t>(furthest / kChainBin) + 1;
			std::vector<Vec3> sums(bins);
			std::vector<float> weights(bins, 0.0f);
			for (uint32_t i = 0; i < count; ++i) {
				if (distance[i] == FLT_MAX)
					continue;
				const auto bin = std::min(static_cast<uint32_t>(distance[i] / kChainBin), bins - 1);
				sums[bin] += triCentre[pieceTris[i]] * tris[pieceTris[i]].area;
				weights[bin] += tris[pieceTris[i]].area;
			}
			std::vector<Vec3> line;
			for (uint32_t b = 0; b < bins; ++b) {
				if (weights[b] > 0.0f)
					line.push_back(sums[b] / weights[b]);
			}
			if (line.size() < 2)
				return false;
			for (int pass = 0; pass < 2; ++pass) {
				auto smoothed = line;
				for (size_t i = 1; i + 1 < line.size(); ++i)
					smoothed[i] = line[i] * 0.5f + (line[i - 1] + line[i + 1]) * 0.25f;
				line = std::move(smoothed);
			}
			std::vector<float> along(line.size(), 0.0f);
			for (size_t i = 1; i < line.size(); ++i)
				along[i] = along[i - 1] + (line[i] - line[i - 1]).Length();
			const float length = along.back();
			// A chain hangs: its end lies below its root (a bun or a braid lying over the head does not swing).
			if (length < kMinChainLength || line.back().z > line.front().z - 0.5f * kMinChainLength)
				return false;

			const auto joints = std::clamp(static_cast<uint32_t>(std::ceil(length / kChainSegment)) + 1, 2u, Limits::kMaxChainJoints);
			o_chain = {};
			o_chain.joints.resize(joints);
			size_t at = 0;
			for (uint32_t j = 0; j < joints; ++j) {
				const float s = length * static_cast<float>(j) / static_cast<float>(joints - 1);
				while (at + 2 < line.size() && along[at + 1] < s)
					++at;
				const float span = along[at + 1] - along[at];
				o_chain.joints[j] = Vec3::Lerp(line[at], line[at + 1], span > 1e-6f ? std::clamp((s - along[at]) / span, 0.0f, 1.0f) : 0.0f);
			}
			// Joints lying on the head move with it; the chain needs some length past them to swing.
			uint32_t pinned = 1;
			while (pinned < joints && !Hangs(a_scalp, o_chain.joints[pinned]) && a_scalp.Height(o_chain.joints[pinned]) < 0.5f * kHangingHeight)
				++pinned;
			// So does what is not braid yet: hair drawn together from the width of the head.
			bool tooWide = false;
			{
				std::vector<double> spread(joints, 0.0), area(joints, 0.0);
				for (uint32_t t : pieceTris) {
					uint32_t nearest = 0;
					float best = FLT_MAX;
					for (uint32_t j = 0; j < joints; ++j)
						if (const float d = (triCentre[t] - o_chain.joints[j]).LengthSquared(); d < best) {
							best = d;
							nearest = j;
						}
					spread[nearest] += static_cast<double>(best) * tris[t].area;
					area[nearest] += tris[t].area;
				}
				std::vector<float> width(joints, 0.0f), lower;
				for (uint32_t j = 0; j < joints; ++j) {
					width[j] = area[j] > 0.0 ? static_cast<float>(std::sqrt(spread[j] / area[j])) : 0.0f;
					if (2 * j >= joints && area[j] > 0.0)
						lower.push_back(width[j]);
				}
				if (!lower.empty()) {
					std::nth_element(lower.begin(), lower.begin() + lower.size() / 2, lower.end());
					if (const float half = lower[lower.size() / 2]; !a_piece.forced && !a_piece.bundle && half > kLongCards) {
						// A braid is short lobes, tubes, or one sheet welded from end to end: several long cards
						// this wide are a lock of loose hair, and one closed body wider than a braid fills out a tail
						// of loose hair. Without any, it is the tail, and swings as one.
						const bool closed = 2 * std::ranges::count_if(pieceTris, [&](uint32_t t) { return tris[t].preserve; }) >= std::ssize(pieceTris);
						const auto fillsTail = [&] {
							PointGrid<Vec3> loose(kAdriftReach);
							for (uint32_t t = 0; t < tris.size(); ++t)
								if (tris[t].valid && !tris[t].preserve && worn[t] == Worn::Loose)
									loose.Insert(triCentre[t], triCentre[t]);
							return 2 * std::ranges::count_if(pieceTris, [&](uint32_t t) { return Near(loose, triCentre[t], kAdriftReach); }) >= std::ssize(pieceTris);
						};
						const size_t sheets = LongSheets(pieceTris).size();
						tooWide = closed ? half > kOneBraid && sheets == 1 && fillsTail() : half > kOneBraid || sheets > 1;
					}
					const float wide = std::max(kFlaredWidth, kFlaredTop * lower[lower.size() / 2]);
					while (pinned < joints && width[pinned] > wide && a_scalp.Height(o_chain.joints[pinned]) < kFlaredHeight)
						++pinned;
				}
			}
			if (!tooWide && static_cast<float>(joints - pinned) * length / static_cast<float>(joints - 1) < kMinChainLength)
				return false;
			o_chain.pinnedJoints = pinned;

			std::vector<float> offsets;
			offsets.reserve(count);
			for (uint32_t t : pieceTris) {
				float best = FLT_MAX;
				const Vec3& p = triCentre[t];
				for (uint32_t j = 0; j + 1 < joints; ++j) {
					const Vec3 a = o_chain.joints[j], d = o_chain.joints[j + 1] - a;
					const float s = std::clamp((p - a).Dot(d) / std::max(d.LengthSquared(), 1e-12f), 0.0f, 1.0f);
					best = std::min(best, (a + d * s - p).Length());
				}
				offsets.push_back(best);
			}
			std::nth_element(offsets.begin(), offsets.begin() + offsets.size() / 2, offsets.end());
			o_chain.radius = std::max(offsets[offsets.size() / 2], 0.25f);
			// A knot (a bun, a roll at the nape) is about as thick as it is long: it moves with the head.
			if (!a_piece.forced && !a_piece.bundle && (line.back() - line.front()).Length() < kKnotRatio * o_chain.radius)
				return false;
			// So does a knot whose loose ends make its line longer: thick, the line rolling over
			// instead of running down, and its hair spread as wide as it is tall.
			if (!a_piece.forced && !a_piece.bundle && o_chain.radius > kLongCards && (line.back() - line.front()).Length() < kKnotRoll * length &&
				line.front().z - line.back().z < kKnotDrop * o_chain.radius) {
				Vec3 centre;
				float area = 0.0f;
				for (uint32_t t : pieceTris) {
					centre += triCentre[t] * tris[t].area;
					area += tris[t].area;
				}
				centre = centre / std::max(area, 1e-12f);
				double xx = 0.0, yy = 0.0, zz = 0.0, xy = 0.0;
				for (uint32_t t : pieceTris) {
					const Vec3 d = triCentre[t] - centre;
					xx += static_cast<double>(tris[t].area) * d.x * d.x;
					yy += static_cast<double>(tris[t].area) * d.y * d.y;
					zz += static_cast<double>(tris[t].area) * d.z * d.z;
					xy += static_cast<double>(tris[t].area) * d.x * d.y;
				}
				const double widest = 0.5 * (xx + yy) + std::sqrt(0.25 * (xx - yy) * (xx - yy) + xy * xy);
				if (zz < kKnotTall * kKnotTall * widest) {
					o_chainless = Chainless::Knot;
					return false;
				}
			}
			if (tooWide) {
				// Close to the head, or short and thick, it is a bun or a braid lying on it, and stays with it.
				std::vector<float> heights;
				for (uint32_t t : pieceTris)
					if (triCentre[t].z < 0.5f * (line.front().z + line.back().z))
						heights.push_back(triHeight[t]);
				const bool bun = (line.back() - line.front()).Length() <= kKnotExtent && o_chain.radius > kLongCards;
				if (!heights.empty() && !bun) {
					std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
					if (heights[heights.size() / 2] >= kHangsClear)
						o_chainless = Chainless::Loose;
				}
				return false;
			}
			o_chain.parentBone = DominantBone(rootTri);
			o_chain.triangles = count;
			return true;
		}

		float Generator::ChainPosition(const ChainCurve& a_chain, const Vec3& a_p, float& o_length, float& o_pinned) const
		{
			const auto& chain = a_chain;
			float best = FLT_MAX, at = 0.0f;
			o_length = 0.0f;
			o_pinned = 0.0f;
			for (uint32_t j = 0; j + 1 < chain.joints.size(); ++j) {
				const Vec3 d = chain.joints[j + 1] - chain.joints[j];
				const float length = d.Length();
				const float s = std::clamp((a_p - chain.joints[j]).Dot(d) / std::max(length * length, 1e-12f), 0.0f, 1.0f);
				if (const float distance = (chain.joints[j] + d * s - a_p).LengthSquared(); distance < best) {
					best = distance;
					at = o_length + s * length;
				}
				o_length += length;
				if (j + 1 < chain.pinnedJoints)
					o_pinned = o_length;
			}
			return at;
		}

		void Generator::ChainSkin(uint32_t a_chain, const Vec3& a_p, std::array<uint16_t, 4>& o_bones, std::array<float, 4>& o_weights) const
		{
			// The nearest segment's two joints, blended along it, so the cards bend smoothly at each joint.
			const auto& chain = chains[a_chain];
			float best = FLT_MAX, f = 0.0f;
			uint32_t k = 0;
			for (uint32_t j = 0; j + 1 < chain.joints.size(); ++j) {
				const Vec3 a = chain.joints[j], d = chain.joints[j + 1] - a;
				const float s = std::clamp((a_p - a).Dot(d) / std::max(d.LengthSquared(), 1e-12f), 0.0f, 1.0f);
				const float distance = (a + d * s - a_p).LengthSquared();
				if (distance < best) {
					best = distance;
					k = j;
					f = s;
				}
			}
			const auto first = static_cast<uint16_t>(chain.firstBone + k);
			o_bones = { first, static_cast<uint16_t>(first + 1), 0, 0 };
			o_weights = { 1.0f - f, f, 0.0f, 0.0f };
			if (f > 0.5f) {
				std::swap(o_bones[0], o_bones[1]);
				std::swap(o_weights[0], o_weights[1]);
			}
		}

		void Generator::SeamSkin(const ChainCurve& a_chain, uint32_t a_vertex, float a_chainShare, std::array<uint16_t, 4>& io_bones, std::array<float, 4>& io_weights) const
		{
			// A pinned joint is the parent bone as it is, so the vertex's own skin may stand in for
			// it, and near the seam with cards on the head the chain gives way to it: the cards on
			// both sides of the seam then move as one, however far from its root joint the seam lies
			// and however many bones the mesh skins its hair to.
			const uint32_t pinnedEnd = a_chain.firstBone + a_chain.pinnedJoints;
			std::array<std::pair<uint16_t, float>, 8> mixed{};
			size_t count = 0;
			const auto add = [&](uint16_t a_bone, float a_weight) {
				if (!(a_weight > 0.0f))
					return;
				for (size_t k = 0; k < count; ++k) {
					if (mixed[k].first == a_bone) {
						mixed[k].second += a_weight;
						return;
					}
				}
				mixed[count++] = { a_bone, a_weight };
			};
			const float chainShare = std::clamp(a_chainShare, 0.0f, 1.0f);
			float headWeight = 1.0f - chainShare;
			for (int k = 0; k < 4; ++k) {
				if (io_bones[k] >= a_chain.firstBone && io_bones[k] < pinnedEnd)
					headWeight += io_weights[k] * chainShare;
				else
					add(io_bones[k], io_weights[k] * chainShare);
			}
			if (!(headWeight > 0.0f))
				return;
			const bool skinned = mesh.boneIndices.size() == mesh.positions.size() && mesh.boneWeights.size() == mesh.positions.size();
			float meshTotal = 0.0f;
			if (skinned)
				for (int k = 0; k < 4; ++k)
					meshTotal += std::max(mesh.boneWeights[a_vertex][k], 0.0f);
			if (meshTotal > 0.0f) {
				for (int k = 0; k < 4; ++k)
					add(mesh.boneIndices[a_vertex][k], std::max(mesh.boneWeights[a_vertex][k], 0.0f) * headWeight / meshTotal);
			} else {
				add(skinned ? static_cast<uint16_t>(std::max(a_chain.parentBone, 0)) : 0, headWeight);
			}
			std::sort(mixed.begin(), mixed.begin() + count, [](const auto& a, const auto& b) { return a.second > b.second; });
			count = std::min<size_t>(count, 4);
			float total = 0.0f;
			for (size_t k = 0; k < count; ++k)
				total += mixed[k].second;
			for (size_t k = 0; k < 4; ++k) {
				io_bones[k] = k < count ? mixed[k].first : 0;
				io_weights[k] = k < count ? mixed[k].second / total : 0.0f;
			}
		}

		void Generator::BindToWoven(const Scalp& a_scalp, std::vector<uint32_t>& io_floating, bool a_short)
		{
			if (woven.empty())
				return;
			struct Sample
			{
				Vec3 p;
				uint32_t piece;
				bool onHead;
			};
			// Woven hair on the head: lying on it, or where a chain leaves it (up to a segment past its pinned joints).
			const auto atHead = [&](uint32_t a_piece, const Vec3& a_p, bool a_hangs) {
				const int32_t line = woven[a_piece].line;
				if (!a_hangs || line < 0)
					return !a_hangs;
				float length = 0.0f, pinned = 0.0f;
				return ChainPosition(lines[line], a_p, length, pinned) <= pinned + kChainSegment;
			};
			PointGrid<Sample> grid(kGatherReach);
			const auto insert = [&](uint32_t a_piece, uint32_t a_tri) {
				const bool onHead = atHead(a_piece, triCentre[a_tri], triHangs[a_tri]);
				grid.Insert(triCentre[a_tri], { triCentre[a_tri], a_piece, onHead });
				for (uint32_t v : tris[a_tri].v)
					grid.Insert(Position(v), { Position(v), a_piece, onHead });
			};
			for (uint32_t i = 0; i < woven.size(); ++i) {
				if (woven[i].gathered)
					continue;
				for (uint32_t t : woven[i].tris)
					insert(i, t);
				for (uint32_t t : woven[i].chosenAway)
					insert(i, t);
			}
			const auto nearest = [&](const Vec3& a_p, bool a_onHead) {
				int32_t piece = -1;
				float best = kGatherReach * kGatherReach;
				grid.Query(a_p, kGatherReach, [&](const Sample& a_s) {
					const float d = (a_s.p - a_p).LengthSquared();
					if ((!a_onHead || a_s.onHead) && d <= best) {
						best = d;
						piece = static_cast<int32_t>(a_s.piece);
					}
				});
				return piece;
			};

			// Inside a hanging braid: within its thickness (and a little) of its centre line.
			const auto insideChain = [&](const ChainCurve& a_line, const Vec3& a_p) {
				const auto& joints = a_line.joints;
				float best = FLT_MAX;
				for (uint32_t j = 0; j + 1 < joints.size(); ++j) {
					const Vec3 d = joints[j + 1] - joints[j];
					const float s = std::clamp((a_p - joints[j]).Dot(d) / std::max(d.LengthSquared(), 1e-12f), 0.0f, 1.0f);
					best = std::min(best, (joints[j] + d * s - a_p).LengthSquared());
				}
				return std::sqrt(best) <= 1.5f * a_line.radius + 0.5f;
			};
			const auto staysOnHead = [&](const CardGuide& a_guide) {
				return std::ranges::none_of(a_guide.path, [&](const PathSample& a_s) { return Hangs(a_scalp, a_s.position); });
			};

			// Hair ending at a piece chosen by hand as cards or a chain, on the head or inside the
			// chain, is gathered into it: pulled tight, it stays cards. So is hair starting there that
			// stays on the head: on a tight cap the cards run either way, into the tie or out from it.
			// What is held by the braids and ties found is already known (StudyStyle).
			for (uint32_t g = 0; g < guides.size(); ++g) {
				auto& guide = guides[g];
				if (a_short || guide.kind != GuideKind::Rooted || ChosenAsStrands(g))
					continue;
				const Vec3 tip = guide.path.back().position;
				const int32_t piece = nearest(tip, false);
				bool gathered = piece >= 0 && woven[piece].forced && (nearest(tip, true) >= 0 || (woven[piece].line >= 0 && insideChain(lines[woven[piece].line], tip)));
				// The first sample may be a root added on the scalp below where the card starts.
				const Vec3 start = guide.path[std::min<size_t>(1, guide.path.size() - 1)].position;
				const auto atForced = [&](const Vec3& a_p) {
					const int32_t at = nearest(a_p, true);
					return at >= 0 && woven[at].forced;
				};
				gathered = gathered || ((atForced(start) || atForced(guide.path[0].position)) && staysOnHead(guide));
				if (gathered)
					guide.kind = GuideKind::Gathered;
			}

			// Hair starting at woven hair grows from it (a braid's tuft below its end, a tail below a
			// tie), unless it runs back onto the head: then it is the hair gathered into it.
			std::vector<uint32_t> left;
			std::unordered_map<uint64_t, int32_t> tieOf;  // by piece and joint
			for (uint32_t g : io_floating) {
				auto& guide = guides[g];
				const Vec3 start = guide.path[0].position;
				const int32_t piece = nearest(start, false);
				if (piece < 0 || (!a_short && guide.path.back().s < kMinTail)) {
					left.push_back(g);
					continue;
				}
				const float tipHeight = a_scalp.Height(guide.path.back().position);
				if (tipHeight < kAttachHeight || tipHeight < a_scalp.Height(start) - 0.5f) {
					if (ChosenAsStrands(g) || !woven[piece].forced)
						left.push_back(g);  // binds as any other floating guide
					else
						guide.kind = GuideKind::Gathered;
					continue;
				}
				const int32_t chain = woven[piece].chain;
				if (const int32_t line = woven[piece].line; line >= 0) {
					// Only the hair below a braid's end grows from it; a stray piece beside it binds as any other.
					float length = 0.0f, pinned = 0.0f;
					if (ChainPosition(lines[line], start, length, pinned) < kTuftStart * length) {
						left.push_back(g);
						continue;
					}
				}
				uint32_t joint = 0;
				if (chain >= 0) {
					std::array<uint16_t, 4> bones{};
					std::array<float, 4> weights{};
					ChainSkin(static_cast<uint32_t>(chain), start, bones, weights);
					joint = bones[0];
				}
				const uint64_t key = (static_cast<uint64_t>(piece) << 32) | joint;
				const auto [it, inserted] = tieOf.try_emplace(key, static_cast<int32_t>(ties.size()));
				if (inserted) {
					ties.emplace_back();
					ties.back().chain = chain;
				}
				auto& tie = ties[it->second];
				tie.centre += start;  // a sum until every tail is in
				++tie.tails;
				guide.kind = GuideKind::Tied;
				guide.tie = it->second;
				guide.ancestor = static_cast<int32_t>(g);
			}
			for (const auto& [key, index] : tieOf) {
				auto& tie = ties[index];
				tie.centre = tie.centre / static_cast<float>(tie.tails);
			}
			for (const auto& guide : guides) {
				if (guide.kind == GuideKind::Tied && guide.tie >= 0)
					ties[guide.tie].radius = std::max(ties[guide.tie].radius, (guide.path[0].position - ties[guide.tie].centre).Length());
			}
			io_floating = std::move(left);
		}

		void Generator::FindTies(const Scalp& a_scalp)
		{
			for (const Gather& gather : gathers) {
				Tie tie;
				tie.centre = gather.centre;
				tie.gathered = gather.arriving;
				const auto index = static_cast<int32_t>(ties.size());
				for (uint32_t g = 0; g < guides.size(); ++g) {
					auto& guide = guides[g];
					if (guide.kind != GuideKind::Free)
						continue;
					const Vec3 start = guide.path.front().position, tip = guide.path.back().position;
					const float fromStart = (start - gather.centre).Length(), fromTip = (tip - gather.centre).Length();
					const bool byTip = fromTip < fromStart;
					// From the tie, or fanning out from it a little way off, where its cards start.
					const Vec3 off = (byTip ? tip : start) - gather.centre;
					const Vec3 away = byTip ? (guide.path[guide.path.size() - std::min<size_t>(guide.path.size(), 4)].position - tip) : InitialTangent(guide);
					if (off.Length() > (off.Dot(away) > 0.0f ? kFanRadius : kLeaveRadius))
						continue;
					const Vec3 end = byTip ? start : tip;
					// Hair leaving the head from here, or falling back over it; hair from elsewhere
					// that only ends here is loose hair passing over the tie.
					if (byTip && a_scalp.Height(end) < a_scalp.Height(tip) + 1.0f)
						continue;
					float highest = 0.0f;
					for (const auto& sample : guide.path)
						highest = std::max(highest, a_scalp.Height(sample.position));
					if (highest < kTailHeight)
						continue;
					if (byTip) {
						std::ranges::reverse(guide.path);
						Recompute(guide.path);
					}
					guide.kind = GuideKind::Tied;
					guide.tie = index;
					guide.ancestor = static_cast<int32_t>(g);
					++tie.tails;
					tie.radius = std::max(tie.radius, std::min(fromStart, fromTip));
				}
				// A knot no loose hair leaves is no tie: a bun is all cards.
				if (tie.tails == 0)
					continue;
				ties.push_back(tie);
			}
		}

		bool Generator::ChosenAsStrands(uint32_t a_guide) const
		{
			if (a_guide >= ownPaths.size() || ownPaths[a_guide].empty())
				return false;
			size_t chosen = 0;
			for (const auto& sample : ownPaths[a_guide])
				chosen += sample.tri < choice.size() && choice[sample.tri] == RegionChoice::Strands;
			return 2 * chosen > ownPaths[a_guide].size();
		}

		void Generator::LabelTriangles(Result& o_result)
		{
			const auto triCount = static_cast<uint32_t>(tris.size());
			regionOf.assign(triCount, Region::Strands);
			chainOf.assign(triCount, -1);
			std::vector<bool> labelled(triCount, false);
			for (uint32_t t = 0; t < triCount; ++t) {
				if (tris[t].preserve) {
					regionOf[t] = Region::Cards;
					labelled[t] = true;
				}
			}
			for (const auto& piece : woven) {
				for (uint32_t t : piece.tris) {
					regionOf[t] = piece.region;
					chainOf[t] = piece.chain;
					labelled[t] = true;
				}
			}

			// Converted triangles go with the card guide nearest them on their sheet: hair gathered
			// into a tie or a braid stays cards, and so does hair too far from the head to grow from it.
			struct GuideSample
			{
				Vec3 p;
				uint32_t guide;
				int32_t component;
			};
			PointGrid<GuideSample> grid(spacing);
			for (uint32_t g = 0; g < ownPaths.size(); ++g)
				for (const auto& sample : ownPaths[g])
					grid.Insert(sample.position, { sample.position, g, tris[sample.tri].component });
			const float reach = 2.0f * spacing;
			PointGrid<Vec3> growing(kAdriftReach);
			std::vector<uint32_t> adrift;
			for (uint32_t t = 0; t < triCount; ++t) {
				if (labelled[t] || !tris[t].valid)
					continue;
				float best = reach * reach;
				int32_t guide = -1;
				grid.Query(triCentre[t], reach, [&](const GuideSample& a_s) {
					const float d = (a_s.p - triCentre[t]).LengthSquared();
					if (a_s.component == tris[t].component && d <= best) {
						best = d;
						guide = static_cast<int32_t>(a_s.guide);
					}
				});
				const GuideKind kind = guide >= 0 ? guides[guide].kind : GuideKind::Free;
				regionOf[t] = kind == GuideKind::Gathered || kind == GuideKind::Dropped ? Region::Cards : Region::Strands;
				labelled[t] = true;
				if (kind == GuideKind::Dropped && worn[t] == Worn::Loose && triHangs[t])
					adrift.push_back(t);
				else if (regionOf[t] == Region::Strands)
					growing.Insert(triCentre[t], triCentre[t]);
			}
			// Loose hair hanging among hair that grows would stay behind as cards when that swings: the
			// strands stand for it too. So they do for a closed body filling out a tail.
			for (uint32_t t = 0; t < triCount; ++t)
				if (tris[t].preserve && !tris[t].ornament && worn[t] == Worn::Loose && triHangs[t] && regionOf[t] == Region::Cards && choice[t] == RegionChoice::Auto)
					adrift.push_back(t);
			for (const auto& body : Connected(adrift)) {
				const auto among = std::ranges::count_if(body, [&](uint32_t t) { return Near(growing, triCentre[t], kAdriftReach); });
				if (2 * among >= std::ssize(body))
					for (uint32_t t : body)
						regionOf[t] = Region::Strands;
			}

			// Triangles the conversion skipped: a copy on the same vertices, or the back face of a
			// kept sheet, goes with that; any other with the nearest labelled triangle.
			std::unordered_map<uint64_t, uint32_t> byPosition;
			for (uint32_t t = 0; t < triCount; ++t)
				if (labelled[t] && tris[t].positionKey != 0)
					byPosition.try_emplace(tris[t].positionKey, t);
			PointGrid<uint32_t> labelledGrid(kContactRadius);
			for (uint32_t t = 0; t < triCount; ++t)
				if (labelled[t])
					labelledGrid.Insert(triCentre[t], t);
			for (uint32_t t = 0; t < triCount; ++t) {
				if (labelled[t])
					continue;
				int32_t from = -1;
				if (tris[t].sameAs >= 0 && labelled[tris[t].sameAs])
					from = tris[t].sameAs;
				else if (const auto it = byPosition.find(tris[t].positionKey); tris[t].positionKey != 0 && it != byPosition.end())
					from = static_cast<int32_t>(it->second);
				else {
					float best = 4.0f * kContactRadius * kContactRadius;
					labelledGrid.Query(triCentre[t], 2.0f * kContactRadius, [&](const uint32_t& a_q) {
						const float d = (triCentre[a_q] - triCentre[t]).LengthSquared();
						if (d <= best) {
							best = d;
							from = static_cast<int32_t>(a_q);
						}
					});
				}
				if (from >= 0) {
					regionOf[t] = regionOf[from];
					chainOf[t] = chainOf[from];
				}
			}

			// A region chosen by hand is the region reported. Cards and Chain choices are woven pieces
			// already (a Chain choice that does not hang stays plain cards); a Strands choice wins over
			// the card guide nearest it, even one dropped for starting far from the scalp, whose
			// triangles then show neither cards nor strands.
			for (uint32_t t = 0; t < triCount; ++t) {
				if (t < choice.size() && choice[t] == RegionChoice::Strands) {
					regionOf[t] = Region::Strands;
					chainOf[t] = -1;
				}
			}

			o_result.triangleRegions = regionOf;
			for (uint32_t t = 0; t < triCount; ++t) {
				o_result.stats.cardTriangles += regionOf[t] == Region::Cards;
				o_result.stats.chainTriangles += regionOf[t] == Region::Chain;
			}
			for (auto& chain : chains)
				chain.triangles = 0;
			for (uint32_t t = 0; t < triCount; ++t)
				if (chainOf[t] >= 0)
					++chains[chainOf[t]].triangles;
		}

		void Generator::BuildCards(Result& o_result) const
		{
			const bool skinned = mesh.boneIndices.size() == mesh.positions.size() && mesh.boneWeights.size() == mesh.positions.size();
			const bool haveFrame = mesh.tangents.size() == mesh.positions.size() && mesh.bitangents.size() == mesh.positions.size();
			const bool haveNormals = mesh.normals.size() == mesh.positions.size();

			// The seal. Where strands grow out of kept cards (a ponytail's tail below its tie, the tuft
			// below a braid's end, hair painted as strands below hair painted as cards), the strands
			// start as a sparse fringe of roots at the cards' edge, and the hair seems to break off
			// there. The first kSealLength of their own cards is drawn as cards too, riding with the
			// cards it touches: the painted hair runs on over the strands' roots and they emerge from
			// under it.
			struct Seal
			{
				uint32_t tri;
				int32_t chain;  // the chain of the kept cards it touches; -1: on the head
				Vec3 flow;      // root to tip
				float start;    // the seam, along the flow
			};
			std::vector<Seal> seals;
			std::vector<uint8_t> sealed(tris.size(), 0);
			if (!settings.carryCards) {
				PointGrid<std::pair<Vec3, int32_t>> keptAt(kContactRadius);
				for (uint32_t t = 0; t < tris.size(); ++t) {
					if (regionOf[t] == Region::Strands)
						continue;
					const int32_t chain = regionOf[t] == Region::Chain ? chainOf[t] : -1;
					for (uint32_t i : tris[t].v)
						keptAt.Insert(Position(i), { Position(i), chain });
				}
				// Only hair long enough for the seal to be its root: short wisps along a braid would
				// turn back into cards almost whole.
				PointGrid<Vec3> tiedStarts(spacing);
				for (const auto& guide : guides)
					if (guide.kind == GuideKind::Tied && guide.path.size() >= 2 && guide.path.back().s >= kSealedHair)
						tiedStarts.Insert(guide.path[0].position, guide.path[0].position);
				for (uint32_t t = 0; t < tris.size(); ++t) {
					if (regionOf[t] != Region::Strands)
						continue;
					const auto& tri = tris[t];
					Vec3 flow = tri.flow;
					if (flow.LengthSquared() < 1e-6f && tri.sameAs >= 0)
						flow = tris[tri.sameAs].flow;  // a back face: its front's
					if (flow.LengthSquared() < 1e-6f)
						continue;
					flow.Normalize();
					// It touches kept cards, close to where tied hair starts; the seal runs from there,
					// so a strip lying alongside the cards keeps only its part by the strands' roots.
					int32_t chain = -2;
					float start = FLT_MAX, rootEnd = FLT_MAX, tipEnd = -FLT_MAX;
					for (uint32_t i : tri.v) {
						const Vec3 p = Position(i);
						rootEnd = std::min(rootEnd, p.Dot(flow));
						tipEnd = std::max(tipEnd, p.Dot(flow));
						keptAt.Query(p, kContactRadius, [&](const std::pair<Vec3, int32_t>& a_k) {
							if ((a_k.first - p).LengthSquared() <= kContactRadius * kContactRadius)
								chain = std::max(chain, a_k.second);
						});
						tiedStarts.Query(p, spacing, [&](const Vec3& a_q) {
							if ((a_q - p).LengthSquared() <= spacing * spacing)
								start = std::min(start, a_q.Dot(flow));
						});
					}
					if (chain < -1 || start == FLT_MAX || rootEnd > start + kSealLength || tipEnd < start - kContactRadius)
						continue;
					seals.push_back({ t, chain, flow, start });
					sealed[t] = 1;
				}
				// A sheet the seal would cover much of is hair lying over the cards (wisps along a
				// braid), not hair growing out of them: it stays strands only.
				std::unordered_map<int32_t, std::pair<float, float>> shares;  // per sheet: its area, the area sealed
				const auto sheetOf = [&](uint32_t a_t) { return tris[a_t].component >= 0 || tris[a_t].sameAs < 0 ? tris[a_t].component : tris[tris[a_t].sameAs].component; };
				for (uint32_t t = 0; t < tris.size(); ++t)
					if (regionOf[t] == Region::Strands)
						shares[sheetOf(t)].first += tris[t].area;
				for (const auto& seal : seals) {
					float lo = FLT_MAX, hi = -FLT_MAX;
					for (uint32_t i : tris[seal.tri].v) {
						lo = std::min(lo, Position(i).Dot(seal.flow));
						hi = std::max(hi, Position(i).Dot(seal.flow));
					}
					const float kept = std::min(hi, seal.start + kSealLength) - std::max(lo, seal.start - kContactRadius);
					shares[sheetOf(seal.tri)].second += tris[seal.tri].area * (hi > lo ? std::clamp(kept / (hi - lo), 0.0f, 1.0f) : 1.0f);
				}
				std::erase_if(seals, [&](const Seal& a_seal) {
					const auto& [area, covered] = shares[sheetOf(a_seal.tri)];
					const bool drop = covered > kMaxSealShare * area;
					sealed[a_seal.tri] = drop ? 0 : 1;
					return drop;
				});
			}

			// Where held hair and loose hair part within one sheet on the head, the sheet is cut along its
			// triangles, and scalp would show in the notches: the loose side's first row is drawn as
			// cards too, under its strands. (None of it hangs, so none of it is seen to stay behind.)
			std::vector<uint32_t> hems;
			if (!settings.carryCards) {
				std::vector<uint8_t> held(mesh.positions.size(), 0);
				for (uint32_t t = 0; t < tris.size(); ++t)
					if (regionOf[t] == Region::Cards && !tris[t].preserve && triHeight[t] < kHangingHeight)
						for (uint32_t i : tris[t].v)
							held[positionId[i]] = 1;
				for (uint32_t t = 0; t < tris.size(); ++t) {
					if (regionOf[t] != Region::Strands || sealed[t] || triHangs[t] || triHeight[t] >= kHangingHeight || std::ranges::none_of(tris[t].v, [&](uint32_t i) { return i < held.size() && held[positionId[i]]; }))
						continue;
					hems.push_back(t);
					sealed[t] = 1;
				}
			}

			// Without the mesh's own tangent frame, the texture's U and V directions on the surface.
			std::vector<Vec3> alongU, alongV, normals;
			if (!haveFrame || !haveNormals) {
				alongU.assign(mesh.positions.size(), kZero);
				alongV.assign(mesh.positions.size(), kZero);
				normals.assign(mesh.positions.size(), kZero);
				for (uint32_t t = 0; t < tris.size(); ++t) {
					if (regionOf[t] == Region::Strands && !sealed[t] && !settings.carryCards)
						continue;
					const auto& v = tris[t].v;
					const Vec3 a = Position(v[0]), b = Position(v[1]), c = Position(v[2]);
					const Vec3 e1 = b - a, e2 = c - a;
					const Vec3 n = e1.Cross(e2);
					const float du1 = mesh.uvs[v[1]].x - mesh.uvs[v[0]].x, dv1 = mesh.uvs[v[1]].y - mesh.uvs[v[0]].y;
					const float du2 = mesh.uvs[v[2]].x - mesh.uvs[v[0]].x, dv2 = mesh.uvs[v[2]].y - mesh.uvs[v[0]].y;
					const float det = du1 * dv2 - du2 * dv1;
					for (uint32_t i : v) {
						normals[i] += n;
						if (std::abs(det) > 1e-10f) {
							alongU[i] += (e1 * dv2 - e2 * dv1) / det * (0.5f * n.Length());
							alongV[i] += (e2 * du1 - e1 * du2) / det * (0.5f * n.Length());
						}
					}
				}
			}

			// Where a chain's cards meet cards kept on the head (a braid leaving a French braid or a
			// cap): the welded vertices both use. The chain's skin gives way to the mesh's own over a
			// segment's length from there, so the seam never opens.
			struct SeamPoint
			{
				Vec3 p;
				int32_t chain;
			};
			PointGrid<SeamPoint> seams(kSeamBlend);
			{
				std::vector<uint8_t> onCards;
				std::unordered_map<uint32_t, std::vector<int32_t>> chainsAt;
				for (uint32_t t = 0; t < tris.size(); ++t) {
					for (uint32_t w : tris[t].w) {
						if (regionOf[t] == Region::Cards) {
							if (w >= onCards.size())
								onCards.resize(w + 1, 0);
							onCards[w] = 1;
						} else if (regionOf[t] == Region::Chain && chainOf[t] >= 0) {
							auto& at = chainsAt[w];
							if (std::ranges::find(at, chainOf[t]) == at.end())
								at.push_back(chainOf[t]);
						}
					}
				}
				std::unordered_map<uint32_t, Vec3> weldedAt;
				for (uint32_t t = 0; t < tris.size(); ++t)
					for (int k = 0; k < 3; ++k)
						weldedAt.try_emplace(tris[t].w[k], Position(tris[t].v[k]));
				for (const auto& [w, at] : chainsAt) {
					if (w < onCards.size() && onCards[w])
						for (int32_t chain : at)
							seams.Insert(weldedAt[w], { weldedAt[w], chain });
				}
			}
			// Cards labelled with a chain but lying far off its line (a branch of the piece the centre
			// line does not follow) would swing on a long lever round their joint: they stay with the head too.
			const auto chainShare = [&](int32_t a_chain, const Vec3& a_p) {
				float nearest = kSeamBlend;
				seams.Query(a_p, kSeamBlend, [&](const SeamPoint& a_s) {
					if (a_s.chain == a_chain)
						nearest = std::min(nearest, (a_s.p - a_p).Length());
				});
				const auto& joints = chains[a_chain].joints;
				float offAxis = FLT_MAX;
				for (size_t j = 0; j + 1 < joints.size(); ++j) {
					const Vec3 d = joints[j + 1] - joints[j];
					const float s = std::clamp((a_p - joints[j]).Dot(d) / std::max(d.LengthSquared(), 1e-12f), 0.0f, 1.0f);
					offAxis = std::min(offAxis, (joints[j] + d * s - a_p).Length());
				}
				const float reach = std::max(kOffAxisRadii * chains[a_chain].radius, kMinOffAxis);
				return Smoothstep(nearest / kSeamBlend) * (1.0f - Smoothstep((offAxis - reach) / kSeamBlend));
			};

			// Mesh vertex a_i, or a_f of the way from it to a_j, skinned to a_chain (-1: the mesh's own skin).
			const auto makeVertex = [&](uint32_t a_i, uint32_t a_j, float a_f, int32_t a_chain) {
				const auto frame = [&](uint32_t a_v, Vec3& o_normal, Vec3& o_tangent, Vec3& o_bitangent) {
					o_normal = haveNormals ? mesh.normals[a_v] : normals[a_v].Normalized();
					if (haveFrame) {
						o_tangent = mesh.tangents[a_v];
						o_bitangent = mesh.bitangents[a_v];
					} else {
						o_tangent = (alongU[a_v] - o_normal * alongU[a_v].Dot(o_normal)).Normalized();
						o_bitangent = (alongV[a_v] - o_normal * alongV[a_v].Dot(o_normal)).Normalized();
					}
				};
				CardVertex vertex;
				frame(a_i, vertex.normal, vertex.tangent, vertex.bitangent);
				vertex.position = Position(a_i);
				vertex.uv = mesh.uvs[a_i];
				if (mesh.colours.size() == mesh.positions.size())
					vertex.colour = mesh.colours[a_f > 0.5f ? a_j : a_i];
				if (a_f > 0.0f) {
					CardVertex other;
					frame(a_j, other.normal, other.tangent, other.bitangent);
					vertex.position = Vec3::Lerp(vertex.position, Position(a_j), a_f);
					vertex.uv = mesh.uvs[a_i] + (mesh.uvs[a_j] - mesh.uvs[a_i]) * a_f;
					vertex.normal = Vec3::Lerp(vertex.normal, other.normal, a_f).Normalized();
					vertex.tangent = Vec3::Lerp(vertex.tangent, other.tangent, a_f).Normalized();
					vertex.bitangent = Vec3::Lerp(vertex.bitangent, other.bitangent, a_f).Normalized();
				}
				const uint32_t source = a_f > 0.5f ? a_j : a_i;  // skinned as the nearer end
				vertex.source = source;
				if (a_chain >= 0) {
					ChainSkin(static_cast<uint32_t>(a_chain), vertex.position, vertex.bones, vertex.weights);
					SeamSkin(chains[a_chain], source, chainShare(a_chain, vertex.position), vertex.bones, vertex.weights);
				} else if (skinned) {
					vertex.bones = mesh.boneIndices[source];
					vertex.weights = mesh.boneWeights[source];
				} else {
					vertex.weights[0] = 1.0f;
				}
				return vertex;
			};
			std::unordered_map<uint64_t, uint32_t> remap;
			const auto index = [&](uint32_t a_i, int32_t a_chain) {
				const uint64_t key = (static_cast<uint64_t>(a_i) << 8) | static_cast<uint64_t>(a_chain + 1);
				const auto [it, inserted] = remap.try_emplace(key, static_cast<uint32_t>(o_result.cardVertices.size()));
				if (inserted)
					o_result.cardVertices.push_back(makeVertex(a_i, a_i, 0.0f, a_chain));
				return it->second;
			};
			const auto inMesh = [&](const std::array<uint32_t, 3>& a_v) {
				return a_v[0] < mesh.positions.size() && a_v[1] < mesh.positions.size() && a_v[2] < mesh.positions.size();
			};
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if ((regionOf[t] == Region::Strands && !settings.carryCards) || !inMesh(tris[t].v))
					continue;
				const int32_t chain = regionOf[t] == Region::Chain && !settings.carryCards ? chainOf[t] : -1;
				for (uint32_t i : tris[t].v)
					o_result.cardIndices.push_back(index(i, chain));
			}

			for (uint32_t t : hems)
				if (inMesh(tris[t].v))
					for (uint32_t i : tris[t].v)
						o_result.cardIndices.push_back(index(i, -1));

			// The seals: each triangle cut to its band, from just before the strands' roots to
			// kSealLength past them along its flow (two parallel cuts, so every new vertex lies on an
			// edge of the triangle, shared with the triangle across that edge).
			std::unordered_map<uint64_t, uint32_t> cuts;
			for (const auto& seal : seals) {
				const auto& v = tris[seal.tri].v;
				if (!inMesh(v))
					continue;
				const float levels[2] = { seal.start - kContactRadius, seal.start + kSealLength };
				std::array<float, 3> along{};
				for (int k = 0; k < 3; ++k)
					along[k] = Position(v[k]).Dot(seal.flow);
				std::array<uint32_t, 7> polygon{};
				size_t corners = 0;
				for (int k = 0; k < 3; ++k) {
					const int n = (k + 1) % 3;
					if (along[k] >= levels[0] && along[k] <= levels[1])
						polygon[corners++] = index(v[k], seal.chain);
					// Where the edge crosses the band's ends, in order along it.
					std::array<std::pair<float, int>, 2> crossings{};
					size_t count = 0;
					for (int level = 0; level < 2; ++level)
						if ((along[k] < levels[level]) != (along[n] < levels[level]))
							crossings[count++] = { (levels[level] - along[k]) / (along[n] - along[k]), level };
					if (count == 2 && crossings[1].first < crossings[0].first)
						std::swap(crossings[0], crossings[1]);
					for (size_t c = 0; c < count; ++c) {
						// Cut from the edge's lower vertex index, so both its triangles cut it alike.
						const bool forward = v[k] < v[n];
						const uint32_t a = forward ? v[k] : v[n], b = forward ? v[n] : v[k];
						const float f = std::clamp(forward ? crossings[c].first : 1.0f - crossings[c].first, 0.0f, 1.0f);
						const uint64_t key = ((((static_cast<uint64_t>(a) << 32) | b) << 6) | (static_cast<uint64_t>(crossings[c].second) << 5)) ^ static_cast<uint64_t>(seal.chain + 1);
						const auto [it, inserted] = cuts.try_emplace(key, static_cast<uint32_t>(o_result.cardVertices.size()));
						if (inserted)
							o_result.cardVertices.push_back(makeVertex(a, b, f, seal.chain));
						polygon[corners++] = it->second;
					}
				}
				for (size_t k = 1; k + 1 < corners; ++k) {
					o_result.cardIndices.push_back(polygon[0]);
					o_result.cardIndices.push_back(polygon[k]);
					o_result.cardIndices.push_back(polygon[k + 1]);
				}
			}
		}

		Vec3 Generator::LiftNormal(uint32_t a_tri, const Vec3& a_pos) const
		{
			// Always away from the head, whichever way the card's winding faces.
			Vec3 n = tris[a_tri].normal;
			if (n.Dot(a_pos - headCentre) < 0.0f)
				n = -n;
			return n;
		}

		PointAttributes Generator::Attributes(uint32_t a_tri, const Vec3& a_pos) const
		{
			const auto& tri = tris[a_tri];
			const Vec3 bary = ClampBarycentric(Barycentric(a_pos, Position(tri.v[0]), Position(tri.v[1]), Position(tri.v[2])));
			const float weights[3] = { bary.x, bary.y, bary.z };

			PointAttributes out;
			Vec3 normal;
			std::array<std::pair<uint16_t, float>, 12> influences{};
			size_t influenceCount = 0;
			const bool skinned = mesh.boneIndices.size() == mesh.positions.size() && mesh.boneWeights.size() == mesh.positions.size();
			for (int i = 0; i < 3; ++i) {
				const uint32_t v = tri.v[i];
				normal += shadingNormal[v] * weights[i];
				out.uv += mesh.uvs[v] * weights[i];
				if (!skinned)
					continue;
				for (int j = 0; j < 4; ++j) {
					const float w = mesh.boneWeights[v][j] * weights[i];
					if (!(w > 0.0f))
						continue;
					const uint16_t bone = mesh.boneIndices[v][j];
					auto it = std::find_if(influences.begin(), influences.begin() + influenceCount, [&](const auto& e) { return e.first == bone; });
					if (it != influences.begin() + influenceCount)
						it->second += w;
					else
						influences[influenceCount++] = { bone, w };
				}
			}
			if (normal.Dot(a_pos - headCentre) < 0.0f && tri.normal.Dot(normal) < 0.0f)
				normal = -normal;  // back side of a double-sided card: shade the outside
			normal.Normalize();
			out.normal = normal;

			// The four strongest bones, renormalised.
			std::sort(influences.begin(), influences.begin() + influenceCount, [](const auto& l, const auto& r) { return l.second > r.second; });
			influenceCount = std::min<size_t>(influenceCount, 4);
			float total = 0.0f;
			for (size_t i = 0; i < influenceCount; ++i)
				total += influences[i].second;
			for (size_t i = 0; i < influenceCount; ++i) {
				out.bones[i] = influences[i].first;
				out.weights[i] = influences[i].second / total;
			}
			if (influenceCount == 0)
				out.weights[0] = 1.0f;  // unweighted vertex: follow bone 0 rather than vanish
			return out;
		}

		bool GrowsHair(const CardGuide& a_guide)
		{
			return a_guide.kind != GuideKind::Dropped && a_guide.kind != GuideKind::Continued && a_guide.kind != GuideKind::Gathered && a_guide.path.size() >= 2 &&
			       a_guide.path.back().s >= Limits::kMinStrandLength;
		}

		uint32_t Generator::PointCount() const
		{
			std::vector<float> lengths;
			for (const auto& guide : guides)
				if (GrowsHair(guide))
					lengths.push_back(guide.path.back().s * settings.lengthScale);
			if (lengths.empty())
				return 0;
			const size_t p95 = std::min(lengths.size() * 95 / 100, lengths.size() - 1);
			std::nth_element(lengths.begin(), lengths.begin() + p95, lengths.end());
			return std::clamp(static_cast<uint32_t>(std::ceil(lengths[p95] / settings.segmentLength)) + 1, Limits::kMinPointsPerStrand, Limits::kMaxPointsPerStrand);
		}

		bool Generator::OnCard(const PathSample& a_sample) const
		{
			const auto& tri = tris[a_sample.tri];
			return tri.valid && std::abs((a_sample.position - Position(tri.v[0])).Dot(tri.normal)) <= kOnCard;
		}

		void Generator::MeasureCards(bool a_area)
		{
			const bool area = a_area;
			std::vector<uint32_t> kept;
			for (uint32_t g = 0; g < guides.size(); ++g)
				if (GrowsHair(guides[g]))
					kept.push_back(g);
			const auto guideCount = static_cast<uint32_t>(guides.size());

			// A frame along each kept guide: tangent, lift (the card normal facing away from the
			// head, square to the tangent) and across the card.
			frames.assign(guideCount, {});
			for (uint32_t g : kept) {
				const auto& path = guides[g].path;
				const auto n = static_cast<uint32_t>(path.size());
				auto& frame = frames[g];
				frame.resize(n);
				// Which side of the card faces away from the head turns over where the card stands edge
				// on to it. The frame does not, or hair on one edge would cross to the other: it keeps to
				// one side of the card, the one that faces away over most of the guide.
				float outward = 0.0f;
				for (uint32_t i = 0; i < n; ++i) {
					const Vec3 d = path[std::min(i + 1, n - 1)].position - path[i > 0 ? i - 1 : 0].position;
					frame[i].tangent = d.LengthSquared() > 1e-12f ? d.Normalized() : (i > 0 ? frame[i - 1].tangent : kUnitZ);
					const Vec3 before = i > 0 ? Turned(frame[i - 1].lift, frame[i - 1].tangent, frame[i].tangent) : kZero;
					Vec3 up = LiftNormal(path[i].tri, path[i].position);
					const float faces = up.Dot((path[i].position - headCentre).Normalized());
					up -= frame[i].tangent * up.Dot(frame[i].tangent);
					up = up.LengthSquared() > 1e-6f ? up.Normalized() : (i > 0 ? before : (path[i].position - headCentre).Normalized());
					const float side = i > 0 && up.Dot(before) < 0.0f ? -1.0f : 1.0f;
					frame[i].lift = up * side;
					outward += faces * side;
				}
				for (auto& f : frame) {
					if (outward < 0.0f)
						f.lift = -f.lift;
					f.across = f.tangent.Cross(f.lift);
				}
			}
			const auto onCard = [&](const PathSample& a_sample) { return OnCard(a_sample); };

			// Each clump's share of the card, per path sample, towards -across and +across, in units:
			// to the card's edge (or where its paint ends), or halfway to the next card guide on the
			// same sheet, whichever is nearer. A clump is as wide as the hair it stands for: a lock
			// narrower than the clump size, or a wide card whose few guides lie far apart (vanilla's
			// fans of cards from the crown, a third of the head across, kept one clump size each
			// before and showed the head between them). With `fill`, a clump reaches on past its
			// card's edge to meet hair running alike beside it.
			const float halfSpacing = 0.5f * spacing;
			extents.assign(guideCount, {});
			for (uint32_t g : kept)
				extents[g].assign(guides[g].path.size() * 2, halfSpacing);
			if (!area) {
				struct Segment
				{
					Vec3 a, b;
					uint32_t guide;
					int32_t ancestor;
					int32_t component;
					bool grows;  // grows strands (else gathered or dropped: its cards stay, and stop a clump all the same)
				};
				std::vector<uint8_t> grows(guideCount, 0);
				for (uint32_t g : kept)
					grows[g] = 1;
				const float maxShare = kMaxShareReach * spacing;
				const float fillReach = std::clamp(settings.fill, 0.0f, 1.0f) * kMaxFillReach;
				// A clump's share stops at the bisector to the nearest point of the hair beside it, which
				// lies at most twice the reach away (bisector distance = d^2 / (2 d.dir) >= d / 2).
				const float shareRadius = 2.0f * maxShare + step;
				const float fillRadius = 2.0f * (maxShare + fillReach) + step;
				PointGrid<Segment> segments(std::max(shareRadius * 0.5f, 1.0f));
				PointGrid<Segment> fillSegments(std::max(fillRadius * 0.5f, 1.0f));  // only growing hair, only with fill
				for (uint32_t g = 0; g < guideCount; ++g) {
					if (guides[g].kind == GuideKind::Continued)
						continue;  // carried on by the hair continuing into it
					const auto& path = grows[g] || g >= ownPaths.size() ? guides[g].path : ownPaths[g];
					for (size_t i = 0; i + 1 < path.size(); ++i) {
						if (!onCard(path[i]))
							continue;
						const Segment segment{ path[i].position, path[i + 1].position, g, guides[g].ancestor, tris[path[i].tri].component, grows[g] != 0 };
						segments.Insert(path[i].position, segment);
						if (fillReach > 0.0f && segment.grows)
							fillSegments.Insert(path[i].position, segment);
					}
				}
				const auto sharesPath = [&](uint32_t a_g, const Segment& a_s) {
					return a_s.guide == a_g || (a_s.ancestor >= 0 && a_s.ancestor == guides[a_g].ancestor);
				};
				// Along a_dir from a_p, how far until a point of the segment is nearer than a_p is: the
				// perpendicular bisector between a_p and the segment's point nearest it. FLT_MAX if the
				// segment lies behind.
				const auto bisector = [](const Vec3& a_p, const Vec3& a_dir, const Segment& a_s, Vec3& o_near) {
					const Vec3 ab = a_s.b - a_s.a;
					const float len2 = ab.LengthSquared();
					const float t = len2 > 1e-12f ? std::clamp((a_p - a_s.a).Dot(ab) / len2, 0.0f, 1.0f) : 0.0f;
					o_near = a_s.a + ab * t;
					const Vec3 to = o_near - a_p;
					const float ahead = to.Dot(a_dir);
					return ahead > 1e-4f ? to.LengthSquared() / (2.0f * ahead) : FLT_MAX;
				};

				std::vector<const Segment*> nearby, beside;
				std::vector<uint8_t> measured;
				for (uint32_t g : kept) {
					const auto& path = guides[g].path;
					const auto n = static_cast<uint32_t>(path.size());
					auto& extent = extents[g];
					measured.assign(n, 0);
					// Every other sample on the cards is measured (the widths are smoothed along the guide
					// anyway), and the last one; those between are interpolated.
					int32_t lastOnCard = -1;
					for (uint32_t i = 0; i < n; ++i)
						if (onCard(path[i]))
							lastOnCard = static_cast<int32_t>(i);
					for (uint32_t i = 0; i < n; ++i) {
						if (!onCard(path[i]))
							continue;  // off the cards (joined to the scalp, or carried over from hair it continues)
						if (i % kShareStride != 0 && static_cast<int32_t>(i) != lastOnCard) {
							measured[i] = 2;  // on the cards, interpolated below
							continue;
						}
						measured[i] = 1;
						const Vec3& p = path[i].position;
						const Frame& frame = frames[g][i];
						const int32_t component = tris[path[i].tri].component;
						nearby.clear();
						segments.Query(p, shareRadius, [&](const Segment& a_s) {
							if (a_s.component == component && !sharesPath(g, a_s) && (a_s.a - p).LengthSquared() <= shareRadius * shareRadius)
								nearby.push_back(&a_s);
						});
						bool besideFound = false;
						for (uint32_t side = 0; side < 2; ++side) {
							const Vec3 dir = side == 0 ? -frame.across : frame.across;
							// On the card: halfway to the nearest guide on the same sheet, and never less
							// than half a spacing, so clumps of guides closer than that still overlap as they
							// always did (each pulled in towards its tip by clumpStrength).
							float share = maxShare;
							Vec3 closest;
							for (const Segment* s : nearby)
								share = std::min(share, bisector(p, dir, *s, closest));
							share = std::max(share, halfSpacing);
							bool open = false;
							float reach = CardExtent(path[i].tri, p, dir, share, &open);
							// Past the card's edge, with fill: halfway to hair beside it running alike,
							// if there is any within reach; else the clump ends with its card.
							if (open && fillReach > 0.0f) {
								if (!besideFound) {
									beside.clear();
									fillSegments.Query(p, fillRadius, [&](const Segment& a_s) {
										if (a_s.component == component || sharesPath(g, a_s) || (a_s.a - p).LengthSquared() > fillRadius * fillRadius)
											return;
										const Vec3 along = a_s.b - a_s.a;
										if (along.LengthSquared() > 1e-8f && along.Normalized().Dot(frame.tangent) >= kFillAlignment)
											beside.push_back(&a_s);
									});
									besideFound = true;
								}
								float meet = FLT_MAX;
								for (const Segment* s : beside) {
									const float d = bisector(p, dir, *s, closest);
									const Vec3 to = closest - p;
									if (d < meet && std::abs(to.Dot(frame.lift)) <= kFillLayerSlope * std::abs(to.Dot(dir)))
										meet = d;  // beside it, not a layer above or below
								}
								if (meet > reach && meet <= reach + fillReach)
									reach = std::min(meet, maxShare + fillReach);
							}
							extent[i * 2 + side] = reach;
						}
					}
					// The samples on the cards between those measured, interpolated.
					for (uint32_t i = 0; i < n; ++i) {
						if (measured[i] != 2)
							continue;
						int32_t before = static_cast<int32_t>(i) - 1, after = static_cast<int32_t>(i) + 1;
						while (before >= 0 && measured[before] != 1)
							--before;
						while (after < static_cast<int32_t>(n) && measured[after] != 1)
							++after;
						for (uint32_t side = 0; side < 2; ++side) {
							if (before >= 0 && after < static_cast<int32_t>(n)) {
								const float f = static_cast<float>(static_cast<int32_t>(i) - before) / static_cast<float>(after - before);
								extent[i * 2 + side] = std::lerp(extent[before * 2 + side], extent[after * 2 + side], f);
							} else if (before >= 0 || after < static_cast<int32_t>(n)) {
								extent[i * 2 + side] = extent[(before >= 0 ? before : after) * 2 + side];
							}
						}
						measured[i] = 1;
					}
					// Samples off the cards take the width of the nearest one on them.
					int32_t last = -1;
					for (uint32_t i = 0; i < n; ++i) {
						if (measured[i]) {
							if (last < 0)
								for (uint32_t k = 0; k < i; ++k)
									for (uint32_t side = 0; side < 2; ++side)
										extent[k * 2 + side] = extent[i * 2 + side];
							last = static_cast<int32_t>(i);
						} else if (last >= 0) {
							for (uint32_t side = 0; side < 2; ++side)
								extent[i * 2 + side] = extent[last * 2 + side];
						}
					}
					// Smoothed along the guide, so a clump follows the card's outline without kinks.
					auto smoothed = extent;
					for (uint32_t pass = 0; pass < kShareSmoothing; ++pass) {
						for (uint32_t i = 0; i < n; ++i)
							for (uint32_t side = 0; side < 2; ++side)
								smoothed[i * 2 + side] = (extent[(i > 0 ? i - 1 : i) * 2 + side] + 2.0f * extent[i * 2 + side] + extent[std::min(i + 1, n - 1) * 2 + side]) * 0.25f;
						std::swap(extent, smoothed);
					}
				}
			}
		}

		uint32_t Generator::GuideKey(uint32_t a_guide) const
		{
			if (a_guide >= ownPaths.size() || ownPaths[a_guide].empty())
				return 0;
			const auto& start = ownPaths[a_guide].front();
			uint32_t key = Mix(start.tri);
			for (int i = 0; i < 3; ++i)
				key = Mix(key ^ static_cast<uint32_t>(static_cast<int32_t>(std::lround(start.position[i] * 100.0f))));
			return key;
		}

		void Generator::BuildStrands(const Scalp& a_scalp, Result& o_result)
		{
			// Each kept card guide is one clump, as in HairCS's wrappers and in TressFX's or
			// Unreal's guide-and-follower hair: rooted round the guide's scalp root, spread across
			// its share of the card at `density` strands per unit of that width, then drawn
			// towards the guide by `clumpStrength` towards the tip. Hair rooted on the scalp grows
			// from guides instead (GrowFromGuides): here only tied hair, or everything with area seeding.
			const bool area = o_result.stats.seedingUsed == Seeding::Area;
			std::vector<uint32_t> kept;
			for (uint32_t g = 0; g < guides.size(); ++g)
				if (GrowsHair(guides[g]) && (area || guides[g].kind == GuideKind::Tied))
					kept.push_back(g);
			if (kept.empty() || o_result.pointsPerStrand == 0)
				return;

			const auto guideCount = static_cast<uint32_t>(guides.size());
			const auto onCard = [&](const PathSample& a_sample) { return OnCard(a_sample); };

			// Strands per clump: `density` per unit of its width, as wide as it is over most of its
			// card, and never fewer than a clump size's worth (a narrow lock or tail keeps the
			// strands it had); fewer where its painted coverage is thin.
			std::vector<float> widths(guideCount, spacing);
			if (!area) {
				std::vector<float> across;
				for (uint32_t g : kept) {
					across.clear();
					const auto& path = guides[g].path;
					for (uint32_t i = 0; i < path.size(); ++i)
						if (onCard(path[i]))
							across.push_back(extents[g][i * 2] + extents[g][i * 2 + 1]);
					if (across.empty())
						continue;
					const size_t k = std::min(static_cast<size_t>(static_cast<float>(across.size()) * kShareWidthPercentile), across.size() - 1);
					std::nth_element(across.begin(), across.begin() + k, across.end());
					widths[g] = std::max(spacing, across[k]);
				}
			}
			float total = 0.0f;
			for (uint32_t g : kept) {
				const float painted = useCoverage ? std::clamp(guides[g].coverage / kFullCoverage, kMinCoverageShare, 1.0f) : 1.0f;
				total += area ? 1.0f : settings.density * widths[g] * painted;
			}
			const float acceptance = total > Limits::kMaxStrands ? Limits::kMaxStrands / total : 1.0f;
			std::vector<uint32_t> counts(guides.size(), 0);
			uint32_t strandTotal = 0;
			for (uint32_t g : kept) {
				KeyedRandom random(4, GuideKey(g), settings.seed);
				const float painted = useCoverage ? std::clamp(guides[g].coverage / kFullCoverage, kMinCoverageShare, 1.0f) : 1.0f;
				counts[g] = area ? 1u : static_cast<uint32_t>(settings.density * widths[g] * painted * acceptance + random());
				counts[g] = std::min(counts[g], Limits::kMaxStrands - strandTotal);
				strandTotal += counts[g];
			}
			GrowClumps(a_scalp, counts, o_result);
		}

		void Generator::GrowClumps(const Scalp& a_scalp, const std::vector<uint32_t>& a_counts, Result& o_result)
		{
			const bool area = o_result.stats.seedingUsed == Seeding::Area;
			std::vector<uint32_t> kept;
			uint32_t strandTotal = 0;
			std::unordered_map<int32_t, uint32_t> sharing;  // card guides per scalp root
			std::vector<uint32_t> keys(guides.size(), 0);
			for (uint32_t g = 0; g < guides.size(); ++g) {
				if (a_counts[g] == 0)
					continue;
				kept.push_back(g);
				keys[g] = GuideKey(g);
				strandTotal += a_counts[g];
				o_result.guides[g].strands += a_counts[g];
				++sharing[guides[g].ancestor];
			}
			for (uint32_t g : kept) {
				auto& out = o_result.guides[g];
				out.width = extents[g];
				out.lift.resize(frames[g].size());
				for (size_t i = 0; i < frames[g].size(); ++i)
					out.lift[i] = frames[g][i].lift;
			}

			// Roots may spread only over the scalp under rooted hair, so none crosses a hairline.
			PointGrid<Vec3> scalpRoots(spacing);
			for (uint32_t g : kept)
				if (guides[g].kind == GuideKind::Rooted || guides[g].kind == GuideKind::Bridged)
					scalpRoots.Insert(guides[g].path[0].position, guides[g].path[0].position);
			const auto onScalpUnderHair = [&](const Vec3& a_p) {
				return Near(scalpRoots, a_p, spacing);
			};

			// One point count for the whole asset (PointCount).
			const uint32_t points = o_result.pointsPerStrand;
			o_result.points.reserve(o_result.points.size() + static_cast<size_t>(strandTotal) * points);
			o_result.strands.reserve(o_result.strands.size() + strandTotal);

			const float exponent = 0.35f + 0.65f * (1.0f - settings.clumpStrength);
			std::vector<PointAttributes> attributes;
			for (uint32_t g : kept) {
				if (a_counts[g] == 0)
					continue;
				const auto& path = guides[g].path;
				const auto n = static_cast<uint32_t>(path.size());
				const float guideLength = path.back().s;
				const auto& frame = frames[g];
				const auto& extent = extents[g];
				attributes.resize(n);
				for (uint32_t i = 0; i < n; ++i)
					attributes[i] = Attributes(path[i].tri, path[i].position);
				// Where a strand lies across its clump, a_u from 0 (its -across edge) to 1: at the
				// same share of the clump's width all along it, so strands keep their order root to tip.
				const auto acrossAt = [&](uint32_t a_i, float a_f, float a_u) {
					const uint32_t k = std::min(a_i + 1, n - 1);
					const float left = std::lerp(extent[a_i * 2], extent[k * 2], a_f);
					const float right = std::lerp(extent[a_i * 2 + 1], extent[k * 2 + 1], a_f);
					return std::lerp(-left, right, a_u);
				};
				const auto at = [&](float a_s, uint32_t& io_i) {
					while (io_i + 2 < n && path[io_i + 1].s < a_s)
						++io_i;
					const float span = path[io_i + 1].s - path[io_i].s;
					return span > 1e-6f ? std::clamp((a_s - path[io_i].s) / span, 0.0f, 1.0f) : 0.0f;
				};

				// How far along the guide it lies on the scalp: strands may root anywhere there,
				// under the hair that started before them, as on a real head. A card combed back
				// from the hairline otherwise grows all its hair from the hairline.
				float scalpRun = 0.0f;
				for (uint32_t k = 0; k < n && a_scalp.Height(path[k].position) <= kAttachHeight; ++k)
					scalpRun = path[k].s;
				const bool tied = guides[g].kind == GuideKind::Tied;
				const float maxAlong = area || tied || guides[g].kind == GuideKind::Free ? 0.0f : std::min(scalpRun, kMaxRootAlong * guideLength);

				// Roots spread over the clump's share of the card where it starts, wider where
				// several card guides share one scalp root.
				const float shared = static_cast<float>(sharing[guides[g].ancestor]);
				const float rootSpread = area ? 0.0f : 0.5f * spacing * std::min(std::sqrt(shared), 4.0f);
				const float clumpRandom = Hash01(keys[g] + settings.seed);
				KeyedRandom random(5, keys[g], settings.seed);
				// Hair growing from a chain's end rides on it: every point skinned to the joints at its root.
				const int32_t tieChain = tied && guides[g].tie >= 0 ? ties[guides[g].tie].chain : -1;
				std::array<uint16_t, 4> chainBones{};
				std::array<float, 4> chainWeights{};
				if (tieChain >= 0)
					ChainSkin(static_cast<uint32_t>(tieChain), path[0].position, chainBones, chainWeights);

				for (uint32_t j = 0; j < a_counts[g]; ++j) {
					// Stratified across the card, so strands keep their order from root to tip.
					const float u = area ? 0.5f : (j + random()) / static_cast<float>(a_counts[g]);
					const float a = area ? 0.0f : random() - 0.5f;
					const float start = maxAlong > 0.0f && random() >= kScalpRootShare ? random() * maxAlong : 0.0f;

					// The scalp frame under the guide where the strand starts.
					uint32_t i = 0;
					float f = at(start, i);
					const Vec3 base = Vec3::Lerp(path[i].position, path[i + 1].position, f);
					Vec3 radial = base - a_scalp.centre;
					const float baseRadius = radial.Length();
					radial = baseRadius > 1e-6f ? radial / baseRadius : kUnitZ;
					const float rootRadius = std::min(baseRadius, a_scalp.Radius(radial));
					const Vec3 t0 = Vec3::Lerp(frame[i].tangent, frame[i + 1].tangent, f);
					const Vec3 acrossHere = Vec3::Lerp(frame[i].across, frame[i + 1].across, f);
					Vec3 scalpAlong = t0 - radial * t0.Dot(radial);
					scalpAlong = scalpAlong.LengthSquared() > 1e-6f ? scalpAlong.Normalized() : acrossHere.Cross(radial).Normalized();
					// The same way round as the clump's own across, so each strand roots on the side of
					// the clump it runs on. radial x along is its opposite where the card lies on the
					// scalp (lift ~ radial), and every strand crossed its clump within the root blend.
					Vec3 scalpAcross = radial.Cross(scalpAlong);
					if (scalpAcross.Dot(acrossHere) < 0.0f)
						scalpAcross = -scalpAcross;
					Vec3 strandRoot = a_scalp.centre + radial * rootRadius;
					if (!tied && !area) {
						// Along the guide the start already spreads the roots; at the guide's own
						// root they spread both ways. Within the clump's own share of the card they
						// may go anywhere; wider (several card guides sharing one root), only over
						// scalp under rooted hair, so none crosses a hairline.
						const float own = acrossAt(i, f, u);
						const float ownEdge = own < 0.0f ? -acrossAt(i, f, 0.0f) : acrossAt(i, f, 1.0f);
						const float wide = start > 0.0f || ownEdge <= 1e-4f ? own : own * std::max(1.0f, rootSpread / ownEdge);
						const float alongShare = start > 0.0f ? 0.0f : a * rootSpread;
						for (float shrink = 1.0f; shrink > 0.1f; shrink *= 0.5f) {
							const float sideways = std::abs(wide) * shrink > std::abs(own) ? wide * shrink : own;
							Vec3 p = strandRoot + scalpAcross * sideways + scalpAlong * (alongShare * shrink);
							p = a_scalp.centre + (p - a_scalp.centre).Normalized() * rootRadius;
							if (shrink < 0.2f || start > 0.0f || std::abs(sideways) <= std::abs(own) + 1e-4f || onScalpUnderHair(p)) {
								strandRoot = p;
								break;
							}
						}
					} else {
						strandRoot = path[0].position;
					}

					const float length = std::max(Limits::kMinStrandLength, (guideLength - start) * settings.lengthScale * (1.0f - settings.tipVariation * random()));
					const float layer = random() * settings.layerJitter;
					const auto offsetAt = [&](uint32_t a_i, float a_f, float a_s, float a_t) {
						const uint32_t k = std::min(a_i + 1, n - 1);
						const Vec3 t = Vec3::Lerp(frame[a_i].tangent, frame[k].tangent, a_f).Normalized();
						const Vec3 up = Vec3::Lerp(frame[a_i].lift, frame[k].lift, a_f).Normalized();
						const Vec3 side = Vec3::Lerp(frame[a_i].across, frame[k].across, a_f).Normalized();
						const float depth = area ? layer : layer + settings.volume * Smoothstep(a_t);
						Vec3 offset = side * (area ? 0.0f : acrossAt(a_i, a_f, u)) + up * depth;
						if (settings.clumpTwist != 0.0f) {
							const float angle = 2.0f * kPi * settings.clumpTwist * a_s;
							offset = offset * std::cos(angle) + t.Cross(offset) * std::sin(angle);
						}
						const float pull = settings.clumpStrength * std::pow(std::clamp(a_s / guideLength, 0.0f, 1.0f), exponent);
						return offset * (1.0f - pull);
					};

					// Hair growing from a tie or a braid's end starts on its own card, no wider than the
					// card is (it spread off the card both ways before).
					const Vec3 rootCorrection = tied ? kZero : strandRoot - (base + offsetAt(i, f, start, 0.0f));
					const float blend = std::min(kRootBlend, 0.3f * length);
					for (uint32_t k = 0; k < points; ++k) {
						const float t = static_cast<float>(k) / (points - 1);
						const float s = start + length * t;
						f = at(s, i);
						const Vec3 centre = Vec3::Lerp(path[i].position, path[i + 1].position, f);
						const Vec3 offset = offsetAt(i, f, s, t);
						StrandPoint point;
						point.position = centre + offset + rootCorrection * (1.0f - Smoothstep(blend > 1e-4f ? (s - start) / blend : 1.0f));
						point.t = t;
						const auto& nearest = attributes[f < 0.5f ? i : i + 1];
						point.bones = tieChain >= 0 ? chainBones : nearest.bones;
						point.weights = tieChain >= 0 ? chainWeights : nearest.weights;
						point.normal = Vec3::Lerp(attributes[i].normal, attributes[i + 1].normal, f).Normalized();
						if (point.normal == kZero)
							point.normal = nearest.normal;
						point.uv = attributes[i].uv + (attributes[i + 1].uv - attributes[i].uv) * f;
						// Across the card in texture space too, so a clump shows the card's painted strands.
						const Triangle& tri = tris[path[f < 0.5f ? i : i + 1].tri];
						const float uu = tri.dPdu.Dot(tri.dPdu), uvDot = tri.dPdu.Dot(tri.dPdv), vv = tri.dPdv.Dot(tri.dPdv);
						const float det = uu * vv - uvDot * uvDot;
						if (std::abs(det) > 1e-12f) {
							const float du = (vv * tri.dPdu.Dot(offset) - uvDot * tri.dPdv.Dot(offset)) / det;
							const float dv = (uu * tri.dPdv.Dot(offset) - uvDot * tri.dPdu.Dot(offset)) / det;
							point.uv += Vec2(std::clamp(du, -kMaxUVOffset, kMaxUVOffset), std::clamp(dv, -kMaxUVOffset, kMaxUVOffset));
						}
						o_result.points.push_back(point);
					}
					Strand strand;
					strand.length = length;
					strand.random = random();
					strand.clumpRandom = clumpRandom;
					strand.cardGuide = g;
					strand.scalpRooted = guides[g].kind != GuideKind::Free && !tied;
					o_result.strands.push_back(strand);
				}
			}
		}

		void Generator::GrowFromGuides(const Scalp& a_scalp, Result& o_result)
		{
			// The card guides growing from the scalp, with what their hair takes from the cards.
			std::vector<Guide> cards;
			for (uint32_t g = 0; g < guides.size(); ++g) {
				const auto& guide = guides[g];
				if (!GrowsHair(guide) || (guide.kind != GuideKind::Rooted && guide.kind != GuideKind::Merged && guide.kind != GuideKind::Bridged))
					continue;
				Guide card;
				card.cardGuide = static_cast<int32_t>(g);
				const float length = guide.path.back().s;
				for (const auto& sample : guide.path) {
					const PointAttributes a = Attributes(sample.tri, sample.position);
					StrandPoint p;
					p.position = sample.position;
					p.normal = a.normal;
					p.uv = a.uv;
					p.bones = a.bones;
					p.weights = a.weights;
					p.t = sample.s / length;
					card.points.push_back(p);
					const size_t k = card.widths.size();
					card.widths.push_back({ frames[g][k].across, extents[g][k * 2], extents[g][k * 2 + 1] });
				}
				cards.push_back(std::move(card));
			}
			if (cards.empty() || o_result.pointsPerStrand == 0)
				return;

			// It grows over the fitted scalp, and keeps out of it only where the scalp was fitted (over
			// the top of the head), not down the neck where hair hangs free. Keep the
			// roots pinned and ease in a small clearance for chords between samples
			// that would otherwise cut through the curved surface.
			const HeadShape surface{ a_scalp.centre, [&a_scalp](const Vec3& a_d) { return a_scalp.Radius(a_d); } };
			const HeadShape collider{ a_scalp.centre, [&a_scalp](const Vec3& a_d) { return a_d.z < kCapMinZ ? 0.0f : a_scalp.Radius(a_d); } };
			GroomSettings groomSettings = settings.groom;
			// Resolve the rest curve at least as finely as its simulated strands.
			// Upsampling a coarse guide cannot recover a turn already lost.
			groomSettings.guidePoints = std::max(groomSettings.guidePoints, o_result.pointsPerStrand);
			groomSettings.seed = settings.seed;
			groomSettings.clearance = std::clamp(settings.groom.clearance, 0.0f, 0.1f);
			o_result.groom = groomSettings;
			MakeGuides(cards, surface, groomSettings, o_result.groomGuides, o_result.partings, &collider);
			o_result.stats.groomGuides = static_cast<uint32_t>(o_result.groomGuides.size());
			o_result.stats.partings = static_cast<uint32_t>(o_result.partings.size());
			if (o_result.groomGuides.empty())
				return;

			Groom groom;
			groom.guides = o_result.groomGuides;
			groom.partings = o_result.partings;
			groom.settings = groomSettings;
			o_result.cardHair = MakeCardHair(CardHairPoints(), surface, CardHairPoints(Region::Cards));
			groom.cards = o_result.cardHair;
			if (settings.lengthScale != 1.0f)
				groom.lengthMask = [scale = settings.lengthScale](const Vec3&) { return scale; };
			// At most Limits::kMaxStrands with the tied hair: thinner, if need be.
			const uint32_t budget = Limits::kMaxStrands - std::min(o_result.StrandCount(), Limits::kMaxStrands);
			std::vector<StrandPoint> points;
			std::vector<Strand> strands;
			for (int attempt = 0; attempt < 4; ++attempt) {
				points.clear();
				strands.clear();
				const Grower grower(groom, surface, o_result.pointsPerStrand, &collider);
				grower.GrowAll(points, strands);
				if (strands.size() <= budget)
					break;
				groom.settings.density *= 0.97f * static_cast<float>(budget) / static_cast<float>(strands.size());
			}
			o_result.groom = groom.settings;
			const uint32_t keep = std::min(static_cast<uint32_t>(strands.size()), budget);
			o_result.points.insert(o_result.points.end(), points.begin(), points.begin() + static_cast<ptrdiff_t>(keep) * o_result.pointsPerStrand);
			o_result.strands.insert(o_result.strands.end(), strands.begin(), strands.begin() + keep);
			for (uint32_t s = 0; s < keep; ++s)
				if (strands[s].cardGuide < o_result.guides.size())
					++o_result.guides[strands[s].cardGuide].strands;
		}

		void Generator::FillCards(const Scalp& a_scalp, Result& o_result)
		{
			// The field over the scalp gives hair by how much scalp it roots on. A lock from a narrow
			// parting, a side lock or a curtain hanging from a braid has far more card than scalp, and
			// would come out sparse. Measure along each card guide how many strands cross its share of
			// the card, and grow the rest round the guide itself.
			const uint32_t points = o_result.pointsPerStrand;
			if (points < 2)
				return;
			struct Hair
			{
				Vec3 position;
			};
			PointGrid<Hair> hair(0.5f * kFillWindow);
			for (uint32_t s = 0; s < o_result.StrandCount(); ++s) {
				const StrandPoint* p = &o_result.points[static_cast<size_t>(s) * points];
				float carried = 0.0f;
				for (uint32_t k = 0; k + 1 < points; ++k) {
					const Vec3 d = p[k + 1].position - p[k].position;
					const float length = d.Length();
					float at = carried;
					for (; at < length; at += kFillStep) {
						const Vec3 q = p[k].position + d * (at / length);
						hair.Insert(q, { q });
					}
					carried = at - length;
				}
			}
			std::vector<float> rows;  // the share missing at each place measured along a guide
			std::vector<uint32_t> counts(guides.size(), 0), order;
			for (uint32_t g = 0; g < guides.size(); ++g)
				if (GrowsHair(guides[g]) && guides[g].kind != GuideKind::Tied && guides[g].kind != GuideKind::Free)
					order.push_back(g);
			// The longest first: shorter hair on top of it needs only what is still missing.
			std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return guides[a].path.back().s > guides[b].path.back().s; });
			uint32_t budget = Limits::kMaxStrands - std::min(o_result.StrandCount(), Limits::kMaxStrands);
			for (uint32_t g : order) {
				const auto& path = guides[g].path;
				const float painted = useCoverage ? std::clamp(guides[g].coverage / kFullCoverage, kMinCoverageShare, 1.0f) : 1.0f;
				const float wanted = kFillDensity * settings.groom.density / GroomSettings{}.density * painted;
				const auto enough = static_cast<uint32_t>(std::ceil(wanted * kFillWindow));
				float width = 0.0f, next = 0.0f;
				rows.clear();
				for (size_t i = 0; i < path.size(); ++i) {
					if (path[i].s < next || !OnCard(path[i]))
						continue;
					next = path[i].s + kFillEvery;
					const Frame& frame = frames[g][i];
					const float left = extents[g][i * 2], right = extents[g][i * 2 + 1];
					float missing = 0.0f;
					for (const float u : { 1.0f / 6.0f, 0.5f, 5.0f / 6.0f }) {
						const Vec3 p = path[i].position + frame.across * std::lerp(-left, right, u);
						uint32_t crossing = 0;
						hair.Query(p, kFillDepth, [&](const Hair& a_hair) {
							if (crossing >= enough)
								return;
							const Vec3 d = a_hair.position - p;
							crossing += std::abs(d.Dot(frame.tangent)) <= 0.5f * kFillStep && std::abs(d.Dot(frame.across)) <= 0.5f * kFillWindow && d.Dot(frame.lift) <= kFillDepth && d.Dot(frame.lift) >= -kFillUnder;
						});
						float bare = 1.0f - static_cast<float>(crossing) / (wanted * kFillWindow);
						if (!settings.carryCards) {
							const auto deep = static_cast<uint32_t>(std::ceil(kFillDeep * wanted * kFillWindow));
							uint32_t through = 0;
							hair.Query(p, kFillThrough, [&](const Hair& a_hair) {
								if (through >= deep)
									return;
								const Vec3 d = a_hair.position - p;
								through += std::abs(d.Dot(frame.tangent)) <= 0.5f * kFillStep && std::abs(d.Dot(frame.across)) <= 0.5f * kFillWindow && std::abs(d.Dot(frame.lift)) <= kFillThrough;
							});
							bare = std::max(bare, kFillDeep - static_cast<float>(through) / (wanted * kFillWindow));
						}
						missing += std::max(bare, 0.0f) / 3.0f;
					}
					rows.push_back(missing);
					width = std::max(width, left + right);
				}
				if (rows.empty())
					continue;
				width = std::max(width, kFillWindow);
				// A bare patch counts however long the lock is: its barest stretch decides.
				const size_t barest = std::min(kFillRows, rows.size());
				std::ranges::partial_sort(rows, rows.begin() + barest, std::greater{});
				const float bare = std::accumulate(rows.begin(), rows.begin() + barest, 0.0f) / static_cast<float>(barest);
				if (bare < kFillBare)
					continue;
				counts[g] = std::min(static_cast<uint32_t>(std::ceil(wanted * width * bare)), budget);
				budget -= counts[g];
				// As they will lie, for the guides after.
				for (float s = 0.0f; s <= path.back().s; s += kFillStep) {
					const size_t i = std::min(static_cast<size_t>(std::lower_bound(path.begin(), path.end(), s, [](const PathSample& a_sample, float a_s) { return a_sample.s < a_s; }) - path.begin()), path.size() - 1);
					for (uint32_t j = 0; j < counts[g]; ++j) {
						const Vec3 q = path[i].position + frames[g][i].across * std::lerp(-extents[g][i * 2], extents[g][i * 2 + 1], (j + 0.5f) / static_cast<float>(counts[g]));
						hair.Insert(q, { q });
					}
				}
			}
			GrowClumps(a_scalp, counts, o_result);
		}

		std::vector<Vec3> Generator::CardHairPoints(Region a_region) const
		{
			std::vector<Vec3> points;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (regionOf[t] != a_region || (a_region == Region::Strands ? !tris[t].valid : tris[t].preserve))
					continue;
				// A square grid of points over the triangle, kept where it is painted: along its longest
				// edge, and across it towards the third corner, kCardHairStep apart.
				std::array<Vec3, 3> p{ Position(tris[t].v[0]), Position(tris[t].v[1]), Position(tris[t].v[2]) };
				uint32_t longest = 0;
				for (uint32_t e = 1; e < 3; ++e)
					if ((p[(e + 1) % 3] - p[e]).LengthSquared() > (p[(longest + 1) % 3] - p[longest]).LengthSquared())
						longest = e;
				const Vec3 a = p[longest], b = p[(longest + 1) % 3], c = p[(longest + 2) % 3];
				const float length = (b - a).Length();
				if (length < 1e-6f)
					continue;
				const Vec3 along = (b - a) / length;
				const Vec3 toC = c - a;
				const Vec3 acrossV = toC - along * toC.Dot(along);
				const float height = acrossV.Length();
				const Vec3 across = height > 1e-6f ? acrossV / height : Vec3();
				const float cAlong = toC.Dot(along);
				for (float h = 0.0f; h <= height + 1e-4f; h += kCardHairStep) {
					// The triangle's span along the edge at this height.
					const float share = height > 1e-6f ? std::min(h / height, 1.0f) : 0.0f;
					const float from = cAlong * share, to = length + (cAlong - length) * share;
					for (float u = from; u <= to + 1e-4f; u += kCardHairStep) {
						const Vec3 q = a + along * u + across * h;
						if (Covered(t, q))
							points.push_back(q);
					}
				}
			}
			return points;
		}

		void Generator::Shuffle(Result& o_result)
		{
			const uint32_t points = o_result.pointsPerStrand;
			std::vector<uint32_t> order(o_result.StrandCount());
			std::iota(order.begin(), order.end(), 0u);
			std::shuffle(order.begin(), order.end(), rng);
			// Simulation uses the prefix even when LOD draws fewer strands. A random
			// sample alone can leave thin locks entirely driven by a different layer.
			// Swap a duplicate out for the first member of each missing lock, within
			// the existing dispatch budget. Leave area fuzz uniformly shuffled.
			const uint32_t count = o_result.StrandCount();
			o_result.guideCount = std::min(count, std::clamp((count + Limits::kStrandsPerGuide - 1) / Limits::kStrandsPerGuide, Limits::kMinGuides, Limits::kMaxGuides));
			const bool ropes = std::ranges::any_of(o_result.strands, [](const Strand& a_s) { return a_s.chain >= 0; });
			if (settings.carryCards && (ropes || o_result.stats.seedingUsed != Seeding::Area)) {
				// Strands that carry cards: a spread of hair by the whole course it takes, no two running
				// closer than kCarrierGap. A card's corners then share guides, and bend with them; from
				// guides any closer, each corner would follow others.
				std::vector<std::array<Vec3, 5>> courses;
				std::vector<uint32_t> chosen, rest;
				const auto course = [&](uint32_t a_strand) {
					std::array<Vec3, 5> at;
					for (uint32_t k = 0; k < at.size(); ++k)
						at[k] = o_result.points[static_cast<size_t>(a_strand) * points + k * (points - 1) / 4].position;
					return at;
				};
				// Every braid has its own.
				std::ranges::stable_partition(order, [&](uint32_t a_s) { return o_result.strands[a_s].chain >= 0; });
				for (uint32_t s : order) {
					const auto own = course(s);
					const bool represented = o_result.strands[s].chain < 0 && (chosen.size() >= kMaxCarriers || std::ranges::any_of(courses, [&](const auto& a_other) {
						float sum = 0.0f;
						for (size_t k = 0; k < own.size(); ++k)
							sum += (own[k] - a_other[k]).LengthSquared();
						return sum < 5.0f * kCarrierGap * kCarrierGap; }));
					if (represented) {
						rest.push_back(s);
					} else {
						chosen.push_back(s);
						courses.push_back(own);
					}
				}
				o_result.guideCount = static_cast<uint32_t>(chosen.size());
				order = std::move(chosen);
				order.insert(order.end(), rest.begin(), rest.end());
			} else if (o_result.stats.seedingUsed != Seeding::Area) {
				std::unordered_set<uint32_t> represented;
				std::vector<uint32_t> spare;
				for (uint32_t i = 0; i < count; ++i) {
					const auto& strand = o_result.strands[order[i]];
					const auto lock = strand.groomGuide != Strand::kNone ? strand.groomGuide :
					                                                       static_cast<uint32_t>(o_result.groomGuides.size()) + strand.cardGuide;
					const bool first = represented.insert(lock).second;
					if (i < o_result.guideCount) {
						if (!first)
							spare.push_back(i);
					} else if (spare.empty()) {
						break;
					} else if (first) {
						std::swap(order[i], order[spare.back()]);
						spare.pop_back();
					}
				}
			}
			std::vector<StrandPoint> shuffledPoints(o_result.points.size());
			std::vector<Strand> shuffledStrands(o_result.strands.size());
			for (uint32_t i = 0; i < order.size(); ++i) {
				shuffledStrands[i] = o_result.strands[order[i]];
				std::copy_n(&o_result.points[static_cast<size_t>(order[i]) * points], points, &shuffledPoints[static_cast<size_t>(i) * points]);
			}
			o_result.points = std::move(shuffledPoints);
			o_result.strands = std::move(shuffledStrands);
		}

		void Generator::AssignGuides(Result& o_result) const
		{
			const uint32_t strands = o_result.StrandCount();
			const uint32_t points = o_result.pointsPerStrand;
			if (strands == 0 || points < 2)
				return;
			const uint32_t guideCount = o_result.guideCount;
			std::vector<uint32_t> representative(o_result.groomGuides.size(), Strand::kNone);
			for (uint32_t g = 0; g < guideCount; ++g) {
				const auto owner = o_result.strands[g].groomGuide;
				if (owner < representative.size())
					representative[owner] = g;
			}

			// The point a_distance from a strand's root (clamped to its ends).
			const auto at = [&](uint32_t a_strand, float a_distance) {
				const float length = std::max(o_result.strands[a_strand].length, 1e-4f);
				const float x = std::clamp(a_distance / length, 0.0f, 1.0f) * (points - 1);
				const uint32_t i = std::min(static_cast<uint32_t>(x), points - 2);
				const StrandPoint* p = &o_result.points[static_cast<size_t>(a_strand) * points];
				return Vec3::Lerp(p[i].position, p[i + 1].position, x - i);
			};
			float cell = kGuideSearchCell;
			const auto cellOf = [&](float a_value) { return static_cast<int32_t>(std::floor(a_value / cell)); };
			std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
			const auto fill = [&] {
				grid.clear();
				for (uint32_t g = 0; g < guideCount; ++g) {
					const Vec3& root = o_result.points[static_cast<size_t>(g) * points].position;
					grid[CellKey(cellOf(root.x), cellOf(root.y), cellOf(root.z))].push_back(g);
				}
			};
			fill();
			// Hair grown from guides roots densely: smaller cells, as few guides a cell as card hair has.
			if (const float perCell = static_cast<float>(guideCount) / static_cast<float>(std::max<size_t>(grid.size(), 1)); perCell > kGuidesPerCell) {
				cell *= std::sqrt(kGuidesPerCell / perCell);
				fill();
			}

			const auto tipHold = [&](uint32_t a_strand) { return o_result.points[(static_cast<size_t>(a_strand) + 1) * points - 1].hold; };

			std::vector<std::pair<float, uint32_t>> candidates;
			// A strand follows the nearby guide that runs most like it: five points
			// along it, each compared with the guide's point at the same distance from
			// the root. Guides shorter than the strand lose on the tip, and guides of another
			// lock that only share the root area lose on the middle and tip.
			for (uint32_t s = 0; s < strands; ++s) {
				if (s < guideCount) {
					o_result.strands[s].guide = s;
					o_result.strands[s].nearGuides = { s, s };
					continue;
				}
				const float length = o_result.strands[s].length;
				const Vec3 probes[5] = { at(s, 0.0f), at(s, 0.25f * length), at(s, 0.5f * length), at(s, 0.75f * length), at(s, length) };
				const auto owner = o_result.strands[s].groomGuide;
				const auto cost = [&](uint32_t a_guide) {
					float sum = 0.0f;
					for (int k = 0; k < 5; ++k)
						sum += (probes[k] - at(a_guide, 0.25f * k * length)).LengthSquared();
					// Prefer motion within a lock unless another guide lies
					// appreciably closer. Never rigidly couple a long tip to a stub.
					if (owner != o_result.strands[a_guide].groomGuide)
						sum += 5.0f * 0.5f * 0.5f;
					// Hair whose end is held does not follow hair whose end swings, nor the other way round.
					const float held = tipHold(s) - tipHold(a_guide);
					return sum + 5.0f * kHeldApart * held * held;
				};
				uint32_t best = 0;
				float bestCost = FLT_MAX;
				// The most like it, best first: the fourth only says where the blend fades out.
				std::array<std::pair<float, uint32_t>, 4> likest;
				likest.fill({ FLT_MAX, 0u });
				const auto offer = [&](uint32_t a_guide) {
					const std::pair<float, uint32_t> own{ cost(a_guide), a_guide };
					if (own < likest.back() && std::ranges::find(likest, own) == likest.end()) {
						likest.back() = own;
						std::ranges::sort(likest);
					}
					bestCost = likest[0].first;
					best = likest[0].second;
				};
				const int32_t cx = cellOf(probes[0].x), cy = cellOf(probes[0].y), cz = cellOf(probes[0].z);
				for (int32_t ring = 1; ring <= kGuideSearchRings && bestCost == FLT_MAX; ring *= 2) {
					candidates.clear();
					for (int32_t dz = -ring; dz <= ring; ++dz) {
						for (int32_t dy = -ring; dy <= ring; ++dy) {
							for (int32_t dx = -ring; dx <= ring; ++dx) {
								const auto it = grid.find(CellKey(cx + dx, cy + dy, cz + dz));
								if (it == grid.end())
									continue;
								for (uint32_t g : it->second)
									candidates.emplace_back((o_result.points[static_cast<size_t>(g) * points].position - probes[0]).LengthSquared(), g);
							}
						}
					}
					// Dense hair (hair grown from guides) has many guides a cell: only those nearest at the root.
					// (Distance, index) is a total order: the same ones in the same order on any library.
					if (candidates.size() > kGuideCandidates) {
						std::nth_element(candidates.begin(), candidates.begin() + kGuideCandidates, candidates.end());
						candidates.resize(kGuideCandidates);
						std::sort(candidates.begin(), candidates.end());
					}
					for (const auto& [unused, g] : candidates)
						offer(g);
				}
				// A crowded root neighbourhood can truncate the lock's own
				// representative out of the candidate list.
				if (owner < representative.size() && representative[owner] != Strand::kNone) {
					offer(representative[owner]);
				}
				if (bestCost == FLT_MAX) {
					for (uint32_t g = 0; g < guideCount; ++g)
						offer(g);
				}
				auto& strand = o_result.strands[s];
				strand.guide = best;
				// Their motion is blended by how alike they lie, fading to nothing where the next guide
				// takes over, so neighbours never follow different guides wholly.
				const auto apart = [&](size_t a_k) { return std::sqrt(likest[a_k].first / 5.0f); };
				const float reach = std::min(kGuideBlendReach * apart(0) + kGuideBlendRoom, likest[3].first < FLT_MAX ? apart(3) : FLT_MAX);
				std::array<float, 3> weights{};
				float total = 0.0f;
				for (size_t k = 0; k < 3; ++k) {
					const float x = likest[k].first < FLT_MAX ? std::max(1.0f - apart(k) / std::max(reach, 1e-4f), 0.0f) : 0.0f;
					weights[k] = std::max(x * x, k == 0 ? 1e-4f : 0.0f);
					total += weights[k];
				}
				for (size_t k = 0; k < 2; ++k) {
					strand.nearWeights[k] = weights[k + 1] / total;
					strand.nearGuides[k] = weights[k + 1] > 0.0f ? likest[k + 1].second : best;
				}
			}
		}

		Generator::PaintMap::Cell Generator::PaintMap::At(uint32_t a_row, float a_across) const
		{
			const Row& row = rows[a_row];
			const float x = std::clamp(a_across / kPaintColumn, static_cast<float>(-row.left), static_cast<float>(row.right)) + static_cast<float>(row.left);
			const auto i = static_cast<uint32_t>(x);
			const Cell& a = cells[row.first + i];
			const Cell& b = cells[row.first + std::min(i + 1, static_cast<uint32_t>(row.left + row.right))];
			const float f = x - static_cast<float>(i);
			return { Vec3::Lerp(a.position, b.position, f), a.uv + (b.uv - a.uv) * f, std::lerp(a.slope, b.slope, f), std::lerp(a.weight, b.weight, f), std::lerp(a.alpha, b.alpha, f) };
		}

		void Generator::MakePaintMap(const PaintedAxes& a_painted, uint32_t a_guide, PaintMap& o_map) const
		{
			o_map.made = true;
			// The guide's path, and on from its end to the end of the card: beside where its own paint
			// ends, a lock may run on to its tip.
			std::vector<PathSample> path = guides[a_guide].path;
			o_map.guideEnd = path.back().s / kPaintRow;
			const auto own = path.size();
			if (OnCard(path.back())) {
				const float from = path.back().s;
				const Vec3 way = path.size() > 1 ? (path.back().position - path[path.size() - 2].position).Normalized() : kZero;
				Trace(path.back().tri, path.back().position, 1.0f, kPaintBeyond, [&](const Vec3& a_p, uint32_t a_tri, float a_s) {
					if (a_s > 1e-4f)
						path.push_back({ a_p, a_tri, from + a_s }); }, nullptr, nullptr, way);
			}
			const auto count = static_cast<uint32_t>(path.back().s / kPaintRow) + 1;
			o_map.rows.resize(count);
			std::vector<PaintMap::Cell> left, right;
			for (uint32_t i = 0, at = 0; i < count; ++i) {
				const float s = static_cast<float>(i) * kPaintRow;
				while (at + 2 < path.size() && path[at + 1].s < s)
					++at;
				const uint32_t next = std::min<uint32_t>(at + 1, static_cast<uint32_t>(path.size()) - 1);
				const float gap = path[next].s - path[at].s;
				const float f = gap > 1e-6f ? std::clamp((s - path[at].s) / gap, 0.0f, 1.0f) : 0.0f;
				const uint32_t nearest = f < 0.5f ? at : next;
				auto& row = o_map.rows[i];
				row.position = Vec3::Lerp(path[at].position, path[next].position, f);
				row.first = o_map.cells.size();
				const uint32_t before = nearest > 0 ? nearest - 1 : 0, after = std::min<uint32_t>(nearest + 1, static_cast<uint32_t>(path.size()) - 1);
				row.tangent = (path[after].position - path[before].position).Normalized();
				const uint32_t tri = path[nearest].tri;
				Vec3 lift = LiftNormal(tri, path[nearest].position);
				lift -= row.tangent * lift.Dot(row.tangent);
				row.across = row.tangent.Cross(lift.Normalized());
				// "Away from the head" turns over where a card stands edge on to it: the sides stay as
				// they were on the row above.
				if (i > 0 && row.across.Dot(o_map.rows[i - 1].across) < 0.0f)
					row.across = -row.across;
				row.onCard = nearest >= own || OnCard(path[nearest]);
				if (!row.onCard) {
					o_map.cells.push_back({ row.position, Vec2(), 0.0f, 0.0f, 1.0f });
					continue;
				}
				const auto read = [&](uint32_t a_tri, const Vec3& a_p) {
					PaintMap::Cell cell;
					cell.position = a_p;
					const Triangle& t = tris[a_tri];
					const Vec3 bary = ClampBarycentric(Barycentric(a_p, Position(t.v[0]), Position(t.v[1]), Position(t.v[2])));
					cell.uv = mesh.uvs[t.v[0]] * bary.x + mesh.uvs[t.v[1]] * bary.y + mesh.uvs[t.v[2]] * bary.z;
					cell.alpha = useCoverage ? mesh.coverage.Sample(cell.uv.x, cell.uv.y) : 1.0f;
					Vec3 tensor;
					a_painted.Accumulate(cell.uv, 1.0f, tensor);
					float coherence = 0.0f;
					const Vec3 strand = SurfaceDirection(t, a_painted.Axis(tensor, coherence));
					const float along = strand.Dot(row.tangent), across = strand.Dot(row.across);
					if (std::abs(along) * kPaintSteepest * 1.5f > std::abs(across)) {
						cell.slope = std::clamp(across / along, -kPaintSteepest, kPaintSteepest);
						cell.weight = coherence * coherence * cell.alpha;
					}
					return cell;
				};
				const size_t k = std::min<size_t>(nearest, own - 1);
				const bool turned = row.across.Dot(frames[a_guide][k].across) < 0.0f;
				const auto side = [&](float a_sign, std::vector<PaintMap::Cell>& o_cells) {
					o_cells.clear();
					WalkSurface(tri, row.position, row.across * a_sign, extents[a_guide][k * 2 + ((a_sign > 0.0f) != turned)] + kPaintPast, kPaintColumn, [&](uint32_t a_tri, const Vec3& a_p) {
						o_cells.push_back(read(a_tri, a_p));
						return true;
					});
				};
				side(-1.0f, left);
				side(1.0f, right);
				row.left = static_cast<int32_t>(left.size());
				row.right = static_cast<int32_t>(right.size());
				o_map.cells.insert(o_map.cells.end(), left.rbegin(), left.rend());
				o_map.cells.push_back(read(tri, row.position));
				o_map.cells.insert(o_map.cells.end(), right.begin(), right.end());
			}
			// The way the locks run, without the curls along them.
			std::vector<Vec2> sums;
			const auto reach = static_cast<int32_t>(kPaintSmooth / kPaintRow);
			int32_t widestLeft = 0, widestRight = 0;
			for (const auto& row : o_map.rows) {
				widestLeft = std::max(widestLeft, row.left);
				widestRight = std::max(widestRight, row.right);
			}
			for (int32_t column = -widestLeft; column <= widestRight; ++column) {
				sums.assign(count + 1, Vec2());
				const auto cell = [&](uint32_t a_row) -> PaintMap::Cell* {
					const auto& row = o_map.rows[a_row];
					return column >= -row.left && column <= row.right ? &o_map.cells[row.first + static_cast<size_t>(column + row.left)] : nullptr;
				};
				for (uint32_t i = 0; i < count; ++i) {
					const auto* c = cell(i);
					sums[i + 1] = sums[i] + (c ? Vec2(c->slope * c->weight, c->weight) : Vec2());
				}
				for (uint32_t i = 0; i < count; ++i) {
					auto* c = cell(i);
					if (!c)
						continue;
					const uint32_t from = static_cast<uint32_t>(std::max(static_cast<int32_t>(i) - reach, 0)), to = std::min(i + static_cast<uint32_t>(reach) + 1, count);
					const Vec2 sum = sums[to] - sums[from];
					c->slope = sum.y > 1e-4f ? sum.x / sum.y : 0.0f;
					c->weight = std::min(2.0f * sum.y / static_cast<float>(to - from), 1.0f);
				}
			}
			// Neighbouring locks part gradually: hair opens no gap between them.
			std::vector<Vec2> across;
			for (const auto& row : o_map.rows) {
				const int32_t n = row.left + row.right + 1;
				PaintMap::Cell* cells = &o_map.cells[row.first];
				across.assign(static_cast<size_t>(n) + 1, Vec2());
				for (int32_t i = 0; i < n; ++i)
					across[i + 1] = across[i] + Vec2(cells[i].slope * cells[i].weight, cells[i].weight);
				for (int32_t i = 0; i < n; ++i) {
					const int32_t from = std::max(i - kPaintBeside, 0), to = std::min(i + kPaintBeside + 1, n);
					const Vec2 sum = across[to] - across[from];
					cells[i].slope = sum.y > 1e-4f ? sum.x / sum.y : 0.0f;
					cells[i].weight = sum.y / static_cast<float>(to - from);
				}
			}
		}

		void Generator::FollowPaint(uint32_t a_first, Result& o_result)
		{
			const uint32_t points = o_result.pointsPerStrand;
			if (points < 2 || a_first >= o_result.StrandCount())
				return;
			const PaintedAxes painted(mesh.coverage.width, mesh.coverage.height, mesh.coverage.shade, PaintedAxes::kLock);
			if (painted.Empty())
				return;
			paintMaps.resize(guides.size());
			struct Laid
			{
				Vec3 position;
				Vec2 uv;
				float base;  // where on the strand as grown, in points
				float s;
			};
			std::vector<Laid> laid;
			std::vector<StrandPoint> grown(points);
			for (uint32_t s = a_first; s < o_result.StrandCount(); ++s) {
				auto& strand = o_result.strands[s];
				if (strand.cardGuide >= guides.size() || guides[strand.cardGuide].path.size() < 2 || extents[strand.cardGuide].empty())
					continue;
				auto& map = paintMaps[strand.cardGuide];
				if (!map.made)
					MakePaintMap(painted, strand.cardGuide, map);
				const auto rows = static_cast<uint32_t>(map.rows.size());
				StrandPoint* own = &o_result.points[static_cast<size_t>(s) * points];
				std::copy_n(own, points, grown.begin());

				laid.clear();
				const float spill = kPaintOverlap * (2.0f * Hash01(static_cast<uint32_t>(strand.random * 16777216.0f) ^ 0xA54FF53Au) - 1.0f);
				const float turns = Hash01(static_cast<uint32_t>(strand.random * 16777216.0f) ^ 0x3C6EF372u);
				const auto along = static_cast<uint32_t>(std::max(std::round(strand.length / kPaintRow), 2.0f));
				float row = 0.0f, offset = 0.0f, previousPlace = 0.0f, bare = 0.0f, tipRow = 0.0f;
				size_t end = 0;  // laid points up to where its paint ends
				bool placed = false, wasPainted = false;
				Vec3 past;  // from the row's place to the strand, where it runs on past its own tip
				const uint32_t most = along + static_cast<uint32_t>(kPaintBeyond / kPaintRow) + 1;
				for (uint32_t i = 0; i <= most; ++i) {
					const bool beyond = i > along;
					Vec3 p;
					Vec2 uv;
					float base = static_cast<float>(points - 1);
					if (!beyond) {
						base = static_cast<float>(points - 1) * static_cast<float>(i) / static_cast<float>(along);
						const uint32_t k = std::min(static_cast<uint32_t>(base), points - 2);
						p = Vec3::Lerp(grown[k].position, grown[k + 1].position, base - static_cast<float>(k));
						uv = grown[k].uv + (grown[k + 1].uv - grown[k].uv) * (base - static_cast<float>(k));
						// The row it lies on: on from the last.
						float best = FLT_MAX, found = row;
						const auto from = static_cast<uint32_t>(row);
						const uint32_t to = std::min(placed ? from + 4 : rows - 1, rows - 1);
						for (uint32_t j = from; j <= to; ++j) {
							const Vec3 d = p - map.rows[j].position;
							const float distance = d.LengthSquared();
							if (distance < best) {
								best = distance;
								found = std::clamp(static_cast<float>(j) + d.Dot(map.rows[j].tangent) / kPaintRow, static_cast<float>(j) - 0.5f, static_cast<float>(j) + 0.5f);
							}
						}
						row = std::clamp(found, row, static_cast<float>(rows - 1));
						tipRow = row;
					} else {
						// As much short of the paint's end as it was of the guide's.
						row += 1.0f;
						if (!placed || !wasPainted || row > static_cast<float>(rows - 1))
							break;
					}
					const uint32_t at = std::min(static_cast<uint32_t>(std::lround(row)), rows - 1);
					const auto& here = map.rows[at];
					float place = previousPlace;
					if (!beyond)
						place = (p - here.position).Dot(here.across);
					const float thinned = Smoothstep((static_cast<float>(i) / static_cast<float>(along) - kPaintDeep) / (1.0f - kPaintDeep));
					// Beside its card's edge: in onto the card.
					const float held = std::clamp(place + spill * std::min(3.0f * (1.0f - thinned), 1.0f), -kPaintColumn * static_cast<float>(here.left), kPaintColumn * static_cast<float>(here.right));
					const float settled = Smoothstep(static_cast<float>(i) * kPaintRow / kPaintSettle);
					const Vec3 straight = map.At(at, held).position;
					if (beyond)
						p = straight + past;
					const bool on = here.onCard && (beyond || (p - straight).Length() < kPaintLift + std::abs(place - held) + kPaintOverlap);
					if (!beyond)
						past = p - straight;
					if (on) {
						p -= here.across * ((place - held) * settled);
						// A lock is as deep as it is grown at its root, and thins out to its tip.
						p = straight + (p - straight) * std::lerp(1.0f, kPaintTipDepth, thinned);
						past = p - straight;
						place = held;
						const auto cell = map.At(at, place + offset);
						const float drift = placed ? place - previousPlace : 0.0f;
						offset += (cell.slope * kPaintRow - drift) * cell.weight * settled - offset * (!useCoverage || map.At(at, place).alpha >= settings.coverageThreshold ? kPaintSpring : kPaintLoose) * kPaintRow;
						// Off the paint: to the nearest there is.
						auto now = map.At(at, place + offset);
						if (useCoverage && now.alpha < settings.coverageThreshold) {
							for (float reach = kPaintColumn; reach <= kPaintReach * turns; reach += kPaintColumn) {
								const float a = map.At(at, place + offset - reach).alpha, b = map.At(at, place + offset + reach).alpha;
								if (std::max(a, b) >= settings.coverageThreshold) {
									offset += (a > b ? -1.0f : 1.0f) * std::min(reach, kPaintTurn * kPaintRow) * settled;
									break;
								}
							}
							now = map.At(at, place + offset);
						}
						p += now.position - straight;
						uv = now.uv;
						const bool covered = !useCoverage || now.alpha >= settings.coverageThreshold;
						bare = covered ? 0.0f : bare + kPaintRow;
						wasPainted = wasPainted || covered;
						placed = true;
					} else {
						offset -= offset * std::min(4.0f * kPaintSpring * kPaintRow, 1.0f);
						p += here.across * offset;
						bare = 0.0f;
					}
					previousPlace = place;
					laid.push_back({ p, uv, base, 0.0f });
					// Near its root it only crosses a gap: the hair it is grown for goes on past it.
					if (bare <= 0.0f || static_cast<float>(i) < kPaintEnds * static_cast<float>(along))
						end = laid.size();
					else if (wasPainted && bare > kPaintGap)
						break;
				}
				if (!placed || !wasPainted)
					continue;
				// Strands grown short of the guide's end stay as much short of the paint's.
				if (laid.size() > along + 1 && end > along + 1) {
					const auto shortfall = static_cast<size_t>(std::max(map.guideEnd - tipRow, 0.0f));
					end = std::max<size_t>(along + 1, end - std::min(end, shortfall));
				}
				end = std::min(end, laid.size());
				if (end < 3)
					continue;
				laid.resize(end);
				for (size_t i = 1; i < laid.size(); ++i)
					laid[i].s = laid[i - 1].s + (laid[i].position - laid[i - 1].position).Length();
				const float length = laid.back().s;
				if (length < Limits::kMinStrandLength)
					continue;
				strand.length = length;
				for (uint32_t k = 1, j = 0; k < points; ++k) {
					const float t = static_cast<float>(k) / static_cast<float>(points - 1), target = t * length;
					while (j + 2 < laid.size() && laid[j + 1].s < target)
						++j;
					const float gap = laid[j + 1].s - laid[j].s;
					const float f = gap > 1e-6f ? std::clamp((target - laid[j].s) / gap, 0.0f, 1.0f) : 0.0f;
					const float base = std::lerp(laid[j].base, laid[j + 1].base, f);
					const uint32_t b = std::min(static_cast<uint32_t>(base), points - 2);
					const float g = base - static_cast<float>(b);
					StrandPoint point = grown[g < 0.5f ? b : b + 1];
					point.position = Vec3::Lerp(laid[j].position, laid[j + 1].position, f);
					point.uv = (laid[j + 1].uv - laid[j].uv).Length() < 0.2f ? laid[j].uv + (laid[j + 1].uv - laid[j].uv) * f : laid[f < 0.5f ? j : j + 1].uv;
					if (const Vec3 normal = Vec3::Lerp(grown[b].normal, grown[b + 1].normal, g).Normalized(); normal != kZero)
						point.normal = normal;
					point.t = t;
					own[k] = point;
				}
				own[0].t = 0.0f;
			}
		}

		void Generator::MeasureCurl(Result& o_result) const
		{
			const PaintedAxes painted(mesh.coverage.width, mesh.coverage.height, mesh.coverage.shade, PaintedAxes::kStrand);
			if (painted.Empty() || o_result.strands.empty())
				return;

			// Along each guide, the sine of the angle from its card's flow to the painted strands,
			// less the mean about it (paint running across a card, or locks bending on it, are no
			// curl), and how clearly it is painted.
			struct Line
			{
				std::vector<float> swing, weight;
				std::vector<float> wavy;   // the weight again, where the paint about it swings far enough; else 0
				std::vector<Vec2> beside;  // swing and weight a little across the card
				std::vector<Vec2> uv;
			};
			std::vector<Line> read;
			float allHair = 0.0f, wavyHair = 0.0f;
			std::vector<float> sums, weights;
			for (const auto& guide : guides) {
				if (!GrowsHair(guide))
					continue;
				const auto& path = guide.path;
				const auto steps = static_cast<uint32_t>(path.back().s / kCurlStep);
				if (steps < kCurlMinSteps)
					continue;
				Line line;
				line.swing.assign(steps, 0.0f);
				line.weight.assign(steps, 0.0f);
				line.uv.resize(steps);
				line.beside.resize(steps);
				for (uint32_t i = 0, at = 0; i < steps; ++i) {
					const float s = static_cast<float>(i) * kCurlStep;
					while (at + 2 < path.size() && path[at + 1].s < s)
						++at;
					const float gap = path[at + 1].s - path[at].s;
					const float f = gap > 1e-6f ? std::clamp((s - path[at].s) / gap, 0.0f, 1.0f) : 0.0f;
					const PathSample& nearest = path[f < 0.5f ? at : at + 1];
					if (!OnCard(nearest))
						continue;
					const Triangle& tri = tris[nearest.tri];
					const Vec3 bary = ClampBarycentric(Barycentric(path[at].position * (1.0f - f) + path[at + 1].position * f, Position(tri.v[0]), Position(tri.v[1]), Position(tri.v[2])));
					line.uv[i] = mesh.uvs[tri.v[0]] * bary.x + mesh.uvs[tri.v[1]] * bary.y + mesh.uvs[tri.v[2]] * bary.z;
					const Vec3 flow = FlowAt(tri, bary), side = flow.Cross(tri.normal);
					// The sine, and how clearly it is painted.
					const auto swingAt = [&](const Vec2& a_uv) {
						Vec3 tensor;
						painted.Accumulate(a_uv, 1.0f, tensor);
						float coherence = 0.0f;
						const Vec3 strand = SurfaceDirection(tri, painted.Axis(tensor, coherence));
						const float along = strand.Dot(flow), across = strand.Dot(side);
						const float length = std::sqrt(along * along + across * across);
						return length < 1e-6f ? Vec2() : Vec2((along < 0.0f ? -across : across) / length, coherence * (useCoverage ? std::min(2.0f * mesh.coverage.Sample(a_uv.x, a_uv.y), 1.0f) : 1.0f));
					};
					const Vec2 here = swingAt(line.uv[i]);
					line.swing[i] = here.x;
					line.weight[i] = here.y;
					const float uu = tri.dPdu.Dot(tri.dPdu), uvDot = tri.dPdu.Dot(tri.dPdv), vv = tri.dPdv.Dot(tri.dPdv), det = uu * vv - uvDot * uvDot;
					if (std::abs(det) < 1e-12f)
						continue;
					const float du = tri.dPdu.Dot(side), dv = tri.dPdv.Dot(side);
					const Vec2 apart = Vec2(vv * du - uvDot * dv, uu * dv - uvDot * du) * (kCurlApart / det);
					line.beside[i] = swingAt(line.uv[i] + apart);
				}
				sums.assign(steps + 1, 0.0f);
				weights.assign(steps + 1, 0.0f);
				for (uint32_t i = 0; i < steps; ++i) {
					sums[i + 1] = sums[i] + line.swing[i] * line.weight[i];
					weights[i + 1] = weights[i] + line.weight[i];
				}
				for (uint32_t i = 0; i < steps; ++i) {
					const uint32_t from = i > kCurlTrend ? i - kCurlTrend : 0, to = std::min(i + kCurlTrend + 1, steps);
					const float mean = (sums[to] - sums[from]) / std::max(weights[to] - weights[from], 1e-6f);
					line.swing[i] -= mean;
					line.beside[i].x -= mean;
				}
				for (uint32_t i = 0; i < steps; ++i)
					sums[i + 1] = sums[i] + line.swing[i] * line.swing[i] * line.weight[i];
				line.wavy.assign(steps, 0.0f);
				for (uint32_t i = 0; i < steps; ++i) {
					const uint32_t from = i > kCurlTrend ? i - kCurlTrend : 0, to = std::min(i + kCurlTrend + 1, steps);
					if (sums[to] - sums[from] > kCurlMinSwing * kCurlMinSwing * (weights[to] - weights[from]))
						line.wavy[i] = line.weight[i];
					allHair += line.weight[i];
					wavyHair += line.wavy[i];
				}
				read.push_back(std::move(line));
			}
			if (wavyHair < kCurlMinShare * allHair || allHair * kCurlStep < kCurlMinHair)
				return;

			// How alike the swing is to itself further along the hair, where it is wavy: most unlike
			// half a wave on.
			std::array<double, kCurlLags + 1> alike{}, pairs{};
			for (const auto& line : read) {
				for (uint32_t lag = 0; lag <= kCurlLags; ++lag) {
					for (uint32_t i = lag; i < line.swing.size(); ++i) {
						const float w = line.wavy[i] * line.wavy[i - lag];
						alike[lag] += w * line.swing[i] * line.swing[i - lag];
						pairs[lag] += w;
					}
				}
			}
			// How alike it is beside it on the card: a crimp runs across all of the hair, coiled locks
			// each go their own way.
			double shared = 0.0, own = 0.0;
			for (const auto& line : read) {
				for (uint32_t i = 0; i < line.swing.size(); ++i) {
					const float w = line.wavy[i] * line.beside[i].y;
					shared += w * line.swing[i] * line.beside[i].x;
					own += w * 0.5f * (line.swing[i] * line.swing[i] + line.beside[i].x * line.beside[i].x);
				}
			}
			for (uint32_t lag = 0; lag <= kCurlLags; ++lag)
				alike[lag] /= std::max(pairs[lag], 1e-6);
			const double variance = alike[0];
			uint32_t zero = 1;
			while (zero <= kCurlLags && alike[zero] > 0.0)
				++zero;
			if (variance <= 0.0 || zero > kCurlLags)
				return;
			const auto trough = static_cast<uint32_t>(std::min_element(alike.begin() + zero, alike.begin() + std::min<uint32_t>(3 * zero + 3, kCurlLags + 1)) - alike.begin());
			const auto regularity = static_cast<float>(-alike[trough] / variance);
			const float length = 2.0f * static_cast<float>(trough) * kCurlStep;
			const float swing = std::min(static_cast<float>(std::sqrt(variance)), 0.95f);
			// Hair fanning over a card turns slowly too, and only once: the longer the wave, the
			// more clearly it has to come back.
			const bool coiled = swing > kCoilSwing || shared + kCrimpRegularity * regularity * own < kCrimpShared * own;
			if (length < kCurlMinLength || (coiled && length > kCoilMaxLength) || regularity < kCurlRegularity + kCurlLongRegularity * std::max(length - 2.2f, 0.0f))
				return;

			auto& curl = o_result.paintedCurl;
			curl.length = length;
			// A sine wave this long, or a coil seen from the side, whose slope has this rms.
			curl.amplitude = std::sqrt(2.0f) * swing / std::sqrt(1.0f - swing * swing) * length / (2.0f * kPi);
			curl.coiled = coiled;

			// Where on the texture hair is painted that curly: each strand takes it from what it samples.
			std::vector<Vec2> map(static_cast<size_t>(kCurlMap) * kCurlMap);  // swing squared, weight
			const auto cellOf = [](const Vec2& a_uv, int32_t a_x, int32_t a_y) {
				const auto wrap = [](float a_v, int32_t a_o) { return static_cast<uint32_t>(static_cast<int32_t>((a_v - std::floor(a_v)) * kCurlMap) + a_o + static_cast<int32_t>(kCurlMap)) % kCurlMap; };
				return static_cast<size_t>(wrap(a_uv.y, a_y)) * kCurlMap + wrap(a_uv.x, a_x);
			};
			const uint32_t half = std::max(trough, 1u);
			for (const auto& line : read) {
				const auto steps = static_cast<uint32_t>(line.swing.size());
				sums.assign(steps + 1, 0.0f);
				weights.assign(steps + 1, 0.0f);
				for (uint32_t i = 0; i < steps; ++i) {
					sums[i + 1] = sums[i] + line.swing[i] * line.swing[i] * line.weight[i];
					weights[i + 1] = weights[i] + line.weight[i];
				}
				for (uint32_t i = 0; i < steps; ++i) {
					if (line.weight[i] <= 0.0f)
						continue;
					const uint32_t from = i > half ? i - half : 0, to = std::min(i + half + 1, steps);
					map[cellOf(line.uv[i], 0, 0)] += Vec2(sums[to] - sums[from], weights[to] - weights[from]);
				}
			}
			const uint32_t points = o_result.pointsPerStrand;
			for (uint32_t s = 0; s < o_result.StrandCount(); ++s) {
				auto& strand = o_result.strands[s];
				float last = -1.0f;
				for (uint32_t key = 0; key < strand.curl.size(); ++key) {
					// The points nearer this key than the next.
					Vec2 sum;
					const uint32_t centre = key * (points - 1) / 3, reach = std::max((points - 1) / 6, 1u);
					for (uint32_t i = centre > reach ? centre - reach : 0; i <= std::min(centre + reach, points - 1); ++i) {
						const Vec2 uv = o_result.points[static_cast<size_t>(s) * points + i].uv;
						for (int32_t y = -1; y <= 1; ++y)
							for (int32_t x = -1; x <= 1; ++x)
								sum += map[cellOf(uv, x, y)];
					}
					strand.curl[key] = sum.y > 0.0f ? std::clamp((std::sqrt(sum.x / sum.y) - kCurlFade) / (swing - kCurlFade), 0.0f, 1.0f) : last;
					if (last < 0.0f && strand.curl[key] >= 0.0f)
						std::fill_n(strand.curl.begin(), key, strand.curl[key]);
					last = strand.curl[key];
				}
				if (last < 0.0f)
					strand.curl.fill(1.0f);
			}
		}

		float Generator::CurlShift(const Result& a_result, uint32_t a_strand, uint32_t a_other)
		{
			const uint32_t points = a_result.pointsPerStrand;
			const StrandPoint& middle = a_result.points[static_cast<size_t>(a_strand) * points + points / 2];
			const StrandPoint* other = &a_result.points[static_cast<size_t>(a_other) * points];
			float nearest = FLT_MAX, along = 0.0f;
			for (uint32_t k = 0; k + 1 < points; ++k) {
				const Vec3 d = other[k + 1].position - other[k].position;
				const float f = std::clamp((middle.position - other[k].position).Dot(d) / std::max(d.LengthSquared(), 1e-12f), 0.0f, 1.0f);
				if (const float distance = (other[k].position + d * f - middle.position).LengthSquared(); distance < nearest) {
					nearest = distance;
					along = other[k].t + (other[k + 1].t - other[k].t) * f;
				}
			}
			return a_result.strands[a_other].curlShift + along * a_result.strands[a_other].length - middle.t * a_result.strands[a_strand].length;
		}

		void Generator::AlignWaves(Result& o_result) const
		{
			const uint32_t points = o_result.pointsPerStrand, count = o_result.StrandCount();
			const auto middle = [&](uint32_t a_strand) { return o_result.points[static_cast<size_t>(a_strand) * points + points / 2].position; };
			PointGrid<uint32_t> grid(kWaveReach);
			for (uint32_t s = 0; s < count; ++s) {
				grid.Insert(middle(s), s);
				// The clump sets the plane its strands wave in (along the card at 0) and their phase.
				o_result.strands[s].clumpRandom *= kWaveSpread;
			}
			// Outwards from any strand, nearest first, each in step with the one it was reached from.
			struct Link
			{
				float distance;
				uint32_t strand, from;
				bool operator>(const Link& a_o) const { return std::tie(distance, strand, from) > std::tie(a_o.distance, a_o.strand, a_o.from); }
			};
			std::vector<uint8_t> done(count, 0);
			std::priority_queue<Link, std::vector<Link>, std::greater<>> next;
			std::vector<float> reached(count, FLT_MAX);
			for (uint32_t first = 0; first < count; ++first) {
				if (done[first])
					continue;
				next.push({ 0.0f, first, first });
				while (!next.empty()) {
					const Link link = next.top();
					next.pop();
					if (done[link.strand])
						continue;
					done[link.strand] = 1;
					if (link.from != link.strand)
						o_result.strands[link.strand].curlShift = CurlShift(o_result, link.strand, link.from);
					const Vec3 p = middle(link.strand);
					grid.Query(p, kWaveReach, [&](uint32_t a_other) {
						if (done[a_other])
							return;
						if (const float d = (middle(a_other) - p).LengthSquared(); d < std::min(reached[a_other], kWaveReach * kWaveReach)) {
							reached[a_other] = d;
							next.push({ d, a_other, link.strand });
						}
					});
				}
			}
		}

		void Generator::GatherCoils(Result& o_result) const
		{
			const uint32_t points = o_result.pointsPerStrand, middle = points / 2;
			const float lockSpacing = std::max(kCoilSpacing * o_result.paintedCurl.amplitude, 0.5f);
			const auto at = [&](uint32_t a_strand) { return &o_result.points[static_cast<size_t>(a_strand) * points]; };
			// Halfway down, each strand joins the nearest lock begun so far, or begins one.
			PointGrid<uint32_t> locks(lockSpacing);
			std::vector<uint32_t> lockOf(o_result.StrandCount());
			for (uint32_t s = 0; s < o_result.StrandCount(); ++s) {
				const Vec3 p = at(s)[middle].position;
				float nearest = lockSpacing * lockSpacing;
				lockOf[s] = s;
				locks.Query(p, lockSpacing, [&](uint32_t a_lock) {
					if (const float d = (at(a_lock)[middle].position - p).LengthSquared(); d < nearest) {
						nearest = d;
						lockOf[s] = a_lock;
					}
				});
				if (lockOf[s] == s)
					locks.Insert(p, s);
			}
			for (uint32_t s = 0; s < o_result.StrandCount(); ++s) {
				auto& strand = o_result.strands[s];
				strand.clumpRandom = Hash01(lockOf[s] * 0x9E3779B9u + settings.seed);
				if (lockOf[s] == s)
					continue;
				StrandPoint* own = at(s);
				const StrandPoint* lock = at(lockOf[s]);
				Vec3 previous = own[0].position;  // before it moved
				for (uint32_t i = 1; i < points; ++i) {
					const Vec3 p = own[i].position;
					const Vec3 tangent = ((i + 1 < points ? own[i + 1].position : p) - previous).Normalized();
					previous = p;
					Vec3 pull;
					float nearest = FLT_MAX;
					for (uint32_t k = 0; k + 1 < points; ++k) {
						const Vec3 d = lock[k + 1].position - lock[k].position;
						const float f = std::clamp((p - lock[k].position).Dot(d) / std::max(d.LengthSquared(), 1e-12f), 0.0f, 1.0f);
						const Vec3 to = lock[k].position + d * f - p;
						if (const float distance = to.LengthSquared(); distance < nearest) {
							nearest = distance;
							pull = to;
						}
					}
					// Sideways only, so a strand keeps its length past a shorter lock's end.
					pull -= tangent * pull.Dot(tangent);
					const float reach = pull.Length();
					if (reach > lockSpacing)
						pull *= lockSpacing / reach;
					own[i].position = p + pull * (kCoilPull * strand.curl[std::min(3 * i / (points - 1), 3u)] * Smoothstep(2.0f * own[i].t));
				}
				float length = 0.0f;
				own[0].t = 0.0f;
				for (uint32_t i = 1; i < points; ++i)
					own[i].t = length += (own[i].position - own[i - 1].position).Length();
				for (uint32_t i = 1; i < points; ++i)
					own[i].t /= std::max(length, 1e-6f);
				strand.length = length;

				strand.curlShift = CurlShift(o_result, s, lockOf[s]);
			}
		}

		void Generator::Unfold(Result& o_result) const
		{
			const uint32_t points = o_result.pointsPerStrand;
			if (points < 4 || o_result.stats.seedingUsed == Seeding::Area)
				return;
			std::vector<uint8_t> sharp(points);
			std::vector<StrandPoint> laid(points);
			std::vector<float> arc(points);
			for (uint32_t s = 0; s < o_result.StrandCount(); ++s) {
				StrandPoint* p = &o_result.points[static_cast<size_t>(s) * points];
				const auto mark = [&] {
					bool any = false;
					std::ranges::fill(sharp, uint8_t{ 0 });
					for (uint32_t i = 1; i + 1 < points; ++i) {
						const Vec3 a = p[i].position - p[i - 1].position, b = p[i + 1].position - p[i].position;
						if (a.Dot(b) >= kFoldedBack * a.Length() * b.Length())
							continue;
						any = true;
						for (uint32_t k = i > 2 ? i - 2 : 1; k <= std::min(i + 2, points - 2); ++k)
							sharp[k] = 1;
					}
					return any;
				};
				bool folded = false;
				for (uint32_t pass = 0; pass < kUnfoldPasses && mark(); ++pass) {
					folded = true;
					for (uint32_t i = 0; i < points; ++i)
						laid[i].position = p[i].position;
					for (uint32_t i = 1; i + 1 < points; ++i)
						if (sharp[i])
							p[i].position = laid[i].position * 0.5f + (laid[i - 1].position + laid[i + 1].position) * 0.25f;
				}
				if (!folded)
					continue;
				// Its points spread evenly again over what is left.
				arc[0] = 0.0f;
				for (uint32_t i = 1; i < points; ++i)
					arc[i] = arc[i - 1] + (p[i].position - p[i - 1].position).Length();
				const float length = arc[points - 1];
				if (length < 1e-4f)
					continue;
				std::copy_n(p, points, laid.begin());
				for (uint32_t i = 1, j = 0; i + 1 < points; ++i) {
					const float target = length * static_cast<float>(i) / static_cast<float>(points - 1);
					while (j + 2 < points && arc[j + 1] < target)
						++j;
					const float gap = arc[j + 1] - arc[j];
					const float f = gap > 1e-6f ? std::clamp((target - arc[j]) / gap, 0.0f, 1.0f) : 0.0f;
					const float t = p[i].t;
					p[i] = laid[f < 0.5f ? j : j + 1];
					p[i].t = t;
					p[i].position = Vec3::Lerp(laid[j].position, laid[j + 1].position, f);
					p[i].normal = Vec3::Lerp(laid[j].normal, laid[j + 1].normal, f).Normalized();
					if (p[i].normal == kZero)
						p[i].normal = laid[j].normal;
					if (const Vec2 along = laid[j + 1].uv - laid[j].uv; along.Length() < 0.2f)
						p[i].uv = laid[j].uv + along * f;
				}
				o_result.strands[s].length = length;
			}
		}

		void Generator::HoldHair(Result& o_result) const
		{
			const uint32_t points = o_result.pointsPerStrand;
			if (points < 2 || o_result.stats.seedingUsed == Seeding::Area)
				return;
			for (auto& p : o_result.points) {
				const float z = (p.position - o_result.scalp.centre).Normalized().z;
				p.hold = LyingHold(z, o_result.scalp.Height(p.position));
			}
			// Stubble and scraps are too short to swing.
			for (uint32_t s = 0; s < o_result.StrandCount(); ++s) {
				const float still = 1.0f - Smoothstep((o_result.strands[s].length - kStillLength) / kStillLength);
				if (still > 0.0f)
					for (uint32_t i = 0; i < points; ++i) {
						float& hold = o_result.points[static_cast<size_t>(s) * points + i].hold;
						hold = std::lerp(hold, 1.0f, still);
					}
			}

			// A headband presses the hair under it to the head, all the way from its roots: loose there, it
			// would swing through the band.
			{
				PointGrid<std::pair<Vec3, uint32_t>> bands(kBandPress);
				bool found = false;
				for (uint32_t t = 0; t < tris.size(); ++t) {
					if (!tris[t].ornament || regionOf[t] != Region::Cards || triHeight[t] >= kPatchHeight)
						continue;
					const auto& tri = tris[t];
					const Vec3 a = Position(tri.v[0]), b = Position(tri.v[1]), c = Position(tri.v[2]);
					const float longest = std::sqrt(std::max({ (b - a).LengthSquared(), (c - b).LengthSquared(), (a - c).LengthSquared() }));
					const auto rows = static_cast<uint32_t>(std::clamp(std::ceil(longest / kAnchorStep), 1.0f, 64.0f));
					for (uint32_t i = 0; i <= rows; ++i)
						for (uint32_t j = 0; i + j <= rows; ++j) {
							const float u = static_cast<float>(i) / static_cast<float>(rows), v = static_cast<float>(j) / static_cast<float>(rows);
							const Vec3 p = a * (1.0f - u - v) + b * u + c * v;
							bands.Insert(p, { p, t });
							found = true;
						}
				}
				for (uint32_t s = 0; found && s < o_result.StrandCount(); ++s) {
					StrandPoint* p = &o_result.points[static_cast<size_t>(s) * points];
					uint32_t last = 0;
					for (uint32_t i = 1; i < points; ++i) {
						const float height = o_result.scalp.Height(p[i].position);
						bool pressed = false;
						bands.Query(p[i].position, kBandPress, [&](const std::pair<Vec3, uint32_t>& a_b) {
							pressed = pressed || ((a_b.first - p[i].position).LengthSquared() < kBandPress * kBandPress && height < triHeight[a_b.second] + kBandOver);
						});
						last = pressed ? i : last;
					}
					for (uint32_t i = 0; last > 0 && i <= last; ++i)
						p[i].hold = 1.0f;
				}
			}

			// Hair that runs into kept hair is held by it: its end rides on what it runs into.
			PointGrid<std::pair<Vec3, uint32_t>> kept(kAnchorReach);
			bool any = false;
			for (uint32_t t = 0; t < tris.size(); ++t) {
				if (regionOf[t] == Region::Strands || !HasCoverage(t))
					continue;
				const auto& tri = tris[t];
				const Vec3 a = Position(tri.v[0]), b = Position(tri.v[1]), c = Position(tri.v[2]);
				const float longest = std::sqrt(std::max({ (b - a).LengthSquared(), (c - b).LengthSquared(), (a - c).LengthSquared() }));
				const auto rows = static_cast<uint32_t>(std::clamp(std::ceil(longest / kAnchorStep), 1.0f, 64.0f));
				for (uint32_t i = 0; i <= rows; ++i)
					for (uint32_t j = 0; i + j <= rows; ++j) {
						const float u = static_cast<float>(i) / static_cast<float>(rows), v = static_cast<float>(j) / static_cast<float>(rows);
						const Vec3 p = a * (1.0f - u - v) + b * u + c * v;
						if (Covered(t, p)) {
							kept.Insert(p, { p, t });
							any = true;
						}
					}
			}
			if (!any)
				return;
			for (uint32_t s = 0; s < o_result.StrandCount(); ++s) {
				const float length = o_result.strands[s].length;
				if (length < kAnchoredStrand)
					continue;
				StrandPoint* p = &o_result.points[static_cast<size_t>(s) * points];
				const Vec3 tip = p[points - 1].position;
				uint32_t from = points - 2;
				while (from > 0 && (tip - p[from].position).LengthSquared() < 1.0f)
					--from;
				const Vec3 along = (tip - p[from].position).Normalized();
				const Vec3 ahead = tip + along * kAnchorAhead;
				float nearest = kAnchorReach * kAnchorReach;
				uint32_t onto = Strand::kNone;
				Vec3 at;
				kept.Query(ahead, kAnchorReach, [&](const std::pair<Vec3, uint32_t>& a_k) {
					const float d = (a_k.first - ahead).LengthSquared();
					if (d >= nearest || tris[a_k.second].flow.Normalized().Dot(along) < kAnchorAlong)
						return;
					nearest = d;
					onto = a_k.second;
					at = a_k.first;
				});
				if (onto == Strand::kNone)
					continue;
				PointAttributes skin = Attributes(onto, at);
				if (regionOf[onto] == Region::Chain && chainOf[onto] >= 0) {
					if (!settings.carryCards) {
						ChainSkin(static_cast<uint32_t>(chainOf[onto]), at, skin.bones, skin.weights);
					} else {
						// The braid is a strand itself (RopeChains): only where it is held can it hold hair.
						float whole = 0.0f, pinned = 0.0f;
						if (leads[chainOf[onto]].strand != Strand::kNone ||
							ChainPosition(chains[chainOf[onto]], at, whole, pinned) > pinned + kCarrySeam)
							continue;
					}
				}
				const float over = std::min(kAnchorLength, kAnchorShare * length);
				for (uint32_t i = 1; i < points; ++i) {
					// The last segment lies wholly on it: its direction is held as well as its end.
					const float left = i + 2 >= points ? 0.0f : (1.0f - p[i].t) * length;
					const float x = std::clamp(1.0f - left / over, 0.0f, 1.0f);
					const float share = x * x * (3.0f - 2.0f * x);
					if (share <= 0.0f)
						continue;
					p[i].hold = std::lerp(p[i].hold, 1.0f, share);
					MixSkin(p[i].bones, p[i].weights, skin.bones, skin.weights, share);
				}
			}
		}

		void Generator::FindLeads(const Result& a_result)
		{
			leads.assign(chains.size(), {});
			const uint32_t points = a_result.pointsPerStrand;
			if (points < 2 || a_result.stats.seedingUsed == Seeding::Area)
				return;
			for (size_t c = 0; c < chains.size(); ++c) {
				const auto& chain = chains[c];
				const uint32_t held = std::min<uint32_t>(std::max(chain.pinnedJoints, 1u), static_cast<uint32_t>(chain.joints.size()) - 1) - 1;
				const Vec3 top = chain.joints[held], along = (chain.joints[held + 1] - top).Normalized();
				if (a_result.scalp.Height(top) < kLeadHeight)
					continue;
				// The strand that comes nearest its top, from the scalp and running into it.
				const float reach = chain.radius + kLeadReach;
				float best = reach * reach;
				for (uint32_t s = 0; s < a_result.StrandCount(); ++s) {
					const StrandPoint* p = &a_result.points[static_cast<size_t>(s) * points];
					if (a_result.scalp.Height(p[0].position) >= kHangingHeight || std::ranges::any_of(p[0].bones, [&](uint16_t a_b) { return a_b >= chainBoneBase; }))
						continue;
					for (uint32_t i = 1; i < points; ++i) {
						const float d = (p[i].position - top).LengthSquared();
						if (d < best && (p[i].position - p[i - 1].position).Dot(along) > 0.0f) {
							best = d;
							leads[c] = { s, i, held };
						}
					}
				}
			}
		}

		void Generator::RopeChains(Result& io_result) const
		{
			if (chains.empty())
				return;
			uint32_t points = io_result.pointsPerStrand;
			const auto chainAt = [&](const StrandPoint& a_p) {
				for (size_t k = 0; k < 4; ++k)
					if (a_p.weights[k] > 0.0f && a_p.bones[k] >= chainBoneBase)
						for (size_t c = 0; c < chains.size(); ++c)
							if (a_p.bones[k] - chains[c].firstBone < chains[c].joints.size())
								return static_cast<int32_t>(c);
				return -1;
			};
			// Its line: the joints, then the longest hair growing from its end.
			std::vector<std::vector<Vec3>> middles(chains.size());
			for (size_t c = 0; c < chains.size(); ++c)
				middles[c] = chains[c].joints;
			const bool area = io_result.stats.seedingUsed == Seeding::Area;
			std::vector<Strand> strands;
			std::vector<StrandPoint> all;
			std::vector<std::pair<float, uint32_t>> tails(chains.size(), { 0.0f, 0u });
			for (uint32_t s = 0; s < io_result.StrandCount(); ++s) {
				const StrandPoint* p = &io_result.points[static_cast<size_t>(s) * points];
				if (const int32_t c = chainAt(p[0]); c >= 0) {
					if (io_result.strands[s].length > tails[c].first)
						tails[c] = { io_result.strands[s].length, s };
				} else if (!area) {
					// (Hair too short to swing carries nothing.)
					strands.push_back(io_result.strands[s]);
					all.insert(all.end(), p, p + points);
				}
			}
			for (size_t c = 0; c < chains.size(); ++c) {
				if (tails[c].first <= 0.0f)
					continue;
				auto& line = middles[c];
				// Onwards is the way its lower half has run: the end itself may curl to any side, or up.
				const Vec3 end = line.back(), along = (end - line[line.size() / 2 - (line.size() > 3 ? 0 : 1)]).Normalized();
				const StrandPoint* p = &io_result.points[static_cast<size_t>(tails[c].second) * points];
				float furthest = 0.0f;
				for (uint32_t i = 1; i < points; ++i) {
					const float on = (p[i].position - end).Dot(along);
					if (on < furthest - chains[c].radius)
						break;  // it turns back
					if (on > 0.5f)
						line.push_back(p[i].position);
					furthest = std::max(furthest, on);
				}
			}
			// The line of a braid hanging from loose hair begins on the scalp, with the strand it grows out of.
			std::vector<std::vector<StrandPoint>> led(chains.size());
			for (size_t c = 0; c < chains.size(); ++c) {
				if (leads[c].strand == Strand::kNone)
					continue;
				const StrandPoint* p = &io_result.points[static_cast<size_t>(leads[c].strand) * points];
				const Vec3 off = middles[c][leads[c].joint] - p[leads[c].point].position;
				led[c].assign(p, p + leads[c].point);
				std::vector<Vec3> line;
				for (uint32_t i = 0; i < leads[c].point; ++i) {
					led[c][i].position += off * Smoothstep(static_cast<float>(i) / static_cast<float>(leads[c].point));
					line.push_back(led[c][i].position);
				}
				line.insert(line.end(), middles[c].begin() + leads[c].joint, middles[c].end());
				middles[c] = std::move(line);
			}

			if (all.empty()) {
				float longest = 0.0f;
				for (const auto& line : middles) {
					float length = 0.0f;
					for (size_t i = 1; i < line.size(); ++i)
						length += (line[i] - line[i - 1]).Length();
					longest = std::max(longest, length);
				}
				points = std::clamp(static_cast<uint32_t>(std::ceil(longest / settings.segmentLength)) + 1, Limits::kMinPointsPerStrand, Limits::kMaxPointsPerStrand);
				io_result.pointsPerStrand = points;
			}
			for (size_t c = 0; c < chains.size(); ++c) {
				const auto& line = middles[c];
				float length = 0.0f, pinned = 0.0f;
				std::vector<float> arc(line.size(), 0.0f);
				for (size_t i = 1; i < line.size(); ++i) {
					arc[i] = length += (line[i] - line[i - 1]).Length();
					if (led[c].empty() && i < chains[c].pinnedJoints)
						pinned = length;
				}
				Strand strand;
				strand.length = length;
				strand.random = Hash01(static_cast<uint32_t>(c) + settings.seed);
				strand.clumpRandom = strand.random;
				strand.curl = {};
				strand.chain = static_cast<int32_t>(c);
				// A beam bends over at a length that goes with its thickness to the power 2/3.
				strand.stiffness = std::clamp(std::cbrt(chains[c].radius * chains[c].radius / (kLooseLock * kLooseLock)), 1.0f, kStiffestRope);
				strands.push_back(strand);
				for (uint32_t i = 0, j = 0; i < points; ++i) {
					StrandPoint point;
					point.t = static_cast<float>(i) / static_cast<float>(points - 1);
					const float s = point.t * length;
					while (j + 2 < line.size() && arc[j + 1] < s)
						++j;
					const float gap = arc[j + 1] - arc[j];
					point.position = Vec3::Lerp(line[j], line[j + 1], gap > 1e-6f ? std::clamp((s - arc[j]) / gap, 0.0f, 1.0f) : 0.0f);
					if (!led[c].empty() && s < arc[led[c].size()]) {
						// On the strand it grows out of, it is that strand.
						const size_t next = std::min<size_t>(j + 1, led[c].size() - 1);
						const float f = next > j && gap > 1e-6f ? std::clamp((s - arc[j]) / gap, 0.0f, 1.0f) : 0.0f;
						const StrandPoint &from = led[c][std::min<size_t>(j, led[c].size() - 1)], &to = led[c][next];
						point.uv = from.uv;
						point.normal = Vec3::Lerp(from.normal, to.normal, f).Normalized();
						point.bones = from.bones;
						point.weights = from.weights;
						MixSkin(point.bones, point.weights, to.bones, to.weights, f);
						point.hold = std::lerp(from.hold, to.hold, f);
						all.push_back(point);
						continue;
					}
					// It is skinned as its own hair is there.
					uint32_t nearest = Strand::kNone;
					float best = FLT_MAX;
					for (uint32_t t = 0; t < tris.size(); ++t)
						if (chainOf[t] == static_cast<int32_t>(c) && regionOf[t] == Region::Chain)
							if (const float d = (triCentre[t] - point.position).LengthSquared(); d < best) {
								best = d;
								nearest = t;
							}
					if (nearest != Strand::kNone) {
						const PointAttributes own = Attributes(nearest, point.position);
						point.uv = own.uv;
						point.normal = own.normal;
						point.bones = own.bones;
						point.weights = own.weights;
					} else {
						point.normal = (point.position - headCentre).Normalized();
						point.bones[0] = static_cast<uint16_t>(std::max(chains[c].parentBone, 0));
						point.weights[0] = 1.0f;
					}
					point.hold = led[c].empty() ? 1.0f - Smoothstep((s - pinned) / (kCarrySeam + kRopeRoot * chains[c].radius)) : 0.0f;
					all.push_back(point);
				}
			}
			io_result.strands = std::move(strands);
			io_result.points = std::move(all);
		}

		void Generator::CarryCards(Result& io_result) const
		{
			auto& vertices = io_result.cardVertices;
			auto& indices = io_result.cardIndices;
			const uint32_t points = io_result.pointsPerStrand;
			const auto trim = [&] {
				io_result.strands.resize(std::min<size_t>(io_result.strands.size(), io_result.guideCount));
				io_result.points.resize(io_result.strands.size() * points);
			};
			std::vector<uint32_t> ropeOf(chains.size(), Strand::kNone);  // each braid's strand
			for (uint32_t s = 0; s < io_result.guideCount && s < io_result.StrandCount(); ++s)
				if (const int32_t chain = io_result.strands[s].chain; chain >= 0)
					ropeOf[chain] = s;
			const bool area = io_result.stats.seedingUsed == Seeding::Area;
			if (io_result.strands.empty() || io_result.guideCount == 0 || points < 3 || (area && std::ranges::all_of(ropeOf, [](uint32_t a_s) { return a_s == Strand::kNone; }))) {
				// Hair too short to swing: its cards, going with their bones.
				for (uint32_t t = 0, at = 0; t < tris.size() && at < indices.size(); ++t)
					if (std::ranges::all_of(tris[t].v, [&](uint32_t v) { return v < mesh.positions.size(); }))
						for (int k = 0; k < 3; ++k, ++at)
							vertices[indices[at]].flow += tris[t].flow * tris[t].area;
				for (auto& vertex : vertices)
					vertex.flow = vertex.flow.Normalized();
				trim();
				return;
			}

			// A tie, bead or band on hair that swings goes with that hair: with the strand through its middle.
			std::unordered_map<uint32_t, uint32_t> bandOf;  // per position in a kept piece: the first, whose strand is...
			std::unordered_map<uint32_t, uint32_t> bandRope;
			if (!area) {
				const auto find = [&](uint32_t a_x) {
					while (bandOf[a_x] != a_x)
						a_x = bandOf[a_x] = bandOf[bandOf[a_x]];
					return a_x;
				};
				struct Piece
				{
					Vec3 centre;
					float area = 0.0f, reach = 0.0f;
				};
				const auto eachKept = [&](auto&& a_do) {
					for (uint32_t t = 0; t < tris.size(); ++t)
						if (regionOf[t] == Region::Cards && std::ranges::all_of(tris[t].v, [&](uint32_t v) { return v < mesh.positions.size(); }))
							a_do(t);
				};
				eachKept([&](uint32_t t) {
					for (uint32_t v : tris[t].v)
						bandOf.try_emplace(positionId[v], positionId[v]);
					for (int k = 1; k < 3; ++k)
						bandOf[find(positionId[tris[t].v[k]])] = find(positionId[tris[t].v[0]]);
				});
				const auto measure = [&] {
					std::unordered_map<uint32_t, Piece> found;
					eachKept([&](uint32_t t) {
						auto& piece = found[find(positionId[tris[t].v[0]])];
						piece.centre += triCentre[t] * tris[t].area;
						piece.area += tris[t].area;
					});
					eachKept([&](uint32_t t) {
						auto& piece = found[find(positionId[tris[t].v[0]])];
						piece.reach = std::max(piece.reach, (triCentre[t] - piece.centre / std::max(piece.area, 1e-12f)).Length());
					});
					return found;
				};

				// The parts of a bow are sheets of their own that touch: together they are one piece,
				// unless they add up to a garland.
				std::unordered_set<uint32_t> bows;
				const auto cellKey = [](const Vec3& a_p, int a_x, int a_y, int a_z) {
					const auto q = [](float a_v, int a_step) { return static_cast<uint64_t>((static_cast<int64_t>(std::floor(a_v / kCarryBowGap)) + a_step) & 0x1FFFFF); };
					return q(a_p.x, a_x) | (q(a_p.y, a_y) << 21) | (q(a_p.z, a_z) << 42);
				};
				const auto eachBeside = [&](const std::unordered_map<uint64_t, uint32_t>& a_cells, const Vec3& a_p, auto&& a_do) {
					for (int k = 0; k < 27; ++k)
						if (const auto beside = a_cells.find(cellKey(a_p, k % 3 - 1, k / 3 % 3 - 1, k / 9 - 1)); beside != a_cells.end())
							a_do(beside->second);
				};
				{
					auto apart = bandOf;
					for (auto& [position, first] : apart)
						first = find(position);
					std::unordered_map<uint64_t, uint32_t> cells;
					std::unordered_set<uint32_t> ornaments;
					eachKept([&](uint32_t t) {
						if (!tris[t].ornament)
							return;
						for (uint32_t v : tris[t].v) {
							ornaments.insert(positionId[v]);
							const Vec3 p = Position(v);
							eachBeside(cells, p, [&](uint32_t a_beside) { bandOf[find(positionId[v])] = find(a_beside); });
							cells.try_emplace(cellKey(p, 0, 0, 0), positionId[v]);
						}
					});
					const auto together = measure();
					for (auto& [position, first] : apart) {
						const uint32_t bow = find(position);
						if (ornaments.contains(position) && together.at(bow).reach <= kCarryBowReach)
							bows.insert(first = bow);
					}
					bandOf = std::move(apart);
				}
				const auto pieces = measure();
				for (const auto& [first, piece] : pieces) {
					if (piece.reach > (bows.contains(first) ? kCarryBowReach : kCarryBandReach) || piece.area <= 0.0f)
						continue;
					const Vec3 centre = piece.centre / piece.area;
					float nearest = kCarryBand * kCarryBand, hold = 1.0f;
					uint32_t strand = 0;
					for (uint32_t s = 0; s < io_result.StrandCount(); ++s)
						for (uint32_t i = 0; i < points; ++i)
							if (const auto& p = io_result.points[static_cast<size_t>(s) * points + i]; (p.position - centre).LengthSquared() < nearest) {
								nearest = (p.position - centre).LengthSquared();
								hold = p.hold;
								strand = s;
							}
					if (hold < kCarryBandHold)
						bandRope[first] = io_result.strands[strand].guide;
				}

				// A bow whose middle is no hair that swings, but sits on a tie that does, goes with the tie.
				{
					std::unordered_map<uint64_t, uint32_t> knots;
					eachKept([&](uint32_t t) {
						if (const auto rope = bandRope.find(find(positionId[tris[t].v[0]])); rope != bandRope.end() && !tris[t].ornament)
							for (uint32_t v : tris[t].v)
								knots.try_emplace(cellKey(Position(v), 0, 0, 0), rope->second);
					});
					eachKept([&](uint32_t t) {
						if (const uint32_t bow = find(positionId[tris[t].v[0]]); !knots.empty() && bows.contains(bow))
							for (uint32_t v : tris[t].v)
								eachBeside(knots, Position(v), [&](uint32_t a_rope) { bandRope.try_emplace(bow, a_rope); });
					});
				}
				for (auto& [position, first] : bandOf)
					first = find(position);
			}

			// The way the hair runs at each vertex, which of them kept cards use, and which braids do.
			const auto bandAt = [&](uint32_t a_position) {
				const auto first = bandOf.find(a_position);
				const auto found = first != bandOf.end() ? bandRope.find(first->second) : bandRope.end();
				return found != bandRope.end() ? found->second : Strand::kNone;
			};
			std::vector<Vec3> flow(vertices.size());
			// The same to light the hair by, where root and tip are alike: pieces running opposite ways that
			// meet (a mirrored texture) are turned to agree, or they would cancel out.
			std::vector<Vec3> line(vertices.size());
			std::vector<uint32_t> rope(vertices.size(), Strand::kNone);
			std::vector<uint8_t> kept(vertices.size(), 0);
			std::vector<uint8_t> loose;  // per triangle
			loose.reserve(indices.size() / 3);
			for (uint32_t t = 0, at = 0; t < tris.size() && at < indices.size(); ++t) {
				if (std::ranges::any_of(tris[t].v, [&](uint32_t v) { return v >= mesh.positions.size(); }))
					continue;  // BuildCards left it out
				const uint32_t ownRope = regionOf[t] == Region::Chain && chainOf[t] >= 0 ? ropeOf[chainOf[t]] :
				                         regionOf[t] == Region::Cards                    ? bandAt(positionId[tris[t].v[0]]) :
				                                                                           Strand::kNone;
				const bool isLoose = (regionOf[t] == Region::Strands && !area) || ownRope != Strand::kNone;
				loose.push_back(isLoose);
				Vec3 way = tris[t].flow;
				if (way.LengthSquared() < 1e-6f && tris[t].sameAs >= 0)
					way = tris[tris[t].sameAs].flow;
				for (int k = 0; k < 3; ++k, ++at) {
					flow[indices[at]] += way * tris[t].area;
					line[indices[at]] += way * (line[indices[at]].Dot(way) < 0.0f ? -tris[t].area : tris[t].area);
					kept[indices[at]] |= !isLoose;
					if (ownRope != Strand::kNone)
						rope[indices[at]] = ownRope;
				}
			}

			// One place, whichever triangles, sides and texture seams meet there: it moves as one.
			const auto placeKey = [](const Vec3& a_p) {
				const auto q = [](float a_v) { return static_cast<uint64_t>(static_cast<int64_t>(std::lround(a_v * kWeldScale)) & 0x1FFFFF); };
				return q(a_p.x) | (q(a_p.y) << 21) | (q(a_p.z) << 42);
			};

			// Cards are modelled in long quads. Each edge longer than kCarryEdge is halved, whatever
			// triangle asks, so triangles sharing it stay joined. The far side of a card is often a copy of it
			// wound the other way round: both must be divided alike, or they come through each other.
			{
				const auto before = [](const Vec3& a_a, const Vec3& a_b) {
					return a_a.x != a_b.x ? a_a.x < a_b.x : a_a.y != a_b.y ? a_a.y < a_b.y :
					                                                         a_a.z < a_b.z;
				};
				std::unordered_map<uint64_t, uint32_t> middles;
				const auto middle = [&](uint32_t a_i, uint32_t a_j) -> int32_t {
					if ((vertices[a_i].position - vertices[a_j].position).LengthSquared() <= kCarryEdge * kCarryEdge)
						return -1;
					const auto [lo, hi] = std::minmax(a_i, a_j);
					const auto [it, inserted] = middles.try_emplace((static_cast<uint64_t>(lo) << 32) | hi, static_cast<uint32_t>(vertices.size()));
					if (inserted) {
						if (vertices.size() >= kMaxCarryVertices) {
							middles.erase(it);
							return -1;
						}
						const CardVertex a = vertices[lo], b = vertices[hi];
						CardVertex m = a;
						m.position = (a.position + b.position) * 0.5f;
						m.normal = (a.normal + b.normal) * 0.5f;
						m.tangent = (a.tangent + b.tangent) * 0.5f;
						m.bitangent = (a.bitangent + b.bitangent) * 0.5f;
						m.uv = (a.uv + b.uv) * 0.5f;
						for (size_t k = 0; k < 4; ++k)
							m.colour[k] = static_cast<uint8_t>((a.colour[k] + b.colour[k] + 1) / 2);
						MixSkin(m.bones, m.weights, b.bones, b.weights, 0.5f);
						vertices.push_back(m);
						flow.push_back(flow[lo] + flow[hi]);
						line.push_back(line[lo] + (line[lo].Dot(line[hi]) < 0.0f ? -line[hi] : line[hi]));
						kept.push_back(kept[lo] && kept[hi]);
						rope.push_back(rope[lo] == rope[hi] ? rope[lo] : Strand::kNone);
					}
					return static_cast<int32_t>(it->second);
				};
				std::vector<uint32_t> out;
				std::vector<uint8_t> outLoose;
				std::vector<std::array<uint32_t, 3>> stack;
				for (size_t t = 0; t < loose.size(); ++t) {
					stack.assign(1, { indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2] });
					while (!stack.empty()) {
						const auto v = stack.back();
						stack.pop_back();
						const std::array<int32_t, 3> m{ middle(v[0], v[1]), middle(v[1], v[2]), middle(v[2], v[0]) };
						const auto count = std::ranges::count_if(m, [](int32_t a_m) { return a_m >= 0; });
						if (count == 0) {
							out.insert(out.end(), v.begin(), v.end());
							outLoose.push_back(loose[t]);
							continue;
						}
						const auto at = [&](int a_k) { return static_cast<uint32_t>(m[a_k]); };
						if (count == 3) {
							stack.push_back({ at(0), at(1), at(2) });
							stack.push_back({ at(2), at(1), v[2] });
							stack.push_back({ at(0), v[1], at(1) });
							stack.push_back({ v[0], at(0), at(2) });
							continue;
						}
						for (int k = 0; k < 3; ++k) {
							const uint32_t a = v[k], b = v[(k + 1) % 3], c = v[(k + 2) % 3];
							if (count == 1 && m[k] >= 0) {
								stack.push_back({ at(k), b, c });
								stack.push_back({ a, at(k), c });
								break;
							}
							if (count == 2 && m[k] >= 0 && m[(k + 1) % 3] >= 0) {
								// The edge from c to a stays whole.
								const uint32_t ab = at(k), bc = at((k + 1) % 3);
								stack.push_back({ ab, b, bc });
								const Vec3 &pa = vertices[a].position, &pc = vertices[c].position;
								const float fromA = (pa - vertices[bc].position).LengthSquared(), fromC = (pc - vertices[ab].position).LengthSquared();
								if (fromA != fromC ? fromA < fromC : before(pa, pc)) {
									stack.push_back({ a, ab, bc });
									stack.push_back({ a, bc, c });
								} else {
									stack.push_back({ a, ab, c });
									stack.push_back({ ab, bc, c });
								}
								break;
							}
						}
					}
				}
				indices = std::move(out);
				loose = std::move(outLoose);
			}

			struct Place
			{
				Vec3 position, flow;
				struct Share
				{
					uint32_t guide;
					float weight;
					float along;  // where on the guide, in points
				};
				std::vector<Share> guides;
				float share = 1.0f;             // how much of its guides' motion it takes
				uint32_t rope = Strand::kNone;  // the strand of the braid it is part of
				bool fixed = false;             // on kept cards
				std::vector<uint32_t> beside;   // the vertices its card's edges lead to
				struct Link
				{
					uint32_t place;
					float weight;
				};
				std::vector<Link> links;  // what it moves with: those, and the cards it lies on or under
				float held = 0.0f;        // like the links' weights: how much of what is beside it is kept
			};
			std::vector<Place> places;
			std::vector<uint32_t> placeOf(vertices.size());
			{
				std::unordered_map<uint64_t, uint32_t> found;
				for (uint32_t v = 0; v < vertices.size(); ++v) {
					const auto [it, inserted] = found.try_emplace(placeKey(vertices[v].position), static_cast<uint32_t>(places.size()));
					placeOf[v] = it->second;
					if (inserted) {
						places.emplace_back();
						places.back().position = vertices[v].position;
					}
					auto& place = places[it->second];
					place.flow += flow[v];
					place.fixed |= kept[v] != 0;
					if (rope[v] != Strand::kNone)
						place.rope = rope[v];
				}
				for (size_t t = 0; t < loose.size(); ++t) {
					if (!loose[t])
						continue;
					for (int k = 0; k < 3; ++k) {
						const uint32_t a = placeOf[indices[t * 3 + k]], b = placeOf[indices[t * 3 + (k + 1) % 3]];
						if (a == b)
							continue;
						if (std::ranges::find(places[a].beside, b) == places[a].beside.end())
							places[a].beside.push_back(b);
						if (std::ranges::find(places[b].beside, a) == places[b].beside.end())
							places[b].beside.push_back(a);
					}
				}
			}

			// Hair is laid in cards close over one another, which must stay in that order as they move: were
			// they carried by other guides, or differently by the same, one would come through the other.
			{
				std::vector<uint32_t> sheet(places.size(), Strand::kNone), queue;
				PointGrid<uint32_t> grid(kCarryLayerReach);
				for (uint32_t i = 0; i < places.size(); ++i) {
					if (places[i].beside.empty())
						continue;
					if (!places[i].fixed)
						grid.Insert(places[i].position, i);
					if (sheet[i] != Strand::kNone)
						continue;
					sheet[i] = i;
					queue.assign(1, i);
					while (!queue.empty()) {
						const uint32_t at = queue.back();
						queue.pop_back();
						for (uint32_t b : places[at].beside)
							if (sheet[b] == Strand::kNone) {
								sheet[b] = i;
								queue.push_back(b);
							}
					}
				}
				std::vector<std::pair<float, uint32_t>> layers;
				for (uint32_t i = 0; i < places.size(); ++i) {
					auto& place = places[i];
					for (uint32_t b : place.beside)
						place.links.push_back({ b, 1.0f });
					if (place.fixed || place.beside.empty())
						continue;
					std::erase_if(place.links, [&](const Place::Link& a_link) {
						place.held += places[a_link.place].fixed ? kCarryHeld * a_link.weight : 0.0f;
						return places[a_link.place].fixed;
					});
					const Vec3 way = place.flow.Normalized();
					layers.clear();
					grid.Query(place.position, kCarryLayerReach, [&](uint32_t a_other) {
						const auto& other = places[a_other];
						const float d = (other.position - place.position).Length();
						if (sheet[a_other] == sheet[i] || other.rope != place.rope)
							return;
						const float reach = way.Dot(other.flow.Normalized()) < kCarryLayerWay ? kCarryLayerCross : kCarryLayerReach;
						if (d < reach)
							layers.emplace_back(d / reach, a_other);
					});
					const size_t count = std::min(layers.size(), kCarryLayers);
					std::ranges::partial_sort(layers, layers.begin() + static_cast<ptrdiff_t>(count));
					for (size_t k = 0; k < count; ++k)
						place.links.push_back({ layers[k].second, kCarryLayerPull * (1.0f - layers[k].first) });
				}
			}

			// Each place takes after the grown strands lying on it, running its way: a strand was given
			// guides by its whole course, so hair passing over other hair is not carried by that.
			struct Segment
			{
				uint32_t strand, point;
			};
			PointGrid<Segment> segments(kCarrySearch);
			float longest = 0.0f;
			for (uint32_t s = 0; s < io_result.StrandCount(); ++s)
				for (uint32_t i = 0; i + 1 < points; ++i) {
					const Vec3 a = io_result.points[static_cast<size_t>(s) * points + i].position, b = io_result.points[static_cast<size_t>(s) * points + i + 1].position;
					segments.Insert((a + b) * 0.5f, { s, i });
					longest = std::max(longest, (b - a).Length());
				}
			// What it costs to go by the segment after a_point, and where along it.
			const auto measure = [&](const Place& a_place, const Vec3& a_way, uint32_t a_strand, uint32_t a_point) {
				const StrandPoint* p = &io_result.points[static_cast<size_t>(a_strand) * points + a_point];
				const Vec3 d = p[1].position - p[0].position;
				const float lengthSquared = d.LengthSquared();
				const float f = lengthSquared > 1e-12f ? std::clamp((a_place.position - p[0].position).Dot(d) / lengthSquared, 0.0f, 1.0f) : 0.0f;
				float cost = (p[0].position + d * f - a_place.position).LengthSquared();
				if (lengthSquared > 1e-12f && a_way.LengthSquared() > 0.5f) {
					const float apart = 1.0f - a_way.Dot(d) / std::sqrt(lengthSquared);
					cost += kCarryAgainst * apart * apart;
				}
				return std::pair{ cost, f };
			};
			// Where along a guide a place lies. A curl passes near a place more than once: of its turns the one
			// nearest a_about (if not negative), so places side by side go by the same one.
			const auto nearestAlong = [&](const Place& a_place, const Vec3& a_way, uint32_t a_guide, float a_about) {
				const float segment = io_result.strands[a_guide].length / static_cast<float>(points - 1);
				float best = FLT_MAX, along = 0.0f;
				for (uint32_t i = 0; i + 1 < points; ++i) {
					auto [cost, f] = measure(a_place, a_way, a_guide, i);
					const float at = static_cast<float>(i) + f;
					if (a_about >= 0.0f) {
						const float off = (at - a_about) * segment;
						cost += kCarryAstray * off * off;
					}
					if (cost < best) {
						best = cost;
						along = at;
					}
				}
				return along;
			};
			// How free the guides that carry a place are there, 0 to 1.
			const auto looseness = [&](const Place& a_place, size_t a_count) {
				float loose = 0.0f, total = 0.0f;
				for (size_t k = 0; k < std::min(a_count, a_place.guides.size()); ++k) {
					const auto& [guide, weight, along] = a_place.guides[k];
					const auto i = std::min(static_cast<uint32_t>(along), points - 2);
					const StrandPoint* p = &io_result.points[static_cast<size_t>(guide) * points + i];
					loose += weight * (1.0f - std::lerp(p[0].hold, p[1].hold, along - static_cast<float>(i)));
					total += weight;
				}
				return total > 0.0f ? loose / total : 0.0f;
			};
			struct Match
			{
				float cost;
				uint32_t strand;
				float along;
			};
			std::vector<Match> matches;
			for (auto& place : places) {
				if (place.fixed || place.beside.empty())
					continue;
				if (place.rope != Strand::kNone) {
					// A braid moves as one, whichever way its lobes run.
					place.guides.assign(1, { place.rope, 1.0f, nearestAlong(place, kZero, place.rope, -1.0f) });
					continue;
				}
				const Vec3 way = place.flow.Normalized();
				for (float reach = kCarrySearch; reach <= kMaxCarrySearch; reach *= 2.0f) {
					matches.clear();
					segments.Query(place.position, reach + 0.5f * std::min(longest, 2.0f), [&](const Segment& a_s) {
						const auto [cost, f] = measure(place, way, a_s.strand, a_s.point);
						if (cost > reach * reach)
							return;
						const float along = static_cast<float>(a_s.point) + f;
						const auto it = std::ranges::find(matches, a_s.strand, &Match::strand);
						if (it != matches.end()) {
							if (cost < it->cost)
								*it = { cost, a_s.strand, along };
						} else if (matches.size() < kCarryStrands) {
							matches.push_back({ cost, a_s.strand, along });
						} else if (const auto worst = std::ranges::max_element(matches, {}, &Match::cost); cost < worst->cost) {
							*worst = { cost, a_s.strand, along };
						}
					});
					if (matches.size() >= 2 || (!matches.empty() && reach * 2.0f > kMaxCarrySearch))
						break;
				}
				float total = 0.0f, hold = 0.0f;
				for (const auto& match : matches) {
					const auto& strand = io_result.strands[match.strand];
					const float weight = 1.0f / ((match.cost + kCarryNear) * (match.cost + kCarryNear));
					const auto i = std::min(static_cast<uint32_t>(match.along), points - 2);
					const StrandPoint* p = &io_result.points[static_cast<size_t>(match.strand) * points + i];
					const float f = match.along - static_cast<float>(i);
					const auto add = [&](uint32_t a_guide, float a_weight) {
						if (!(a_weight > 0.0f))
							return;
						const auto it = std::ranges::find(place.guides, a_guide, &Place::Share::guide);
						if (it != place.guides.end())
							it->weight += a_weight;
						else
							place.guides.push_back({ a_guide, a_weight, 0.0f });
					};
					add(strand.guide, weight * (1.0f - strand.nearWeights[0] - strand.nearWeights[1]));
					add(strand.nearGuides[0], weight * strand.nearWeights[0]);
					add(strand.nearGuides[1], weight * strand.nearWeights[1]);
					hold += weight * std::lerp(p[0].hold, p[1].hold, f);
					total += weight;
				}
				if (total > 0.0f) {
					for (auto& guide : place.guides) {
						guide.weight /= total;
						guide.along = nearestAlong(place, way, guide.guide, -1.0f);
					}
					// Held more firmly than its guides, it moves that much less.
					place.share = std::clamp((1.0f - hold / total) / std::max(looseness(place, place.guides.size()), 0.05f), 0.0f, 1.0f);
				}
			}

			// Beside kept cards of its own sheet, loose hair stays with them: the sheet does not tear. This far off
			// them is each place, over the hair.
			std::vector<float> fromKept(places.size(), kCarrySeam);
			{
				std::vector<std::pair<float, uint32_t>> heap;
				for (uint32_t i = 0; i < places.size(); ++i)
					if (places[i].fixed && !places[i].beside.empty()) {
						fromKept[i] = 0.0f;
						heap.emplace_back(0.0f, i);
					}
				std::ranges::make_heap(heap, std::greater{});
				while (!heap.empty()) {
					std::ranges::pop_heap(heap, std::greater{});
					const auto [d, i] = heap.back();
					heap.pop_back();
					if (d > fromKept[i])
						continue;
					for (const auto& [b, weight] : places[i].links) {
						const float next = d + (places[b].position - places[i].position).Length();
						if (places[b].fixed || next >= fromKept[b])
							continue;
						fromKept[b] = next;
						heap.emplace_back(next, b);
						std::ranges::push_heap(heap, std::greater{});
					}
				}
			}

			for (uint32_t i = 0; i < places.size(); ++i)
				if (!places[i].fixed)
					places[i].share *= Smoothstep(fromKept[i] / kCarrySeam);

			// The guides are spread over the hair, so they change gradually along it and no card is torn between
			// two of them; a place no strand was found for takes its neighbours'.
			const auto spreadOver = [&](std::vector<Place>& io_places, int a_rounds) {
				std::vector<std::vector<Place::Share>> spread(io_places.size());
				std::vector<float> shares(io_places.size());
				for (int round = 0; round < a_rounds; ++round) {
					for (size_t i = 0; i < io_places.size(); ++i) {
						const auto& place = io_places[i];
						if (place.fixed || place.links.empty())
							continue;
						auto& sum = spread[i];
						sum = place.guides;
						for (auto& own : sum)
							own.along *= own.weight;
						float count = place.guides.empty() ? 0.0f : 1.0f, share = place.share * count;
						float whole = place.held;
						for (const auto& link : place.links)
							whole += link.weight;
						count += place.held / whole;
						for (const auto& link : place.links) {
							const auto& other = io_places[link.place];
							if (other.guides.empty())
								continue;
							const float weight = link.weight / whole;
							share += other.share * weight;
							count += weight;
							for (const auto& theirs : other.guides) {
								const float part = theirs.weight * weight;
								const auto it = std::ranges::find(sum, theirs.guide, &Place::Share::guide);
								if (it != sum.end()) {
									it->weight += part;
									it->along += theirs.along * part;
								} else {
									sum.push_back({ theirs.guide, part, theirs.along * part });
								}
							}
						}
						shares[i] = count > 0.0f ? share / count : place.share;
						std::ranges::sort(sum, [](const auto& a, const auto& b) { return a.weight != b.weight ? a.weight > b.weight : a.guide < b.guide; });
						if (sum.size() > kCarryGuides)
							sum.resize(kCarryGuides);
						float total = 0.0f;
						for (const auto& guide : sum)
							total += guide.weight;
						for (auto& guide : sum) {
							guide.along /= std::max(guide.weight, 1e-20f);
							guide.weight /= std::max(total, 1e-20f);
						}
					}
					for (size_t i = 0; i < io_places.size(); ++i) {
						if (io_places[i].fixed || io_places[i].links.empty())
							continue;
						io_places[i].guides.swap(spread[i]);
						io_places[i].share = shares[i];
					}
				}
			};
			// First from patch to patch of the hair, each a little of every card lying there and running the same
			// way: patches are the same size however finely the cards are modelled, and cards lying on one another
			// take the same guides. Then from vertex to vertex, which evens out the patches' edges.
			{
				std::vector<Place> patches;
				std::vector<uint32_t> patchOf(places.size(), Strand::kNone);
				PointGrid<uint32_t> grid(kCarryPatch);
				for (uint32_t i = 0; i < places.size(); ++i) {
					const auto& place = places[i];
					if (place.fixed || place.links.empty())
						continue;
					const Vec3 way = place.flow.Normalized();
					float nearest = kCarryPatch;
					grid.Query(place.position, kCarryPatch, [&](uint32_t a_patch) {
						const auto& patch = patches[a_patch];
						const float d = (patch.position - place.position).Length();
						if (d < nearest && patch.rope == place.rope && way.Dot(patch.flow) >= kCarryLayerWay) {
							nearest = d;
							patchOf[i] = a_patch;
						}
					});
					if (patchOf[i] == Strand::kNone) {
						patchOf[i] = static_cast<uint32_t>(patches.size());
						grid.Insert(place.position, patchOf[i]);
						auto& patch = patches.emplace_back();
						patch.position = place.position;
						patch.flow = way;
						patch.rope = place.rope;
					}
				}
				std::vector<float> counts(patches.size(), 0.0f), shares(patches.size(), 0.0f), links(patches.size(), 0.0f);
				for (uint32_t i = 0; i < places.size(); ++i) {
					if (patchOf[i] == Strand::kNone)
						continue;
					auto& patch = patches[patchOf[i]];
					patch.held += places[i].held;
					links[patchOf[i]] += places[i].held + static_cast<float>(places[i].links.size());
					for (const auto& link : places[i].links) {
						const uint32_t other = patchOf[link.place];
						if (other != Strand::kNone && other != patchOf[i] && std::ranges::find(patch.links, other, &Place::Link::place) == patch.links.end())
							patch.links.push_back({ other, 1.0f });
					}
					if (places[i].guides.empty())
						continue;
					counts[patchOf[i]] += 1.0f;
					shares[patchOf[i]] += places[i].share;
					for (const auto& theirs : places[i].guides) {
						const auto it = std::ranges::find(patch.guides, theirs.guide, &Place::Share::guide);
						if (it != patch.guides.end()) {
							it->weight += theirs.weight;
							it->along += theirs.along * theirs.weight;
						} else {
							patch.guides.push_back({ theirs.guide, theirs.weight, theirs.along * theirs.weight });
						}
					}
				}
				for (size_t p = 0; p < patches.size(); ++p) {
					// The part of it that is beside kept hair, as so many patches.
					const float part = patches[p].held / std::max(links[p], 1.0f);
					patches[p].held = part * static_cast<float>(patches[p].links.size()) / std::max(1.0f - part, 0.1f);
					if (counts[p] <= 0.0f)
						continue;
					patches[p].share = shares[p] / counts[p];
					for (auto& guide : patches[p].guides) {
						guide.along /= std::max(guide.weight, 1e-20f);
						guide.weight /= counts[p];
					}
				}
				spreadOver(patches, kCarrySpread);
				for (uint32_t i = 0; i < places.size(); ++i)
					if (patchOf[i] != Strand::kNone && !patches[patchOf[i]].guides.empty()) {
						places[i].guides = patches[patchOf[i]].guides;
						places[i].share = patches[patchOf[i]].share;
					}
				spreadOver(places, kCarrySmooth);
			}

			// The spreading brings some motion back to the hair right at kept cards: none there.
			for (uint32_t i = 0; i < places.size(); ++i)
				if (!places[i].fixed)
					places[i].share *= Smoothstep(fromKept[i] / kCarryRim);

			// The guides that carry it most, fading out where the next takes over, and the part
			// of each beside it.
			for (auto& place : places) {
				if (place.fixed || place.guides.empty())
					continue;
				const Vec3 way = place.rope != Strand::kNone ? kZero : place.flow.Normalized();
				const float least = place.guides.size() > CardVertex::kGuides ? place.guides[CardVertex::kGuides].weight : 0.0f;
				place.guides.resize(std::min(place.guides.size(), CardVertex::kGuides));
				float total = 0.0f;
				for (auto& guide : place.guides) {
					guide.weight = std::max(guide.weight - least, &guide == place.guides.data() ? 1e-4f : 0.0f);
					guide.along = nearestAlong(place, way, guide.guide, guide.along);
					total += guide.weight;
				}
				for (auto& guide : place.guides)
					guide.weight /= total;
			}
			// Between two turns of a curl, neighbours may have gone by different ones: evened out.
			std::vector<std::array<float, CardVertex::kGuides>> evened(places.size());
			for (int round = 0; round < kCarryEven; ++round) {
				for (size_t i = 0; i < places.size(); ++i)
					for (size_t k = 0; k < places[i].guides.size(); ++k) {
						const auto& own = places[i].guides[k];
						float sum = own.along, count = 1.0f;
						for (const auto& [b, weight] : places[i].links)
							if (const auto it = std::ranges::find(places[b].guides, own.guide, &Place::Share::guide); it != places[b].guides.end()) {
								sum += it->along * weight;
								count += weight;
							}
						evened[i][k] = sum / count;
					}
				for (size_t i = 0; i < places.size(); ++i)
					for (size_t k = 0; k < places[i].guides.size(); ++k)
						places[i].guides[k].along = evened[i][k];
			}
			// A thick braid bends over a length like its thickness: its hair goes by the strand through it
			// on both sides of where it lies, not by one point of it, which would crease it there.
			for (auto& place : places) {
				// (A band on loose hair goes by a strand that is no braid's.)
				if (place.fixed || place.rope == Strand::kNone || io_result.strands[place.rope].chain < 0 || place.guides.size() + 2 > CardVertex::kGuides)
					continue;
				const auto own = std::ranges::find(place.guides, place.rope, &Place::Share::guide);
				if (own == place.guides.end())
					continue;
				const Strand& strand = io_result.strands[place.rope];
				const float last = static_cast<float>(points - 1);
				const float off = kRopeBend * chains[strand.chain].radius * last / std::max(strand.length, 1e-3f);
				const auto whole = *own;
				own->weight = 0.4f * whole.weight;
				place.guides.push_back({ whole.guide, 0.3f * whole.weight, std::max(whole.along - off, 0.0f) });
				place.guides.push_back({ whole.guide, 0.3f * whole.weight, std::min(whole.along + off, last) });
			}
			for (uint32_t v = 0; v < vertices.size(); ++v) {
				vertices[v].flow = (flow[v].Dot(line[v]) < 0.0f ? -line[v] : line[v]).Normalized();
				vertices[v].loose = !kept[v] && rope[v] == Strand::kNone;
			}
			for (uint32_t v = 0; v < vertices.size(); ++v) {
				const auto& place = places[placeOf[v]];
				auto& vertex = vertices[v];
				if (kept[v] || place.fixed || place.guides.empty())
					continue;
				for (size_t k = 0; k < place.guides.size(); ++k) {
					vertex.guides[k] = place.guides[k].guide;
					vertex.guideWeights[k] = place.guides[k].weight;
					vertex.along[k] = place.guides[k].along;
				}
				vertex.share = place.share;
				vertex.hold = 1.0f - place.share * looseness(place, CardVertex::kGuides);
			}
			trim();
		}

		void Generator::FitHeadCollider(Result& o_result) const
		{
			o_result.headBone = FindHeadBone();
			o_result.headCentre = headCentre;
			if (o_result.points.empty())
				return;
			// Just inside all but the innermost few strand points: those lie on the scalp or
			// are tucked under it, and the styled shape must never collide.
			std::vector<float> distances;
			distances.reserve(o_result.points.size());
			for (const auto& point : o_result.points)
				distances.push_back((point.position - headCentre).Length());
			const size_t k = static_cast<size_t>(static_cast<float>(distances.size()) * kHeadRadiusPercentile);
			std::nth_element(distances.begin(), distances.begin() + k, distances.end());
			o_result.headRadius = std::clamp(distances[k] * 0.95f, kMinHeadRadius, kMaxHeadRadius);
		}

		bool Generator::Run(Result& o_result, std::string& o_error)
		{
			o_result = {};
			o_result.stats.totalTriangles = mesh.TriangleCount();
			if (mesh.positions.empty() || mesh.indices.empty()) {
				o_error = "empty mesh";
				return false;
			}
			if (mesh.indices.size() % 3 != 0 || std::ranges::any_of(mesh.indices, [&](uint32_t v) { return v >= mesh.positions.size(); })) {
				o_error = "invalid triangle indices";
				return false;
			}
			if (!mesh.normals.empty() && mesh.normals.size() != mesh.positions.size()) {
				o_error = "incomplete normal data";
				return false;
			}
			if (mesh.uvs.size() != mesh.positions.size()) {
				o_error = "the mesh has no texture coordinates";
				return false;
			}
			// The weld key quantizes each coordinate into 21 signed bits. Reject
			// corrupt vertices before rounding or using UVs as texture addresses.
			const auto finite = [](const Vec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
			for (size_t v = 0; v < mesh.positions.size(); ++v) {
				const auto& p = mesh.positions[v];
				const auto& uv = mesh.uvs[v];
				if (!finite(p) || std::max({ std::abs(p.x), std::abs(p.y), std::abs(p.z) }) * kWeldScale >= 1048575.0f ||
					!std::isfinite(uv.x) || !std::isfinite(uv.y) || (!mesh.normals.empty() && !finite(mesh.normals[v]))) {
					o_error = "invalid hair vertex";
					return false;
				}
			}
			step = std::clamp(settings.segmentLength * 0.5f, 0.2f, 1.0f);

			Weld();
			BuildTriangles();
			ResolveChoices();
			ProtectGeometry();
			// Ribbons, clips and feathers are worn with hair as meshes of their own.
			float area = 0.0f;
			for (const auto& tri : tris)
				area += tri.area;
			if (settings.keepWoven && area < kMinHairArea && std::ranges::all_of(choice, [](RegionChoice c) { return c == RegionChoice::Auto; })) {
				o_error = "no loose hair: the mesh is too small to be more than an ornament";
				return false;
			}
			// Locs built as closed tubes need no texture flow to hang and swing.
			const auto anyValid = [&] { return std::ranges::any_of(tris, [](const Triangle& t) { return t.valid; }); };
			const bool locs = std::ranges::any_of(tris, [](const Triangle& t) { return t.strandTube; });
			if (!locs && !anyValid()) {
				o_error = "no loose hair with usable texture coordinates";
				return false;
			}
			BuildAdjacency();
			BuildComponents();
			DropBackFaces();
			headCentre = FindHeadCentre();
			o_result.stats.flowMapShare = ChooseFlow();
			BuildVertexFields();

			if (!locs && !anyValid()) {
				o_error = "no triangle has a usable texture flow";
				return false;
			}

			visits.assign(tris.size(), 0);
			visitStamp.assign(tris.size(), 0);
			traceStamp.assign(tris.size(), 0);

			FitScalp(o_result.scalp);
			KeepOrnaments(o_result.scalp);
			bool turned = OrientHair(o_result.scalp);
			// Hair chosen by hand to run the other way: its root is where the conversion found its tip.
			for (uint32_t t = 0; t < tris.size() && t < settings.triangleFlow.size(); ++t)
				if (settings.triangleFlow[t] == FlowChoice::Reverse && tris[t].valid) {
					tris[t].flow = -tris[t].flow;
					turned = true;
				}
			if (turned)
				BuildVertexFields();
			o_result.triangleDirections.assign(tris.size(), kZero);
			for (uint32_t t = 0; t < tris.size(); ++t)
				if (tris[t].valid)
					o_result.triangleDirections[t] = tris[t].flow;

			// Chain joints are bones numbered after the mesh's own.
			chainBoneBase = static_cast<uint32_t>(mesh.boneNames.size());
			for (const auto& bones : mesh.boneIndices)
				for (uint16_t bone : bones)
					chainBoneBase = std::max<uint32_t>(chainBoneBase, bone + 1u);
			// Braids, ties and buns stay cards: what is left of the cards becomes strands.
			FindWoven(o_result.scalp);
			o_result.stats.convertedTriangles = static_cast<uint32_t>(std::ranges::count_if(tris, [](const Triangle& t) { return t.valid; }));

			Seeding mode = settings.seeding;
			if (mode != Seeding::Area && o_result.stats.convertedTriangles > 0) {
				SeedRoots();
				SeedFill(true);
				if (mode == Seeding::Auto) {
					// Short hair if most of the traced hair (by length, not by count) lies in short
					// card guides. Dense long hair yields many short streamlines too (from card side
					// edges, between transparent gaps, through small fill triangles), and those can
					// outnumber the long ones.
					std::vector<float> lengths;
					double total = 0.0;
					for (const auto& g : guides) {
						lengths.push_back(g.path.back().s);
						total += g.path.back().s;
					}
					std::ranges::sort(lengths);
					float weightedMedian = 0.0f;
					double below = 0.0;
					for (float length : lengths) {
						below += length;
						weightedMedian = length;
						if (below >= 0.5 * total)
							break;
					}
					mode = weightedMedian < kShortHairLength && gathers.empty() ? Seeding::Area : Seeding::Scalp;
				}
			}
			o_result.stats.cardGuides = static_cast<uint32_t>(guides.size());
			if (mode == Seeding::Area) {
				guides.clear();
				SeedArea(o_result.scalp);
				for (const auto& guide : guides)
					ownPaths.push_back(guide.path);
			} else {
				PruneRedundant(o_result.stats);
				PartDraped(o_result.scalp);
				for (const auto& guide : guides)
					ownPaths.push_back(guide.path);
				BindToScalp(o_result.scalp, o_result.stats);
			}
			o_result.stats.seedingUsed = mode;
			LabelTriangles(o_result);

			// The card guides as bound, for tools that show or edit them (Strand::cardGuide indexes these).
			o_result.guides.resize(guides.size());
			for (uint32_t g = 0; g < guides.size(); ++g) {
				auto& out = o_result.guides[g];
				out.kind = guides[g].kind;
				out.tie = guides[g].tie;
				out.path.reserve(guides[g].path.size());
				for (const auto& sample : guides[g].path)
					out.path.push_back(sample.position);
			}

			o_result.pointsPerStrand = PointCount();
			MeasureCards(o_result.stats.seedingUsed == Seeding::Area);
			BuildStrands(o_result.scalp, o_result);
			if (mode != Seeding::Area) {
				GrowFromGuides(o_result.scalp, o_result);
				FollowPaint(0, o_result);
				const uint32_t grown = o_result.StrandCount();
				FillCards(o_result.scalp, o_result);
				FollowPaint(grown, o_result);
			}
			double lengthSum = 0.0;
			for (const auto& strand : o_result.strands)
				lengthSum += strand.length;
			o_result.averageLength = o_result.strands.empty() ? 0.0f : static_cast<float>(lengthSum / static_cast<double>(o_result.strands.size()));
			BuildCards(o_result);
			o_result.chains = chains;
			o_result.ties = ties;
			o_result.chainBoneBase = chainBoneBase;
			for (const auto& chain : chains)
				o_result.chainBoneCount += static_cast<uint32_t>(chain.joints.size());
			o_result.stats.wovenPieces = static_cast<uint32_t>(std::ranges::count_if(woven, [](const WovenPiece& a_piece) { return !a_piece.tris.empty(); }));
			if (o_result.strands.empty() && o_result.cardIndices.empty()) {
				o_error = "no strand could be traced";
				return false;
			}
			MeasureCurl(o_result);
			if (o_result.paintedCurl.coiled)
				GatherCoils(o_result);
			else if (o_result.paintedCurl)
				AlignWaves(o_result);
			Unfold(o_result);
			if (settings.carryCards)
				FindLeads(o_result);
			HoldHair(o_result);
			FitHeadCollider(o_result);
			if (settings.carryCards)
				RopeChains(o_result);
			Shuffle(o_result);
			AssignGuides(o_result);
			if (settings.carryCards) {
				CarryCards(o_result);
				// Braids on short hair swing: it is not simulated as short hair is (not at all).
				if (!chains.empty() && !o_result.strands.empty())
					o_result.stats.seedingUsed = Seeding::Scalp;
				o_result.chains.clear();
				o_result.chainBoneCount = 0;
			}
			return true;
		}
	}

	float LyingHold(float a_up, float a_height)
	{
		float hold = kHoldBySide.back().second;
		for (size_t k = 0; k + 1 < kHoldBySide.size(); ++k)
			if (a_up < kHoldBySide[k + 1].first) {
				const auto& [a, atA] = kHoldBySide[k];
				const auto& [b, atB] = kHoldBySide[k + 1];
				hold = std::lerp(atA, atB, std::clamp((a_up - a) / (b - a), 0.0f, 1.0f));
				break;
			}
		return kMostHold * hold * std::exp(-std::pow(std::max(a_height, 0.0f) / kHoldHeight, kHoldPower));
	}

	bool Convert(const CardMesh& a_mesh, const Settings& a_settings, Result& o_result, std::string& o_error)
	{
		Generator generator(a_mesh, a_settings);
		return generator.Run(o_result, o_error);
	}
}
