# Tasks

Measurements run the editor with a scratch HOME (a copy of `~/.netradiant`), never the real one, with game Q3, mod `q3bench` and map `q3dm7_full.map`. The benchmark can be triggered from the menu, or by setting `NETRADIANT_CAMERA_BENCHMARK=1` together with `NETRADIANT_CAMERA_SCREENSHOT` (design D7).

## 1. Counters and benchmark

- [x] 1.1 Add the light-pass draw, light-upload and shadow-region counters and the lighting-mode suffix of `Renderer_GetStats` (design D6). Verify: in textured mode the stats line is byte-identical to before; in lighting mode it shows `lights`/`uploads`/`shadow`, and `shadow: 0` on a still redraw.
- [x] 1.2 Rewrite `CamWnd::BenchMark` as a synchronous, `glFinish`-timed 101-frame sweep that restores the angles and prints the `camera-benchmark` report, and take `Misc > Benchmark` out of `#if 0` (design D7). Verify: running it twice in one session from the same view prints identical draw counts; pitch and roll are kept during the sweep; afterwards the camera shows its original view; frame times have sub-millisecond resolution.
- [x] 1.3 Record the baseline in a new `## Results` section at the end of `design.md`, using the benchmark at the `q3dm7_full` spawn view and at one interior view (position and angles written down), with "Lighting shadows" on and off. Verify: the section lists mean/p95/max ms, light-pass draws, uploads and shadow regions for all four runs.
- [x] 1.4 Capture reference lighting-mode images, before any renderer change, with `NETRADIANT_CAMERA_SCREENSHOT` and `NETRADIANT_CAMERA_ORIGIN`/`NETRADIANT_CAMERA_ANGLES` (`radiant/camwindow.cpp:1711`). Views: `q3dm7_full` (spawn and interior), the benchmark map at a view of its foliage `misc_model`s next to lit brushes (the transformed path), and `town1`. Keep them in the scratchpad for the parity diffs in 2.4. Verify: the images exist, and the environment values for each view are written in `## Results`.

## 2. Light-major light passes

- [x] 2.1 Add the dense light index table to `OpenGLShaderCache` with its own dirty flag set in light attach/detach, and the stable counting sort of PBR light-bucket entries in `Renderables_flush`, with misses drawn last and asserted in debug (design D1). Verify: a debug assertion build confirms each flushed light bucket is grouped by light; the benchmark's sort and lookup time is ≤ 1.5 ms at the spawn view (time the sort with `Timer` and print it once behind a debug define).
- [x] 2.2 Add the per-run `params()` read and the PBR overload of `setLightParams`, the (light, `localToWorld` by value) upload cache with its resets, and the identity fast path in `setLightParams`/`setShadowParams` (design D2–D4). Verify: the stats line shows uploads far below light-pass draws at the spawn view (recorded in `## Results`, not gated), and the image diff in 2.4 passes, including the foliage view.
- [x] 2.3 Document in the gamepack README's "Shading" section that light passes are drawn grouped by light and that the result equals face-by-face order within half-float rounding, and describe the new stats fields. Verify: the README renders and names the three fields as the stats line prints them.
- [x] 2.4 Diff the 1.4 references against the same views after 2.1–2.2 with a script (max absolute channel difference). Verify: no pixel differs by more than 1 in any channel; the script and the result go in `## Results`.

## 3. Spot atlas survives camera moves

- [x] 3.1 Break ties in `SpotByDistance` by light pointer, store the winner set, and make `ShaderCache_updateShadows` refit an oversubscribed spot atlas only when the winner set for the current camera origin changes (design D5). Verify: during the benchmark sweep on `q3dm7_full` the shadow counter reads 3 on each of frames 1-100 (the one `light_sun` only) and 0 on frame 0; deleting a spot and undoing restores the same shadows; moving the camera past a spot until it enters the nearest 16 makes that frame's count 3 + 16, and that spot now casts.
- [x] 3.2 Update the gamepack README's "Shadows" caching paragraph (around "Shadow maps persist between frames") to state the winner-set rule. Verify: the paragraph matches the modified `pbr-shadow-maps` requirement.

## 4. Integration

- [x] 4.1 Re-run the 1.3 measurements and add them to `## Results` beside the baseline. Verify: frame 0 at the spawn view ≤ 35 ms, p95 over frames 1-100 ≤ 45 ms, shadow regions 3 on each of frames 1-100; uploads recorded; any target missed is recorded with the profile line that explains it.
- [x] 4.2 Check editing in lighting mode on `q3dm7_full`: drag a brush through a spot's cone, edit a spot's `cone`, add and delete a `light_spot`, toggle "Lighting shadows". Verify: the shadows and lighting update on the next redraw in each case, with no GL errors in the console.
- [x] 4.3 Format the changed lines with `git clang-format` (repo `.clang-format`), build, and run the stock check (`tools/stockcheck/stockcheck.py`) on the benchmark and town maps. Verify: the build is warning-free in the touched files and the stock check passes.
