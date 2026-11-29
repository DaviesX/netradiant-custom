# q3map2-shbake Delta

## MODIFIED Requirements

### Requirement: Bake toggles
`-shbake` SHALL run two bakes, each one sh-baker call over the same point list:
- the *full* bake, with `indirect_only` false;
- the *indirect* bake, with `indirect_only` true. It drops all direct light at the baked point: punctual, emissive and direct sky light. Bounces still see every light and the sky.

`-shnofull` SHALL skip the full bake and `-shnoindirect` the indirect bake. Both may be given, and then nothing is baked.
- Without the full bake, every lightmap luxel a surface uses and every baked vertex colour SHALL be the neutral 64 64 64, a multiplier of 1.0 on opengl1 in a window. The same luxels SHALL be used, and the same left at 0 0 0, as with the full bake. Every grid point outside solid SHALL get ambient 63 63 63, directed 0 0 0 and direction bytes 0 0: the brightest ambient the engine reaches. The ambient is the grid fit's ambient for a target of byte 64, which takes the clamp of 63; the directed light is 0, not the 18 the fit would give for that target, so that no direction is favoured. Grid points in solid stay black.
- Without the indirect bake, no side file and no editor mapping file SHALL be written. Every `-shbake` run SHALL first remove an earlier run's side file, L0 dumps and editor mapping file for the map, so only its own outputs remain.

The two bakes SHALL NOT change each other's output.

#### Scenario: No indirect bake
- **WHEN** the benchmark is baked single-threaded with `-shbake` and with `-shbake -shnoindirect`
- **THEN** the BSPs are byte-identical, and the second run leaves no `maps/bench/bench.shsf` and no `maps/bench/bench.shem`, even in the directory where the first run wrote them

#### Scenario: No full bake
- **WHEN** the benchmark is baked single-threaded with `-shbake` and with `-shbake -shnofull`
- **THEN** the side files are byte-identical, the editor mapping files are byte-identical, the BSPs have the same lightmap page count and the same lightmap index and luxel position on every surface, and every luxel a surface uses in the second BSP's pages is 64 64 64

#### Scenario: No full bake with sky light
- **WHEN** the town is baked single-threaded with `-shbake` and with `-shbake -shnofull`
- **THEN** the side files are byte-identical

#### Scenario: Neither bake
- **WHEN** the benchmark is baked with `-shbake -shnofull -shnoindirect`
- **THEN** the log reports no bake, every luxel a surface uses in the lightmap pages is 64 64 64, and no side file or editor mapping file is written

## ADDED Requirements

### Requirement: Editor mapping output
When the indirect bake runs and a face-key file matching the BSP exists, the stage SHALL write the editor mapping file to `maps/<name>/<name>.shem` through the shared writer, after the side file and from the same luxels. It SHALL list every keyed face with at least one lightmapped triangle, in ascending key order, carrying the face-key file's map hash, geometry hash and flags.

#### Scenario: Written beside the side file
- **WHEN** the town is baked with `-shbake`
- **THEN** `maps/town1/town1.shem` exists, reads back, and carries the same map hash and geometry hash as `maps/town1.srfm`

### Requirement: Face-key file checked before use
The stage SHALL read `maps/<name>.srfm` and compare its surface count, per-surface triangle counts and geometry hash with the loaded BSP. A missing, unreadable or mismatched file SHALL produce one warning naming the reason and no editor mapping file; the compile SHALL continue and its other outputs SHALL be unchanged.

#### Scenario: Stale face-key file
- **WHEN** the benchmark's `.srfm` is replaced by the town's and the benchmark is baked with `-shbake`
- **THEN** the log warns that the face-key file does not match the BSP, no `bench.shem` is written, and the BSP and side file equal those of a normal run

#### Scenario: Missing face-key file
- **WHEN** the `.srfm` is deleted before `-light -shbake`
- **THEN** the log warns that it is missing and the compile succeeds without an editor mapping file

### Requirement: Face texture frame and extent
A face's texel frame SHALL be the luxel lattice of its dominant bake lightmap (the one holding the largest share of its lightmapped triangles' area), so that texel centres fall on that lightmap's luxel centres. The rows SHALL take `.map` coordinates, the point as the editor draws it, for world and brush-entity faces alike. The texture SHALL be the smallest texel rectangle holding every covered texel, plus a one-texel border on each side.

#### Scenario: Frame from the dominant lightmap
- **WHEN** a fixture map whose single long wall face `-meta` splits into two draw surfaces, about 70% of its area in the first, is baked with `-shbake` and the raw-lightmap merge test switch, so the two surfaces get two bake lightmaps
- **THEN** that face's texel size equals the first lightmap's luxel size and its texel centres coincide with that lightmap's luxel centres

#### Scenario: Brush entity frame in map coordinates
- **WHEN** a fixture with a `func_door` that has an `origin` key of 64 0 0 and no origin brush, another with an origin brush, and a `func_group` with an `origin` key of 64 0 0, are baked with `-shbake`
- **THEN** for a face of each, the rows applied to the `.map` position of the face's centre give a texel inside the face's rectangle whose mask is 1, and the texel's centre maps back to that position within half a texel

### Requirement: Covered texels sampled from the bake
A texel SHALL be covered when its square overlaps one of the face's lightmapped triangles. Its value SHALL come from the triangle containing its centre, else the nearest one (lowest triangle index on ties): the luxel itself when that triangle's lightmap is the frame's, else a bilinear fetch from that triangle's own lightmap at the centre clamped into the triangle, unbaked luxels dropped and weights renormalised. A covered texel with no baked luxel to read SHALL have mask 0.

#### Scenario: Single-lightmap face is an exact copy
- **WHEN** a town face whose lightmapped triangles all lie in one bake lightmap is read back from the editor mapping file
- **THEN** every mask-1 texel's coefficients and visibility are bit-identical to the side file's luxel at the corresponding page position

#### Scenario: No value from a neighbouring chart
- **WHEN** a face's lightmap shares its page with another lightmap packed directly beside it
- **THEN** every mask-1 texel's coefficients equal a convex mix of its own lightmap's baked luxels within one binary16 rounding step (2⁻¹⁰ relative), and no texel takes a value from the other lightmap's luxels

### Requirement: Faces left out
The stage SHALL leave out faces it cannot resample faithfully: faces whose lightmapped triangles include one in a nonplanar bake lightmap (nonplanar), autosprite faces (autosprite), faces whose texture would exceed 4096 texels on a side (oversize), and faces no texel square overlaps (uncovered). Unkeyed and vertex-lit triangles SHALL contribute nothing. The log SHALL print one summary line with the faces written, how many are exact copies, the faces left out per reason, the texel count and the file size; the faces written plus those left out SHALL equal the keyed faces with at least one lightmapped triangle.

#### Scenario: Summary printed
- **WHEN** the town is baked with `-shbake`
- **THEN** the log has one editor-mapping line whose written-face count equals the file's face count, whose written and left-out counts sum to the keyed faces with a lightmapped triangle, and it reports zero nonplanar faces

### Requirement: Raw-lightmap merge test switch
With the environment variable `Q3MAP2_TEST_NO_LM_MERGE` set, `-light` SHALL give every draw surface its own raw lightmap, and SHALL print one warning saying the switch is for tests and its lightmaps must not ship. The switch SHALL NOT be listed in `-help`. Without it, raw lightmaps SHALL be merged exactly as before.

#### Scenario: Switch off by default
- **WHEN** the town is baked with `-shbake` without the variable
- **THEN** the BSP and side file equal those of the base commit on every lump

#### Scenario: Switch on
- **WHEN** the split-wall fixture is baked with the variable set
- **THEN** the log has the warning, and the wall face's triangles lie in two bake lightmaps
