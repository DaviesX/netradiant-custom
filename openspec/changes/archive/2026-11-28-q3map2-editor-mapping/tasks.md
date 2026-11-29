# Tasks

## 1. Shared module `libs/sheditormap.h`

- [x] 1.1 Write the header-only `libs/sheditormap.h`:
  - The header comment names the change and capability and says the module is shared by q3map2 (writer) and the editor (reader). It gives both byte layouts normatively, the key definition, the texel frame, the mask and border rule, the fingerprints, the version rule and every refusal, and ends with the GPL line.
  - Types: `FaceKey`, the face-key table (`SRFMFile`) and the editor mapping (`SHEMFile`, with per-face planes, rows, size, coefficients, visibility and mask).
  - A binary16 codec copied from `q3map2_extension.cpp`; FNV-1a 64; `GeometryHash` over plain spans (surface type, counts, xyz, indexes).
  - Writers that validate everything first and write `.tmp` then rename. Readers that return `std::optional` with an error string, using overflow-safe size checks.
  - It depends only on std and `math/vector.h` and builds with `-fno-exceptions -fno-rtti`.

  Verify: it compiles in 1.2's test.
- [x] 1.2 Write `libs/sheditormap_test.cpp` and `make test-sh-editor-map`, modelled on `test-fog-volume`: `-Ilibs`, built from the test object alone, kept out of `$(INSTALLDIR)`, with the binary added to `.gitignore`. Cover the spec's scenarios:
  - golden bytes for both files, built by hand;
  - versions 0 and 2 rejected;
  - each writer refusal, with no file left behind;
  - a truncated or extended file rejected with expected and actual sizes;
  - non-zero padding and missing NULs rejected;
  - round trips with varied values;
  - binary16 bit parity with `q3map2_extension_internal::FloatToHalf` over a sweep of values (the test links `q3map2_extension.o` for this check only; the header needs nothing from it);
  - an empty editor mapping file (no faces, no shaders) written as 40 bytes and read back;
  - an FNV-1a reference vector;
  - the corner-texel-centre check on a hand-built frame;
  - a failed write keeping the old file.

  Verify: `make test-sh-editor-map` passes.

## 2. `-bsp` writes the face-key file

- [x] 2.1 `q3map2.h` / `map.cpp`:
  - Add `int mapSideNum = -1` to `side_t`, plus the owning brush's entity and primitive numbers (both defaulting to −1) and the shader name as written on the face (with the `textures/` prefix, before any indexed or terrain substitution).
  - Set them in `ParseRawBrush` from a per-brush parse counter at the side append (`map.cpp:991`), never from `sides.size()`. Bevels and other appended sides keep −1.
  - Set `mapSideNum = −1` on the flipped fog copy of a side (`new side_t( side )` with `planenum ^ 1`, `surface.cpp:1422-1428`).

  Verify: a debug print over the benchmark shows parse-order numbers surviving `RemoveDuplicateBrushPlanes` and `AddBrushBevels` (removed in the same task).
- [x] 2.2 `surface.cpp` / `surface_meta.cpp`: add the per-triangle face-id vector to `mapDrawSurface_t`, as in design decision 3:
  - Fill it for Face surfaces after triangulation.
  - Append it per meta triangle in `AddMetaTriangleToSurface`'s non-test branch.
  - Permute it in `OptimizeTriangleSurface`.
  - Handle it in `ClearSurface`, `clearData`, `CloneSurface` (clones get none) and `TidyEntitySurfaces`.
  - Fog back sides (via 2.1's −1), `q3map_backShader` clones (`ds.backSide`; clones never inherit ids), patches, models, decals and `_skybox` copies carry none.

  Verify: the vector's length equals `numIndexes / 3` on every emitted surface (assert while developing).
- [x] 2.3 Collect each emitted surface's ids beside `SetSurfaceExtra` (`surface.cpp:3051`). In `EndBSPFile` (`writebsp.cpp:340`), first remove any earlier `maps/<name>.srfm` and `maps/<name>/<name>.shem`. Then build the face table and write `maps/<name>.srfm` atomically with the map hash, region flag and geometry hash. Each face record holds:
  - the key;
  - the written shader;
  - the plane in `.map` coordinates (q3map2's plane shifted back by the entity's origin-brush centre);
  - the model-to-map offset (that centre, 0 0 0 without an origin brush).

  A write failure warns and leaves no `.srfm`. `-onlyents` touches neither file. Verify: the town and benchmark compiles produce `.srfm` files that read back.
- [x] 2.4 Write a scratchpad check script (path recorded for the PR) for the spec's `-bsp` scenarios:
  - BSP byte-identity before and after on the town and benchmark, single-threaded with `-meta -keeplights` against a build of the base commit;
  - every key resolving into `town1.map` (shader, plane tolerance, triangles on the plane);
  - fixtures for the patch primitive number, a dropped duplicate face, a func_group entity number, a door with an origin brush and a door with an `origin` key and no origin brush (planes and offsets), a terrain face keeping its written shader, a region flag, and a meta merge across two abutting brushes;
  - the stale `.shem` removed by `-bsp`.

  Verify: all checks pass. Scripts: `/tmp/claude-1000/-home-davis-projects-netradiant-custom/522705be-4259-44ac-a479-57bd50f58c8a/scratchpad/checks/check_bsp.py` (with `fixtures.py`, `qcompile.py`, `edmap.py`). The benchmark's BSP differs from the base commit's only in a patch's control-vertex `lightmap[]` and normal, which `ParsePatch` never initialises (`patch.cpp:223-226`); the check compares with those masked.

## 3. `-light -shbake` writes the editor mapping file

- [x] 3.1 `light_sh.cpp`: add the `.shem` path to `ShRemoveStaleSideFile`. Add `ShWriteEditorMapping()`, called after `ShWriteSideFile` under the same `ShBakeKeepsSH()` gate (`light.cpp:1974-1976`). It reads `maps/<name>.srfm`, and checks the surface count, per-surface triangle counts and geometry hash against the loaded BSP. On a missing, unreadable or mismatched file it prints one warning and returns. Verify: the stale and missing scenarios warn and the compile succeeds.
- [x] 3.2 Implement the per-face resampling (design decisions 5–7):
  - Group triangles by face over every surface.
  - Skip unkeyed, vertex-lit and `_skybox` (`parentSurfaceNum >= 0`) triangles. Leave out a face that has a triangle in a nonplanar raw lightmap, and autosprite faces.
  - Pick the dominant raw lightmap by area.
  - Factor the forward projection out of `AddSurfaceToRawLightmap` (origin `lm.minmax.mins`, axes of `lm.axisNum` over `lm.actualSampleSize`); never use the stored `lm.origin`/`lm.vecs`.
  - Build the rows from it with the half-texel shift and the rectangle's corner. Compose them with p_y = p_map − offset + key (the `.srfm` offset and the entity's BSP `origin` key) so they take `.map` coordinates.
  - Self-check every triangle vertex against its stored `lightmap[0] / superSample`, and warn once on a mismatch over 1e-3 luxel.
  - Find the covered rectangle and border by square overlap.
  - Sample from the triangle's own `bspShLuxels`: exact on the frame's lattice, otherwise bilinear with the centre clamped into the triangle and the −1 taps dropped.
  - Dilate the border, sort faces by key, and write through `libs/sheditormap.h`.
  - Print the summary line, and make a writer failure warn.

  Verify: the town and benchmark write `.shem` files that read back.
- [x] 3.3 Update `help.cpp`'s `-shbake` text to name `maps/<name>.srfm` and `maps/<name>/<name>.shem`, and add both patterns to `.gitignore`. Verify: `q3map2 -help light` shows them and `git status` stays clean after a town compile.
- [x] 3.4 Write a scratchpad check script (path recorded for the PR) for the shbake delta's scenarios:
  - the town's `.shem` hashes equal the `.srfm`'s;
  - single-lightmap faces' mask-1 texels bit-identical to the `.shsf` page luxels;
  - no texel reading a neighbouring chart: each mask-1 texel equals the bilinear mix of its own lightmap's baked luxels recomputed by the script, within one binary16 step (2⁻¹⁰ relative);
  - border dilation;
  - a fixture with one long wall split about 70/30 across two lightmaps, whose frame coincides with the dominant lightmap's luxel centres;
  - the two door fixtures (origin brush; `origin` key with no origin brush), whose rows map the `.map` face centre into a mask-1 texel;
  - the summary count equal to the file's face count, with zero nonplanar faces on the town;
  - `-shnoindirect` leaving no `.shem`, and `-shnofull` giving a byte-identical `.shem`;
  - the stale `.srfm` (the town's in the benchmark) warning with the BSP and side file unchanged.

  Verify: all checks pass. Scripts: `/tmp/claude-1000/-home-davis-projects-netradiant-custom/522705be-4259-44ac-a479-57bd50f58c8a/scratchpad/checks/check_light.py` and `light_pair.sh` (lit BSP and side file identical to the base commit's on every lump). Stock q3map2 merges every surface of a planar brush face into one raw lightmap, so the 70/30 fixture is baked with the test switch `Q3MAP2_TEST_NO_LM_MERGE` (design decision 11, the shbake delta's "Raw-lightmap merge test switch"); the check also covers the summary arithmetic and a `func_group` with an `origin` key.

## 4. Stock check

- [x] 4.1 `tools/stockcheck/stockcheck.py`:
  - In `compile_map()`, delete stale `maps/<map>.srfm` and `maps/<map>/<map>.shem` before compiling.
  - Fail when the light stage leaves no `.shem`.
  - Keep `pack()`'s allowlist excluding both, and name them in its docstring and in `tools/stockcheck/README.md`'s list of files left out.

  Verify: the spec's "Stale editor mapping file ignored" scratch run fails for the missing file.
- [x] 4.2 Run `tools/stockcheck/stockcheck.py content/town town1` and `content/benchmark bench`. Verify: both pass, and their pk3s hold no `.srfm` or `.shem`.

## 5. Docs

- [x] 5.1 Gamepack README (`setup/data/gamepacks/pbr/README.md`): add an "Editor mapping" section beside the SH bake section, covering:
  - what each file holds and which stage writes it;
  - the key and how the editor's numbering matches it (contributing faces, no brushes in point entities);
  - the fingerprints and staleness;
  - exact copies versus resampled faces;
  - the faces left out;
  - the town's sizes and summary line.

  Verify: the section's numbers match a town compile.
- [x] 5.2 `CLAUDE.md`:
  - Add Track B task **B14** (this change, ticked when archived; needs B5 and B13).
  - Add Track A task **A15**: the editor loads the `.shem` into the lighting preview, copying sh-renderer's indirect formulation documented as the gamepack README's "Indirect light", and uses the SH grid for unmatched faces. It needs B14.
  - Mention both files under the packaging ground rule as never packed.

  Verify: the task list reads consistently.
- [x] 5.3 `docs/pbr-plan/pbr-plan.tex`: add B14 and A15 to the task sections, with the two files under §4.2's outputs. Verify: `latexmk -pdf` in `docs/pbr-plan/` builds without new warnings.

## Workflow follow-up

- Ask before pushing the branch or opening the PR to `DaviesX/netradiant-custom` (remote `fork`). Run `git clang-format` on changed lines and format new files whole first.
- Archive the change after review and merge, then sync its specs.
