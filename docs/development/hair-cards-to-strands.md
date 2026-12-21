# Hair cards to strands

`src/Features/HairStrands/CardsToStrands/` turns a textured hair-card mesh into strand curves
that grow from the scalp. Hair Strands runs it in game (`StrandGenerator.cpp` adapts the game's
mesh and style to it). It depends on the C++ standard library only (its own `Vec2`/`Vec3`, no
Skyrim, DirectX or logging types), so standalone tools can build it as it is: the test harness in
`tools/hair_cards_to_strands/`, and a hair designer.

Hair Strands' own pipeline and the earlier stages (welding, flow, tracing) are described in
[Hair Strands](hair-strands.md#conversion-algorithm-strandgeneratorcpp). This page covers the
module as a whole and how strands reach the scalp.

## The problem

Up to `0-5-1` the generator seeded a strand on every upstream card edge the flow entered, and
along streamlines through whatever triangles that missed. A card's upstream edge is often not on
the scalp: an outer layer standing off the cap, an under-layer, a ponytail below its tie, a side
lock tucked behind the ear, the start of a lock past a transparent gap in the texture. Every one
of those grew strands from mid-air, pinned to the head bone. On the synthetic layered style
(below), 26% of strands started more than 2 units off the skull, 11% were stubs under 2 units,
and a detached piece of card grew 77 strands of its own. A ponytail's tail was a separate wisp
hanging under the head (28% floating).

## Prior work

- **HairCS** ([arXiv 2609.16465](https://arxiv.org/abs/2609.16465), "Reconstructing
  Strand-Based Hair from Hair Cards") is the closest match. Per its abstract: it extracts each
  card's flow orientation, root side and centreline as a guide; binds guides to root
  candidates Poisson-sampled on the scalp (30,000 of them) by integer programming; inflates
  each guide into a "wrapper" whose cross-section matches its share of the scalp; and fills
  every wrapper with a clump of strands. It names the same problems: card roots are not spread
  over the scalp, flat cards have to become a volume without voids or crowding, and partings
  and layers must survive. The full text could not be read from this environment, so the
  details here are our own.
- **Hair Tool** for Blender ([Convert Hair](https://joseconseco.github.io/HairTool_3_Documentation/convert_hair.html))
  extracts one curve per card from its UVs, which must run root to tip, with a flip switch.
  That is the old per-card approach: nothing ties a curve to the scalp.
- **Ornatrix** [Guides from Mesh](https://ephere.com/plugins/autodesk/maya/ornatrix/docs/1/Guides_from_Mesh.html)
  plants roots on a mesh and grows guides from them; [Hair from Guides](https://ephere.com/plugins/autodesk/maya/ornatrix/docs/2/Hair_from_guides.html)
  fills a volume of strands round the guides.
- **Guide interpolation.** Grooming tools make dense hair from guides by clump interpolation (each
  strand follows one guide through a transported frame) or prism interpolation (three guides,
  barycentric), as surveyed in [Real-Time Physically Guided Hair Interpolation](https://graphics.cs.utah.edu/research/projects/physically-guided-hair-interpolation/hairinterp-siggraph2024.pdf)
  (SIGGRAPH 2024). Unreal's groom ([reference](https://docs.unrealengine.com/4.27/en-US/WorkingWithContent/Hair/Reference))
  and TressFX simulate guides and carry the strands round them.
- Learned methods ([DiffHairCard, arXiv 2505.18805](https://arxiv.org/abs/2505.18805),
  [CGHair, arXiv 2604.03716](https://arxiv.org/abs/2604.03716), [Strands2Cards](https://dl.acm.org/doi/10.1145/3757377.3763864))
  go the other way, strands to cards, or reconstruct hair from images; none fits a
  deterministic, millisecond conversion.

This module follows HairCS's outline (guides from cards, bound to the scalp) with cheap geometric
steps in place of its two optimisations. Until `0-16-0` it then grew a clump per guide, as HairCS
fills a wrapper: the cards' layout survived into the hair (roots in stripes along the cards' runs
over the scalp, each clump a flat ribbon, its card again). Since `0-16-0` hair on the scalp grows
as guide-based groomers grow it: roots scattered evenly over the scalp, each strand interpolated
from the guides near it (Ornatrix's [Hair from Guides](https://zoo.ephere.com/plugins/autodesk/maya/ornatrix/docs/5/Hair_from_guides.html),
Houdini's [groom](https://www.sidefx.com/docs/houdini/fur/groom.html), Blender's
[Interpolate Hair Curves](https://docs.blender.org/manual/en/latest/modeling/geometry_nodes/hair/generation/interpolate_hair_curves.html)),
from good guides made from the card guides. It has to run in well under a second on a worker
thread and give the same result every time.

## Inputs

`CardsToStrands::CardMesh`:

| Field                                    | Meaning                                                                    |
| ---------------------------------------- | -------------------------------------------------------------------------- |
| `positions`, `normals`, `uvs`, `indices` | the cards in bind pose; Skyrim units, +Z up                                |
| `boneIndices`, `boneWeights`             | four influences per vertex (optional; strands copy them)                   |
| `boneNames`, `boneBindPositions`         | the skull centre is `NPC Head` + 5 units up; else the mesh's top           |
| `coverage`                               | the diffuse's alpha (and luminance, for the painted-streak flow), any size |
| `flow`                                   | a flow map (RG = tip-to-root in texture space), optional                   |

`CardsToStrands::Settings`: `density` (strands per unit of card width), `clumpSize` (card width
per guide traced, so the most a clump stands for where guides lie close), `clumpStrength`,
`clumpTwist`, `fill` (how far clumps reach past their card's edge to the hair beside it, 0 to 1;
see [Grow strands](#algorithm)), `volume`, `layerJitter`, `segmentLength`,
`lengthScale`, `tipVariation`, `coverageThreshold`, `seeding` (Auto, Scalp, Area), `flowAxis`,
`seed`, and what stays cards (see [Hair that is not loose](#hair-that-is-not-loose)):
`keepWoven`, `excludeUV`, `chainUV` and `triangleRegions`, and what was chosen by hand about
roots (see [Choosing the root end and attach points](#choosing-the-root-end-and-attach-points)):
`triangleFlow` and `attachPoints`. Hair Strands maps its style onto these in `ToSettings`.

`CardMesh::tangents` and `bitangents` (optional) are the tangent frame the cards' normal map is
read in, as Skyrim's Lighting vertex shader builds it; only the cards kept as cards use them.

`Settings::groom` (`GroomSettings`) is how hair on the scalp grows from guides
([Grow strands from guides](#algorithm)): `density` (strands per square unit of scalp, 30),
`guideSpacing` (2 units between made guides), `guidePoints` (16 a guide), `maxGuideDistance`
(hair grows within 2 units of a guide's root), `clumpSize`,
`clumpStrength` and `clumpProfile`, `subClumpSize` and `subClumpStrength`, `twist`,
`lengthVariation`, `frizz`, `flyaways`, `keepOutside` and `clearance`. Legacy `fillVolume`,
`followCards` and `cardReach` are retained for compatibility and ignored by growth. With it, `density`, `volume`, `layerJitter`, `clumpStrength`,
`clumpTwist`, `tipVariation` and `fill` above are for tied hair (a ponytail's tail, a braid's
tuft) and area seeding only; `clumpSize` still spaces the card guides traced. Convert grows
with `seed` and clearance capped at 0.1 units, fading to zero at roots. The game leaves
`frizz` and `flyaways` at 0: it adds its own as it draws.

## Outputs

`CardsToStrands::Result`:

- `points`: `StrandCount() × pointsPerStrand` points (position, normal, uv, four bones and
  weights, `t` along the strand), every strand the same point count.
- `strands`: length, a random value, the simulated guide it follows, the clump's random value,
  the card guide it came from (`cardGuide`) and whether it grows from the scalp. The first
  `guideCount` are simulated, with at least one per lock when the budget allows.
- `guides`: the card guides left after dropping repeats, as bound (root to tip, the root on
  the scalp), what became of each (`GuideKind`: rooted, merged, bridged, continued, dropped,
  or free with area seeding) and how many strands grew round it. A tool can show or edit
  them. For each that grew strands, per path sample: `width`, how far its clump reached across
  the card towards -across and +across (its share of the card, as Building strands measures
  it), and `lift`, the card's normal facing away from the head (across = tangent x lift), so a
  tool can grow hair from the guide again as wide as the conversion did (the Skyrim Hair
  Designer's guides).
- `groomGuides` and `partings`: the guides hair on the scalp grew from (`Guide`: points from
  root to tip carrying normal, uv, bones and weights; the card guide it came from) and the
  parting lines laid between them, and `groom`, the settings it grew with (the density lowered
  if it would have grown more than 40,000 strands), and `cardHair`, the cards' hair it kept to
  (`CardHair`: points 0.25 apart over the painted triangles converted to strands, and how far
  the outermost lies off the scalp by direction). A tool regrows the same hair from them with a
  `Grower` over the fitted scalp (`Groom::cards` the card hair, or `MakeCardHair` of its points
  over the same scalp); each strand grown from guides has its `cell` (stable whatever the
  guides) and `groomGuide` (the guide it takes most after).
- `scalp`: the fitted scalp (centre, sphere radius, a radius per direction). `Height(p)`
  and `Project(p)` work against it.
- `headBone`, `headCentre`, `headRadius`: the head collider.
- `triangleRegions`: what each mesh triangle became (`Region`: Strands, Cards, Chain).
- `triangleDirections`: the way each mesh triangle's hair runs, root to tip (unit, along the
  triangle; zero where it has no flow), after any `triangleFlow` choice: for drawing root ends.
- `chains`: the hanging braids, each a `ChainCurve` (joints in the bind pose, how many lie
  pinned on the head, the braid's thickness, the bone it hangs from, its first bone number).
- `ties`: where hair is gathered and tails grow from (a ponytail's tie, a braid's end).
- `cardVertices`, `cardIndices`: the triangles kept as cards, as a mesh to draw, with the
  chain triangles skinned to their chain's joints. Joints are bones `chainBoneBase` on.
- `stats`: triangles, flow-map share, what happened to the card guides (traced, repeats
  dropped, rooted, continued, merged, bridged, dropped, gathered, tied), woven pieces found,
  and the triangles kept as cards and on chains.

## Algorithm

1. **Card analysis** begins with a position-only weld across UV and normal seams.
   Count coincident triangles once so double-sided sheets remain open. For each connected
   surface, count open boundary loops and measure surface area and boundary length.
   With `keepWoven`, closed shells and tubes with short rims relative to their area
   retain their original triangles and skin. A component without usable UV flow also
   stays intact. A mesh with no convertible surface falls back to the game's original draw.
   An explicit triangle choice takes priority. The remaining sheets use the normal-aware
   weld, back-face removal, texture or UV flow, root votes and painted coverage.
   This test cannot distinguish an open ornament painted like hair from a loose lock.
   Use `tools/hair_cards_to_strands/geometry_check.py` with the converter executable to
   check a mixed mesh and malformed inputs.
2. **Fit the scalp** (`FitScalp`). The painted hair is sampled (15 probes a triangle, by area).
   Directions from the skull centre are binned (24 azimuth × 12 elevation); below 0.2 under the
   horizon is ignored, because hair hangs free there. In each bin the innermost 10% of hair lies
   on the scalp (the cap's cards, or the cards nearest the skin). A sphere is fitted to those
   inner points by linear least squares, its centre pulled towards the skull centre (weight 0.1
   of the data, at most 4 units off it) and refitted once without bins more than 15% off it.
   Each direction's scalp radius is its inner hair, held within 0.8 to 1.15 of the sphere's
   radius, then smoothed twice over its neighbours. Too little hair over the head: a sphere
   through the innermost 10% of the hair.
3. **Card guides.** Streamlines traced along the cards from upstream edges and through
   triangles they missed, trimmed to the painted hair. The pitch is the smaller of
   `clumpSize` and half the groom guide spacing, clamped to 0.4–2 units. Each sheet
   carries fractional pitch forward across its incoming edges.
   `seeding: auto` switches to area seeding when half the
   traced length lies in guides under 1 unit. That is weighted by length, not a median count:
   dense long hair traces far more short streamlines than long ones. Apachii hair 09 (33,000
   triangles) traces 7,288, 7,005 of them repeats or fragments, and its median guide is under
   1 unit; by count it came out as 35,000 strands 1.1 units long, by length as 8,020 strands
   of median length 27.8, all rooted on the scalp.
4. **Drop repeats** (`PruneRedundant`), longest first and within one sheet only (overlapping
   sheets are layers, each carrying its own hair). A guide goes if over 80% of it runs within
   half a spacing of a kept one, or if it is a fragment: shorter than 0.35 of its sheet's long
   hair (90th percentile) and over half of it within a spacing of a kept guide. Fragments are
   streamlines from a card's side edge, or the rest of a lock past a transparent gap.
5. **Bind to the scalp** (`BindToScalp`).
    - A guide starting within 1.25 units of the scalp is **rooted**. If it starts above it, a
      root on the scalp a little upstream is added, so hair leaves the scalp at a slant.
    - Any other guide is floating. Up to 8 passes, so that hair can continue hair that itself
      continues hair:
        - **Continued.** Bound hair whose tip ends within 2.5 units of where the floating guide
          starts, running the same way (cosine ≥ 0.3), carries on into it: each such guide's
          end is eased onto the floating guide's start and the floating guide's path appended.
          Every lock gathering into a ponytail's tie continues down the tail, rather than the
          tail hanging off one of them. The floating guide itself grows no strands.
        - **Merged.** Otherwise the guide continues the bound hair it starts on: the sample
          within 4 units with the lowest distance + 3 × (1 − cosine), running the same way
          (cosine ≥ 0.3) and not behind it. Its path becomes that hair up to there, eased over
          to its own start, then its own. An under-layer grows from the scalp under the layer
          above it.
    - What is left joins the scalp along a Hermite curve if it starts within 5 units of it
      (**bridged**) and is dropped otherwise: hair has to come from the head.
6. **Make guides** (`MakeGuides`, `Groom.cpp`), from the card guides bound to the scalp
   (rooted, merged, bridged). Card guides never grow hair themselves.
    - Samples of the cards' hair on the scalp: each card guide's root, and again every 0.5 units
      along the stretch it lies on the scalp (within 1.25 units of it, at most 0.6 of its
      length): hair rooted under a card carries on as the card does. Each sample's shape is the
      card guide from there, from a root on the scalp under it, eased onto the card guide over
      the first 2 units (at most 30% of it), with the cards' normals, UVs and skinning.
      Automatic roots are limited to the crown, temples and nape (+Y forward). For a unit
      direction `d` from the fitted skull centre, the lower edge is
      `d.z >= 0.12 + 0.48 max(d.y,0)^2 - 0.32 max(-d.y,0)^2`. A card beginning below this
      edge is rebound to it, keeping its hanging curve; further scalp samples stop at the edge.
    - Fragments are left out: a sample shorter than 0.35 of a longer one within the cutoff that
      runs like it over its length (a piece traced between gaps in the texture would grow stubs).
    - Guide roots are Poisson-disc sampled from the samples, in an order keyed by where they lie,
      spaced `guideSpacing` apart from guides of the same hair: hair lying on the other's (a
      sample further along the same card), hair further along the next card (2 units along it,
      where it is on its card, within a spacing of the other's hair and not 0.5 over or under it,
      running from there as the other's does from the same point), or running alike (below) with
      neither lying more than 0.5 units over the other along its cards' normal (beside it: not
      before its root or past its tip), measured from 0.1 of the way along to the tip. A layer
      over or under other hair (an under-layer hanging inside the hair over it, a shorter layer,
      the top layer standing off the hair under it at a parting) gets guides of its own.
      Tips farther apart than `guideSpacing` also keep separate guides: similar root-relative
      shapes with different ends must not erase a source lock when rebinding compresses its roots.
    - The outermost guides stay inside the cards' edge, so the hairline stays where the cards
      put it: the first pass takes only samples that card hair surrounds (in each of 8
      directions round them some lies 0.8 x 1.5 to 3 units away), 1.5 units being where hair
      growing from a guide is still at full density. Any hair counts: across a parting, or
      under another layer, the scalp is covered, so it is not the hair's edge (a guide there
      carries the hair rising from the parting). Then, where hair is still more than 2.5 units
      from a guide of the same hair (a lock narrower than that, a row of roots along a
      hairline), a pass at half the inset, then one anywhere.
    - Each guide is the sample at its root (the field of the samples there is the sample
      itself), resampled to `guidePoints` points and kept out of the scalp. Automatic conversion
      uses at least as many guide points as strand points. Two 1-2-1 smoothing passes move each
      point by at most 0.08 units per pass to preserve tight bends.
    - Parting lines: between neighbouring samples (within a spacing) whose hair runs apart, each
      away from the other within 45 degrees of the line between them; through the points halfway
      between, thinned to half a spacing apart. Each point's way is the longer axis of the points
      round it; points join along it (cosine 0.5 or more at both ends) into a minimum spanning
      forest of links up to a spacing long, walked end to end into lines, each reaching on half a
      spacing past its ends. Lines of fewer than 5 points are dropped as noise.
7. **Grow strands from guides** (`Grower`, `Groom.cpp`), over the fitted scalp.
    - Roots: the six faces of a cube round the scalp's centre, each an equal-angle grid of cells
      with one jittered root each, enough cells that none holds more than one root. A cell grows
      a root with odds of its area on the scalp (its slant counted up to 2) times `density`
      times the density mask. Each cell draws its own random numbers, keyed by the cell, so roots
      never move when the guides change. Rows of cells are independent.
    - A root grows only within `maxGuideDistance` of a guide's root, thinning out over the last
      quarter of that distance. Card-made hair also stays within the painted scalp footprint:
      card samples between -0.5 and 3 units above the scalp are projected onto it, with root
      density fading from 0.3 to 0.6 units from that support. Projection clamps to the scalp edge,
      and automatic roots cannot lie below it. Hand-styled guides release these bounds.
    - Separate locks can project onto the same scalp root. In an entirely card-derived groom,
      `ReserveRoots` assigns cells to guides in rounds, longest guides first. Each guide can
      claim one root per round on its side of a parting within the cutoff (at most 2 units).
      Short locks get up to two rounds and locks at least a head diameter long get up to 24.
      For the first 12 rounds, a long lock that runs out of cells may use unoccupied cells
      sampled at triple density. These extra cells share a budget of one eighth of the
      ordinary supported candidates. The overall strand limit still applies. Reserved strands
      follow one guide with at most 0.5 units of transverse spread after joining the lock.
      Rebuild reservations when automatic guides change. Adding a hand-styled guide switches
      the groom back to ordinary assignment.
    - Shape: each remaining root is assigned to the nearest valid guide root within the cutoff, on
      its side of every parting. Exact distance ties choose the lower guide index.
      Each of the 8 nearest guides on the root's side of the partings is carried to the root and
      turned with the surface near it (fully up to 0.5 units along, not at all past 2.5). With
      source cards, a root starts at the closest position along that guide's scalp stretch and
      takes its remaining curve and texture phase; its transverse spread turns with the curve,
      and its distance along the flow from the guide's root becomes depth: 0.7 of it under the
      guide's hair (before the root: over), at most `kLayerGap` (0.5 units), so a lock has
      thickness rather than lying as a flat ribbon. The field is the owner and the neighbours
      running alike with it and not a layer over or under it (`Alike`, `Layered`), blended with
      Franke and Little's weights (falling to zero at the ninth guide out, so a guide's root has
      exactly its shape). Unlike guides never blend and are never chosen at random: hair at a
      parting or a layer's edge keeps to its side. The strand is then drawn towards its owner's
      carried shape by a share of its own (0.5, give or take 0.3, from the cell's random
      numbers): it follows its guide, with no seam where the next guide's hair begins and no two
      strands exactly alike. Towards the owner's shape, not its line: a lock keeps the width of
      its roots. Strands derived entirely from cards sample the joined path at even arc
      distances through its final point. This keeps tight turns from skipping ahead past
      the tip. Hand-styled paths use uniform chords.
    - Length: the length mask, and up to `lengthVariation` short at random, by trimming.
      For card guides the random fraction is cubed so most fibres reach close to the painted tip.
    - Clumping: clump centres scattered `clumpSize` apart like roots, each shaped by the field. A
      strand gathers towards the nearest clump within twice the clump size with the same guide owner, by
      `clumpStrength` x (distance along / clump length)^`clumpProfile`, `twist` turning it round
      the clump. Sub-clumps, `subClumpSize` apart and gathered into their clump, gather the
      strands of that clump the same way by `subClumpStrength`.
    - Source cards (`Groom::cards`) bound automatic scalp roots, but do not attract or lift
      the generated strands. Guide paths define the style. Legacy `fillVolume`, `followCards`
      and `cardReach` fields are read and saved for compatibility but ignored by the grower.
    - Frizz and flyaways (the Skyrim Hair Designer's), then kept out of the scalp where it was
      fitted (above 0.2 under its centre's horizon; not down the neck, where hair hangs free).
      Card-made hair corrects scalp contact locally, keeping its hanging tail in place; moving
      the whole tail with a rebound root loses an under-layer.
    - UVs, normals, bones and weights from the assigned guide, at the same share of
      its remaining length after the root's start; UVs jittered up to 0.03 across the guide's line in the texture, so strands do
      not all read one line of it. `Strand::cardGuide` is that guide's card guide.
    - At most 40,000 strands with the tied hair: if more grow, the density is lowered and all
      grow again.
    - The pieces are public, so a tool can regrow part of the hair: `Grower::Roots` (a row's),
      `RootOf` (a cell's), `Grow` (one strand, with the guides and clump it took after),
      `GrowRow`, `GrowAll`, and `Clumps` (the clump centres and what each took after).
8. **Tied hair and area seeding** (`BuildStrands`) grow round their own card guides as before.
   Each bound guide is one clump: `density` strands per unit
   of its width (below; the width 80% of the way up its widths along the card), never fewer than
   `density × spacing`, fewer (down to 35%) where its painted coverage is thin, 40,000 at most.
    - Width: a clump is as wide as its share of the card. At every other sample of the guide
      lying on a card (those between interpolated), a straight walk over the surface each way
      across it (`CardExtent`) stops where the card ends (an open edge, a fold, a triangle not
      converted), where the paint does (from painted hair), or halfway to the next card guide on
      the same sheet: the perpendicular bisector to that guide's nearest point, whichever comes
      first, never under half a spacing (unless the card ends sooner) and at most twice the
      spacing. Gathered and dropped guides count as neighbours (their cards stay cards), guides
      sharing its scalp root do not (their paths are its own up to where they leave it). Samples
      off the cards take the nearest one's widths, and the widths are smoothed along the guide.
      Until `0-15-0` a clump was half a spacing each way at most, so a card held one clump size of
      hair per guide however far apart its guides lay. Vanilla's big fans of cards from the
      crown (remake female hair 01's lower layers, 6 to 7 units wide at the bottom) are strips of
      big triangles; fill seeding needs one streamline through each, so they trace 2 to 4 guides
      2 to 4 units apart, and the head showed between their clumps. A lock or a tail narrower
      than `clumpSize` still grows no wider than its card.
    - `fill`: where a walk ends at an open edge of the card or where its paint ends (not at a
      fold, nor at cards kept as cards: no hair grows across a braid), the clump may reach on
      straight, up to `fill` × 3 units past it, to halfway to growing hair on another sheet beside it: running alike
      (cosine 0.7 or more) and beside it rather than a layer above or below (rising under half
      the distance across). With none within reach the clump ends with its card, so a card's
      outer edge grows no hair into the air. Cards side by side fill the gap between them from
      both sides and meet in the middle.
    - Roots: half at the guide's scalp root, spread across it over its share of the card there
      (and along it; wider, up to 4×, when several guides share one root, but beyond the share
      only over scalp that rooted hair covers, so none crosses a hairline or parting). The other
      half spread along the stretch the guide lies on the scalp, up to 0.6 of its length: hair
      combed back from the hairline grows from under the hair before it, not all from the
      hairline.
    - Shape: the guide's path plus an offset in its frame (tangent, the card normal away from
      the head, across). Across the card each strand keeps its place in its clump's width (a
      stratified share of it from one edge), so strands keep their order from root to tip as the
      clump widens and narrows. Its root keeps that order too: the scalp's across direction is
      taken the same way round as the clump's. Until `0-15-0` it was radial × along, the opposite
      of tangent × lift where a card lies on the scalp, and every strand rooted on the mirrored
      side of its clump and crossed it within the root blend: on vanilla remake 01 and 02 and
      Apachii 01, 03 and 09, 98-100% of strands were in clumps whose order across was reversed a
      quarter of the way along (rank correlation -0.92 to -1.00 with the root's; now +0.89 to
      +0.96). That was the tangle at every clump's root, and why regrowing a clump round its
      curve (which keeps each root's side) untangled it. The lift is layer jitter plus `volume`
      towards the tip. `clumpTwist` turns the offset round the tangent, and `clumpStrength` pulls
      it in towards the tip. The difference between the scalp root and the guide's start is
      blended out over the first 2 units (at most 30% of the strand).
    - UVs follow the offset across the card (through ∂P/∂U and ∂P/∂V, at most 0.25), so a clump
      shows the card's painted strands; bones, weights and normals come from the triangle
      under the guide. Strands end up to `tipVariation` short of the guide's tip.
9. **Shuffle, simulated guides, head collider**: as before (see
   [Hair Strands](hair-strands.md#conversion-algorithm-strandgeneratorcpp), steps 7 and 8). A
   strand's simulated guide is chosen from the 64 guides nearest its root at most, and where
   guides lie densely (more than 6 a 2-unit cell on average) the search cells shrink: hair grown
   from guides has several times the strands.

Area seeding (buzz cuts, stubble) grows short strands only on triangles within 1.25 units of the
fitted scalp, each its own guide.

## Hair that is not loose

Strands suit loose hair. A braid traced as strands follows each lobe of the plait and falls
apart into a mess of short clumps, and the hair pulled tight into a ponytail's tie stands off
the head and swings loose. So the conversion finds the parts that are not loose hair and keeps
them as cards (`Region::Cards`); braids hanging free swing on a chain of rigid segments of
their own (`Region::Chain`); and loose hair below a tie or a braid's end grows from there.
`keepWoven` (on by default) turns this off; then, with no region chosen by hand, the result is
exactly that of `0-6-0`.

### Finding woven hair (`FindWoven`)

Braids in Skyrim meshes are geometry, not texture: KS, Apachii and BG3 braids use the same
strand texture as the loose hair, and only vanilla's atlas paints plaits. Measured on the test meshes,
each sheet (welded component) gets a shape from its painted part: its principal axes (spreads:
twice the standard deviation along each), which ways its surface faces round its long axis
(normals folded into six directions), how closed its cross-sections are (of twelve directions
round the axis in 1.5-unit slices, the share holding hair), and how its hair runs along it.

| Shape | Test | Is |
| --- | --- | --- |
| Tube | faces 5 of 6 ways round its length, cross-sections 75% closed, 1.5x longer than thick, hair running along it (0.6), at most 2.75 thick (4.5 if its texture shows a plait: streak coherence under 0.4) | a braid or dreadlock built as a tube |
| Twist | as a tube, but open (an arc) | a plait's twisted strand, or a curl |
| Ring | under 4 wide, flat, facing out round its axis, closed round it | a tie or band |
| Lobe | under 4 long, faces 3 of 6 ways | a plait's lobe, or a bun's piece |

A curl's ribbon spirals round an empty axis, so it is open (a twist) or too thick: ponytail
curls (Apachii 79) and a ponytail rolled into one cone of cards (Apachii Saram, pony 2: 2.9 to
4.0 thick) stay loose. Flat cards never face more than one or two ways, so a layered cut does not
read as a ring however its tiers curve (KS Tails: 33 flat pieces passed the ring test until it
checked which way they face).

Woven sheets in contact (0.75 units) form groups. A group is woven if it is slim, under 2 units
wide where you look at it (the median, over its triangles, of the second spread of the hair
within 3 units), and holds a tube, or at least four lobes of which 30% hang free. Lobes lying on
the head are as often a layered cut as a plait, and keeping a layered cut as cards would lose
all its strands, so only tubes make woven hair on the head. A wide group (a curtain of
dreadlocks, a mass of BG3 curls, measured 2.13 to 2.38) keeps only its long hanging tubes, each
on its own. A ring near the scalp (3 units) is a tie by itself. Small sheets touching a woven
group over 60% of their samples, with under half its area, join it (a plait's lobes built as
flat strips).

A piece is then split: what lies on the head (within 2 units of the scalp, and above the skull,
direction z from its centre above -0.6) stays with the head bone as cards, and each connected
hanging part becomes a chain if it is at least 3 units long past its pinned joints and its end
lies below its root (a bun on top does not swing). A hanging part that is not slim (braids
hanging side by side and touching) splits into a chain per sheet. Chains go to the biggest parts
first, 16 at most, 16 joints each.

**The chain** (`BuildChain`) follows the piece's centre line from its end nearest the scalp:
triangle centres linked within 1.5 units, Dijkstra from the lowest, binned by distance through
the piece in 1-unit steps, the area-weighted centre of each bin, smoothed twice, resampled at 2
units or more. Joints lying on the head (within 1 unit and above the skull) are pinned to the
parent bone (the dominant bone at the root). Its radius is the median distance of the piece's
triangles from the centre line. Card vertices on a chain blend the two joints of their nearest
segment by where they project on it.

Where a chain's cards meet cards kept on the head (the braid leaving a French braid, a cap or a
crown, or a braid painted half Cards and half Chain), the two sides share welded vertices. Those
must move as one, or the braid tears off the head as it swings. Within 2 units of such a vertex
the chain's skin gives way to the mesh's own (smoothstep over the distance), and the pinned joints'
weights always go to the mesh's own skin, which is exact where the mesh skins hair to more than the
parent bone. So do vertices more than 4 radii (at least 4 units) off the chain's line: a branch of
the piece its centre line does not follow (Apachii 03 has one 10 units off, at the back of the
head) would otherwise swing on a long lever round its joint.

### Gathered hair, ties and tails (`BindToWoven`, `FindTies`)

Woven triangles take no part in tracing, so loose hair stops at them and hair below a braid's
end starts there. Before binding:

- **Gathered.** A rooted card guide ending at woven hair on the head (a braid along the scalp,
  a tie, the top 2 units of a chain), or inside a hanging braid (within 1.5 radii + 0.5 of its
  centre line), is gathered into it: pulled tight to the head, it stays cards. So is one
  starting there and lying on the head all the way: on a tight cap the cards run either way
  (Apachii Navi's cap runs from the band to the forehead). A guide that merges onto gathered
  hair is gathered too (a layer under the cap).
- **Tied.** A floating guide starting at woven hair grows its strands from there: a braid's
  tuft below its end (only past 70% of a chain's length; strays along a braid bind as usual),
  or hair below a woven tie. One that runs back onto the head from there is gathered instead.
  Strands of a guide tied to a chain are skinned rigidly to its joints at their root, so they
  ride on the braid, and the simulation's targets follow them (`TargetSkin` counts chain
  weights at full guidance).
- **Ties without a band** (`FindTies`). A floating guide that rooted hair runs into (as
  continuation finds it) is a tail. Tails starting within 2.5 units of each other share a tie
  if at least four card guides gather into it from roots at least 4 units apart, converging (their
  roots twice as far apart as their tips), with every tail within 2.5 units of its centre, at
  least six tail card guides, and the tie within 3 units of the scalp. A layered cut's lower
  tier carrying on from the one above fails on convergence (its hair runs side by side) or on
  its few tails (the synthetic curly and coily presets found false ties with three and four). The feeders are
  gathered, and so is all hair lying on the head that runs to the tie (its tip or root within
  the tie's radius + 2.5, or its last segment pointing at it): a cap's front row stops short of
  the tie. The tails, and any other floating guide starting at the tie, are tied: their strands
  root on their own card at their start, spread across it as far as the card reaches. Until
  `0-11-3` they also spread off the card both ways by up to a quarter of a spacing and across
  it by the full spacing, and a ponytail's tail grew from a ball of roots round its tie.

Card guides dropped for starting far from the head keep their cards now (before, they vanished
with the rest of the cards).

### Regions of every triangle (`LabelTriangles`), and the kept cards (`BuildCards`)

Woven triangles take their piece's region. Every other converted triangle goes with the card
guide nearest it on its sheet (within 2 spacings, its own path before binding extended it):
gathered and dropped guides keep their cards. Triangles the conversion skipped take the region
of their copy on the same vertices, or of the kept sheet whose back face they are, or of the
nearest labelled triangle within 1.5 units. `cardVertices` copies each kept triangle's vertices
(per chain, so a vertex shared with a chain triangle is skinned twice), with the mesh's tangent
frame (or one from the UVs) and its bones, or two joints of its chain.

**The seal.** Where tied hair grows out of kept cards (a ponytail's tail below its tie, the
tuft below a braid's end, hair painted Strands below hair painted Cards or Chain), its strands
start as a thin fringe of roots at the cards' edge, and the hair looked broken off there. So
`cardVertices` also draws a band of the strands' own cards over their roots: each Strands
triangle touching kept cards (within 0.75 units) near the start (within a spacing) of tied hair
at least 5 units long is cut, along its flow, to the band from 0.75 units before the strands'
roots to 1 unit past them. The cut's vertices lie on the triangle's edges and are shared with
the triangle across each edge; they ride with the cards the band touches (a chain's joints, or
the mesh's own skin). A sheet the band would cover more than 35% of is hair lying over the
cards (wisps along a braid), not growing out of them, and is not sealed. `triangleRegions`
still reports those triangles as Strands. On the 51 real meshes the seal adds 80 to 570 card
triangles to a ponytail or a braid's tufts (vanilla remake 05, 09, 11, 12, 16; Apachii 79, 64,
Saram, Corse; KS TombRaider), and 1,200 to 2,900 to the BG3 curls (Orin, Laezel, Minthara,
Karlach).

### Choosing regions by hand

`Settings::triangleRegions` sets any triangle's region (`RegionChoice`: Auto, Strands, Cards,
Chain); it wins over `excludeUV` and `chainUV`, whose rectangles set Cards and Chain by the
triangle's UV centre. Triangles chosen as Cards or Chain form pieces of their own (connected
sets); a Chain piece is one chain, pinned where it lies on the head, and stays cards if it does
not hang. Triangles chosen as Strands are never woven, and a card guide whose own path lies mostly
over them is never gathered into a braid or a tie (`BindToWoven`, `FindTies`, or merging onto
gathered hair): it stays rooted, or merges, and grows strands that end at the braid or tie.
`Result::triangleRegions` reports Strands for every triangle chosen so. What a Strands choice
cannot do is give hair a root: a card guide dropped for starting far from the scalp grows
nothing, so its chosen triangles show neither cards nor strands. A designer can show `triangleRegions`,
let the user paint `RegionChoice`s per triangle (or pick a piece and set all its triangles), and
convert again: triangle indices do not change with the other settings.

A choice changes only the triangles chosen. `FindWoven` finds braids, twists, ties and buns from
every triangle, as if nothing were chosen, and only then takes the chosen triangles out of the
pieces it found (`WovenPiece::chosenAway`). A braid partly chosen as cards is still a braid, its
chain built through all of it; a braid chosen away whole keeps its centre line (`lines`) without
a chain, so hair ending at it is still gathered and hair below its end still grows from it.
Pieces found get chains before pieces chosen as Chain. Random numbers are drawn per root edge,
per triangle and per card guide (`KeyedRandom`, keyed by where the guide starts), not from one
stream for the mesh, so a choice that changes how many numbers one part of the mesh draws does
not reseed the rest. What a choice can still change elsewhere is hair whose streamline runs
through the chosen triangles: chosen cards are not traced, so a streamline stops there and the
hair past them starts anew (or is gathered into them). On Apachii hair03, painting the top 30%
of the hanging braid as Cards turned all 762 triangles of the gathered cap to strands before;
now it changes no other triangle, nor does painting the whole braid as Cards; painting the top
30% of the cap itself as Cards moves 40 of the other 2,500 triangles, where its streamlines ran.

### Choosing the root end and attach points

`Settings::triangleFlow` (`FlowChoice` per mesh triangle: Auto, Reverse) turns a triangle's flow
round after `ChooseFlow`: its hair's root is where the conversion found its tip. For cards traced
from the wrong end, whose hair then roots on the head or on a card at its tip.

`Settings::attachPoints` (a position and a radius each) attaches hair by hand (Scalp seeding).
Before binding, each card guide with an end within a point's radius (the nearer end, of the
nearest point) grows from that point by that end: reversed if it was its tip, the point added
as its first sample, `Tied` to a tie at the point (`AttachGuides`). The ties are made after
`FindTies` (`TieAttached`), so none pulls other hair in; a point within `kGatherReach` of a
chain's triangles puts its tie on that chain, and the hair swings with the braid. Attached hair
takes no other part in binding.

### Chains in motion (`ChainSimulator`)

The chain is simulated on the CPU, in the same module so a designer can preview it: points at
the joints, the pinned ones carried by the parent bone. Each free joint moves with its target
(where the parent bone alone carries it) plus a velocity of its own relative to it, Verlet-style:
gravity (687 units/s², Skyrim's), `inertia` (0.4) of the target's acceleration taken against it,
at most `maxInertia` (400 units/s²), and `damping` (0.12) of it lost per 1/60 s step. Damping the velocity relative to the
head, not in the world, matters: a braid on a running actor otherwise meets a headwind of
`damping` x speed per step, about 2000 units/s² at a run against gravity's 687, and streams up
behind the head. Then `iterations` passes pull each segment towards its styled direction as the
segment before it carries it (TressFX's local shape constraint: half the pull on each end, the
pinned ones excepted); `iterations` passes keep each segment's length moving only the joint
further from the root (follow the leader) and push joints out of capsule colliders by the braid's
radius, but never further than its styled place lies, and never less than half of it. What the
constraints moved becomes velocity, less `dftlDamping` (0.9) of the length correction of the
joint below (DFTL, Müller et al. 2012), without which follow the leader adds energy and the
chain swings by itself. A push out of a collider gives no speed away from it beyond what the
joint already had: as velocity, every stride of a back or arm capsule moving into the braid
kicked it off the body. `Bones` gives each joint's skin-to-world transform: the bind pose turned
with its segment and carried to the joint as drawn, the parent bone as it is now plus the offset
simulated at the last two steps blended by the frame's position between them, so a chain follows
the head smoothly between steps. The pinned joints keep the parent bone's turn, so the first free
segment bends from the head's pose to the next joint's. Until `0-11-2` the last pinned joint
turned with the segment leaving it, swinging the cards round the root with it: swung 30 degrees,
the seams of nine real braided meshes (Apachii 03, Viking long braid, Navi 2 braids, KS
TombRaider, KS Dreadlocks, BG3 Orin, vanilla remake 03, 14, 16) opened by 0.5 to 4.6 units. Now
none opens (`swing.py` in the session's harness: every chain swung rigidly round its root, the
kept cards skinned as the game does); the blend stretches a few long card edges instead, by up
to 1.2 units, and by 3.3 units on Apachii 03's off-line branch.

`tools/hair_cards_to_strands/chain_check.cpp` checks it against a head at rest, running,
starting and stopping, spinning, shaking, running while bobbing, turning (in 0.15 s, and in
one frame), and running with the back rocking 3 units against the braid at a stride's rate. A
36-unit braid sags 2 units under gravity and holds still; no motion lifts a joint more than 3
units above its styled place or strays one more than 12 from it (0-7-1's defaults, which felt
light in game, lifted it 11 and swung it 22 on the half turn, 7 and 14 running with a bob, and
the rocking back stretched its segments 5%); segments keep their length within 0.3%; joints stay out of
the head and neck; the chain comes to rest within two seconds of the head stopping; cards round
the last pinned joint stay exactly where the head puts them (they moved up to 0.57 units before
`0-11-2`). The `0-7-0`
simulator, which damped world velocity and pulled only the lower end of each segment, failed
all but rest: braids rose up to 50 units above their styled place (above the head), stretched
segments by up to 88% on a snap turn, and were still swinging two seconds after a run stopped.

### Strands in motion, for previews (`StrandSimulator`)

The game simulates guide strands on the GPU (`StrandSim.cs.hlsl`, see `hair-strands.md`,
Physics). `StrandSimulator` is a CPU port of it for tools that preview what the game will do with
a hairstyle (the Skyrim Hair Designer): the shader's integration with gravity, damping and the
global pull, velocity shock propagation, local shape constraints, wind, length constraints, the
stretch limit and the position clamp, on fixed 1/60 s steps across each frame with the targets
interpolated (`SimClock` is `StrandRenderer::BeginFrame`'s clock), and the head field's collision
(`HeadShape`: the head's surface per direction from a centre, no point pushed shallower than its
target lies). `Follow` draws a strand as `StrandSkin.cs.hlsl` does: its own target moved by its
guide's drawn offset at the same distance from the root, spread by the tip separation, out of the
head. Both follower root points remain at their own targets, irrespective of guide length or
tip separation; otherwise a longer follower samples movable guide points at its root.
`StrandMotion` holds a style's motion fields. `SetRest` changes the guides' rest shapes
without restarting them, for a tool that lets guides hang under the simulation while they are
styled. Left out: the body's distance field, the
bone capsules, the cards' field, and skinning other than the head bone (the game's Guidance 0).

`tools/hair_cards_to_strands/sim_check.cpp` replays the head poses and frame times the shader's
NumPy port (`tools/hair_strands_sim_check.py --reference FILE`) recorded for 31 cases (hanging,
level and rising locks, a scalp lock and a fringe on an ellipsoid head; still, turning,
sprinting, bowing, walking; every preset; 30 to 144 fps with uneven frames; wind; tip separation)
and compares the guide as drawn, its simulated points and a follower, every frame: the C++ (in
single precision, as the shader) stays within 0.007 units of the port (double), the limit is 0.1.
Hair sliding over the head after a sprint stops is not compared: contact makes it chaotic, and
a 1e-5 nudge to its rest shape parts the port from itself by 3 units within a second. Measured
with it, head still for 4 s (straight unless named): a 20-unit lock styled level ends with its
tip 16.6 units from where it was styled (wavy 16.4, curly 11.1, coily 1.1, locs 21.2); a 10-unit
one 5.5; a 4-unit one 0.02; a 20-unit one styled rising at 45 degrees 21.6 (it falls past level);
one styled hanging 1.2. The global pull holds only the first 40% of a strand to its style.

## Results

Measured with `0-16-0` (hair on the scalp grown from guides) on six real meshes against `0-15-0`
(a clump per card guide), with the defaults. The vanilla remake meshes were exported without
their texture (it lies in the game's archives; the owner's projects convert them so too), the
Apachii ones with theirs. Head showing through is `tools/hair_cards_to_strands/showthrough.py`:
of the scalp sphere where a root of either conversion lies within 2 units (the face and neck
left out), the share no strand covers seen orthographically from eight directions round the
head and eight more from 30 degrees above, strands drawn as 0.08-unit dots. It is not the earlier
session's script the older table below used, so its numbers differ from that table's. How
closely the hair keeps to the cards is `tools/hair_cards_to_strands/fidelity.py`: the distance
95% of strand points lie within of a painted card, and lift over the top of the head (per
10-degree direction, the 95th percentile height of the hair off the scalp sphere against the
outermost card's, the median of those; 1 is as high as the cards).

| Hair | Strands (`0-15-0` → `0-16-0`) | Guides, partings | Head showing through | 95% within, units of a card | Lift over the top | Conversion, one thread |
| --- | --- | --- | --- | --- | --- | --- |
| vanilla remake 01 | 3,185 → 22,821 | 130, 9 | 5.9% → 1.8% | 0.31 → 0.43 | 1.07 → 0.88 | 45 → 701 ms |
| vanilla remake 02 | 2,796 → 22,443 | 109, 5 | 8.2% → 2.6% | 0.28 → 0.46 | 1.02 → 0.89 | 46 → 677 ms |
| vanilla remake 19 | 5,677 → 20,488 | 123, 23 | 12.1% → 6.4% | 0.33 → 0.42 | 1.09 → 0.95 | 76 → 779 ms |
| vanilla remake 05 | 3,074 → 9,640 | 37, 0 | 83.7% → 65.4% | 0.40 → 0.85 | (no cap) | 36 → 224 ms |
| Apachii 01 | 4,969 → 25,715 | 185, 5 | 3.2% → 1.6% | 0.28 → 0.48 | 1.08 → 0.98 | 131 → 887 ms |
| Apachii 09 | 8,232 → 20,920 | 165, 6 | 2.5% → 4.5% | 0.27 → 0.51 | 1.02 → 0.85 | 545 → 1,513 ms |

Roots now cover the scalp evenly where the cards' hair lies, with no stripes of bare scalp
between the cards' runs, and each lock is no longer a flat ribbon. Grown from the guides alone
(before keeping to the cards, as `fillVolume=0 followCards=0`), the hair was smoother than the
cards and lay on the scalp: 95% of points within 0.70 to 1.07 units of a card, lift over the
top 0.33 to 0.92 (0.33 on vanilla 01, whose top layer arches about a unit over its middle
parting), and 15.7% of Apachii 09's head showing (its big hair stands off the scalp in layers).
Historical blended-field diagnosis (superseded by single-guide growth): blending guides from neighbouring cards lands between the cards, and their waves, out of step,
cancel; the guides themselves keep to the cards (95% of their points within 0.29 on vanilla 01),
and neither closer guides nor sharper blending helped. Keeping to the cards halves the distance
and brings back the lift, and with it the cards' locks and partings; the hair still lies a
little lower over a parting than the cards (0.52 to 0.56 units off the scalp on vanilla 01's,
the cards 0.70 to 0.81, `0-15-0` 0.51 to 0.63). Guides 2 units apart do as well as closer ones
(0.75 units apart: 443 on vanilla 01, the same distance and lift); 3 units apart fewer still,
but hair grows only within 2 units of a guide and the synthetic bob grows 15,487 strands
against 18,003.
Vanilla 05 keeps most of its cap as cards, so strands cover little of the head either way.
Vanilla 19's crossing braids lay spurious partings. Of the time, keeping to the cards is about
40% (vanilla 01: 691 ms, 393 without): making guides takes 27 ms on vanilla 01 and growing its 22,821 strands 478 ms on one
thread (21 us a strand; 27 on vanilla 19, 37 on Apachii 09), where growing from the guides alone
took 7.5 to 16; `groom_check` grows 20,000 strands without cards in 0.13 s.

`check.py` passes every case with its limits unchanged: roots 97.3-100% on the skull (the bob's
97.3% the lowest, against a limit of 97%), none floating, stubs at most 2.8%, at most 0.4% of
points inside the skull, fidelity (95% of points within) at most 0.54 units of a card against
0.84 before, and coverage of the painted cards 0.89-1.00 against 0.89-1.00. Strand counts rise
from 1,260-4,540 to 15,500-21,700 (the field's density is per square unit of scalp); the tied
ponytail and area seeding are as before.

The measurements below are of `0-15-0` and earlier.

Measured with `0-15-0` on seven real meshes (vanilla remake female 01, 02, 05, 19; Apachii 01, 03,
09), against `0-14-0`. Head showing through: of the head's surface under the hair (a root within 2
units on the scalp sphere, the face and neck left out), the share no strand covers seen
orthographically from eight directions round the head and eight more from 30 degrees above, the
strands drawn as 0.08-unit dots (the session's `showthrough.py`):

| Hair | Strands (`0-14-0` → clump shares → `fill` 1) | Head showing through | Conversion |
| --- | --- | --- | --- |
| vanilla remake 01 | 2,700 → 3,185 → 3,588 | 9.1% → 4.7% → 2.7% | 39 → 46 → 89 ms |
| vanilla remake 02 | 2,280 → 2,796 → 3,073 | 8.9% → 4.2% → 3.3% | 40 → 46 → 79 ms |
| vanilla remake 19 | 5,100 → 5,677 → 6,833 | 19.9% → 17.5% → 14.8% | 66 → 77 → 114 ms |
| Apachii 01 | 4,860 → 4,969 → 5,660 | 4.5% → 4.4% → 1.2% | 124 → 132 → 211 ms |
| Apachii 09 | 7,777 → 8,232 → 9,163 | 1.3% → 0.4% → 0.3% | 513 → 548 → 944 ms |

Vanilla remake 05 and Apachii 03 keep most of their caps as cards, so strands cover little of the
head there either way (their counts rise 30% and 2%). `check.py` passes as before: on its
synthetic styles, whose cards are narrow and their guides close, strand counts are the same but for
the untextured layered style (+2%) and the coily preset (+1%), coverage within 0.007 and the 95th
percentile distance from a card within 0.02.

Measured with `0-11-3` on the real meshes below (the harness that rendered them, in the
session's scratchpad): of the tied strands' points, those more than 0.5 units from any painted
card fell from 3.2% to 0% on KS TombRaider, from 0.9% to 0.1% on vanilla remake 05 and from
1.1% to 0% on 09, and the tails of Apachii 79 and vanilla 05 no longer start as a ball of roots
round the tie. Strand counts and regions are unchanged on all 51.

The numbers below were measured before random numbers were keyed per root edge, triangle and
card guide ([Choosing regions by hand](#choosing-regions-by-hand)). Conversions now differ draw
for draw: on seven Apachii meshes (01, 03, 05, 09, 12, 20, 40) strand counts and median
lengths stay within the spread the earlier generator showed across seeds 1 to 3, and the
regions found are the same but for a few triangles. `check.py` has not been run again since.

`python tools/hair_cards_to_strands/check.py` on the synthetic styles in `synth.py` (a skull
ellipsoid of radii 6, 7.2 and 7.6 with layered cards on it), compared with the `0-5-1` generator:

| Style                                                                                                                 | Floating roots (before → now) | Stubs under 2 units | Median length |
| --------------------------------------------------------------------------------------------------------------------- | ----------------------------- | ------------------- | ------------- |
| layered long (cap, curtain, outer layer 1.8 off, floating under-layer, side locks, fringe, stray piece, texture gaps) | 26.5% → 0%                    | 11% → 0.7%          | 10.0 → 19.5   |
| ponytail (cap gathered into a tie, tail)                                                                              | 28% → 0%                      | 15% → 0.1%          | 9.5 → 30.7    |
| bob                                                                                                                   | 6.1% → 0%                     | 15% → 0.8%          | 8.0 → 8.6     |
| buzz (area seeding)                                                                                                   | 0% → 0%                       | short on purpose    | 0.5 → 0.5     |

The stray piece now grows no strands (77 before). Every case (four styles, the curly, coily and
locs presets, no texture, area seeding, wide clumps, another seed) roots at least 99.7% of
strands within 1 unit of the skull (97% with area seeding, whose roots lie on the cards up to
1.25 units out), puts at most 0.1% of points more than 0.3 units inside it, and keeps 95% of
points within 0.6 units of a card (0.85 with the coily preset's volume). Outside area seeding,
strands cover 88-100% of the painted cards. A conversion takes 40-180 ms. Area seeding the long
style (23,000 strands) takes 0.9 s, and a dense 14,000-triangle test 0.5 s.

With [Hair that is not loose](#hair-that-is-not-loose) (`0-7-0`), every synthetic case converts
strand for strand as before, with `keepWoven` on or off: none has woven hair, and only the
layered style's stray piece (24 triangles) is now kept as cards rather than dropped. The
ponytail without its texture finds its tie: the cap (43% of the triangles) stays cards and all
570 strands grow from the tie, rooted within 0.62 units of its radius. With the texture the
cap's painted hair stops over 2.5 units short of the tail, so the tail carries on from the cap as
before.

On real meshes, exported from the owner's mods with the designer's `hair_convert ... ctsm=`
(51 meshes: KS Hairdo's, Apachii, BG3 ports, Vanilla Hair Remake), rendered region by region:

| Hair | Kept as cards | On chains | What was found |
| --- | --- | --- | --- |
| Loose: Apachii 01, 09, 53, 58, 95, Eclipse pony, KS Tails, Swallow Tail, vanilla remake 01, 07, 15, 18, 20 | 0-2% | 0 | nothing (KS Tails' 33 flat tier pieces once read as rings) |
| Apachii 03 "Long Braids" | 28% | 33%, 2 chains | the cap gathered into two hanging braids, their tufts tied to the chain ends |
| KS TombRaider | 18% | 26%, 1 chain | the French braid on the head stays cards, the braid below it swings, its tail grows from its end |
| KS Abracadabra braid, Apachii Viking long braid | 86-90% | 10-14% | cap and bun gathered, the braid a chain; no strands |
| Apachii Navi braids long, Navi 2 braids | 57-63% | 26-32% | cap gathered into the band, the braids chains, the beaded side braids too |
| Apachii 79 (high ponytail), Saram ponytail, BG3 foxtail | 24-68% | 0-7% | the cap gathered into the tie; the curly tail grows from it |
| Vanilla remake 05, 09, 11, 12 (ponytails) | 20-33% | 0 | a tie of 15-26 tails, 23-34 card guides gathered into it |
| Vanilla remake 02, 03, 04, 06, 08, 13, 14, 16 (small braids) | 15-55% | 9-21%, 1-7 chains | the vanilla atlas's plait-textured braids |
| KS Dreadlocks, Amara dreads | 35-64% | 19-21%, 7-16 chains | a chain per dreadlock, 16 at most; the rest cards |
| Apachii 64 (curly bun), BG3 Arabel, Laezel, Minthara | 36-68% | 0 | buns and pulled-back hair gathered; their loose locks strands |

Misses: vanilla 19's braids (a crown of braids wider than 2 units where it meets the hanging
ones), 10's braided crown and 17's braided buns stay strands, as before; vanilla 21's dreadlocks stay cards without
chains (each too short past the head to swing); BG3 Karlach's mane keeps 2 short chains and some
ties among its curls.

## Tools

`tools/hair_cards_to_strands/`:

- `convert.cpp`: a command-line front end, `cards_to_strands <mesh.ctsm> <out.ctsr>
[key=value ...]` (keys as in `Settings`, `groom.<key>` for `Settings::groom`, with `keepWoven=0|1` and `excludeUV` / `chainUV`
rectangles as `minU,minV,maxU,maxV`, `regions=<file>`: one `RegionChoice` byte per mesh
triangle, as `triangleRegions`, `flow=<file>`: one `FlowChoice` byte per triangle, and
`attach=x,y,z[,radius]`, more than once for more points). Build:
  `g++ -std=c++20 -O2 -I src/Features/HairStrands/CardsToStrands tools/hair_cards_to_strands/convert.cpp src/Features/HairStrands/CardsToStrands/CardsToStrands.cpp src/Features/HairStrands/CardsToStrands/Groom.cpp -o cards_to_strands`.
  Its results (`.ctsr`, version 3) carry the guides made, the partings, and each strand's cell
  and guide.
- `ctsio.py`: writes and reads meshes (`.ctsm`) and reads results (`.ctsr`); the formats are in its
  docstring.
- `synth.py`: the synthetic hairstyles.
- `chain_check.cpp`: checks `ChainSimulator` (see Chains in motion).
- `sim_check.cpp`: checks `StrandSimulator` against the shader's NumPy port (see Strands in
  motion): `python tools/hair_strands_sim_check.py --reference build/sim_reference.bin`, then
  `g++ -std=c++20 -O2 -I src/Features/HairStrands/CardsToStrands tools/hair_cards_to_strands/sim_check.cpp src/Features/HairStrands/CardsToStrands/CardsToStrands.cpp -o sim_check`
  and `sim_check build/sim_reference.bin`.
- `check.py`: builds the converter, runs every case and fails on a missed limit: loose styles
  must keep (almost) nothing as cards, and the untextured ponytail must find its tie and grow its
  tail from it. `--render DIR` draws each style from the side, back and top; `--compare EXE` runs
  another converter with the same command line beside it; `--exe EXE` checks a converter
  already built (where there is no g++, the Skyrim Hair Designer's `cards_to_strands_cli`).
- `groom_check.cpp`: checks the `Grower` and `MakeGuides` on a sphere: within the cutoff every
  patch of surface has roots at the density (within 25%) and none lie beyond it; roots stay put
  when guides change; a strand at a guide's root is that guide; a tie between alike guides
  belongs to the lower index and lies between both, nearer its own, and guides
  combed apart give one or the other, never between; a parting keeps the guides across it out;
  growth is deterministic and row by row gives what growing everything does; made guides lie a
  spacing apart, inside the cards, with a parting between hair combed apart. Each root has
  one owner, first among the guides it looked at; distant guide edits cannot change its
  strand, including with clumping enabled.
  Legacy card attraction settings cannot alter the guide path; source support and scalp
  phase alignment remain enforced. 20,000 strands grow in under 0.5 s on one
  thread. `groom_check mesh.ctsm` converts a mesh and times making its
  guides and regrowing its hair. Build as `sim_check.cpp`, with `Groom.cpp` too.
- `showthrough.py`: how much of the head shows through conversions (`.ctsr`) compared over the
  same scalp (see Results).
- `fidelity.py`: how closely conversions keep to the cards they came from (`fidelity.py
  mesh.ctsm a.ctsr b.ctsr ...`): distance from the painted cards, the share of them reproduced,
  and lift over the top of the head (see Results). Strand path coverage takes 40,000 deterministic
  area-weighted samples on triangles assigned to strands, skips texels below 0.3 alpha, and
  measures the fraction within 0.6 units of a strand sampled every 0.32 units or closer.
  The lowest quartile uses the bottom 25% of painted samples by Z. Compare the same
  triangle assignments across runs. Coverage alone cannot measure fullness or motion.

## Limits

- Hair grows up to `maxGuideDistance` (2 units) past the outermost guides. `MakeGuides` keeps
  them about 1.5 units inside the cards' hair, but where that hair is narrower (a lock, a
  corner, a row of roots along the nape) a guide lies nearer its edge and its hair reaches up to
  2 units past it. Check the hairline from the front; the cutoff may want tuning.
- Partings are found from hair running apart at its roots; crossing braids (vanilla 19)
  can lay spurious ones. Nearest-guide assignment respects those boundaries.
- Big hair standing off the scalp (Apachii 09) shows more of the head than its clumps did (4.5%
  against 2.5%; see Results).
- Root ownership is discrete at nearest-guide boundaries, but shapes are not: alike
  neighbours blend in near the boundary. Unlike neighbours never do, so a missing lock between
  unlike guides must be supplied by a guide.
- Locks have depth, so individual fibres can lie off the source surface. Use zero clumping
  and variation to judge the guide paths alone. Dense clusters can exhaust the local root
  budget and leave some locks thin.
- Making guides from the card guides needs them to be good: the regions chosen by hand, the
  attach points and the flow choices are still the way to fix a conversion.
- The scalp is fitted to the innermost hair. Big-volume hair with no scalp cap and no cards
  near the skin fits a scalp too far out, and roots sit on the inner hair shell. The actor's
  head mesh would give the real scalp; Hair Strands already reads it for collision.
- Root binding is greedy and local, not HairCS's global assignment: scalp coverage follows the
  cards that reach the scalp, so a style whose cap is sparse is sparse at the roots.
- Continuation needs the feeding hair's tip within 2.5 units of the tail's start. A tie modelled
  as a solid band between them roots the tail on the band when the band is found as woven; with
  **Keep Braids and Ties as Cards** off, or a band that does not read as a ring, the tail merges
  onto the nearest lock instead.
- Finding woven hair is a set of shape tests tuned on 51 real meshes (see Results), not a
  learned or global method: braids lying on the head made of lobes stay strands, a crown of
  braids meeting hanging ones can read too wide, and a mass of small rolled clumps (BG3 hair) can
  give a few short chains. `triangleRegions`, `excludeUV` and `chainUV` correct it by hand.
- A tie needs at least six tail card guides and its hair's painted tips within 2.5 units of
  the tail. A cap whose texture fades out well before the tie is not gathered.
- Chains are one per hanging part, 16 at most: a curtain of dreadlocks beyond that keeps its
  cards still. A chain swings rigidly per segment: a braid does not twist about its own length.
- The conversion has run on real meshes only through the command line; the game draws the
  kept cards and chains, untested in game so far; see [Hair Strands, Verifying changes](hair-strands.md#verifying-changes).
