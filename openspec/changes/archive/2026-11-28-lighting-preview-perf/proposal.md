# Proposal

## Why

The camera's lighting mode drops to about 15 fps on large maps. q3bench's `q3dm7_full` (about 12k drawn faces, 93 lights, 49 of them shadow-casting spots) takes 68 ms on a still frame, and 75 ms at the 95th percentile while rotating, on an RTX 4060 Ti. The frame is CPU-bound: the main thread is busy 99.8% of the time and the GPU about 28%.

Profiling (2026-11-28) shows that most of that CPU time is redundant work, not drawing:

- `setLightParams` is 51% of the still frame. It uploads about 13 light uniforms and inverts a matrix for each face × light draw: 1.59M uniform calls per frame.
- `LightInstance::params` is 20%. It runs three times per draw.
- Re-rendering the 16 spot shadow tiles on every camera rotation is about 10% of a rotating frame. It happens because the map has more casting spots than tiles.

All of this depends only on the light, the camera and the shadow assignment, none of which changes between the draws of one frame.

## What Changes

- **Light-major light passes.** Each material's light-pass entries are drawn grouped by light, then by transform, instead of face by face.
- **Light uniforms per light, not per draw.** Uniforms are uploaded only when the (light, transform) pair changes. A light's parameters are read once per run of draws for that light.
- **Identity-transform fast path.** No matrix inverse for the identity transform, which worldspawn and `func_group` brushes all use.
- **Spot tiles survive camera moves.** When more casting spot or area lights exist than the atlas holds, the atlas is re-rendered only when the set of lights nearest the camera changes, not on every camera move. Rotating the camera never re-renders it.
- **Lighting statistics.** In lighting mode, "Show stats" also reports light-pass draws, light uploads and shadow tiles rendered in the frame.
- **Camera benchmark.** `Misc > Benchmark` (today compiled out with `#if 0`) becomes a reproducible measurement. It renders the camera synchronously through a fixed 360° yaw sweep and prints frame-time statistics and per-frame counts.

Not in this change: the static shadow-caster buffer, per-instance dirty flags, stable spot slots, brush VBOs, tighter light lists, occlusion queries and a multi-light shader. Each one is chosen or rejected after re-profiling with this change's counters.

## Capabilities

### New Capabilities

- `camera-benchmark`: the editor's camera benchmark command. It renders a fixed camera sweep and reports frame-time statistics and draw counts, so renderer performance can be measured the same way on any map.

### Modified Capabilities

- `pbr-shadow-maps`: "Shadow map caching and invalidation". When the atlas is oversubscribed, the spot atlas is regenerated when the set of lights nearest the camera changes, not on any camera move.
- `pbr-lighting-preview`:
  - Added: light passes give the same image whatever order they are drawn in, within half-float rounding.
  - Added: lighting statistics in the camera's stats line.

## Impact

- `radiant/renderstate.cpp`: `Renderables_flush`, `GLSLPBRProgram::setLightParams` and `setShadowParams`, the stats counters, and the `ShaderCache_updateShadows` refit test.
- `radiant/camwindow.cpp` and `radiant/mainframe.cpp`: the benchmark command and its menu entry.
- `include/iglrender.h`: on `GLProgram`, a virtual 4-argument `setLightParams` overload that takes the light's parameters (by default it forwards to the existing one) and a virtual `lightMajor()`, false by default. All modules are built together, so no plugin ABI concern.
- `radiant/xywindow.cpp`: unchanged, but it shares `Renderer_GetStats`, and its stats line must stay identical.
- No shader, file format, entity or game-pack changes.
  - The preview's light model and shadow sampling are unchanged, so parity with sh-baker and `renderer_sh` is unaffected.
  - The image changes only by the half-float rounding of a different additive order.
- Stock check: unaffected, since no q3map2 or content change. It is still run as the exit criterion.
