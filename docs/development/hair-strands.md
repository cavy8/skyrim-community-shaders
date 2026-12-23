# Hair Strands

Makes hair move. Hair card meshes are converted at runtime into simulated strands (guides); what the
guides move and what is drawn depends on the look. Personal feature, added 2026-09-28 (Alpha).

The player, followers (`IsPlayerTeammate`) and everyone else each have a look of their own
(`PlayerLook`, `FollowerLook`, `OtherLook`: `ActorLook`):

-   **As the game has it** (`Game`): the feature leaves their hair alone.
-   **Cards, moving** (`Cards`): the hairstyle exactly as its artist made it, texture, layering and
    tips included, and unseen strands move every vertex. At rest nothing differs from the game's own
    hair. See [Carried cards](#carried-cards-cardskincshlsl-cardlightinghlsl).
-   **Strands** (`Strands`, the default): the same cards cut into thin locks along the hair painted on
    them, with single hairs drawn on the locks and loose off them. See
    [Locks and single hairs](#locks-and-single-hairs-hairlockscpp-lockshlsli).
-   **Generated strands (experimental)** (`Generated`): ribbons grown from the cards are drawn in place
    of them. `.skhair` files from the designer are always drawn this way. What follows about strand
    drawing, strand counts and strand shape is about this look.

Cards and Strands are one conversion: `HairLook` on a style only says which of its triangles are drawn,
so hair changes from one to the other without converting again. That is also the distance step: past
`StrandDistance` everyone but the player goes from Strands to Cards, and past `LodEnd` to the game's own
hair. A style may insist on a look (its **Appearance**): always cards, or always generated strands.

The first in-game run (2026-09-28, `0-1-0`) showed three faults, fixed in `0-1-1`:

-   Brows, lashes, beards and hairlines were converted too. They carry the hair-tint
    material, and the old classification fell back to it for any head part. See
    [What converts](#what-converts).
-   Strands were drawn over the cards (the default mode was Hybrid). Strands now always
    replace the cards, and the cards come back only as the fallback: past the strand
    distance, over the budget, while generating, or when the actor fades.
-   Strands did not match the hair's shape. The generator filled the whole card geometry,
    but cards are mostly transparent: tapered tips, gaps between locks, and whole empty
    regions of beard and brow meshes. Strands now follow the texture's alpha. See
    [Conversion algorithm](#conversion-algorithm-strandgeneratorcpp).

The second run (`0-1-1` before the depth fix) drew the strands (the statistics counted them)
but showed the hair as a flat, sky-coloured card silhouette, the same look as a hair
permutation that is still compiling. Two causes:

-   Alpha-tested hair has a depth prepass (Utility shader), and its lighting pass tests depth
    for equality against it. No strand fragment off the exact card surface passes, so no
    strand was ever visible on alpha-tested hair. That was already true in the first run,
    where only the blended brows and beards showed strands.
-   The cards were hidden in the lighting pass only. Their prepass depth stayed, so the
    deferred composite shaded the card silhouette from an empty G-buffer.

The strands now draw with their own depth state, and the cards are hidden from the depth
prepass as well. See [Why it is built this way](#why-it-is-built-this-way).

The third run (`0-1-1`) showed five faults, fixed in `0-1-2`:

-   Some hair exploded into huge, long strands (up to 40,000 strands averaging 60-90 units).
    `MeshExtract` read positions as half floats unless `VF_FULLPREC` was set. SSE always
    stores float positions, and plain `BSTriShape` hair (flags `0x5b`) does not carry the
    flag, so every attribute of those meshes was read from the wrong bytes. Positions are
    now always floats, and a layout that disagrees with the descriptor's size fails the
    conversion.
-   Criss-crossing sheets of strands: the same cause (strands across garbage triangles).
-   Strands through heads. Clumping averaged point *k* of every strand in a clump, but point
    *k* sits at a different distance on strands of different length, and that average lies
    inside the skull. On KS Simonne, clumped points up to 5.5 units off the hair surface.
    The width-sized depth nudge also lifted strands on cards tucked under the scalp through
    the skin.
-   Distant shadows over the hair. The sun and shadow-light shadows come from a
    screen-space shadow mask built from the depth prepass, and with the cards gone from the
    prepass the mask at hair pixels held the shadow of whatever was behind the hair.
-   Thin, see-through hair. The pixel-width floor counted output pixels, not rendered
    ones, so with DLSS strands were narrower than a rendered pixel. The exploded hairs also
    took 40,000 strands each out of the per-frame budget, which thinned the rest.

The first `0-1-2` build, run the same day, showed vanilla Nord hair as ladders of short
strands over sky-coloured holes:

-   Holes: the prepass hook drew strand depth only while `inWorld` was set, but the depth
    prepass (`Main_RenderDepth`) runs before the world pass sets it. The cards kept their
    prepass depth while the lighting pass hid them, so the head behind failed its depth test
    and only strands just in front of the card surface drew. The instance itself now marks
    the world's hair.
-   Stubs (median strand 1.1 units). Vanilla's atlas lays one strip sideways (hair along U),
    and every strand on those cards ran across the strip. And vanilla hair is fully
    double-sided with front and back copies interleaved: keeping the first copy of each
    triangle left each side a checkerboard of isolated triangles, so every strand ended
    within one. KS Simonne lost length the same way at bands shared with another sheet's
    back (median 2.9 units). See [Conversion algorithm](#conversion-algorithm-strandgeneratorcpp).

The second `0-1-2` build fixed the hair but broke the world: terrain vanished, and other
objects dropped out or drew in the wrong order. With ReverseZ on, the depth prepass binds a
flipped depth test (`GREATER_EQUAL`). The strand draw read the pass's states back through
ReverseZ's read-back hooks, which return the unflipped ones, and then restored those raw.
That left `LESS_EQUAL` bound while the game and ReverseZ both still took the flipped state
as bound, so every later prepass draw tested depth backwards and wrote none. Terrain
Blending draws terrain from the prepass depth, so the terrain disappeared. The lighting
pass had escaped until then only because the hair's `EQUAL` test reads the same either
way. Reads and writes now never mix the two: with Bottle's current ReverseZ (no passthrough),
everything goes through its hooks, which return requested states and map what is bound.

`0-2-0` (2026-09-28) adds strand physics: guide strands simulated on the GPU, which every
other strand follows. It works on SMP and non-SMP hair alike, and SMP bone motion only
guides it. See [Motion](#motion). The solver was checked against a Python
port, not yet in game.

The first `0-2-0` run (Vanilla Hair Remake SMP with Sassy SnW's retexture) showed two faults:

-   Tips flew about unless stiffness was 1 (fixed in `0-2-1`). Followers turned their offset
    from the guide by the guide's bend, so the offset acted as a lever. That hair's strands
    average 3.8 units over 14 points, so a guide bends a lot per unit of offset. In the
    NumPy port at idle, a follower 2.5 units beside such a guide strayed 7× as far from its
    target as the guide and stretched 35%. A follower twice the guide's length strayed 12×
    as far. Followers now take the guide's displacement from its target. See
    [Motion](#motion).
-   Black spots at strand tips and dashes inside the hair (fixed in `0-2-2`). Strands took
    the texture colour without its alpha, and 86% of that retexture's transparent texels
    are black. Of the other textures checked, KS Hairdos' fill them with hair colour, and an
    Apachii one is dark there too. Tips taper into transparency, and strands cross
    transparent gaps between painted locks. Strands now have their own colour texture with
    those texels filled. See [Why it is built this way](#why-it-is-built-this-way).

The second run (`0-2-2`) showed:

-   Tips still twitched, on every hairstyle, with SMP or without (fixed in `0-2-3`). Dynamic
    follow-the-leader damping fed each length correction back into the velocity of the
    point before it. Under a steady load (any head tilt, or wind) those corrections never
    stop. Together with the local shape constraint, which turns each segment by its
    parent's current direction, that made the strand flutter. In the NumPy port, with the
    head held still and tilted, 69 of 224 cases (4 lock shapes, the 5 presets and 2 slider
    extremes, 8 tilts) never came to rest and moved up to 2 units a frame. A 3.8-unit lock
    shook at a 5° tilt. Without that damping none did, at 30, 60, 144 and 240 fps. Velocity
    relative to the target now loses 0.2 per 1/60 s instead. See
    [Motion](#motion).
-   Dirt and Blood's overlays drew in the shape of the hidden cards (fixed in `0-2-4`). Its
    spells play effect shaders (11 `EFSH` records in its plugin). An effect shader on an
    actor sets `effectData` on each shape's shader property, and the engine draws that
    shape again with `BSEffectShader`. Only the Lighting and Utility passes were hooked.
    Effect passes over hair that draws strands are now hidden. See
    [Why it is built this way](#why-it-is-built-this-way).

The third run (`0-2-4`) had calmer hair at rest, but the smallest movement sent strands flying,
"like a sine wave" (fixed in `0-2-5`). The solver check passed, because it only simulated one
20-unit lock. A NumPy port of a whole head of scalp locks (256 guides, 14 points each, median
3 units long, like Vanilla Hair Remake's) showed two faults:

-   Short hair swung as far as long hair. Stiffness fell from `rootStiffness` to
    `tipStiffness` along each strand's own length, but a load (air drag while walking, the
    head's own acceleration, wind, gravity as the head tilts) moves points about the same
    distance on any strand. After one step aside every tip ended about 1 unit off target,
    whatever its length. Locks under 2 units swung 56% of their length (median) and 2-4-unit
    locks 31%. Walking off and stopping, 76% and 41%. The bend piled up in the last few points,
    so the tips hooked over (neighbouring segments near the tip 22-37° apart, 2-3° at rest).
    Stiffness now falls over 20 units of strand, or the whole strand if it is longer. A short
    lock has the stiffness of the same length of long hair near its root, and strands of 20
    units or more keep the stiffness they had.
-   Tips flicked back and forth for about a second after every swing, on hair of any length.
    The length and local shape constraints move only each segment's far point, so a swing's
    corrections ran on down the strand as a wave that reached the tip and came back: after
    one step aside, the 20-unit lock's tip turned back 12 times. Without the local shape
    constraint the flicking was 20× smaller. Moving both ends of each segment stopped it too,
    but then a heavy steady load had no resting shape: on a head on its side (anyone lying
    down), locks with short segments jittered by up to 0.5 units a frame. The constraints are
    unchanged; instead the bending motion is damped (see [Motion](#motion)).
    The flicking is now 50× smaller. Only velocity is damped, so under any load hair comes to
    rest in the shape it would without the damping.

With both, one step aside swings those locks 7% and 3% of their length (medians), and walking
off and stopping 12% and 6%.

After the fourth run (`0-2-5`) the owner found the defaults too springy and asked for damping
0.4 and root stiffness 0.4 (`0-2-6`). `damping` was air drag on world velocity. At 0.4 a run
blew a 20-unit lock 76% of its length off target, and a fringe over the forehead 102%, back
into the head (NumPy port, 350 units/s). `damping` now takes out swings: velocity relative
to the target, in place of the fixed `RelativeDamping` of 0.2. Air drag is a fixed 0.06. See
[Motion](#motion). Styles saved before `0-2-6` hold an air drag value in
`damping` (0.04-0.18): re-save them or their swings settle more slowly than the presets'.

The same run showed hair going into the head while walking, and the front hair flying about
(fixed in `0-2-7`). The head sphere is fitted inside the hair, so it lies well inside the
forehead, face and back of the head. In the NumPy port a fringe pressed back by the walk went
0.26-1.64 units into an ellipsoid head before the sphere stopped it, and with world drag at
0.4 it went 2.5 units in and jittered. Only guides collided, and followers take their guide's
displacement, so strands nearer the scalp than their guide went in further. Collision now uses
the actor's own head mesh (see [Motion](#motion)), for guides and for every
strand point: the fringe stays out of the head at 0.00 units.

KS Hairdos looked semi-transparent from some directions (fixed in `0-2-8`). Each KS hair is
two copies of one mesh: the Hair part, alpha **blended** (`NiAlphaProperty` 0x12ED, test 40),
and a Misc "Hl" part, alpha **tested** only (0x12EE, test 200). The Hl copy was hidden as a
layer, and the strands drew in the blended pass. Blended geometry is drawn forward, after the
deferred passes, and has no depth prepass, so the prepass held whatever lay behind the hair:
the `0-1-2` "distant shadows over the hair" fault, which the strand prepass depth had fixed
only for alpha-tested hair. The Hl copy's own passes now draw the strands (see
[Why it is built this way](#why-it-is-built-this-way)), so KS hair takes the same path as
vanilla hair.

`0-3-0` (2026-09-29) takes the flow from the hair's flow map where it has one, and elsewhere
from the part of the texture each card samples. Until then each connected piece of the mesh
was turned to run away from the head and downwards, which says little for hair lying on the
scalp. Vanilla hair has flow maps (Vanilla Hair Flowmaps, the ones Hair Specular reads).
Measured against them, the old flow ran backwards on 14% (female hair 06), 19% (13) and 35%
(14) of the card area, all on the crown and top of the head. Without the maps it now runs
backwards on 0%, 1% and 12%; the 12% is hair 14's braids wrapped sideways round the head.
With the maps installed it follows them. The top of KS TombRaider, combed back into its
braid, grew from the braid (16% of its area) and now grows from the hairline. See
[Conversion algorithm](#conversion-algorithm-strandgeneratorcpp).

The owner then found hair highly resistant to leaving its styled shape, even at SMP Guidance
0: jumping off a cliff, long hair lifted only at the ends, and motion settings pushed far
enough to free it made it fly everywhere. `0-3-0` replaces the solver with a port of TressFX
4.1's simulation, as a known-working baseline to tune from. Real-time conversion, SMP
guidance, weather wind, the head field, the body colliders and the follow scheme stay. The
`0-2-5` requirements still hold: short scalp locks keep their shape through a step aside, and
a swing dies down once the head stops, as a pendulum's does, instead of running up and down
the strand. See [Motion](#motion). `0-3-0` was checked with DXC (both
compute shaders), the constant buffer layout against DXC's reflection, a clang syntax check of
the style code, and the NumPy port. Merged with the flow change, it builds with MSVC, and fxc
compiles both compute shaders (with the same buffer layouts as `Strands::SkinCB` and
`GuidePoint`) and the strand Lighting permutations. Neither half has been run in game.

`0-4-0` (2026-09-30) lays hair over the character's own body and what it wears. Below the head,
hair used to collide with bone capsules of fixed radii, kept well inside any body. Each capsule
shrank to wherever the styled hair already lay, so hair never collided with its own styled
shape. Armour was never in the colliders, and hair went through it. Now eight colliders (neck,
three spine segments, clavicles, upper arms) are fitted to the worn meshes: body, armour, the
head mesh's neck. They are rebuilt on a worker whenever what the actor wears changes. Hair
styled into armour (or into a body larger than the one it was made on) lies on it. Hair styled
on the bare body stays as styled. See [Motion](#motion). In the NumPy port the
colliders lie within 0.35 units of the true surface. A lock styled through the shoulder lies
over it and comes to rest. Hair stays out of the body (0.3 units deep at most, drawn) while
breathing, walking, running and turning at 30 to 144 fps. TressFX's capsule response stops a
point dead. Against a moving body, that left hair to be shoved again every step, and it shook.
The body colliders use their own response (below), and the worst shake is 0.08 units.

`0-5-0` (2026-10-01) collides hair with everything the character visibly wears. The `0-4-0`
colliders were eight radial maps, rigid on the neck, spine, clavicle and upper arm bones.
Nothing covered the hips, forearms or legs, so hair down to the waist went through them. A joint
away from its bind pose collided where that part sat in the bind pose. Each direction held one
surface, and shields, weapons and quivers (rigid meshes) were not seen at all. Now the worn
meshes (body, armour and clothes, and the rigid ones hanging on the body) make one decimated
collision mesh, built on a worker when what is worn changes. Every frame the GPU skins it and
builds a narrow-band signed distance field round the hair's reach, as TressFX 4.1 does with its
collision mesh, and the guides and the drawn strands collide with that. See
[Motion](#motion). The NumPy port builds the field as the shaders do, from
three closed synthetic bodies: bare, in a cuirass 2.5 units off the body, and with a 2-unit
shield on the back as well. Within 1.5 units outside, the field is off by −0.38 to +0.18 units
(1st to 99th percentile). At most 8 of 3,000 points outside read inside, and 3 to 48 of 1,000
points up to 6 units deep do not. Hair styled through the shoulder comes to rest over it, hair on
the back rests as styled, and the same hair in the cuirass rests on the cuirass. Breathing,
walking, running and turning at 30, 60 and 144 fps leave drawn hair 0.00 units deep on the bare
body. A 45-unit lock to the waist, in the cuirass with the shield, goes at most 0.23 deep, and
neither shakes more than without the body. On the way the port found three faults in the
response, now fixed (*Contact*, *Thin parts* and *Steps between frames* below). VSP's move on top
of the surface's drove hair on a running body into it (3.4 units deep at 60 fps, 8.3 at 30). A
hair tip swinging into the shield went through it. At 30 fps the steps between frames missed the
body at a sprint. The shaders compile with DXC (all five entry points), the constant buffers
match DXC's reflection, and the C++ passes a clang syntax check against CommonLib. It has not been
built with MSVC, fxc has not compiled the new kernels, and none of it has run in game.

`0-5-1` (2026-09-30) fixes the first in-game run of `0-5-0` in iron armour. Short hair snapped
onto the cuirass's collar, and collision made hair shake. The cause was the inside band. A
thickness ray that found no face to leave through counted as 15 units of solid. Behind every
open edge (a collar's rim, a hem, a pauldron's edge) and every sheet, the field then called up
to 7.5 units of open air "inside". The iron collar's rim faces down, so the air above it, where
nape hair hangs, read up to 7.5 units deep, and hair there was thrown out across the collar. A
NumPy port of the collision mesh and field, run on the real iron cuirass and body with vanilla
`hair01`'s strands, shows it. 1,826 strand points read inside, and 31 of 52 strands near the
field ended over 1 unit off their style (up to 8.8). Breathing, 29 of 52 shook, by up to 10.5
units. Now a ray counts only if it leaves through a face, however far, before it leaves the
mesh's box. A triangle none of whose rays counts, or a sheet, has no inside at all: the field is
the distance either side of it. In the same port no strand point reads inside, hair rests
exactly as it does with no body, and
nothing shakes. Points inside the armour's thick plates read inside as before (183/594 pauldron
points, 80 of 170 cuirass points against 82). Also: the split length now grows with the merge
cell. At a fixed 2.5 units the splits undid the coarser merges, so a busy outfit stayed over the
65,536-triangle budget, and whole meshes were left out. The log showed it as `6.33-unit cells`,
one retry more than was used. Triangles on vertices with no bone weight (they skin to the
camera) are left out. It builds with MSVC, fxc compiles the kernels, and the sim check passes.
It has not run in game.

`0-6-0` (2026-10-01) grows every strand from the scalp. Strands used to start on whatever card
edge the flow entered: outer layers standing off the cap, under-layers, a ponytail below its tie
and the start of a lock past a transparent gap all grew strands from mid-air, pinned to the head
(on a synthetic layered style 26% of strands, on a ponytail 28%). The conversion now lives in an
engine-agnostic module, `CardsToStrands/`, shared with standalone tools. It fits a scalp to the
innermost hair, traces one guide per `clumpSize` of card width and drops guides that repeat a
longer one. Guides starting on the scalp grow from it, and guides starting off it continue the
rooted hair they start on or that ends where they start. Each guide then grows a clump of
strands rooted round it on the scalp. See [Hair cards to strands](hair-cards-to-strands.md). On
the synthetic styles no strand roots more than 2 units off the skull, stubs fall from 11-15% to
under 1%, and median strand length doubles on long hair. `Clump Size` is now the card width
each clump (one card guide) stands for. The module and the game's adapter build with g++ and clang, and the adapter's output matches
the command-line converter's exactly. It has not been built with MSVC or run in game.

`0-16-0` (2026-10-06) grows hair on the scalp from guides as one field, as guide-based groomers
do, in place of a clump round each card guide (which kept the cards' layout: roots in stripes,
each lock a flat ribbon). Good guides are made from the card guides, 2 units apart over where
the cards' hair lies on the scalp and inside its edge, a set per layer, with parting lines where
the hair either side runs apart. Roots are scattered evenly over the scalp, within 2 units of a
guide. Each root belongs to its nearest eligible guide on the same side of the partings and
follows it, blended near the boundary with neighbours running alike (never with unlike ones);
card-made hair has depth as well as width in its lock. Clumps stay within that guide's strands. Card samples
bound automatic roots without attracting generated hair away from its guide. Legacy
`fillVolume`, `followCards` and `cardReach` settings remain readable but no longer affect growth.
Tied hair (a ponytail's tail, a braid's tuft) and area seeding grow as before. New style keys:
`scalpDensity`, `guideSpacing`, `maxGuideDistance`, `fillVolume`, `followCards`, `subClumpSize`,
`subClumpStrength`, `lengthVariation`; `clumpSize`, `clumpStrength` and `clumpTwist` now shape the field's clumps
too, and `density`, `volume` and `layerJitter` apply to tied hair only. Every hair converted at
run time (no `.skhair`) grows differently. The October 6 conversion repair lowers the default
`scalpDensity` to 30 (matching `GroomSettings`), bounds the painted hairline and smooths card
corrections; vanilla remake female hair01 now has about 11,300 strands, against 22,900 at the
earlier default. Explicit style settings keep their value. See [Hair cards to strands](hair-cards-to-strands.md) (Grow strands,
Results). It builds with MSVC; it has not run in game.

`0-18-0` adds guide interaction, moving scalp contact, transported curl frames,
spacing-dependent bend strength and motion history for procedural ribbons.
Update the plugin and Hair Strands shaders together. The draw constants have changed
and the new grid kernel needs to be present. Existing hairstyles and settings still load.

`0-19-0` decides how each part of a hairstyle is worn (loose, held flat, woven) before converting
it, fills cards the scalp field leaves bare, lays strands along the locks painted on the cards to
their pointed tips, and grows waves and curls where the texture shows them. `StrandInfo` and the draw constants changed, so update the plugin and shaders together.
See [Hair cards to strands](hair-cards-to-strands.md#hair-that-is-not-loose). Not tested in game.

`0-20-0` replaces the simulation and adds the hair cache.

-   [Motion](#motion) is a new solver, an inextensible elastic rod, for strands and hanging braids alike. The
    TressFX port and its settings are gone; motion settings in saved styles are ignored.
-   The converter tells far more hair that is tied, pinned, looped or slicked from hair that is
    loose, roots loose hair at the right end, and gives each point a hold. See
    [How the hair is worn](hair-cards-to-strands.md#how-the-hair-is-worn-studystyle).
-   Conversions are kept on disk and made ahead of time. See
    [Hair cache](#hair-cache-assetcachecpp-preparationcpp).
-   **Flyaways and Frizz** scales the stray hairs of every automatic conversion.

Update the plugin and shaders together. In game, some strands never came to rest, most of all
those touching the body.

`0-20-1` (2026-12-22) lets hair come to rest. Four forces did work from nowhere, which kept a strand
going once something, usually a contact, had knocked it out of its shape:

-   The styled bend turned with the strand but did not press back on what turned it.
-   Where a segment pointed right against its styled direction, the way its bend had been turned was
    arbitrary and jumped.
-   The body pushed along the blended normals of its mesh, not along the slope of the distance it
    measured, and all the way out of any depth in one substep.
-   A point deep in the body was pushed out or left alone by a limit it could cross back and forth.

[Motion](#motion) describes how each works now. RaceMenu's overlays no longer count as worn meshes:
51 meshes on one player had coarsened its collision mesh from 1.25 to 2.81-unit cells. Update the
plugin and shaders together. Not tested in game.

`0-21-0` (2026-12-22) is the first version driven by on/off comparisons in the game itself, on some
sixty NPCs in motion. What they showed:

-   *Bones.* The vertex data all partitions of a skin share holds the skin instance's bone numbers. They
    were read as positions in the partition's own bone list, which is the same for a shape with one
    partition and wrong for many with more: hairlines stood off the head, and parts of armour collided
    where they were not.
-   *See-through hair.* Vertex colours the material does not use, cards coming through the ones over them,
    and a second layer in an NPC's face mesh that its record does not list and the game drew unmoved.
-   *Hair through clothes.* The field had gaps inside the body where hair stayed, and linings and skin
    under clothes told hair that got in that it was outside.

Earlier builds are build-verified, and the generator fixes are checked on real meshes (see
[Verifying changes](#verifying-changes)). Work through
[Unverified assumptions](#unverified-assumptions) first.

## Pipeline

| Stage | Where | Thread | When |
| --- | --- | --- | --- |
| Classify: is this geometry hair? | `StrandRenderer::Classify` | render | first draw of a geometry |
| Resolve style (file → preset → editor override) | `StrandRenderer::ResolveStyle` | render | first draw, and after style files or settings change |
| Copy mesh (bind pose, weights, UVs) | `MeshExtract.cpp` | render | once per hair and style |
| Copy one mip of the diffuse texture, and of the flow map if there is one, to staging textures, map them once the GPU is done | `BeginCoverageReadback`, `BeginFlowReadback`, `PollCoverageReadback` | render | once per hair and style, a frame or two before generation |
| Decode the texture's alpha and luminance (any format, BC included, via DirectXTex) and fill its colour for strands; decode the flow map | `DecodeCoverage`, `DecodeFlow` | worker | start of the generation job |
| Look the hair up in the cache, fitting an entry to this head; else generate it and store it | `AssetCache` | worker | before generation |
| Generate strands (fit the scalp, bind card guides to it, grow a clump per guide), pick guide strands, fit the head collider | `StrandGenerator.cpp` → `CardsToStrands/` | worker (`std::async`, 2 at a time) | once per hair and style, shared by every actor |
| Convert hair ahead of time into the cache | `Preparation.cpp`, `HairForms.cpp` | workers at the lowest priority | from the main menu on |
| Upload asset (strands, colour texture) | `StrandRenderer::BeginFrame` | render | when the job finishes |
| Read the actor's head mesh into the head field | `BuildHeadField` | render, in `SetupGeometry` | once per actor and hair asset, with physics and collision on |
| Look at what the actor wears; copy the colliding triangles of what changed | `UpdateBodyField`, `FindBodyMeshes`, `PrepareBodyField` | render, in `SetupGeometry` | every 15 frames; a copy when the worn meshes change |
| Build the body colliders' maps | `BuildBodyField` | worker (`std::async`, one per hair) | when the worn meshes change |
| LOD, bone palette, colliders (`GatherColliders`, `GatherBodyColliders`), simulation and skinning compute | `PrepareStrands` (`UpdateLod`, `Skin`, `PrepareSimulation`) | render, in `SetupGeometry` | first pass of the hair each rendered frame (depth prepass or lighting) |
| Draw strand depth | `StrandRenderer::Draw` (depth only) | render, in the Utility `RestoreGeometry` | every Utility draw of the hair that writes depth (the depth prepass) |
| Draw ribbons | `StrandRenderer::Draw` | render, in `RestoreGeometry` | every main-view lighting draw of the hair |

Everything lives in `src/Features/HairStrands.{h,cpp}` (feature, settings, UI) and
`src/Features/HairStrands/` (the `Strands` namespace; the body colliders are `BodyField.{h,cpp}`).
Shaders are in `features/Hair Strands/Shaders/HairStrands/`.

## Why it is built this way

-   **Draw inside the hair's pass, with the hair's own pixel shader.** Hooks on
    `BSLightingShader` vtable slots 6 (`SetupGeometry`) and 7 (`RestoreGeometry`) bracket
    the card draw. Just before `RestoreGeometry`, every texture, sampler, constant buffer,
    render target and blend state for the hair is still bound. `StrandLighting.hlsl` is
    compiled with the *same defines* as the hair's permutation (from
    `ShaderCache::GetDefinesString(shader, modifiedPixelDescriptor)`), so its pixel shader is
    `Lighting.hlsl`'s. Deferred output, motion vectors, Hair Specular, Hair Backlighting and
    Light Limit Fix all apply to strands with no per-feature work. Only VS/PS, input layout,
    topology, VS `b7`/`t0-t2`, PS `t0` (lighting draws) and the rasterizer state are swapped,
    and all of them are put back exactly.
-   **Strands have their own colour texture.** A strand has no alpha, but its texture
    coordinates cross transparent texels: gaps between painted locks, and the tapered tips.
    Their colour is whatever the artist left there, black in many hair textures. The
    generation job builds a copy of the read-back mip (at most 512 texels across) in which
    every texel is filled from the painted hair around it. It weights the colour by alpha
    (smoothstep 0.1–0.6) and fills by push-pull: the weighted colour is averaged down a
    pyramid, then each level's missing weight is filled from the level above. Painted texels
    keep their colour exactly, and each filled level is that mip. The texture keeps the
    source's colour space, and the lighting draw binds it at PS `t0` in place of the card
    texture. On Sassy SnW's `hairlong.dds`, transparent texels went from luminance 0.09 to
    0.41 (painted hair: 0.39). Without a readback (no alpha), strands use the card texture.
-   **Skin from the bone palette, not the card vertices.** Each strand point gets the
    barycentric blend of its triangle's bone weights (top four, unorm8). A compute shader
    applies `boneWorld × skinToBone`, the same transform the game skins the cards with.
    Positions are camera relative (`posAdjust`). The previous draw supplies motion history
    with a fallback to last frame's palette and `previousPosAdjust` for new points.
    With physics on, the same pass makes each strand follow its
    simulated guide (see [Motion](#motion)).
-   **Game objects are only read inside the two hooks.** At that point the geometry, skin
    instance and bone nodes are guaranteed alive. Instances are keyed by `BSGeometry*` but
    never dereferenced elsewhere, and re-validated by skin instance and vertex count because
    addresses get reused.
-   **Hiding cards costs nothing.** For a card draw that strands replace, the shadow
    state's viewport moves to 1024×1024 at (30000, 30000), so every card fragment is clipped
    before the pixel shader. It works for opaque, alpha-tested and blended hair. A `discard`
    in `Lighting.hlsl` was rejected: it would have cost early-Z on every opaque permutation.
    The strands are drawn with the card's own viewport. It is read back from the one the game
    applied, so a dynamic resolution scale applied there is kept. If the hidden viewport never
    reaches the draw, the log says `Hiding the cards did not reach the draw` once.
-   **Kept cards are drawn by the strands, not by the game.** Hiding is all or nothing per
    draw, so the triangles a hair keeps as cards (braids, ties, gathered hair) are drawn again
    right after the strands, in the same hooks, from the asset's own copy of them
    (`CardVertex`, an index buffer): `HairStrands/CardLighting.hlsl`, compiled with the hair's
    permutation defines like `StrandLighting.hlsl` but without `HAIR_STRANDS`, so its pixel
    shader is `Lighting.hlsl`'s as the game uses it, with the card texture, alpha test and
    normal map the pass bound. Its vertex shader skins the cards with the strands' bone palette
    (the chain joints included) and the mesh's own tangent frame (`MeshExtract` reads it as the
    Lighting VS does: row one from the position's, normal's and tangent's fourth components, row
    two from the tangent). UVs use the material's offset and scale from the draw's constant
    buffer, because the prepass's Utility shader binds another `b1`. The depth prepass draws
    them with `CardDepth.hlsl`, which alpha-tests the texture the Utility pass bound at `t0`
    exactly as `Utility.hlsl` does: sampled with `SharedData::MipBias`, against both that
    pass's threshold (`AlphaTestRef.x` in its `b2`) and the render state's (`AlphaTestRefRS`,
    `b11`, the one `Lighting.hlsl` tests). Depth written through transparent card parts would
    cut holes in whatever lies behind, and depth the lighting pass's alpha test then discards
    shows the sky: without the mip bias (about -1.6 under DLSS) the prepass read a blurrier mip
    whose strand gaps passed. If the lighting pass's card permutation is still compiling, it
    shades with the one that drew the prepass depth. A Utility pass without `ALPHA_TEST` draws
    them with no pixel shader. The lighting pass widens the equal test as the
    strands do but keeps the pass's depth writes (off for blended hair) and its rasterizer and
    blend state, so the cards cull and blend as authored. A hair kept wholly as cards (a braid
    on its own) has no strands and draws only its cards. Shadow maps still use the game's cards,
    so a swinging braid's shadow stays where it was styled.
-   **The depth prepass gets the strands' depth, not the cards'.** Alpha-tested hair writes
    its depth in a Utility shader prepass (`RenderDepth`) before the lighting pass. The
    screen-space shadow mask (sun and shadow lights) and other screen-space passes are
    built from that depth. A hook on `BSUtilityShader` slots 6 and 7 hides the cards in
    every Utility pass with the same viewport trick. Where the pass writes depth, it draws
    the strands with the strand VS and no pixel shader, and logs each such Utility
    descriptor once (`Strand depth drawn in Utility pass`). The lighting pass then draws the
    same depth again. Shadow-map passes (`RenderShadowmap`) and reflections keep the cards,
    so cards still cast the shadows. The prepass runs in `Main_RenderDepth`, before the world
    pass sets `inWorld`. Only an instance a world lighting pass created is touched, and that
    is what marks the world's hair. Skinning runs once
    per rendered frame (`State::frameCount`, counted at Present) in whichever of the hair's
    passes comes first, so the prepass and the lighting pass use the same pose whatever
    order the feature's per-frame hooks run in. The prepass uses the strand shaders of the
    lighting permutation that last drew the hair. If this frame's permutation is still
    compiling, the lighting pass shades with those too, because the cards cannot come back
    once their depth is gone.
-   **Blended hair with an alpha-tested layer draws its strands in the layer's passes.** When
    a hidden layer (see [What converts](#what-converts)) is alpha-tested and its twin is
    blended (KS Hairdos' "Hl" parts; `DrawsTwin`), the layer's depth prepass draws the
    strands' depth and its deferred lighting pass draws the strands, with a strand variant of
    the layer's own permutation. The blended pass then only hides its cards. The twin is
    skinned with its own geometry and skin instance, read from the layer's pass only once that
    geometry is found under the same actor's face node (`LiveTwinSkin`), so it is alive. Until
    the layer's strand permutation has compiled, the blended pass draws the strands as before,
    over the prepass depth. Blended hair without an alpha-tested layer is still drawn forward
    with no prepass depth.
-   **What a shape is can change.** The same hairstyle put on again is there beside the one it replaces for a
    moment and is taken for its layer. So a shape that is not hair, or that goes with hair which is not being
    drawn (`HasMainHair`), is classified again after 10 frames, then ever more rarely.
    Putting a hairstyle on also lists its extra parts among the character's own head parts, so a part is
    looked for among the others' extra parts even when it is listed itself.
-   **Effect shaders over the hair are hidden with the cards.** A magic effect membrane or
    an overlay such as Dirt and Blood's draws the hair's own geometry again with
    `BSEffectShader`, so it traces the cards. A hook on `BSEffectShader` slots 6 and 7
    hides that pass with the same viewport trick when the hair (for a layer, its twin) drew
    strands this frame or the last. Reflections keep the cards, and so their effects. The
    effect does not show on the strands at all (see [Not done](#not-done-candidates)).
-   **Strands bring their own depth state.** The hair's lighting pass tests depth with
    `EQUAL`. The strand draw uses the pass's own depth-stencil state with writes on and
    `EQUAL` widened to `LESS_EQUAL`, in the game's standard depth convention; ReverseZ's
    `OMSetDepthStencilState` hook flips it to `GREATER_EQUAL` when depth is reversed. The VS also moves each ribbon
    0.02 units nearer along its view ray, so strands lying on the hairline cap do not
    z-fight it. It is a fixed distance on purpose: a nudge the size of the ribbon (which
    grows with distance and LOD) lifted strands on cards tucked under the scalp through the
    skin. All state, and the card viewport, is read, set and restored through ReverseZ's
    context hooks: reads return the requested (unflipped) state and sets map it, so a restore
    binds exactly what the game's own draw would. Never restore a hooked read raw: an
    unflipped state bound behind ReverseZ's back makes every later draw test depth backwards.
-   **Procedural style in the vertex shader.** The generator makes the low-frequency shape
    (flow, clumps, volume) as 4–32 control points per strand. The VS adds curls, coils, waves
    and frizz analytically on a centripetal Catmull-Rom spline. The knots account for
    uneven control point spacing. Style offsets and slopes use the normal, binormal
    and tangent of each frame separately. The previous edge uses the previous LOD
    width and pixel floor so a change of projected width produces motion.

## What converts

`StrandRenderer::Classify` runs once per geometry. A shape becomes strands only if all of
these hold:

1. It belongs to an actor and uses the hair-tint material, the one the HAIR technique (and
   so Hair Specular and Hair Backlighting) treats as hair. Beads, ties and other solid parts
   of a hair mesh keep their own material and stay as they are.
2. It has an alpha property (test or blend), a diffuse texture and readable skinned geometry.
3. Under the face node it belongs to a **Hair** head part. Outside that node it belongs
   to a worn model or uses a hair or long-hair partition. Shape names indicating collision
   proxies, accessories, braids or locs are excluded, including when grouping siblings.
   A name covering an entire mixed hairstyle can keep loose hair as cards too.
   `StrandStyle.cpp` sorts names into three: collision proxies are never touched (`IsProxyName`);
   pins, ties, beads and jewellery are not hair but can be worn on it (`IsOrnamentName`); braids and
   locs (`IsWovenName`) are left out of the Strands look only, unless a style asks for them. With
   the cards look they convert like any hair, and swing.

An extra hairline part keeps its original geometry unless a matching strand draw replaces
it. A match needs the same actor, diffuse and signature of positions, UVs, triangles,
bone names, bind origins and skin influences. This also applies to two primary Hair
shapes. Vertex counts alone cannot distinguish mirrored locks. Reordered copies can
remain visible. When the matching layer is alpha-tested and the primary is blended,
the alpha-tested passes draw the strands for depth and deferred lighting.

An NPC's face mesh can hold a hair layer the NPC's record does not list. One hair-tinted, with alpha,
and with the diffuse texture or the vertex count of the NPC's Hair part is taken for part of it
(`FindUnlistedHair`).

Since `0-8-0` a hair split into several shapes on one texture converts as one, as the hair
designer converts it (`FindShapeGroup`): the shapes that pass the checks above under the same
head part (for a wig, the same parent node) and name the same diffuse texture, in scene order,
a second copy of a shape (same signature) counting as that shape. The first shape hosts: it reads
every shape's mesh, takes them into its own skin space through the bind pose of the bone each
leans on most, and its strands and kept cards stand for them all, drawn with its material and
under its style. The others are *hosted*: hidden, like a layer, while the host draws strands,
and back as cards whenever it does not (past the LOD distance, over budget, fading). A shape
skinned to a bone the first shape is not converts on its own. Converting together matters for
hair built in layers: an under-layer can merge onto the hair it lies on only when both are in
the same conversion. The asset key lists the hosted shapes.

A hairstyle can also come as several head parts: a main part and its *extra* parts (HDPT `HNAM`).
With the cards look:

-   An extra part on the same texture with the same alpha mode that hangs off the head
    (`HangsOffHead`: a vertex over 14 units from the head bone, or no head bone in its skin at all) is
    the hairstyle's own braid or tail. It joins the main part's group and is converted with it, its
    bones the host lacks standing in as the nearest the host has.
-   Any other shape worn with the hair (beads, ribbons, a second set of bangs on another texture) is an
    *ornament* (`HairOrnaments.cpp`). Pieces of it lying on hair that moves are carried by the same
    strands as the hair under them: small ones as rigid wholes, large ones vertex by vertex. A circlet,
    horns or a scalp cap lies on still hair and stays with the head. An ornament keeps its own
    material and is drawn in its own passes; its vertices follow the hair's own in the same buffers.
    Ornaments are worked out at every load and are not in the cache.

Within a converted hair, since `0-7-0`, only loose hair becomes strands. Braids, twists, ties,
buns and the hair pulled tight into them keep their cards, and braids hanging free swing on
chains of their own; loose hair below a ponytail's tie or a braid's end grows strands from there
(see [Hair cards to strands, Hair that is not loose](hair-cards-to-strands.md#hair-that-is-not-loose)).
The strands draw those kept cards themselves (see [Why it is built this way](#why-it-is-built-this-way)).
The style's **Keep Braids and Ties as Cards** turns this off, and its UV rectangles keep parts
as cards or as swinging cards by hand.

## Conversion algorithm (`StrandGenerator.cpp`)

`StrandGenerator.cpp` copies the mesh and style into `CardsToStrands` (engine-agnostic, in
`src/Features/HairStrands/CardsToStrands/`) and packs its result for the GPU. Steps 1 to 3, 7 and
8 are as below; since `0-6-0`, steps 4 to 6 are replaced by fitting a scalp and binding card
guides to it, then (since `0-16-0`) making guides from them and growing the hair on the scalp
from those as one field, tied hair as a clump of strands per card guide, described in
[Hair cards to strands](hair-cards-to-strands.md). Steps 4 to 6 below describe `0-5-1` and
earlier, kept for the history of the fixes they mention.

1. **Weld** positions (1/1000 unit). Vertices at one position join only if their normals
   face the same way (dot above 0), so the two sides of a double-sided card stay separate
   sheets while a card that curves round the head stays one. A triangle repeated on the same
   welded vertices (a back face sharing the front's vertices) is dropped. Back faces on
   vertices of their own are dropped a sheet at a time: a sheet more than half of whose area
   repeats earlier kept sheets goes, and any other sheet is kept whole, overlap included.
   Dropping copy by copy leaves an interleaved double-sided mesh (vanilla hair lists front
   and back alternately) as two checkerboards of isolated triangles. It also cuts holes
   where a sheet shares a band with another's back. Either way, strands stop at every hole.
2. **Flow** per triangle, root to tip, projected into the triangle. With `flowAxis` V, -V, U
   or -U it is that texture axis (∂P/∂V or ∂P/∂U from the UVs). With `auto`:
   -   **Flow map.** A material with the back-lighting flag and a back-lighting texture (slot
       7) over 32×32 has a flow map, as Hair Specular reads it (`Lighting.hlsl`): RG × 2 − 1
       is the direction from tip to root in texture space, and black texels have none. Where
       its mean over a triangle (15 probes) is at least 0.3 long, it is mapped through the
       triangle's ∂P/∂U and ∂P/∂V onto the surface. PGPatcher's "Add Hair Flow Map" puts
       Vanilla Hair Flowmaps' maps there; they cover 98-100% of vanilla hair. With them,
       vanilla hair hanging below the head runs down on 90-100% of its area, which confirms
       the tip-to-root sense.
   -   **Axis from the texture.** Elsewhere each UV island (vertices sharing a position and a
       UV; one card's strip of the atlas) runs the way the strands are painted in the texels
       it samples. That is the structure tensor of the diffuse's alpha-weighted luminance,
       smoothed over about 1/85 of the texture and summed over the island: painted strands
       are streaks, so brightness changes fastest across them. On every atlas checked the
       streaks agree strongly (coherence 0.6-0.9). Below 0.2, or without a readback, the
       island takes U when it is more than 1.5× longer that way on the surface, else V.
       Vanilla's atlas lays one strip sideways (V 0.74–0.88): 24% of the Nord hair's card
       area and 71% of `0_td18_hair_9`'s. The shape rule sent strands across wide, short
       cards, such as KS Tails' layered tiers (8 units wide, 5 long).
   -   **Root and tip.** Islands joined by welded seams form pieces that turn together:
       across a seam hair continues, or runs beside its neighbour, the same way (or away
       from a parting). A seam where the flow mostly crosses, or keeps changing sign, joins
       nothing. Hair runs away from the skull centre (the `NPC Head` bone + 5 units up) and,
       on balance, downwards, but only hair hanging free shows that. Free means 1.3 to 1.8
       scalp radii from the skull centre, the scalp radius being the distance of the
       innermost 10% of the hair's area. On the scalp and the nape hair runs either way:
       down from the crown, back from the hairline, or up into a tie. A piece partly on the
       flow map follows the map. A piece whose free-hanging part clearly votes one way (a
       mean of 0.3 over the whole piece) keeps that way. Every other piece follows the
       decided pieces that sample the same texels, in 64×64 cells of the texture, because
       the same texels show the same painted strands. With nobody to follow, its own weak
       vote stands. Only decided pieces vote in the cells: Apachii hair 79 maps its scalp
       block either way up, and weak votes from such cards are noise. A decided piece keeps
       its way whatever the texels say, because some cards map their strip upside down
       (one long card of KS TifaLong).
3. **Trace** streamlines across welded edge adjacency, following barycentrically
   interpolated vertex flow. A strand stops at a boundary, at a fold (neighbour normals
   more than about 100° apart), where the flow reverses, or where it re-enters a triangle
   it already crossed (other than stepping straight back): flow circling a bun or a closed
   lock would otherwise wind round to the 200-unit cap.
4. **Seed.** Place source guides along the incoming edges of each sheet at a pitch
   bounded by half the groom guide spacing. Carry unused fractions of a pitch over
   to the next edge. A fill pass adds streamlines through triangles the roots missed.
   Automatic seeding grows short hair directly on the surface when at least half the
   traced length comes from guides shorter than one unit.
5. **Trim to the painted hair.** With a coverage mask (the diffuse alpha, read back at no
   more than 512 texels across), each traced streamline keeps only the run from its first
   point whose alpha reaches `coverageThreshold` to the last one before a transparent gap of
   more than 0.5 units. Roots can therefore start downstream of a transparent card edge, and
   strands end where the painted lock ends. Seeds in transparent stretches are dropped, so
   strand count follows painted area. Fill seeding skips triangles with no painted texel on
   a 4-step barycentric probe grid. Without a mask (a texture with no alpha, a failed
   readback, or `coverageThreshold` 0), the whole card counts, as before.
6. **Resample** every strand to one point count per asset: the 95th-percentile length
   divided by `segmentLength`, clamped to 4–32 points. Then lift points off the surface
   (layer jitter plus `volume` towards the tip), clump, and shuffle. A clump is the strands
   of one connected piece whose roots share a grid cell. Each member is pulled (plus
   optional twist) towards the clump's longest strand at the same distance from the root,
   so the clump centre is a real strand on the hair surface. Members whose roots leave the
   cell more than 60° away from that strand (a parting, a crown whorl) are not pulled.
   LOD draws a prefix of this list.
7. **Guides.** The first strands are simulated, one per eight strands, bounded to
   64–4,096 and the available count. For scalp and tied hair, a lock missing from this
   sample replaces a duplicate while slots remain. Each follower compares five points
   at equal distances along its length against nearby guides and its own groom guide's
   representative. Switching groom guides adds the cost of half a unit of separation
   at each point. This helps crossing locks move independently. `StrandInfo.guide`
   holds the choice and a simulated guide names itself.
8. **Head collider.** A sphere round the skull centre (the `NPC Head` bone + 5 units up)
   with the radius at which only 2% of strand points lie inside (× 0.95, clamped to 2–10
   units).

## LOD and budget

The Strands look goes to Cards past `StrandDistance`, except on the player, and every look goes to the game's
own hair past `LodEnd` (with 5% hysteresis). The rest of this section is about Generated strands.

-   Per frame, `BeginFrame` ranks last frame's hair (the player first, then the nearest).
    It allows up to `MaxActors`, and scales strand counts to fit `MaxStrandsPerFrame`.
    Everything else keeps its cards.
-   Per hair: fraction = lerp(1, `MinStrandFraction`, smoothstep(`LodStart`, `LodEnd`, distance))
    × `DensityScale` × budget share. Width is scaled by 1/fraction (up to `MaxWidthScale`)
    so coverage stays about the same. Where that is still under `MinPixelWidth`, the
    fraction drops further, because the VS widens thin strands to the pixel floor anyway.
    The floor counts rendered pixels (the dynamic-resolution height, so an upscaler's
    lower render resolution is accounted for), not output pixels.
-   Curve detail (render points per control segment) comes from the curl or wave period
    up close and falls to 1 at `LodEnd`, capped by `MaxSubdivisions`.
-   The compute pass skins only the drawn prefix. Cost scales with drawn strands × points.
-   Physics fades out over the last quarter of `PhysicsDistance` (default 400). Every guide
    is simulated while a hair is: guides are cheap next to the drawn strands.

## Performance monitoring

The shared profiler reports hair's CPU and GPU pass timings in the Hair Strands settings'
Profiling section, the performance overlay's CS passes, and the profiling statistics under
`HairStrands`. It records `Simulation`, `Skinning`, `BodyField`, `CardField`,
`StrandsDepth`, `StrandsLighting`, `CardsDepth` and
`CardsLighting` separately. Collision field timings cover builds only; a cached field adds
no sample. Simulation and skinning run once per rendered frame per hair, while the draw
timings cover each depth or lighting pass that draws it. These timers measure rendering
work, not background conversion jobs or all CPU preparation. When frame annotations are
enabled, the shared profiler also emits the corresponding RenderDoc events.

To check in game, enable hair strands and view a converted hairstyle up close, then open
its settings' Profiling section or enable CS passes in the performance overlay. Compare
GPU and CPU timings in profiling statistics; turn physics off to stop `Simulation` and
collision field samples, Simple physics to stop `BodyField`, and disable Hair Strands to
stop all its samples (the profiler retires their history after 60 collected frames).

## Motion

Guide strands (at most a few thousand a hair) are simulated on the GPU in `StrandSim.cs.hlsl`;
every other strand follows up to three of them in `StrandSkin.cs.hlsl`. Braids that hang free are
simulated on the CPU by the same solver. The reference for all of it is C++,
`CardsToStrands/Motion.h` and `Motion.cpp`: change that first, check it with `motion_check`, then
bring the shaders in step and check them against it with `gpu_check` (see
[Verifying changes](#verifying-changes)).

### The model

A guide is an elastic rod that cannot stretch, with the mass, bending stiffness and air drag of a
lock of hair. Everything is in units (70 a metre) and seconds, and nothing depends on how many
points a strand has or on the frame rate:

-   **At rest, the hairstyle is the hairstyle.** Hair is modelled as it hangs, so its styled shape
    already is what gravity made of it. `Prepare` works out what holds each point up in that
    shape: first the tension along the strand, then the strand's own set (the moment that keeps a
    wave from being pulled straight, up to what hair can have: `MaxSet`), and only what is left is
    held by the head and the hair round it. The set turns with the strand; the head's support turns
    with the head. A lock hanging straight down needs neither and swings as freely as hair does.
-   **Holds.** Each point has a hold from 0 to 1, made by the converter: how firmly the head, a tie
    or a braid keeps it in place. 0 is loose; from 0.99 up it is pinned. Between them a damped
    spring pulls it to its place, critical for its strength, so a slicked-back crown barely stirs
    while the ends below the tie swing. A strand held at both ends (a loop, hair drawn loosely into
    a bun) hangs between them with only its middle moving.
-   **Inertia, and how a game moves heads.** A game's head starts, stops and turns far harder than
    a neck can. The hair feels the share `inertia` of the head's turn and acceleration; the
    acceleration it feels levels off smoothly towards 2,000 units/s²; and what of a frame's turn is
    faster than 12 radians a second carries the hair along whole, with everything it touches
    (`HeadTurn::excess`). A camera snap turns the hair with the head instead of cracking it like a whip.
-   **Air.** Drag pulls each point towards the air's speed, 0.3 as strongly along the strand as across
    it, so running makes long hair stream and falling lifts it. The wind (`Wind::Get()`, outdoors)
    swells, sways and lifts in gusts that travel through the hair (`WindAt`).

### A step

Steps are 1/60 s on one clock shared by all hair (`SimClock`): frames are clamped at 0.05 s, with at
most 4 steps each and none while paused. Targets move from last frame's pose to this frame's across the
frame. Strands are drawn at this frame's targets plus their offset from them, interpolated between
the last two steps: the motion shows one step late, the roots never.

Each step runs 8 substeps:

1.  *Predict* from inertia, gravity, the air, the neighbours' pull and the support.
2.  *Bend.* Bending, damping and the pull of the holds are solved implicitly, all points of the
    guide at once: a pentadiagonal system of 3 × 3 blocks. The bend wanted at a point is the styled
    one, turned as the segment before it has turned from its styled direction (the least turn). The
    force is exactly the slope of the energy of missing it, the press back on that segment
    included, so bending does no work round a loop and every strand runs down. The least turn is
    ambiguous for a segment pointing right against its styled direction, so within 60° of there the
    bend wanted fades to none. Bends sharper or shorter than a substep can follow are as
    stiff as it can follow (`MaxCrease`, `MinBend`); what that leaves out goes into the pull of the styled place,
    so a short stiff lock still stands.
3.  *Tighten.* The tensions that put every segment back to its length are solved together, a
    tridiagonal system, two Newton iterations. Points held anywhere along the strand need nothing special.
4.  *Contacts* with the head, the body and the kept cards. A contact takes a point's motion into the
    surface from it, and friction from its slide along, as much as that motion loads it. Being put
    back on the surface gives it no speed, so a contact stops hair and never throws it. Segments
    a contact draws out by more than 5% (`ContactSlack`) go back to that: a strand hooked on a collar
    slips instead of stretching and snapping back. Smaller stretch is the next substep's to put right;
    corrected here as well, the two would keep resting hair creeping.

Hair restarts from its targets when first simulated, after more than 2 frames unsimulated, when its
asset changes, and (per strand, on the GPU) when its root moves further in a frame than 40 units
or 4,000 units/s x frame time. Hair with `simulate` off, area-seeded (short) hair and hair past the
physics distance is plain skinning; the motion fades out over the last quarter of the distance.

**Targets, and how SMP guides.** A target is the point skinned by the head bone alone (the styled
shape, rigid on the head), blended towards its full skinning by the global **SMP Guidance**
(default 0.35). Non-SMP hair is skinned to the head, so both are the same; hair without a head bone
always uses its full skinning.

### What hair collides with

-   **Which.** At Advanced (`PhysicsMode` 2), the body's distance field, built every frame from what
    the actor wears. Until an actor's collision mesh is built, when none can be, or always at Simple
    (`PhysicsMode` 1, which builds no collision mesh), capsules found up the head bone's own
    skeleton: neck (neck to head, radius 3), chest (spine 2 to neck, 5.5), back (spine 1 to spine 2,
    6.5), shoulders (clavicle to upper arm, 3.5) and upper arms (upper arm to forearm, 3), following the
    live pose, their radii scaled by the head bone's. With no head field, the head is a sphere.
    Per point, each capsule shrinks to the depth the point's target already lies at (never below half
    its radius), so the styled shape itself never collides.
-   **The body's distance field** (`BodySdf.cpp`, `BodySdf.cs.hlsl`, `HairStrandsSkin::CollideBody`).
    TressFX 4.1 collides hair with a signed distance field of its collision mesh, built every
    frame on the GPU: the mesh skinned, then per triangle the distance to every grid cell near
    it, the nearest kept with an atomic minimum. This is the same, from what the actor wears.
    -   *Sources.* Every shown, lit geometry under the actor's 3D: skinned (body, armour, clothes,
        cloaks) and rigid (shields, weapons and quivers on their nodes). Head parts are left out
        (the hair among them), and hair-tinted geometry (wigs); the head mesh is added back for
        its neck. Of meshes with the same vertices on the same bones only one counts: RaceMenu
        draws each overlay as a clone of the skin, dozens of them. Triangles wholly on the head bone or bones under it (the face, helmets, hoods)
        are the head field's, and so are rigid meshes under the head bone.
    -   *Collision mesh.* Built on a worker when what is worn changes, from one copy of each
        mesh's vertices (or their GPU buffer read back). Vertices within 1.25-unit cells are
        merged, never across their main bone or the octant they face, so a plate's two sides and
        parts on different bones stay apart. Of two faces closer than 0.6 units back to back (a
        thin plate, or a surface with its back faces modelled) the one facing away from the
        body's long axis stays: across such a pair the field would flip sign from cell to cell,
        and a plate thinner than a cell slips between them. A two-sided material is one sheet,
        turned to face out as most of its area does. Triangles with edges longer than two merge
        cells (2.5 units at first) are split. Each triangle gets an inside band (below).
        Of all that is worn, only the outermost is kept (`KeepOutermost`): a face from which at most 2 of 16
        rays get out past everything worn looks into a shut space, and a lining or skin under a
        shirt would tell hair in there that it is outside. An arm shuts in nothing but itself, as it hangs
        where it does only in the pose the mesh was copied in. Triangles on a vertex with no bone weight are left out: the GPU would skin it to the
        camera. Past 65,536 triangles the vertices are merged 1.5 times further apart, up to
        three times. The split length grows with the merge cell; at a fixed length the splits
        brought the triangles back. Still over the budget, the meshes last in the list lose
        their triangles, and the log says how many.
    -   *Field.* For every simulated actor, every frame, three dispatches: the collision mesh
        skinned with its sources' bones this frame and last; each triangle splatted into the
        cells within 2 cells of it, and into the cells up to its inside band straight behind it
        (within 45°); then per cell, from its nearest triangle, the signed distance and the
        surface's move over the frame. A cell no triangle reached looks along the grid's six ways: if
        the first cells reached lie inside on at least four, it does too (`MeasureDeep`). Such
        gaps run along folds (an armpit) and through the middle of thick parts. The grid is in the actor's own axes,
        1.25 units a cell at its scale, snapped so cells stay fixed on the actor. It covers what
        the hair can reach (its furthest strand point from the skull centre, stretched 20%, plus
        2 units) where the body is. Every hair of an actor shares its field.
    -   *Sign.* From the nearest triangle's vertex normals at the closest point, not its face
        normal: the mesh is decimated, and its small triangles turn every way. A cell more than
        75° from that normal is inside. One nearly level with the surface (beside an open edge: a
        collar, a hem) counts as outside, so hair passing an edge is not pulled round it. A
        triangle with nothing solid behind it (below) has no inside: every cell it is nearest to
        is outside, on whichever side, and hair there is kept off it on its own side.
    -   *Inside band.* How deep the field reaches behind a surface: half how thick the mesh is
        there (the shortest of five rays, straight in and four tilted 40°, to the face each
        leaves through, however far), at least a cell, at most 7.5 units. Hair styled into
        thick armour (a cuirass standing off the body, big pauldrons) lies deep inside it and
        must still be found. A band reaching past the middle of a limb would take a point just
        past its far side, out of that side's outside band, for the inside, and a band across a
        wide cone of directions would do the same past a shoulder: hence half the thickness, and
        45°. A ray that leaves the mesh's box through no face is open (past a rim, a hem, an
        edge) and does not count. Rays stop at the box's edge. If none of the five closes, or the triangle is a sheet (one face of a thin pair,
        a two-sided material), nothing is solid behind it, and its band is 0. Before `0-5-1` an
        open ray counted as 15 units of solid, and the air above the iron cuirass's
        downward-facing collar rim read 7.5 units inside it.
    -   *Collision.* A point nearer the surface than its clearance (or inside) is put back along the
        slope of the filtered distance itself (`BodyNormal`, four samples about the point). Along
        the mesh's normals, which differ from that slope wherever two surfaces meet, a strand could
        gain by going round in a loop. In the simulation a point that came nearer this substep is put
        back by as much, and one that was too near already climbs out at 10 units/s (`ClimbSpeed`):
        the field jumps where the nearest surface changes, and a point put out of such a depth at
        once would load the strand like a spring. The clearance is how far its target lies, between 0.14 and 0.35 units, so a styled
        shape (up to 0.9 for strands that carry cards, about half a lock's thickness)
        resting on the body rests as styled, and one styled into armour lies on the armour,
        however deep its target lies. Deep inside, the field is more often wrong (past a thin part,
        beyond its near side's reach, over an open neck) than the point is that deep, and pushing it
        out would throw it through the part: the push fades from 1 unit deep to none at 2.5
        (`BodyBelief`). At a sharp limit points would be pushed out and let go by turns.
    -   *Steps between frames.* The field is the body at the frame's end. A substep part-way through
        the frame takes the point ahead by the surface's move over the rest of the frame,
        collides it there, and takes it back. The actor's root carries the point first (its move
        from last frame's pose to this frame's), and the surface's own move is read where that
        puts it: at a sprint the body moves 5 units in half a frame at 30 fps, and read at the
        point itself, out of the field's reach, the surface's move would be missing.
    -   *Thin parts.* A point that goes past the middle of a thin part in one substep (a hair tip
        swinging into a 2-unit shield at 2 units a step, an arm sweeping through hair) reads the
        far side's surface, and the push would put it out through the part. So when a point reads
        inside, the field is also read where it began the substep, carried with the surface: if the
        normal there faces the other way, the point goes back there, on that side. Only inside: in
        a crease (an arm against the side) the nearest surface changes sides with nothing gone
        through.
    -   *Sunk strands.* Hair styled for a bare neck can lead through a collar, and an arm can close on a
        lock. A strand that starts, or has lain for a second, deeper in the body than 1.75 units or through one of
        its surfaces (`ThroughBody`) is laid out anew over the body from its styled shape (`LayOut`) and drawn
        there over a quarter of a second, once until something moves it again.
    -   *Followers.* Every drawn point but a strand's first two is kept off the field once more
        in `StrandSkin.cs.hlsl`, as far as its own target lies; its previous position against
        last frame's surface (this frame's, taken back by its move).
    -   *Rebuilds.* Every frame the actor's 3D is walked for what it wears: each mesh's geometry,
        skin, counts and a hash of eight vertex positions (body morphs move them). A change held
        for 10 frames builds the collision mesh again (the first at once); meanwhile the old one
        is used, its meshes no longer worn skinned to nothing far away.
-   **The head field.** The head is the actor's own head mesh (its Face head part: FaceGen
    and RaceMenu morphs included), read once per actor and hair (`BuildHeadField`). It is
    stored as a radial height field: a 64 × 64 octahedral map of directions from the hair's
    skull centre (about 3° a texel), each holding the distance to the outermost head surface.
    The mesh is brought into the hair's skin space through both meshes' bind poses on the
    head bone, so the field rides the head bone rigidly; vertices less than half on the head
    bone (the neck) are left out and the neck capsule covers them. Points 0.2 units apart over
    every head triangle are splatted into it, each texel keeping the outermost; texels with
    four or more filled neighbours are filled from them three times (eye sockets, the mouth),
    and the neck opening stays empty (no collision). Radii are capped at 1.5× the median, so
    ears, muzzles and horns cannot throw passing hair out to their tips. A point is pushed out
    along its direction from the centre, never deeper than its target lies below the surface
    at the target's own direction. Guides collide with it in every substep, on the head's pose
    at that substep; every strand point is kept out
    once more after following its guide (`StrandSkin.cs.hlsl`, previous positions against last
    frame's head). On a synthetic head with eye holes (a mirror of the build and lookup), the
    field is within +0.13 units of the true surface everywhere (median +0.04). Without a head
    mesh skinned to the head bone, when it covers under half the directions, or when its
    median radius is not within 0.7-2× the head sphere's (the meshes do not share that
    centre), the head sphere is used as before; the reason is logged (info for the player,
    debug for others).

### Cohesion (`GuideGrid.cs.hlsl`)

Hair styled side by side moves as a lock. `GuideGrid` scatters how far the last step's points are
from their places, and how fast that changes, into a 32 x 32 x 48 grid of 1.5-unit cells; each
point is then pulled towards what the hair styled round it does (`cohesion`). The grid lies over the
*styled* shape, not over where the hair is now: hair that swings past other hair does not stick to
it, and the grid does not slide through the hair. A single 1.875 MiB buffer serves all actors, and
integer atomics on the four corners of the tetrahedron round each point keep the sum independent
of order. It is rebuilt between the steps of slow frames. It needs collision on and physics at
Advanced; assets with over 4,096 guides, and any hair while the shader compiles, go without.

### Carried cards (`CardSkin.cs.hlsl`, `CardLighting.hlsl`)

With the cards look the converter returns the whole mesh, its triangles divided finely enough to bend,
and the simulated guides alone as strands
([Hair cards to strands, Carried cards](hair-cards-to-strands.md#carried-cards-carrycards)). Each
vertex names up to six guides, how much of each it takes, how far along each it lies, and how much
of their motion it takes (`share`). `CardSkin.cs.hlsl` skins it as the game does and moves it as the
guides have moved *and turned* from their styled places, then keeps it out of the head, off the
body and off kept cards. With no motion the offset is exactly zero. Last frame's result gives motion
vectors.

Cards lie on one another, and where they are pressed that order must stay, or the ones below show
through. So a push never flattens them:

-   On the head a card keeps part of its styled height however hard it is pressed: three quarters of the first
    1.5 units, 0.3 of the rest. Cards lying on the scalp take 0.35 of their guides' motion, and all
    of it from 3.5 units up.
-   On the body it keeps 0.4 of its clearance, and is never nearer than 0.4 units (`BodyFloor`):
    between two vertices a card is flat and a shoulder is round. The push goes in up to three steps, as
    over a fold the way out turns, along a slope taken over a whole cell. It is believed deeper than a
    strand's (fading from 4.5 units to none at 7.5), since a card is placed, not thrown.
-   A card styled inside the jaw or neck stays there until its guides move it.

`CardLighting.hlsl` draws the moved cards in every pass that draws the hair (depth prepass, G-buffer,
blended layers) with the material's own technique, so the hair is lit as the game's cards are. Vertex
colours count only where the material uses them: some hairs hold zero alpha in a stream nothing
reads.

A braid is one guide through its middle (`RopeChains`), simulated with the rest of the hair. Being
thick it is stiffer: `StrandInfo::Stiffness` scales the style's stiffness by the braid's thickness
to the power 2/3 (as the length at which a beam bends under its weight does), up to 2.5 times. The
CPU chains below are for the Strands look.

### Locks and single hairs (`HairLocks.cpp`, `Locks.hlsli`)

The Strands look has to keep what the artist did, which strands grown from scratch never quite did, and
still part, fray and catch the light as hair. So the cards themselves are cut. `CutLocks` runs when a
conversion is loaded for hair that shows strands (it is not cached) and appends to its cards, which stay as
they are:

1.  **Where the hair runs.** The converter gives every card vertex the direction of the hair painted
    there. Over each connected sheet two values are fitted by least squares (conjugate gradients): one
    rising by a unit per unit *across* the hair and level along it, one the other way round. The first
    is held to the flow much harder than to an even rise: a cut that leaves the painted hair shows, a lock
    that widens does not. Both sides of a card, and cards modelled twice, count as one sheet, or the copies
    would part along different lines.
2.  **Cuts.** Every triangle is split where the first value crosses uneven steps of about 0.3 units (4 mm).
    A vertex close to a cut is moved onto it (in that value, not in space), so there are no slivers. At
    rest the locks lie edge to edge and are the cards, to the last pixel. Triangles of braids, buns, ties
    and hair on the scalp (nothing in them both carried and loose) are not cut. Too many vertices on a
    dense mesh widens the steps (`kMostVertices`).
3.  **What moves a lock.** All of a lock at one distance along it gets the same mix of guides, so it bends
    as one flat lock and does not shear. Two locks side by side take after the same guides, each in
    somewhat other proportions (`kOwnWay`): that is what parts them when the hair swings. Where a lock meets
    hair that is not cut it goes as that does, or a crack would open beside every braid.
4.  **Single hairs.** Up to 1,800 hairs follow the locks' middles and leave them towards the tips, as
    camera-facing slivers of the lock's own texture. They are shuffled, so any first part of them is an even
    thinning: how many are drawn follows from their width on screen, `flyaways` and the flyaway slider.

`HAIR_LOCKS` variants of `CardLighting.hlsl` and `CardDepth.hlsl` draw them. A texel of a hair texture is
wider than several hairs, so up close the cards look smeared; `HairStrandsLocks::Draw` draws hairs of three
widths from the vertex's place across and along the hair: lighter and darker, leaning (the normal), out
of line (the fibre direction the highlight uses), and parting the texture's soft edges. Each width fades
before it is finer than a pixel and their mean is the texture itself, so the colour does not change with
distance and the change to cards at `StrandDistance` has nothing to show. Both shaders must shape
alpha alike.

The vertex and index buffers of an asset hold, in order: the cards, worn ornaments, the locks, the single
hairs. `CardSkin.cs.hlsl` skins only the part in use (`FirstPoint`). Locks have five to ten times the cards'
vertices: a typical long hair takes some 20 MB on the GPU against 3 for its cards, and each head wearing it
some 5 MB against 1. So hair of a group set to Cards is loaded without them, and past `StrandDistance` a head
keeps a buffer for its cards only.

### Chains (hanging braids)

With the Strands look, a braid, plait or bound tail hanging free is kept as cards and skinned to a chain of joints
(`CardsToStrands::ChainCurve`, at most 16 joints, 16 chains per hair). `ChainSimulator` runs it on
the CPU in `StrandRenderer::SimulateChains` as the same rod, on the same clock, with its own
settings (`braidStiffness`, `braidDamping`, `braidInertia`, `braidGravity`). Joints lying on the
head are pinned to it. It collides with the head sphere and the bone capsules by the braid's
thickness, never further out than the styled braid lies. The joints become bones appended to the
palette after the skin instance's, so the same shaders skin the braid's cards and any strands growing from
its end. Strands collide with the braid where it swings to (below); strands do not push braids.

### Kept cards (`CardField.cpp`, `CardField.hlsli`)

Since `0-12-0` strands collide with the cards the hair keeps (braids, ties, buns, the hair gathered
into them), including braids swinging on chains. The guide grid above handles interaction between locks.

-   *The field.* `BuildCardCollisionMesh` turns the kept cards into the body field's collision
    vertices and triangles once per asset, every triangle with inside band 0 (a card is a sheet).
    Every frame a hair with kept cards is simulated, `CardField::Prepare` skins them with the
    hair's own palette, chain joints included, and runs `BodySdf.cs.hlsl`'s three kernels into a
    second set of shared textures: a grid in the head's axes, snapped to cells fixed on the head,
    0.5 units a cell (at actor scale 1; coarsened 1.25x up to eight times to fit 128 cells an
    axis and 512K cells), reaching 2 cells either side of a card. It covers the cards on the head
    (their skin-space box plus 1 unit, for cards on the neck or SMP bones) and each chain's joints
    at their last step plus the furthest its cards lie from them, clipped to the strands' reach.
    A card may span the grid (`maxExtent` is the grid's size, not the body's 32 cells). It is
    bound at b1, t7 and t8 for both strand compute shaders, with `SkinCB` flag 32.
-   *Sampling.* Each cell holds the distance to its nearest card and the direction away from it
    on the cell's side, so linear filtering, as the body's sampling does, would never read 0 at a
    card and its direction would vanish there. `SampleCards` carries each of the eight cells'
    values to the point along the cell's own plane (its nearest card, flat), turns the cells
    facing the other way (beyond the card) to face as the heaviest cell does, and weighs them as
    linear filtering would. The result is 0 at the card and changes sign across it. A NumPy mirror
    (session scratchpad `card_sample_check.py`) reads a flat sheet exactly and a 1-unit tube
    within 0.09 units.
-   *Collision.* In the simulation after the body, with the same contact response: a point is kept as far off the cards as its target lies, between
    0.1 and 0.4 units (`CardMinClearance`, `CardMaxClearance`), moves on with them (a swinging
    braid carries it aside), and slides along them against friction. A card has no inside,
    so a point that went through one in a substep (it ends behind the plane of the card it started
    off, near a card facing the other way) goes back to where it began, on its side. Across the
    inside of a braid's tube the far wall faces the other way too, but the point stays in front of
    the near wall's plane, so that is not taken for a crossing. Followers, which have no history,
    are kept off the cards the same way and put back on their target's side of a card when they
    are found behind it near their target.
-   *Off.* The setting "Collide with Braids and Ties" (`CardCollision`, under Collision) turns it
    off. Statistics show the fields built a frame.

### Followers (`StrandSkin.cs.hlsl`)

The converter gives each strand up to three guides with weights, the nearest hair of its own kind.
A thread walks each drawn strand from root to tip: each point is its own target moved by the
guides' drawn offsets at the same distance from the root, less where it is held more firmly than
they are. Following several, neighbouring strands part smoothly where one guide's hair meets the
next's. The guides' turn changes only the normal: turning the offset from the guide with it
would make the offset a lever. The worker packs each point's distance along its strand (unorm16) and
its place on the first guide (5.11 fixed point) into the last word of the 48-byte control point
(`BindStrand`).

A segment is kept within 1.5% of its length, and each point off the head, the body and the kept
cards once more, no deeper than its own target. Each thread reads its own final position and normal
from the previous draw before overwriting them, for motion vectors; an asset change, a gap in
skinning or another camera invalidates that history, and newly drawn strands use the previous
palette and offsets. With simulation disabled, one thread runs per point.

### Settings

Per style, under `motion` in style files; the defaults are straight hair's.

| Setting | Default | What it is |
| --- | --- | --- |
| `gravity` | 1 | share of Earth's |
| `stiffness` | 5 units | how long a piece stands out against gravity before it bends over |
| `hold` | 1 | scales how firmly hair on the head keeps its place |
| `damping` | 3 /s | how fast motion relative to the head dies out |
| `airDrag` | 0.8 /s | how fast hair takes on the air's speed |
| `cohesion` | 0.5 | how much hair styled side by side moves as one |
| `friction` | 0.5 | against the head, the body and kept hair |
| `inertia` | 0.7 | share of the head's accelerations and turns the hair lags behind |
| `windResponse` | 1 | scales the wind |

`braidMotion` holds a hanging braid's `gravity` (1), `stiffness` (9), `damping` (3) and `inertia`
(0.5). Styles saved before `0-20-0` hold TressFX's settings, which mean nothing to this solver: they
take their hair type's motion.

State per instance: `HairStrands::GuideState`, 112 bytes per guide point. Per actor with body
collision: its collision mesh (32 bytes a vertex, 16 a triangle: about 1.5 MB at the
65,536-triangle budget) and bone palette. Shared by every actor: the skinned collision vertices
(48 bytes each) and the field (20 bytes a cell, at most 512K cells: 10 MB), grown to the largest
asked for. Positions are relative to the camera of the simulation that wrote them and shifted by
the camera's move each frame.

## Hair cache (`AssetCache.cpp`, `Preparation.cpp`)

Converting a hair takes 0.2 to 2 seconds of one core; loading a conversion takes 10 to 50 ms.
Conversions are kept in `%LOCALAPPDATA%\CommunityShaders\HairStrands\Cache\v<converter version>`, one
compressed file each. Not in the game's Data folder: Mod Organizer 2 shows that folder through a
virtual file system that keeps its own list of what is in it, and creating and renaming thousands of files
there from several threads while the game loads crashed the game. Folders of other converter versions are deleted.

-   **The key** is what the conversion depends on but for where the vertices are: texture
    coordinates and triangles, the texture's alpha and shade as the converter reads them, the flow
    map, the style's generation fields and `CardsToStrands::kConverterVersion`. **Raise that
    constant with every change to what `Convert` gives**, or old conversions keep being used.
-   **One entry serves many heads.** An NPC's head file (FaceGen) holds a copy of each hair part with
    its vertices moved to fit the head. An entry keeps the vertices it was made from; a mesh that
    differs is served by moving every strand point, card vertex and joint as the mesh round
    it moved (`FitTo`), if nearly all vertices moved at most 4 units and none more than 8. Otherwise the mesh is
    converted and becomes another entry on that key, up to 8.
-   **Preparation** fills the cache in the background from the main menu on: first the hair part
    files NPCs have, the most worn first, then the NPCs' head files for hair no part matches (heads
    are often built with another version of a hair mod than the one installed). `HairNif.cpp` reads the files
    without the game, giving exactly the mesh `MeshExtract` would; `HairTexture.cpp` reads the same
    mip from the .dds as the readback takes from the GPU, so both give the same key.
    `prepared.bin` remembers what was done. Workers run at the lowest priority: half the
    cores (at most 6) in the main menu, at most 2 in game.
-   **Measured** on a load order of 1,409 plugins, loose files only (`prepare_check`): 1,056 hair
    parts and 5,716 head files took 3 to 5 minutes with 6 workers and gave 891 entries, 1.1 GB, at
    under 500 MB of memory; the next run took 4 seconds and converted nothing. The tool reads only loose
    files: 560 of those parts lie in archives, which the game reads too, so it takes longer there.
-   Styles being edited are not stored until saved. Past **Largest Size**, the hair unused the longest is
    dropped when a preparation starts or ends.

## Authoring styles

The loader reads `Data/SKSE/Plugins/CommunityShaders/HairStrands/*.json` in name order,
then `UserStyles.json` (the in-game editor's file) last. The most specific matching entry
wins, and later entries win ties. Match fields are optional and case-insensitive:
`headPart` (editor ID), `model` (relative to `Meshes`) and `shape` (node name). An entry
with no `match` applies to all hair.

```json
{
    "version": 1,
    "styles": [
        {
            "match": { "headPart": "HairFemaleNord01" },
            "preset": "curly",
            "curlRadius": 0.3,
            "excludeUV": [[0.0, 0.0, 0.25, 0.1]]
        },
        { "match": { "model": "actors\\character\\hair\\mybeads.nif" }, "enabled": false }
    ]
}
```

-   A style resolves as the preset's defaults, then every field the entry sets. Every value
    is clamped (`Strands::Sanitize`). Malformed files and entries are logged and skipped.
-   The global **Convert** setting chooses between *All hair (automatic)* and *Authored
    styles only*. With the second, hair with no entry keeps its cards. `"enabled": false`
    excludes a hair in either mode.
-   With no authored entry or sidecar, automatic conversion follows the mesh and texture. Waves
    and curls painted on the cards are measured there and drawn at the size and strength painted
    (see [Waves and curls painted on the cards](hair-cards-to-strands.md#waves-and-curls-painted-on-the-cards-measurecurl)),
    with the Wavy or Curly preset's motion; none are inferred from a name. An authored entry, or
    an edit in game, sets its own.
    Within an authored entry, `preset: auto` guesses from the head part, model and shape names.
    `afro`/`coil`/`kink`/`4c` → coily, `locs`/`dread`/`braid`/`twist`/`cornrow` → locs,
    `curl`/`ringlet` → curly, `wave`/`wavy` → wavy, anything else → straight.
-   Fields: generation (`seeding`, `flowAxis`, `density`, `segmentLength`, `lengthScale`,
    `volume`, `layerJitter`, `clumpStrength`, `clumpSize`, `clumpTwist`, `scalpDensity`,
    `guideSpacing`, `maxGuideDistance`, `fillVolume`, `followCards`, `subClumpSize`,
    `subClumpStrength`, `lengthVariation`,
    `shortLength`, `coverageThreshold`, `seed`, `excludeUV`, `keepWoven`, `chainUV`; hair on the
    scalp grows from guides with `scalpDensity` strands a square unit, `density`, `volume` and
    `layerJitter` being for tied hair, see
    [Hair cards to strands](hair-cards-to-strands.md#inputs)), render (`rootWidth`,
    `tipWidth`, `waveAmplitude`, `waveLength`, `curlRadius`, `curlLength`, `curlStart`, `frizz`,
    `flyaways`) and motion (`simulate`, and the `motion` and `braidMotion` objects; see
    [Settings](#settings)). Tooltips in the editor explain each field. Units are Skyrim units,
    about 1.4 cm. Motion fields apply live. Motion fields written before `0-20-0` are not read.
-   `asset` (since `0-9-0`): a `.skhair` file, relative to `Data`, that the Skyrim Hair
    Designer (skyrim-hair-designer) exported for this hair; its `docs/FORMAT.md` has the
    layout. See [Hair from the designer](#hair-from-the-designer).
-   In-game editor: select a hair in view, edit it, and the change applies to every actor
    wearing it. Render fields apply live; generation fields apply when the slider is
    released. **Save** writes the fully resolved style, matched on that exact head part,
    model and shape, to `UserStyles.json`.

### Hair from the designer

A style entry naming an `asset` loads the hair from that file instead of converting it
(`AssetFile.cpp`). It is matched like any style, so it ships as a style file here, e.g.
`{ "match": { "model": "...\\hair03.nif" }, "asset": "meshes\\...\\hair03.skhair" }`. The file
holds the designer's conversion part by part, a part being the shapes it converted together (one
texture, as [What converts](#what-converts) groups them in game); its records are `RestPoint`,
`StrandInfo` (with its width in an array of its own) and `CardVertex`, so loading copies them and
maps bones: each bone name to the skin instance's bone of that name (the head bone, with a
warning, when there is none), chain joints after the skin instance's bones.

A hair no style entry matches (since `0-10-0`) uses the file beside its NIF, if there is one:
`meshes\...\hair03.nif` loads `meshes\...\hair03.skhair`. An export dropped next to the mesh
needs no style file. Any style entry that matches the hair, even one without an `asset`, wins
over the file beside the NIF.

-   The generation job still reads the texture back: strands take their colour from it. The flow
    map and `CardsToStrands` are skipped.
-   The part holding the converting shape must list every shape converted with it here, with the
    vertex and triangle counts they have now, and its strands must have at most 32 points
    (`MAX_POINTS`). Otherwise the file is logged and the hair converts as usual. A shape in no part
    keeps its cards (hairlines, anything the designer did not convert). A shape the game converts on
    its own but the file holds as a part's second shape gets an asset with no strands and no cards:
    its cards are hidden, and the part's first shape draws it.
-   Shapes are found in the file by name. The game renames a head part's geometry to the part's
    editor ID (`hair19.nif`'s `Hair19` is `HairFemaleNord19` in game), so since `0-11-1` a shape
    named after its head part is found by its vertex and triangle counts instead. Among shapes
    with the same counts (copies of one shape), the one whose name the editor ID ends with,
    longest first, wins (NPC2Wig: `NPC2Wig_KSsky161_F_Sky161Inv`); still tied, the shape is in
    no part. Checked on 2026-10-02 against a load order's 11,478 head parts: all but NPC2Wig's
    five use a single-shape NIF; wigs (KS SMP) keep their NIF's shape names.
-   The style's render and motion fields still apply; its generation fields are ignored.
-   `StrandInfo.width` (the designer's Set Thickness, 1 for converted hair) scales `rootWidth` and
    `tipWidth` per strand.
-   The asset key takes the file's name and write time: a file exported again loads when styles
    next reload.
-   Log: `loaded from <file>: N strands x P points ...`, or `in <file>, drawn by its part's first
    shape`, or `<reason>; converting it instead`.

## Hair types

| Preset | What it changes |
| --- | --- |
| Straight | defaults: light clumping, little frizz; motion as in [Settings](#settings) |
| Wavy | per-lock sine waves (period 4); keeps its shape a little more firmly (stiffness 5.5, damping 3.3) |
| Curly | helical curls (radius 0.35, period 1.6; each clump winds its own way round, up to a fifth tighter or wider), strong clumping, so locks spiral together as ringlets; springy (stiffness 6.5, damping 4, cohesion 0.6, inertia 0.6) |
| Coily | tight coils from the root (radius 0.18, period 0.45), little clumping (a cloud rather than ringlets), high volume and frizz, denser and thicker strands so the scalp does not show; holds its shape (stiffness 10, hold 4, damping 8, air drag 0.5, cohesion 0.8, inertia 0.35, wind 0.4) |
| Locs | clump pull 0.95 with twist: strands collapse into twisted ropes (locs, braids, twists); heavy, each swinging on its own (stiffness 8, damping 2.5, air drag 0.35, cohesion 0.2, wind 0.7) |

Short hair (buzz cuts, fades, fuzz) is covered by area seeding, not a preset. Long hair just
gets more control points, up to 32. Dark hair over a light background shows gaps between
strands most: raise `density` or the root width for it.

## Shared-file hunks

All are in `Lighting.hlsl`, all are additive. The first two are gated on `HAIR_STRANDS`, which only
`StrandLighting.hlsl` defines, the third on `HAIR_LOCKS`, which only `CardLighting.hlsl`'s lock variant
does, so the game's permutations compile unchanged.

1. After the non-landscape base colour and normal sample: strands take the colour at `t0`
   (their own colour texture, see above; `HAIR_STRANDS_COLOR_MIP_BIAS` is 0) with alpha 1
   and a flat normal.
2. After the double-sided TBN flip: strands restore the unflipped TBN, because a
   camera-facing ribbon has no back side.
3. `VS_OUTPUT` carries where on the hair a pixel lies (`HairPlace`, `HairSeed`); the base colour, alpha,
   normal and hair tangent are shaped by the single hairs there.

`StrandLighting.hlsl` also `#undef`s `DO_ALPHA_TEST`, which only gates discards in
`Lighting.hlsl`, and supplies its own VS, compiling `Lighting.hlsl` with `VSHADER` undefined.
Registration is the usual `Feature.cpp` / `Globals` append. There is no `FeatureData` or
permutation bit.

## Verifying changes

-   Build: `./BuildDevFast.bat`.
-   Shaders: `StrandLighting.hlsl` is not in `.github/configs/shader-validation.yaml`, so
    compile it by hand with fxc as VS and PS. Use `-D HAIR -D DO_ALPHA_TEST` plus the
    Lighting feature defines, with and without `DEFERRED`/`SKINNED`. The strand VS output
    signature must match the strand PS input signature. Compile `CardLighting.hlsl` the same
    way (VS and PS, without `HAIR_STRANDS`), and `CardDepth.hlsl` as `ps_5_0`; its input is the
    first two outputs of the card VS. Compile `StrandSkin.cs.hlsl`,
    `StrandSim.cs.hlsl`, `GuideGrid.cs.hlsl` and `BodySdf.cs.hlsl` (entry points `SkinVertices`, `Splat` and
    `Finalize`) as `cs_5_0` with `-I package/Shaders -I "features/Hair Strands/Shaders"`.
    `triangle` is a reserved word too.
    fxc rejects partial writes to `Guides[]` fields inside a branch (`X4532`), so the sim
    writes each guide point whole, once. HLSL `for (uint i ...)` leaks `i` into the function
    scope, so the sim declares its indices once. `point` is a reserved word. fxc does not
    short-circuit `&&`: guard a call with side effects with `if`. Off Windows, DXC for Linux
    checks the compute shaders' syntax (`dxc -T cs_6_0 -HV 2018 -E main` with the same
    includes), and `-Fc` lists the `SkinCB` offsets to compare with `Strands::SkinCB`. It
    does not replace fxc.
-   Motion, from a Visual Studio developer shell (the build line is at the top of each file in
    `tools/hair_cards_to_strands/`; each takes under a minute and exits 1 on failure):
    -   `motion_check.cpp` checks the C++ solver against what hair does: every preset at rest holds
        its style still; a lock's swing has a pendulum's period and dies down; the same motion
        gives the same hair at 30 to 144 fps, with uneven frames and at 10 or 32 points; hair held
        at both ends moves only between them; running, stopping, stairs, sprints, snap turns and
        head shakes stay within reach, out of the head and unstretched; hair on a shoulder stays
        on it without shaking; 96 waves and coils shaken hard all come to rest, on their own and on a
        shoulder; cohesion keeps neighbours together.
    -   `chain_check.cpp` does the same for hanging braids.
    -   `carry_check.cpp mesh.ctsm...` converts hairs for the cards look, shakes the head hard for 2.5 s and
        measures how far the cards' edges stretch and how often a card comes through the one over
        it. It fails a hair whose cards are not the mesh's own, of which 4% of the edges reach 1.5 times
        their length, or whose cards come through a quarter of the time. Run it over many hairs: one hairstyle
        breaking says more than the average.
    -   `lock_check.cpp mesh.ctsm...` cuts converted hairs into locks: at rest they must be the cards again (area
        in space and in the texture), both sides of a card and the pieces of a lock must go alike, and single
        hairs must be unbroken.
    -   `ornament_check.cpp hair.ctsm shape.ctsm...` puts shapes on a converted hair and prints how much of
        each goes with it, and what tears.
    -   `gpu_check.cpp` runs `GuideGrid`, `StrandSim`, `StrandSkin` and `StrandLighting`'s vertex shader
        on D3D11 WARP through the same frames as the C++ solver, with and without cohesion,
        contacts and wind, and compares guides, followers and motion vectors. A strand a second C++
        solver, started 0.0001 units off, parts from too is balanced on an edge and not compared.
        Only the shader collides with the body's field: there, 512 guides shaken over a made-up
        body in plate armour must stay out of it and come to rest on it.
-   Cache, built the same way: `cache_check.cpp` (stored and fitted hair against converting it),
    `nif_check.cpp` (`HairNif` against meshes exported from the game's files, and how many NPC heads
    a cache made from hair parts serves) and `prepare_check.cpp` (a whole preparation run on files on disk).
-   Converter: `python tools/hair_cards_to_strands/check.py` (needs numpy and scipy; a few
    seconds) builds the `CardsToStrands` module with the host compiler and converts synthetic
    hairstyles: layered long hair, a ponytail, a bob and a buzz cut, with presets, no texture,
    area seeding, wide clumps and another seed. It fails if under 97% of strands root on the
    skull, over 1% float more than 2 units off it, over 5% are stubs, over 1% of points sink
    into it, 5% of points stray over 2 units from the cards, under 85% of the painted cards are
    covered, or the detached stray piece grows strands. `--render DIR` draws each style;
    `--compare EXE` runs another build beside it. See
    [Hair cards to strands](hair-cards-to-strands.md#tools). Before `0-6-0` the generator
    built on its own with a small shim (SimpleMath, a `logger` stub, `RE::BSGeometry`
    declared) and synthetic cards. That is how the 2026-09-28 checks ran: root/tip
    orientation with flipped V, double-sided cards with back faces on shared and on their
    own interleaved vertices, strips along U, weight normalisation, every preset, area
    seeding and UV exclusion. Check strand *length*, not just validity: an early
    double-sided test passed while making 1.5-unit stubs. Eight generations take 0.25 s.
-   Real meshes: a small Python NIF reader dumps a skinned shape (positions, UVs, normals,
    bone weights, triangles, bone names and bind
    origins) for the same harness. Measure strand lengths against the mesh's bounding box
    (looping streamlines) and each point's distance to the nearest mesh vertex (clumping or
    lift pulling strands off the hair). On 2026-09-28, KS Simonne went from 6-16 strands at
    the 200-unit cap to none (max 33.4 on a 47-unit mesh). Its worst clumped point went
    from 3.2-5.5 units off the hair to 1.8-3.4. The child hair `0_td18_hair_9` (flags
    `0x5b`) gives 2,413 strands of median length 3.6, where the game had made 40,000
    averaging 58. With the per-strip axis and per-sheet back-face drop, median strand
    lengths are 12.6 on vanilla Nord hair (was 1.1), 13.9 on `0_td18_hair_9` (was 3.6) and
    22.4 on Simonne (was 2.9). Unclumped strand points stay within 2.3 units of a mesh
    vertex. To see why strands end, count `Trace`'s stop reasons in a scratch copy.
-   Flow (`0-3-0`): the same reader also dumps every texture slot and the back-lighting flag;
    feed the harness the diffuse at its readback size (alpha, and luminance × alpha) and the
    flow map's RG. Score each triangle's flow two ways. Vanilla hair has flow maps: run it
    without them and compare. Hair more than 4 units below the skull centre must run down.
    Then look at the triangles whose flow changed, over a textured render of the mesh: a
    card's own shape and its texture can disagree, and the arrows are easy to misread, so
    measure the flow's direction over a region (mean y for front-to-back) before judging.
    Checked on 2026-09-29 against 11 KS and Apachii long hairs, ponytails and braids and 4
    vanilla hairs (numbers above); hanging hair runs down on 90-100% of its area on all of them
    but Apachii hair 79 (71%: its tail curls sideways).

## Unverified assumptions

Check these first in game:

-   Clumps as wide as their card share (`0-15-0`, see
    [Hair cards to strands](hair-cards-to-strands.md#algorithm)): converted hair has 10-30% more
    strands on wide or sparsely traced cards (vanilla remake 01: 2,700 to 3,185), with
    correspondingly more simulation and drawing. Check vanilla remake hair 01 and 02 from behind
    and the side: the head should no longer show between the clumps of the big lower-layer cards,
    and no clump should twist over itself just off the scalp. `Settings::fill` is not yet a style
    field, so the game converts with it off.
-   Stair snaps (`0-13-2`): walk and run up and down individually modeled stairs with short
    and long hair, including hair resting on a shoulder or armour. Compare normal walking,
    turns, jumps and landings on level ground. The offline stair and collision cases pass;
    the threshold's coverage of actual Skyrim steps remains untested in game.
-   Loose-hair weight (`0-13-1`): stronger gravity and 16 length passes return long locks
    sooner after stopping, with the pre-`0-11-3` VSP values. The offline 36-unit straight lock
    is about 7.4 units from rest 0.4 s after a sprint stops (about 10.8 with the old tuning).
    Check the first rebound as well as recovery: reduced VSP can give a larger initial swing.
    Compare short scalp strands for sag, long locks for stretch, and collision with a shield.
    Saved styles need the new motion values applied explicitly; braid-chain physics is unchanged.
-   Card collision (`0-12-0`): statistics show "Braid and tie collision: N fields a frame" for a
    simulated hair with kept cards. Loose hair over a bun or tie should rest on it, and a
    swinging braid push it aside; 0.4 units of clearance may show as a gap round braids, and
    0.5-unit cells may be too coarse for thin ties. Untested in game.
-   Each draw happens between slots 6 and 7 with its state still bound (FrameAnnotations
    assumes the same), and `RestoreGeometry` still has the pass's pixel shader constants bound.
-   `partitions[i].buffData->rawVertexData` is kept on the CPU after load. RaceMenu's body
    morphs rely on this. `triList` holds global indices in SSE; local ones are mapped
    through `vertexMap` when detected.
-   The skinning convention is `boneWorldTransforms[b] × skinToBone(b)`, with no extra
    root-parent transform. Strands offset from the cards would point here.
-   Setting `viewPort` + `DIRTY_VIEWPORT` in the shadow state reaches `RSSetViewports` on
    the card draw. If it does not, the log warns once and cards show under the strands.
-   The hair's depth prepass is a Utility pass that writes depth, outside shadow maps and
    reflections. The log should name its descriptor once (`Strand depth drawn in Utility
    pass`, expected to include the `RenderDepth` bit 0x2000). If that line never appears, or card
    outlines still show as flat sky-coloured shapes, the prepass is reaching neither hook.
-   The strand VS draws the same depth in the Utility prepass as in the lighting pass: it
    reads only its own `b7`/`t0-t2` and `ViewProj` from `b12`, the game's single per-frame
    buffer bound for every shader. Holes in moving hair would point here.
-   A hair switches to strands in the prepass only after its lighting pass has drawn strands
    once (the prepass needs that permutation's shaders), so expect one frame of card outline
    when it first converts.
-   The diffuse texture from `BSLightingShaderMaterialBase::diffuseTexture->rendererTexture`
    is the one the card draw samples, and its alpha is coverage. A hair whose log line says
    `strands fill the whole cards` had no usable alpha.
-   The default `coverageThreshold` of 0.3 on a mip of at most 512 texels. Too high thins
    and shortens strands; too low brings back strands over transparent card areas.
-   The actor's head parts are listed in its NPC record (`headParts`, or RaceMenu's
    overlays). A hair not listed there keeps its cards.
-   The previous-frame convention (relative to `previousPosAdjust`) matches the game's
    skinned motion vectors. A mismatch would show as ghosting on moving hair with TAA or DLSS.
-   Motion is checked against its C++ reference, over real bodies and armour on a software device, and
    since `0-21-0` in game on turning NPCs. An arm lifted into long hair can hide the ends of a lock in its
    sleeve for a moment.
    Standing still, hair should lie exactly as styled. Walking, long hair sways with a second or
    so to come to rest; a camera snap turns it with the head; jumping off something high lifts it.
    Hair that trembles at rest points at a contact (the body field against the styled shape);
    hair that lags or leads the head by a frame points at the drawn offsets' interpolation.
-   The cache (`0-20-0`) reads hair files through the game's own file system, loose or in a BSA; only loose files
    were tested offline. The log says how many files a preparation went through, converted and
    could not read. A converted hair's line should then say `from the cache` or `fitted to this head`.
-   Check outdoor wind against the rain direction and compare the same hairstyle at multiple
    sample counts. Wind response should stay similar as the control point count changes.
-   The strand colour texture binds at PS `t0`, which is `TexColorSampler` in every Lighting
    permutation hair uses. Strands in a flat colour or another texture would point here.
-   The hair's skin instance lists `NPC Head [Head]` (non-SMP and most SMP hair) and that
    bone's parents are `NPC Neck [Neck]`, `NPC Spine2 [Spn2]` and `NPC Spine1 [Spn1]`, with
    the clavicles and arms under spine 2. Without them there is only the head sphere.
-   KS hair (`0-2-8`): the log should name a Utility descriptor for strand depth drawn in the
    Hl part's prepass, and RenderDoc should show `Hair Strands` inside the deferred pass, not
    the blended one. KS hair still see-through after that would point at strand coverage
    (density × width per layer of cards: at the defaults about 0.7 at the root and 0.2 at the
    tip), not at the pass.
-   Body collision (`0-5-0`): the player's log should say `body collision from N meshes: V
    vertices, T triangles (… cells)` a moment after loading and after every change of what is
    worn (debug level for other actors). N is the body, hands, feet, head and what is worn over them;
    dozens mean clones are not recognised (`SameSurface`). Cells over 1.25 units mean the outfit was over the
    triangle budget; `K over the budget left out` means it still was, and meshes are missing. `no body collision (…)` names why the bone capsules are
    used instead, and `body collision skips …` (debug) a mesh that could not be read. The
    statistics show `Body collision: N characters, T triangles, F fields a frame`, and RenderDoc a
    `Hair Strands Body Field` event (three dispatches) before each simulated actor's hair.
    Assumed: worn meshes keep their CPU vertex data (as the hair's and head's do) or their GPU
    vertex buffer has the same layout (read back otherwise); rigid meshes' `rendererData` holds
    their vertices and 16-bit triangle list, on the CPU or the GPU; armour, shields and weapons
    hang under `Get3D(false)`, their skin instances' bones the actor's skeleton nodes; the root
    node moves and turns with the actor (the grid's axes, and what carries hair through the steps
    between frames) and its world scale is the actor's. Hair lying off
    the body by a constant gap, or into it, points at the skinning (bone world × skin-to-bone, as
    the hair's), or at a mesh's vertex normals facing in (the sign). A mesh whose normals face
    in, or thin plates thicker than 0.6 units modelled one-sided, push hair to the wrong side.
    Cost: aim for well under 0.3 ms of GPU time per simulated actor; check the event in a
    capture. The splat is one thread per triangle over up to a few hundred cells.
-   The bone capsules' radii (neck 3 to back 6.5), used only until an actor's collision mesh is
    built, or when none can be, are guesses meant to sit inside any body. Hair floating off the
    shoulders means they are too large; hair through them, too small.
-   The head field (`0-2-7`): the player's log should say `head collider from head mesh …
    (N% of directions)`, with N around 85-90. The Face head part hangs under the face node by
    its editor ID, its CPU vertex data is kept (as the hair's), and its skin lists
    `NPC Head [Head]`. Hair pushed off the head by a constant gap, or into it, would mean the
    bind-pose chain (hair skin → head bone → head mesh skin) is off.
-   Flow maps (`0-3-0`): a vanilla hair patched by PGPatcher should log `flow map on N% of
    the hair` with N near 100 (98-100 in the harness), and a hair without one no such
    suffix. Strands growing from the tips on such hair would mean the map's sense is not
    tip to root. The map is decoded as stored, so a map in an sRGB format would read
    differently from Hair Specular, which samples it linearised.
-   `RE::GetSecondsSinceLastFrame()` is real frame time, and `UI::GameIsPaused()` covers
    menus. Slow-motion kill cameras may play hair at full speed.
-   Shapes converted together (`0-8-0`): the shapes of a head part hang within four levels of
    the node named by its editor ID, in the NIF's order, and their skin-to-bone transforms agree
    on the bind pose, so one bone carries a shape into the host's skin space. A hosted shape's
    strands offset from where its cards were would point here. The `converting N shapes on one
    texture together` log line names each group.
-   Hair loaded from a `.skhair` file (`0-9-0`) sits where the designer showed it: the designer
    writes positions in the skin space of the part's first shape as it reads the NIF, and the
    game keeps that shape's vertices in the same space. Checked only offline: hair03's export
    loads with every bone mapped and every index in range (a harness around `AssetFile.cpp`).

## Not done (candidates)

-   Hair gathered into a tie, and braids. Since `0-7-0` gathered hair, ties and braids keep
    their cards and hanging braids swing on chains (see [What converts](#what-converts)); a
    ponytail's tail grows from its tie. Untested in game. Apachii hair 79's nape hair, which runs
    down from its tie, is kept as cards with the tie's band. Misses on the real meshes and their
    causes are in [Hair cards to strands, Limits](hair-cards-to-strands.md#limits).
-   Long loose hair built from separate segments. `0-6-0` continues a segment from the hair
    ending where it starts, or merges it onto the hair it starts on; untested in game. Joining
    strands to "a card just ahead that runs the same way" does not work: 93-100% of ordinary
    strand tips have one within 0.75 units (a longer neighbouring layer).
-   Braids twisting about their own length, chains colliding with the body field (they use the
    bone capsules), and swinging braids' shadows (cast by the game's cards where they were
    styled).
-   Strand shadow maps and self-shadowing beyond Hair Specular's, and deep opacity maps.
    Cards cast the shadows.
-   Contacts between single strands, and strands pushing braids or kept cards. Hair moves with the
    hair styled beside it ([Cohesion](#cohesion-guidegridcshlsl)), but locks thrown over each
    other pass through. Braids feeling the strands would need the grid read back to the CPU.
-   The body field reaches 2.5 units in front of a surface and up to 7.5 behind it. Hair whose
    styled place lies deeper inside armour than that, or that gets deeper than 2.5 units below
    its target in one step, is not pushed out. Just inside that reach a target is pushed all
    the way out; just past it, not at all.
-   A surface with nothing solid behind it (an open shell, a sheet, a two-sided material) has
    no inside: hair that crosses it in one step stays on the far side. Hair styled through such
    a surface is not lifted onto it. A one-sided cuirass is solid only where one of the five
    rays meets its far side; near its neck, arm and waist openings all five can escape, and it
    has no inside there.
-   Layers worn over each other: the field takes the nearest surface's side. Between a cloak
    and the cuirass under it, a point nearer the cuirass is outside: hair styled on the body
    there stays under the cloak where the gap is wider than its clearance.
-   Which way a sheet faces is a guess (away from the body's long axis, by area). A cape whose
    triangles mostly face the body puts hair under it.
-   A sharp concave crease (an arm pressed to the side) can read inside just outside it: the
    sign from interpolated vertex normals is least sure there.
-   The rebuild waits for what is worn to hold still for 10 frames, and a body morph that leaves
    the eight hashed vertices of each mesh where they were goes unseen until the next change.
-   Wind from anything but the weather (spells, dragons, player speed beyond air drag).
-   Wigs have no head part. Since `0-11-0` their key takes the model of the worn item whose
    attached node holds the geometry (from the actor's biped), so they match on model like head
    parts and load a `.skhair` beside their NIF. A wig no biped slot claims still has no model
    and matches on shape name and vertex/triangle count.
-   Actor fade-out keeps the cards: strands have no alpha to fade with.
-   Beards and other facial hair keep their cards. They would need their own flow and
    density rules, since beard cards lie flat on the skin.
-   Model-space-normal hair permutations keep their cards.
-   Effect shaders on strand hair (magic effect membranes, Dirt and Blood) are hidden, not
    drawn on the strands. That needs a strand variant of `Effect.hlsl`, as
    `StrandLighting.hlsl` is of `Lighting.hlsl`, with its own membrane permutations.
