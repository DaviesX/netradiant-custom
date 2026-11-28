# Design

## Context

See proposal.md (Why) for the measurements. The relevant mechanics, as the code stands:

- **Fan-out.** `OpenGLShader::addRenderable` (`radiant/renderstate.cpp:1555-1585`) pushes each lit face into its material's `RENDER_BUMP` bucket once per light in the face's light list. Entries therefore arrive face-major: f1·L1, f1·L2, …, f2·L1, …
- **Per-entry work.** `Renderables_flush` (`:3067-3141`) does the following for each entry:
  - calls `light.params()` to check for a Doom 3 light (`:3089`);
  - calls `setLightParams` (`:887-922`): `params()` again, an affine inverse, about 13 `glUniform*` calls;
  - calls `setShadowParams` (`:929-955`): `params()` a third time, a `std::map` lookup, up to 3 matrix multiplies and `glUniformMatrix4fv` uploads.
- **What a `params()` call costs.** `LightInstance::params` (`plugins/entity/light.cpp:2570-2576`) walks the target map for spot lights (`firstTargetPosition`), recomputes the direction, and rebuilds `RendererLightParams`, including two `cos()` calls.
- **One shared light program.** Every material's light pass goes through one program object, `g_pbrGLSL` (`:954`). `GLSLPBRMaterialProgram::enable` (`:1150-1155`) only sets the three material uniforms, so light uniforms survive bucket and program switches.
- **Inputs of `setLightParams`.** Its output depends only on:
  - the light's params and colour (constant within a frame);
  - `localToWorld`;
  - the viewer (constant within a render call);
  - the shadow assignment (fixed by `ShaderCache_updateShadows` before the scene is drawn);
  - `g_shadowCameraView` (likewise).
- **Spot atlas refit.** `ShaderCache_updateShadows` (`:2593-2625`) refits the spot atlas when `stale || ( moved && g_spotShadowOversubscribed )`. Any camera change counts as moved (`Shadow_cameraMoved`, `:2578`).
- **Existing stats.** The stats line comes from `Renderer_GetStats` (`:134-143`), with counters bumped by `count_prim`, `count_state` and `count_transform`. `Misc > Benchmark` exists but is compiled out (`radiant/mainframe.cpp:1168-1170`). `CamWnd::BenchMark` (`radiant/camwindow.cpp:2422`) only sets angles, which queues redraws, so its timing measures nothing.

## Goals / Non-Goals

**Goals:**
- Remove the per-draw light setup cost while keeping the image within half-float rounding.
- Stop camera rotation, and camera moves that don't change the nearest set, from re-rendering an oversubscribed spot atlas.
- Provide counters and a repeatable benchmark, so this change and the next ones are measured rather than estimated.

**Non-Goals:**
- Changing the shaders, the light model, shadow sampling or the cascade fit. Parity with sh-renderer stays untouched.
- Reducing the number of draws: no VBOs, batching, occlusion culling or tighter light lists.
- Caching the sun cascades, or caching per spot when only part of the scene changes. The shadow-caster buffer and dirty flags are a later change.

## Decisions

### D1. Sort each light bucket by a dense light index with a stable counting sort, at flush time

`Renderables_flush` reorders a bucket's entries before drawing when they carry a light. The key is a dense index per light. A stable counting sort is O(n) and keeps the collection order within a light; collection order is roughly instance order, so transforms stay grouped. Comparing the entries' transforms is unnecessary.

The index table is owned by `OpenGLShaderCache`: a vector of light pointers sorted by address. It has its own dirty flag, set in `attach( RendererLight& )` and `detach( RendererLight& )` and nowhere else. The table is rebuilt from `m_lights` (already a `std::set<RendererLight*>` ordered by address) at the start of `render` when the flag is set. It does not reuse `m_lightsChanged`: every light edit sets that flag, and `evaluateChanged` clears it lazily for the light lists (`:2043-2054`). Each entry is looked up by binary search; 93 lights take 7 comparisons.

A lookup miss should never happen, because every light in a face's list is attached. If it does, the entry is drawn after the sorted entries in its original order: correct, only uncached. Debug builds assert on a miss.

Only the PBR light program's buckets are sorted, recognised through the accessor of D3. The Doom 3 bump buckets (non-PBR games, the `:3093-3133` path) keep today's order, so no untested path changes.

Budget: sorting plus lookup at most 1.5 ms on the profiled `q3dm7_full` start view (about 120k entries). It is measured with the benchmark.

Alternatives considered:
- `std::sort` on (light, transform): O(n log n), estimated 5-8 ms for 120k entries, which eats much of the win.
- Building light-major buckets at collection time, with one vector per (material, light): it needs a per-bucket lookup for every insert, and it changes `OpenGLStateBucket` for every caller.
- Storing the index in the cached light lists: it touches the `LightList` interface (`include/irender.h`) and brush light lists. Kept as the fallback if the binary search shows up in the profile.

### D2. An upload cache in `GLSLPBRProgram`

The program remembers the (light pointer, `localToWorld` by value) of its last upload. `setLightParams` returns early when both match. Comparing the transform by value costs 16 floats, and it catches distinct `Matrix4` objects that hold the same identity.

The cache is reset:
- at the start of `OpenGLShaderCache::render` (the viewer can change between calls);
- on `create` and `destroy` of `g_pbrGLSL`;
- whenever anything else writes the light uniforms. Today nothing else does; a comment at the uniform declarations says so.

The shadow uniforms belong to the same upload and are cached with it.

Alternative considered: a dirty bit per uniform. More state, no benefit, since the uniforms change together whenever the light or the transform changes.

### D3. Read `params()` once per run

The flush keeps a pointer to the light of the current run and its `params()` result, and passes both to the program. The Doom 3 check at `:3089` and `setShadowParams` reuse them.

`GLProgram::setLightParams` (`include/iglrender.h:41`) keeps its signature. `GLProgram` gains two virtuals, both with defaults, so the other programs need no change:
- an overload that also takes `const RendererLightParams&`, which by default forwards to the three-argument version;
- `lightMajor()`, false by default, which says the program's passes may be drawn grouped by light.

`GLSLPBRMaterialProgram`'s light pass returns true and forwards the overload to `g_pbrGLSL`. The flush sorts only buckets whose program is light-major, and it always calls the overload with the run's params. (The first draft named a `pbrLightProgram()` accessor; a flag plus an overload does the same without exposing a radiant class in `include/`.)

Calling `params()` fewer times is safe. Its only side effect is refreshing the cached spot direction from the light's target. On a still frame neither the shadow update (which runs only on a refit) nor the light lists (which use `testAABB`) call it. But the flush keeps at least one call per light run, so every light whose passes are drawn has its direction refreshed in that frame, as today. Drawing a light entity also refreshes it (`plugins/entity/light.cpp:2450`).

### D4. Identity fast path

When `localToWorld` is the identity (exactly; checked once per upload), `setLightParams` skips the inverse and the point and direction transforms, and `setShadowParams` skips the `worldToShadow × localToWorld` multiplies. The light direction is still passed through `vector3_normalise` when non-zero, as the general path does (`:899-901`). The values uploaded are then bit-identical to the general path's, because multiplying by the identity is exact.

Under Q3 every brush, brush entities included, has the identity transform, so the general path is exercised only by `misc_model` surfaces.

### D5. Refit an oversubscribed spot atlas only when its winner set changes

`Shadow_generate` already ranks casting spot and area lights by distance to `camera.origin` (`SpotByDistance`, `:2451-2461`). The change:
- Ties are broken by light pointer, so the ranking is stable while the camera is still.
- The winners (the first 16) are stored as a sorted vector of pointers.
- The casting spot and area list is gathered by a helper shared by `Shadow_generate` and `ShaderCache_updateShadows`, so the two can't disagree.
- `ShaderCache_updateShadows` asks for a spot refit when `stale`, or when the atlas is oversubscribed and the winner set computed for the current camera origin differs from the stored one. The stored set is consulted only while `g_spotShadowOversubscribed` is set.
- Every spot refit replaces the stored set; when the atlas is not oversubscribed, it is cleared. A stale refit always replaces it, so a light deleted and re-created at the same address is never mistaken for an unchanged winner. Both events set `g_shadowLightsDirty`, which makes that frame's refit stale.

On `q3dm7_full`, the check on a moving frame calls `params()` once for each of the 93 lights while gathering the casting set. Sorting the 49 casting spots then calls it twice per comparison, a few hundred calls in all. A frame that does refit ranks again in `Shadow_generate`. That is well under 1% of the 120k calls the flush used to make, so it is negligible. Each light's assignment (tile and matrix) stays valid while it remains a winner, because the tiles don't depend on the camera. So a set that is unchanged except for order needs no refit.

Alternatives considered:
- Hysteresis at the 16th place. It is not needed for correctness, and it would weaken the spec's "nearest lights are shadowed" rule. Left out.
- Stable slots, re-rendering only newcomers. Deferred: the caster-buffer change makes re-rendering a tile cheap enough that slot reuse matters less.

### D6. Counters

Three new counters sit beside `g_count_prims`:
- light-pass draws, counted in the flush when an entry has a light;
- light uploads, counted in `setLightParams` past the early return;
- shadow regions, 3 per sun refit plus 1 per spot tile.

The shadow update runs before `Renderer_ResetStats` (`radiant/camwindow.cpp:2200` and `:2237`), so the shadow-region counter is not reset there. `ShaderCache_updateShadows` zeroes it at its own start, then counts the regions it renders. It therefore reads 0 when the maps are reused, and when the update doesn't run.

`Renderer_GetStats` appends `| lights: N | uploads: N | shadow: N` only when the frame drew in PBR lighting mode. That is signalled by a flag set by `render` and cleared in `Renderer_ResetStats`. The XY views also call `Renderer_GetStats` (`radiant/xywindow.cpp:1912`), and the clear keeps their line byte-identical to today's.

### D7. Benchmark

`CamWnd::BenchMark` is rewritten:
1. Remember the angles. Render one untimed settling frame at the current view, so stale shadows and lazy evaluation don't land in frame 0.
2. Render frame 0 at the current view, then 100 frames at yaw steps of 3.6° from it, keeping position, pitch and roll. For each frame:
   - set the angles directly, bypassing `Camera_setAngles`' deferred draw;
   - call `CamGLWidget::drawSynchronously()`. It makes the widget's context current, sets `m_drawRequired`, calls `paintGL` directly and then `glFinish`. `QOpenGLWidget::repaint()` returned without painting on the development machine, so it is not used.
   A frame's time runs from just before `paintGL` to after `glFinish`. It includes the MSAA resolve blit and the stats overlay, as a real frame does. It is measured with `Timer::elapsed_sec()`, because `elapsed_msec()` truncates to whole milliseconds (`libs/timer.h:37`). The draw counters are read after each frame.
3. Restore the angles through `Camera_setAngles`, which queues one normal redraw. Nothing needs discarding, because the sweep never queues a deferred draw.
4. Print the report specified in `camera-benchmark`. The median is the mean of the two middle frames of the 100.

The menu entry moves out of `#if 0`.

For agent-driven measurement, setting `NETRADIANT_CAMERA_BENCHMARK=1` together with the screenshot hook (`NETRADIANT_CAMERA_SCREENSHOT`, with `NETRADIANT_CAMERA_ORIGIN`/`NETRADIANT_CAMERA_ANGLES` for the view) runs the benchmark once from the event loop, after the screenshot is saved. Input injection doesn't reach the window under the GNOME Wayland session, and `gdb -p` can't attach because Yama `ptrace_scope` only allows tracing children. The menu entry is the interactive way to run it. The report goes to the console and `radiant.log`.

## Risks / Trade-offs

- **Reordering changes the HDR summation order, so images are not bit-identical.** → The spec allows 1 per 8-bit channel. Verified by capturing before/after views of `q3dm7_full`, the benchmark map and the town, and diffing them with a script.
- **A future writer of the light uniforms outside `setLightParams` would read stale cache state.** → The cache lives in `GLSLPBRProgram`, beside the only code that writes those uniforms, and a comment at the uniform locations says so. The reset at `render` start bounds any staleness to one frame.
- **The binary-search lookup costs more than estimated.** → The benchmark measures the flush. Fallback: store the index with the cached light lists (D1).
- **The winner-set check calls `params()` a few hundred times on every moving frame.** → That is negligible next to 120k, and the benchmark's frame times show it if not.
- **The benchmark measures one sweep from the current view, so results depend on where the camera starts.** → Measurement tasks record the camera position and angles with each result, in the Results section that apply adds at the end of this file. Views are set reproducibly with `NETRADIANT_CAMERA_ORIGIN` and `NETRADIANT_CAMERA_ANGLES` (`radiant/camwindow.cpp:1711-1722`).
- **The light-pointer tie-break differs between editor sessions.** → It is needed only for stability within a session. Equally distant spots are rare, and either choice satisfies the spec.

## Measurement plan

Baseline before the code changes and the result after, both with the rewritten benchmark, on `q3bench/maps/q3dm7_full.map` from its spawn view and from a recorded interior view. Recorded: mean and p95 ms, light-pass draws, uploads, shadow regions, with "Lighting shadows" on and off. Targets on the profiling machine:
- still frame (benchmark frame 0) at the spawn view ≤ 35 ms (68 ms before);
- sweep p95 over frames 1-100 ≤ 45 ms (75 ms before);
- shadow regions = 3 on each of frames 1-100 (the map's one `light_sun`; no spot refits), and 0 on frame 0.

Uploads are recorded, not gated. The cache hits only within a material's bucket, so uploads come to about the sum over materials of the lights in each material. The expected order is a few percent of light-pass draws, against 100% today.

## Results

Measured on the profiling machine (RTX 4060 Ti, NVIDIA 580.178.04, GL 4.6 compatibility, camera view 1126 × 650, MSAA 8) with the scratchpad suite. Each run launches the editor with an isolated HOME and "Show stats" off. The view is set with `NETRADIANT_CAMERA_SCREENSHOT`, `NETRADIANT_CAMERA_ORIGIN` and `NETRADIANT_CAMERA_ANGLES`, and the benchmark runs with `NETRADIANT_CAMERA_BENCHMARK=1` (see the D7 deviation below). Times in ms. Draws, light-pass draws and uploads are per frame; "sweep" is the mean over frames 1-100.

Views (origin; angles pitch yaw roll):
- dm7 spawn: `q3bench/maps/q3dm7_full.map`, startup view, origin 1392 -2210 24, angles 0 90 0
- dm7 interior: same map, origin 800 -352 -16, angles 0 225 0
- bench foliage: `benchmark/maps/bench.map`, origin 180 -40 56, angles 0 15 0 (tree and grass `misc_model`s, chain-link fence, lit brick)
- town1: `town/maps/town1.map`, startup view, origin 0 0 24, angles 0 0 0

Reference images for the parity diffs (task 1.4) were captured in the same runs, before any renderer change.

### Baseline (counters and benchmark only, renderer unchanged)

| Run | Shadows | Frame 0 | Sweep mean | Median | p95 | Max | Draws f0 / sweep | Light-pass f0 / sweep | Uploads f0 / sweep | Shadow regions f0 / sweep |
|---|---|---|---|---|---|---|---|---|---|---|
| dm7 spawn | on | 67.5 | 27.0 | 12.3 | 73.2 | 77.7 | 130671 / 39658 | 124211 / 37610 | 124211 / 37610 | 0 / 19 |
| dm7 spawn | off | 59.0 | 18.5 | 4.9 | 57.8 | 60.2 | 130671 / 39658 | 124211 / 37610 | 124211 / 37610 | 0 / 0 |
| dm7 interior | on | 13.7 | 25.4 | 22.2 | 47.2 | 50.7 | 26258 / 37968 | 24588 / 35924 | 24588 / 35924 | 0 / 19 |
| dm7 interior | off | 12.6 | 17.7 | 14.9 | 38.1 | 41.3 | 26258 / 37968 | 24588 / 35924 | 24588 / 35924 | 0 / 0 |
| bench foliage | on | 0.83 | 0.78 | 0.73 | 1.11 | 1.99 | 149 / 135 | 110 / 92 | 110 / 92 | 0 / 3 |
| town1 | on | 0.92 | 0.85 | 0.82 | 0.99 | 2.03 | 365 / 389 | 216 / 225 | 216 / 225 | 0 / 3 |

Every rotated frame re-renders 19 shadow regions on `q3dm7_full` (3 sun cascades plus 16 spot tiles), about 8 ms of the sweep mean. Draw counts repeat exactly between runs, across sessions as well.

### Deviation from D7 (since folded into D7)

The plan was to trigger the benchmark with `gdb -p` and to paint with `repaint()`. Neither works on this machine, so D7 now describes the environment hook and `CamGLWidget::drawSynchronously`. `drawSynchronously` has been run only on NVIDIA under Wayland.

### After (light-major passes, upload cache, winner-set spot refit)

| Run | Shadows | Frame 0 | Sweep mean | Median | p95 | Max | Draws f0 / sweep | Light-pass f0 / sweep | Uploads f0 / sweep | Shadow regions f0 / sweep |
|---|---|---|---|---|---|---|---|---|---|---|
| dm7 spawn | on | 29.5 | 11.9 | 7.7 | 31.3 | 34.9 | 130671 / 39658 | 124211 / 37610 | 5319 / 2003 | 0 / 3 |
| dm7 spawn | off | 27.0 | 9.0 | 3.2 | 25.8 | 28.6 | 130671 / 39658 | 124211 / 37610 | 5319 / 2003 | 0 / 0 |
| dm7 interior | on | 8.3 | 12.2 | 10.4 | 22.8 | 26.6 | 26258 / 37968 | 24588 / 35924 | 1971 / 2375 | 0 / 3 |
| dm7 interior | off | 6.1 | 8.4 | 7.2 | 17.4 | 19.3 | 26258 / 37968 | 24588 / 35924 | 1971 / 2375 | 0 / 0 |
| bench foliage | on | 0.80 | 0.76 | 0.69 | 1.07 | 1.95 | 149 / 135 | 110 / 92 | 63 / 51 | 0 / 3 |
| town1 | on | 0.83 | 0.83 | 0.81 | 0.96 | 1.89 | 365 / 389 | 216 / 225 | 65 / 44 | 0 / 3 |

Against the targets: frame 0 at the dm7 spawn view is 29.5 ms (target ≤ 35, was 67.5). The p95 over frames 1-100 is 31.3 ms (target ≤ 45, was 73.2). Shadow regions are exactly 3 on every frame 1-100: the mean is 3, and each moved frame refits the sun's 3. Uploads are 4.3% of light-pass draws at frame 0 and 5.3% over the sweep (recorded, not gated). Draw counts are unchanged: this change reorders draws, it does not remove them.

Steps, measured on the dm7 spawn view:
- Light-major passes and the upload cache alone (before the spot refit): frame 0 29.7 ms, sweep mean 15.4 ms, p95 35.2 ms.
- The winner-set refit then took the sweep mean from 15.4 to 11.9 ms.
- With `LIGHT_SORT_DEBUG 1`, the counting sort and lookups took 1.24-1.32 ms per frame for about 124k entries (budget 1.5 ms). No bucket came out ungrouped.

Translation check (task 3.1, a temporary local patch, reverted): the camera walked from the spawn origin along +y, 16 units a frame for 100 frames, with the yaw fixed. The spot atlas was re-rendered (19 regions) on the 18 frames where the nearest-16 set changed, and only the sun (3) on the other 83.

Editor checks by the user, 2026-11-28 (tasks 3.1 and 4.2, `q3dm7_full` in lighting mode): deleting a spot and undoing restores its shadows. A spot entering the nearest 16 starts casting. Dragging a brush through a spot's cone, editing a spot's `cone`, adding and deleting a `light_spot`, and toggling "Lighting shadows" all update on the next redraw, with no GL errors. All passed. Found during these checks, and not caused by this change: unchecking "Shadows" in the entity inspector doesn't stop a light from casting. The inspector deletes the key instead of writing `_shadows 0`, and an absent key means the default, which is to cast. Left to its own change.

### Image parity (task 2.4)

`imgdiff.py` (scratchpad) compares each reference image of task 1.4 with the same view after the change. It reports the maximum absolute 8-bit channel difference and the count of pixels differing by more than 1.

| View | Max difference | Pixels > 1 |
|---|---|---|
| bench foliage | 0 | 0 |
| dm7 interior, shadows off | 1 | 0 |
| dm7 interior, shadows on | 1 | 0 |
| dm7 spawn, shadows off | 1 | 0 |
| dm7 spawn, shadows on | 0 | 0 |
| town1 | 1 | 0 |

### Build and stock check (task 4.3)

- `git clang-format --force HEAD` was applied to the changed lines.
- The touched files build without warnings. The `-Wdelete-non-virtual-dtor` warning on `GLSLPBRMaterialProgram`, already present in HEAD, is gone because the class is now `final` (it has no subclasses).
- `tools/stockcheck/stockcheck.py` passes compile, opengl1 and opengl2 for `content/benchmark bench` and `content/town town1` (`stockcheck-out/20261128-113007`, `stockcheck-out/20261128-113036`).
- After the review fixes (true median, once-per-bucket assert): rebuilt without warnings, and the stock check passes again for both maps (`stockcheck-out/20261128-134444`, `stockcheck-out/20261128-134513`).
