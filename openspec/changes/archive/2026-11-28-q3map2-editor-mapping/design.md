# Design

## Context

See proposal.md for the motivation. The current state (paths under `tools/quake3/q3map2/` unless stated):

- **Editor numbering already exists in q3map2.**
  - `brush_t::entityNum, brushNum` are commented "editor numbering" (`q3map2.h:762`). `brushNum` is the per-entity `mapPrimitiveNum`, which advances for brushes and patches alike (`map.cpp:1176-1177`, `patch.cpp:310-311`, `map.cpp:1586`).
  - The editor's Find Brush counts the same way: `BrushFindByIndexWalker` counts every primitive (`radiant/map.cpp:1941-1955`). q3map2's `xml_Select` feedback already relies on this (`radiant/feedback.cpp:83`).
  - func_group brushes keep the func_group's entity number (`map.cpp:1613-1615` before `MoveBrushesToWorld` at 1652-1656).
- **The side index is lost while the map is parsed.**
  - Sides are appended in file order (`map.cpp:991`).
  - `RemoveDuplicateBrushPlanes` erases degenerate and duplicate sides (`map.cpp:1126-1144`).
  - `AddBrushBevels` appends bevels and swaps axial sides into slots 0–5 (`map.cpp:597, 637-639, 732`).
  - `side_t` has no original index (`q3map2.h:723-745`).
- **Provenance through `-bsp`.**
  - Non-meta: one Face surface per side (`DrawSurfaceForSide`, `surface.cpp:671-672`). Fog chopping and subdivision rebuild through the same side (`fog.cpp:339, 348`, `surface.cpp:1031`). `FixTJunctions` only adds vertices.
  - Meta: each meta triangle carries one side, `src.side = ds.sideRefs.front()` (`surface_meta.cpp:308`). Merging mixes sides of the same plane and shader (`surface_meta.cpp:178-186, 1303-1310`). `sideRefs` cannot be read per triangle (duplicates at 1473 and 1422; nulls skipped).
  - Duplicate, flipped or degenerate meta triangles are dropped (`surface_meta.cpp:200-258`). `FixMetaTJunctions` is `#if 0`.
  - Final triangle order is fixed by `OptimizeTriangleSurface` (`surface.cpp:2187-2290`), the last change before `EmitDrawIndexes`. `SetSurfaceExtra` runs once per emitted surface (`surface.cpp:3051`), so surface index = BSP surface index.
- **`-light` sees only the BSP and the `.srf`.** It loads the `.map` only without `_keepLights` and then only for lights (`light.cpp:3332-3337`, `map.cpp:1171`). The town uses `-keeplights`.
- **Luxels in `-light -shbake`.**
  - Order: MapRawLightmap → ShBakeWorld → StoreSurfaceLightmaps → ShWriteSideFile → WriteBSPFileAfterLight (`light.cpp:1941-1979`).
  - After the store, each raw lightmap's `bspShLuxels` (w × h, −1 marker for unbaked) holds exactly what the page holds (`lightmaps_ydnar.cpp:2088-2107`). Everything is still alive at ShWriteSideFile.
  - Per vertex, `yDrawVerts[v].lightmap[0] = (dot(xyz − origin, vecs) + 0.5) × superSample`, an axial projection per raw lightmap (`lightmaps_ydnar.cpp:742-757`). The luxel centre of column x is at dot = x.
    - `origin` and `vecs` are locals of `AddSurfaceToRawLightmap` and are never stored: `origin = lm.minmax.mins` (`:696`), and `vecs` is the unit axis pair of `lm.axisNum` divided by `lm.actualSampleSize`.
    - The stored `lm.origin`/`lm.vecs` are the inverse map, from luxel to world. They are moved onto the plane (`:778-793`) and rescaled to super-luxel spacing (`:341-357`), so they must not be used as the forward projection.
  - `yDrawVerts` are the BSP's model-space positions plus the entity's BSP `origin` key (`SetEntityOrigins`, `light.cpp:705-722`).
    - That key is the `.map`'s `origin` key plus the origin brush's centre (`MergeOrigin`, `map.cpp:749`).
    - `-bsp` moves brushes by minus the origin brush's centre (`AdjustBrushesForOrigin`, `map.cpp:1653`), and moves a `func_group`'s brushes by its `origin` key as it merges them into worldspawn (`MoveBrushesToWorld`, `map.cpp:1264`).
    - So a `.map` point p_map is at p_map − offset + key in `yDrawVerts`, where offset is minus the sum of `-bsp`'s shifts of the brush, which comes to the origin brush's centre (0 without one) for a brush entity and to minus the `origin` key for a `func_group`, and key is the sum of the BSP `origin` keys of the entities naming the surface's model (one entity, or a parent and its `_clone`/`_ins` copies, as `SetEntityOrigins` adds them; 0 for worldspawn).
  - Pages have no gutter: another raw lightmap may sit in this one's unused texels (`lightmaps_ydnar.cpp:1711-1745`).
  - Planar raw lightmaps start at unsnapped mins (`lightmaps_ydnar.cpp:696`), so lattices of different raw lightmaps don't align. Nonplanar raw lightmaps (`lm.plane == nullptr`) can hold a neighbouring plane's value per luxel (`light_ydnar.cpp:700-712`).
- **Conventions.** The side-file module (`q3map2_extension.{h,cpp}`): a normative format comment, a magic plus version, a binary16 codec, validate-then-write to `.tmp` and rename, `std::optional` readers that never abort, and `make test-q3map2-extension` with golden bytes. Header-only `libs/skylight.h` and `libs/fogvolume.h` are shared by q3map2 and the editor, each with its own `make test-…` target.

## Goals / Non-Goals

**Goals:**
- Give the editor per-face indirect SH and sky visibility it can use with a lookup and a second texture coordinate, with no geometric matching.
- Exact data where the bake is exact: a face in one bake lightmap gets the side file's luxels bit for bit.
- Never affect the shipped outputs. The BSP and side file stay byte-identical, and failures in this path only warn.

**Non-Goals:**
- The editor half: loading, validating against the live scene, drawing, and the grid fallback. That is a follow-up change (A15).
- Patches, models, decals, terrain/indexed faces and nonplanar merges. The editor lights those from the SH grid.
- Direct light, the full bake, or anything `renderer_sh` reads.
- Keys that survive edits. A key is valid for the `.map` exactly as compiled. The fingerprints and per-face plane and shader let the editor tell stale entries apart.

## Decisions

1. **Two files, with `-bsp` passing provenance to `-light`.**
   - `-bsp` alone knows a triangle's source face; `-light` alone knows its luxels. So `-bsp` writes `maps/<name>.srfm` and `-light -shbake` reads it and writes `maps/<name>/<name>.shem`.
   - Alternatives considered:
     - Extending the `.srf`. It is text, one block per surface, while the data is per triangle. A missing `.srf` is also a hard error in `-light` (`surface_extra.cpp:222-223`), and this data must never be fatal.
     - Putting the keys in the BSP (an extra lump, or vertex fields). That changes what ships, and stock engines read the BSP.
     - Making `-light` load the `.map` and re-derive provenance. That repeats `-bsp`'s whole surface pipeline.

2. **The key is (entity, primitive, face) in `.map` file order, with a new parse-order side number.**
   - Add `int mapSideNum = -1` to `side_t`, set from a per-brush parse counter where `ParseRawBrush` appends a side (`map.cpp:991`). Erasing and swapping sides keep the field, and bevels keep −1.
   - The default must be explicit: `emplace_back()` value-initialises, and 0 is a valid face.
   - Entity and primitive come from `brush_t::entityNum`/`brushNum`. A side has no back-pointer to its brush, so the parse also stores the brush's entity and primitive numbers on each side. A merged meta surface's `mapBrush` is only the seed's brush.
   - The parse also keeps the shader name as written on the face, with the `textures/` prefix, before `GetIndexedShader` or any other substitution. That name is what the editor compares with the face's shader.
   - On the editor's side, the face number is the index among contributing faces. The editor writes only contributing faces (`radiant/brushtokens.h:576-578`), so after a save it equals the file order. That is the follow-up's concern.
   - Alternatives considered: a geometric key (plane plus a point). It is ambiguous for coplanar faces of overlapping brushes, and it is what this change exists to avoid.

3. **A per-triangle face-id vector carried to emit time.**
   - `mapDrawSurface_t` gains a vector parallel to its triangles.
   - Face surfaces fill it with their one side's id after `StripFaceSurface`/`MaxAreaFaceSurface`, all equal.
   - Meta surfaces append `tri.side`'s id where `AddMetaTriangleToSurface` appends the triangle's indexes (the non-test branch, `surface_meta.cpp:1415-1418`).
   - `OptimizeTriangleSurface` permutes it with the same `best/3` mapping it applies to the triples.
   - `ClearSurface`, `clearData`, `CloneSurface` (clones get none) and `TidyEntitySurfaces` handle it.
   - At `SetSurfaceExtra` time the surface's ids are appended to a global list in BSP surface order.
   - Fog back sides: the flipped heap copy of a side made for fog volumes (`new side_t( side )` with `planenum ^ 1`, `surface.cpp:1422-1428`) gets `mapSideNum = −1` at the copy, so its triangles carry no key. `q3map_backShader` clones (`ds.backSide`, `surface.cpp:110-113`) carry none because clones never inherit ids.
   - Triangle order is never changed for this, so the BSP stays byte-identical.

4. **Fingerprints: FNV-1a 64 over the source file and over the draw-surface geometry.**
   - The map hash covers the bytes q3map2 read, `.map` or `.reg`, with a region flag. The editor can then hash the saved map and know whether every key is exact.
   - The geometry hash covers surface types, counts, vertex positions and indexes. That is what `-bsp` emits and `-light` leaves untouched, so `-light` can tell that the `.srfm` belongs to the BSP it loaded.
   - FNV-1a is a few lines and needs no dependency. Collisions don't matter here, since this is a staleness check, not security.
   - Alternatives considered: file modification times. They are fragile across copies and checkouts, and the stock check's temp copies.

5. **Per-face textures resampled in q3map2, not a map into the side file's pages.**
   - A face spread over several raw lightmaps or pages would otherwise need several clip regions in the editor. Pages have no gutter, so the editor's bilinear filter would read neighbouring charts at edges.
   - q3map2 reads `lm->bspShLuxels` directly, with exact clamping and the unbaked marker visible. Pages have that marker already turned into 0.
   - The frame is the dominant raw lightmap's lattice, so single-lightmap faces are exact copies and multi-lightmap faces are resampled once.
   - The rows are rebuilt from the forward projection, not the stored inverse:
     - u = dot(p_y − `lm.minmax.mins`, e_s) / `actualSampleSize` − x0, and v likewise with e_t and y0.
     - e_s and e_t are the unit axes `AddSurfaceToRawLightmap` picks for `lm.axisNum`, and (x0, y0) is the face rectangle's lower corner in luxels.
     - The centre of luxel x sits at dot = x, so texel i's centre (i + 0.5) is luxel x0 + i, and the rows carry that half-texel shift.
     - On the face plane, an axial projection is affine in world coordinates.
   - The implementation factors the projection out of `AddSurfaceToRawLightmap`, so the two can never disagree. A self-check compares the rows' result at every triangle vertex with that vertex's stored `lightmap[0] / superSample`.
   - The cost is about 3 MB on the town, never packed, against a 3.4 MB side file.
   - Alternatives considered:
     - Per-face page rectangles in the `.shsf`. These are inexact at chart borders and need editor clipping.
     - Super-luxel resolution. That data is overwritten in place by the downsample (`lightmaps_ydnar.cpp:2508`), and it would not match what `renderer_sh` samples.

6. **Everything in `.map` coordinates.**
   - The editor draws brush-entity faces where the `.map` puts them. So the plane and the rows both take `.map` coordinates, and so does the validation the follow-up does.
   - `-bsp` accumulates minus every shift it applies to a brush on each side (`side_t::mapOffset -= offset` in `AdjustBrushesForOrigin`) and writes that into each `.srfm` face record as the offset. `-light` reads the BSP `origin` key.
   - It substitutes p_y = p_map − offset + key into the rows above, which folds into the rows' fourth column.
   - Alternatives considered: rows in BSP or game coordinates, with the editor converting. That would push the origin-brush and `origin`-key arithmetic into the editor, which is exactly what this change exists to avoid.

7. **Coverage by square overlap, with a one-texel dilated border.**
   - Conservative coverage keeps edge texels that q3map2 itself mapped. The border, mean-filled with mask 0, lets the editor filter bilinearly without darkening edges, while the mask still says where data is real.
   - Hidden parts of a face (outside `visibleHull`, culled sides) have no triangles, so they get mask 0 and the editor uses the grid there.

8. **One header-only module for both formats.**
   - `libs/sheditormap.h` holds both layouts, readers, writers, the binary16 codec and the FNV-1a and geometry-hash helpers.
   - The codec is a copy of the side file's. Its test links `q3map2_extension.o` only to check the two copies are bit-identical; the header itself needs nothing beyond std and `math/vector.h`. The geometry hash takes plain spans, so neither q3map2's nor the editor's BSP structs leak in.
   - q3map2 already builds with `-Ilibs`. The editor includes it through a thin TU, as it does `skylight.h`.
   - Alternatives considered: extending `q3map2_extension.{h,cpp}`. The editor does not link it, and the side file must stay a format `renderer_sh` can re-implement without this editor-only data.

9. **Failures warn, never stop.**
   - Writer failures and a missing or mismatched `.srfm` print one warning, and the compile carries on. This is editor convenience data.
   - The stock check still requires the `.shem`, so regressions in the path show up in CI-like runs.
   - A `.shem` with zero faces is valid: a map with no lightmapped brush faces gets an empty file, not a missing one, so "missing" always means the path failed.

10. **Which run removes which file.**
    - `-bsp` deletes the old `.srfm` and `.shem` before writing the new `.srfm` atomically. A failed write therefore leaves no `.srfm` that names the new BSP, never an old one that would pass the counts check by chance.
    - The `.shem` must go at `-bsp` because its keys and geometry hash describe the old BSP.
    - The `.shsf` stays as today, removed only by `-shbake`. Its consumer, C4b, checks its pages against the BSP lightmap pages and falls back when they differ. Changing that is outside this change.

11. **Tests.**
   - `make test-sh-editor-map` covers golden bytes for both formats, every refusal, the reader checks, round trips and codec parity with the side file.
   - Bake behaviour is covered by scratchpad scripts named in the PR, as for B12 and B13:
     - BSP byte-identity before and after the change;
     - every key resolving into `town1.map` (a small `.map` parser);
     - exact-copy faces bit-identical to `.shsf` page texels;
     - fixtures for the meta merge, a face split about 70/30 across two lightmaps (baked with the test switch below), a door with an origin brush, a door with an `origin` key and no origin brush, a `func_group` with an `origin` key, and a terrain face;
     - the neighbouring-chart check, to one binary16 step (2⁻¹⁰ relative);
     - the stale and missing `.srfm` cases.
   - Stock q3map2 never puts one planar brush face in two raw lightmaps: `SetupSurfaceLightmaps` merges every surface with the same plane, entity and shader attributes whose bounds touch (`lightmaps_ydnar.cpp:1141-1165`), and raises the sample size when the merged lightmap outgrows the page instead of refusing the merge. The resampling path for such faces is kept for robustness (plane-epsilon misses, future merge rules), and is tested through a test-only switch: with the environment variable `Q3MAP2_TEST_NO_LM_MERGE` set, `AddSurfaceToRawLightmap` refuses every merge, so each draw surface gets its own raw lightmap with an unaligned lattice. It prints a warning, is not listed in `-help`, and is never used for a real compile, since it gives seams between surfaces of one plane.

## Risks / Trade-offs

- **[Keys go stale after edits]** Adding or deleting primitives or entities, CSG and similar edits renumber faces. → The map hash tells the editor whether keys are exact; otherwise it validates plane and shader per face and falls back to the grid. Identical swapped brushes would pass validation with the wrong data, which is rare and corrected by the next compile.
- **[Editor state the writer drops]** An empty group entity without an origin, and brushes with no contributing faces, shift live indices until the map is reloaded (`plugins/mapq3/write.cpp:101-105`, `radiant/brushtokens.h:555-557`). Brushes inside point entities are numbered by q3map2 but discarded by the editor (`plugins/mapq3/parse.cpp:180-187`). → All of these are editor-side concerns, documented for A15. Generated maps such as `gen_town.py`'s output must keep brushes out of point entities.
- **[Seams on multi-lightmap faces]** Lattices of different raw lightmaps don't align, so resampled parts blur slightly and a seam can show at the join. → Accepted. The summary line counts exact copies, so the effect is measurable on the town.
- **[Plane snapping merges editor faces]** `FindFloatPlane` can collapse two editor faces to one planenum, and the later face is then dropped. → That face simply has no entry, because keys use `mapSideNum`, not positions.
- **[Old `-bsp` outputs]** A BSP compiled before this change has no `.srfm`. → `-light` warns and writes no `.shem`. Recompiling with `-bsp` fixes it.
- **[Region compiles]** They overwrite the same outputs with region numbering. → They are flagged in both files, and the editor refuses flagged files.
- **[Plain `-light` after `-shbake`]** It leaves an earlier `.shem`, as it leaves the `.shsf`. The keys still match the BSP, but the lighting may be stale. → Accepted. The next `-shbake` replaces it.

## Migration Plan

Merge, rebuild q3map2 with `SH_BAKER=1`, and recompile maps with `-bsp` and `-light -shbake` to get both files. Nothing reads the files until A15 lands. A rollback reverts the commit; leftover `.srfm` and `.shem` files are inert and ignored by every tool.
