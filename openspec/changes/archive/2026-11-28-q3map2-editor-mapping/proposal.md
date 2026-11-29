# Proposal

## Why

The editor's lighting preview has no indirect light and no sky visibility. It adds an unshadowed sky term and a constant ambient, so interiors are overlit and the preview drifts from `renderer_sh`, which will read both from the `-shbake` side file (C4b, C6). The side file's luxels are addressed by the BSP's draw surfaces. The editor draws its own brush faces, and neither the BSP nor the side file records which brush face a draw surface came from. Matching them in the editor by geometry is fragile: meta merging, coplanar faces, faces split over several lightmaps, and pages without gutters. q3map2 knows each triangle's source face while it compiles, and it holds the luxels while it bakes. So q3map2 writes an editor-only file that gives the indirect SH and sky visibility per editor brush face, keyed by the editor's own numbering. The editor's side of the work then reduces to a lookup. This change is the q3map2 half. A follow-up editor change loads the file into the preview.

## What Changes

- `-bsp` records, for every output triangle that came from a brush face, the face's key in editor numbering: entity number, primitive number (patches included, as the editor's Find Brush counts) and face number (the face's position in the brush as written in the `.map`). It writes them, with each face's plane and shader and fingerprints of the `.map` and the BSP geometry, to a new binary file `maps/<name>.srfm` beside the `.srf`. It also removes an earlier run's editor mapping file. The BSP itself is unchanged.
- `-light -shbake`, when the indirect bake runs, writes the editor mapping file `maps/<name>/<name>.shem` beside the side file. For each brush face with lightmapped triangles, it holds the key, plane and shader, an affine map from world position to the face's texels, and a small texture of the indirect bake's L0–L2 RGB SH and sky visibility with a coverage mask, resampled from the bake's luxels. When the face lies in one lightmap, the texels are exact copies of the side file's luxels.
- Faces that can't be keyed or resampled are left out: patches, models, decals, vertex-lit and nonplanar-merged surfaces, autosprites and fog back sides. The editor lights them from the SH grid.
- A missing, old or mismatched `.srfm` makes `-light` warn and write no editor mapping file. It never stops the compile.
- Every `-shbake` run removes an earlier editor mapping file, as it does the side file. `-shnoindirect` writes none.
- A new header-only module `libs/sheditormap.h` defines both formats, with readers, writers and fingerprint functions shared by q3map2 and the editor. It is tested by `make test-sh-editor-map`.
- The stock check deletes stale `.srfm` and `.shem` files before compiling, fails when the light stage writes no editor mapping file, and never packs either file.
- Docs: the gamepack README, q3map2's `-shbake` help, `CLAUDE.md` (new tasks B14 for this change and A15 for the editor follow-up) and the plan.

## Capabilities

### New Capabilities

- `q3map2-editor-mapping`: the face-key file written by `-bsp` and the editor mapping file written by `-shbake`. Covers their contents, byte layouts, versions, value encoding, key definition, fingerprints, writer refusals, reader checks, and the self-contained shared module.

### Modified Capabilities

- `q3map2-shbake`: the indirect bake also writes the editor mapping file, and every `-shbake` run removes an earlier one.
- `stock-check`: stale editor-mapping outputs are deleted before compiling, the light stage must write the editor mapping file, and neither file is packed.

## Impact

- Code: `tools/quake3/q3map2/` (`map.cpp` side numbering, `surface_meta.cpp` and `surface.cpp` per-triangle face ids, `writebsp.cpp` for the `.srfm`, `light_sh.cpp` for the `.shem`, `help.cpp`), the new `libs/sheditormap.h` and `libs/sheditormap_test.cpp`, the `Makefile` test target, `tools/stockcheck/stockcheck.py`, and `.gitignore`. No sh-baker change and no new dependency.
- Output: two new files per compile, never packed. On the town, the `.shem` is about 3 MB and the `.srfm` about 20 KB. The BSP and the side file stay byte-identical to before.
- Downstream: a follow-up editor change (A15) reads the `.shem` through `libs/sheditormap.h` and uses it in the lighting preview. `renderer_sh` never reads either file.
