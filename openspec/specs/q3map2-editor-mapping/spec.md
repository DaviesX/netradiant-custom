# q3map2-editor-mapping Specification

## Purpose
Two editor-only files written by q3map2: the face-key file from `-bsp`, which records each output triangle's source brush face in editor numbering, and the editor mapping file from `-light -shbake`, which gives the indirect bake's SH and sky visibility per editor brush face. The editor's lighting preview reads the second; neither enters a pk3 or `renderer_sh`.

## Requirements

### Requirement: Face key
A brush face SHALL be identified by three numbers counted from 0 in `.map` file order: the entity number (every entity, worldspawn first), the primitive number within that entity (brushes and patches alike, as the editor's Find Brush counts) and the face number (the face's position among the brush's faces as written). Keys SHALL NOT depend on sides q3map2 later removes, reorders or adds.

#### Scenario: Patch advances the primitive number
- **WHEN** worldspawn holds a brush, then a patch, then a brush
- **THEN** the second brush's faces have primitive number 2

#### Scenario: Removed duplicate face keeps later numbers
- **WHEN** a brush's third face (face number 2) repeats the plane of its first, so q3map2 drops it
- **THEN** no key with face number 2 exists for that brush, and its fourth face still has face number 3

#### Scenario: func_group keeps its entity number
- **WHEN** entity 3 is a `func_group` whose brushes q3map2 moves into worldspawn
- **THEN** the keys of those brushes' faces have entity number 3

#### Scenario: Bevels have no key
- **WHEN** q3map2 adds bevel sides to a brush
- **THEN** no triangle is keyed to a bevel side

### Requirement: Face record
Each keyed face SHALL carry its key; its shader name as written on the face in the `.map`, with the `textures/` prefix and before any indexed or terrain substitution; and its plane, q3map2's snapped unit normal n and distance d with n·p = d, in `.map` coordinates. In the face-key file it SHALL also carry the model-to-map offset: the translation from the BSP's model coordinates to `.map` coordinates, which is minus the sum of every shift `-bsp` applied to the face's brush: a brush entity's origin-brush centre (0 0 0 without an origin brush), since `-bsp` shifts its brushes by minus that centre, or minus a `func_group`'s `origin` key, since `-bsp` shifts its brushes by that key.

#### Scenario: Brush entity with an origin brush
- **WHEN** a `func_door` with an origin brush is compiled and one of its faces lies on the plane x = 512 in the `.map`
- **THEN** that face's record has normal (1, 0, 0) or (−1, 0, 0) and distance ±512 to match, not a plane shifted by the origin, and its offset is the origin brush's centre

#### Scenario: Brush entity with an origin key and no origin brush
- **WHEN** a `func_door` with an `origin` key of 64 0 0 and no origin brush is compiled and one of its faces lies on the plane x = 512 in the `.map`
- **THEN** that face's record has distance ±512 and offset 0 0 0

#### Scenario: func_group with an origin key
- **WHEN** a `func_group` with an `origin` key of 64 0 0 is compiled and one of its faces lies on the plane x = 512 in the `.map`
- **THEN** that face's record has distance ±512 and offset −64 0 0, and its triangles in the BSP lie on x = 576

#### Scenario: Terrain face keeps its written shader
- **WHEN** a face written with `textures/town/ground` is compiled under a `q3map_terrain` shader that substitutes an indexed shader
- **THEN** the face record names `textures/town/ground`

### Requirement: Fingerprints
Both files SHALL carry two 64-bit FNV-1a hashes: the map hash over the bytes of the source file q3map2 compiled, and the geometry hash over each BSP draw surface in order (u32 surface type, u32 vertex count, u32 index count, the vertices' xyz as float32, then the surface's u32 indexes), all little-endian. Bit 0 of the flags SHALL be set when the source was a region (`.reg`) file.

#### Scenario: Map hash matches the saved map
- **WHEN** the town is compiled and the FNV-1a 64 hash of `maps/town1.map` is computed independently
- **THEN** both files carry that hash and have flag bit 0 clear

#### Scenario: Region compile flagged
- **WHEN** a region of the benchmark is compiled from its `.reg` file
- **THEN** the face-key file has flag bit 0 set

### Requirement: Face-key file layout
The face-key file (`SRFM`, version 1) SHALL be little-endian, every section 4-byte aligned, and SHALL end exactly after its last section:
1. header, 48 bytes: magic `SRFM`, then u32 version, flags, surface count, triangle count, face count, shader count and string bytes, then u64 map hash and u64 geometry hash;
2. the string table: string-bytes bytes, a multiple of 4, holding shader-count NUL-terminated non-empty names, then zero bytes;
3. the face table, 44 bytes per face: u32 entity, primitive, face and shader index, then float32 nx, ny, nz and d, then float32 offset x, y, z;
4. one u32 triangle count per BSP draw surface, in surface order, summing to the triangle count;
5. one u32 face index per triangle, surfaces in order and triangle k of a surface at its indexes 3k…3k+2, with 0xFFFFFFFF for a triangle with no key.

#### Scenario: Golden bytes
- **WHEN** the writer is given a hand-built table of two surfaces, three triangles, two faces and one shader
- **THEN** its output equals a byte array built by hand from this layout

### Requirement: Editor mapping file layout
The editor mapping file (`SHEM`, version 1) SHALL be little-endian, every section 4-byte aligned, and SHALL end exactly after the last mask:
1. header, 40 bytes: magic `SHEM`, then u32 version, flags, shader count, face count and string bytes, then u64 map hash and u64 geometry hash;
2. the string table, as in the face-key file;
3. the face table, 76 bytes per face: u32 entity, primitive, face and shader index; float32 nx, ny, nz, d; float32 u row (ax, ay, az, aw) and v row (bx, by, bz, bw); u32 width and height; float32 texel size in map units;
4. per face in table order: nine coefficient planes (L0, L1m1, L10, L11, L2m2, L2m1, L20, L21, L22), each width × height texels of three binary16 values (R, G, B), then one visibility plane of width × height binary16 values; texels row by row, x fastest;
5. per face in table order: width × height u8 mask values.

#### Scenario: Golden bytes
- **WHEN** the writer is given a hand-built face of 2 × 1 texels with chosen values
- **THEN** its output equals a byte array built by hand from this layout

### Requirement: Face texel frame
A world point p on a face SHALL map to texel coordinates u = ax·px + ay·py + az·pz + aw and v likewise with the v row. Texel (i, j) SHALL cover [i, i+1) × [j, j+1), its centre at (i + 0.5, j + 0.5). The texel size SHALL equal the luxel size of the bake lightmap the frame was taken from.

#### Scenario: Corner texel centre
- **WHEN** a face record's rows are applied to the world point at the centre of the face's texel (0, 0)
- **THEN** the result is (0.5, 0.5) within 1e-3

### Requirement: Texel values and mask
Coefficients SHALL be the indirect bake's radiance SH in the side file's basis and units, and visibility its cosine-weighted sky visibility in [0, 1]. A mask value SHALL be 1 for a covered texel holding a value and 0 otherwise. A mask-0 texel next to a covered one (8-neighbourhood) SHALL hold the mean of its covered neighbours, and every other mask-0 texel zero.

#### Scenario: Border dilated
- **WHEN** a face's texture is read back
- **THEN** each mask-0 texel touching a mask-1 texel holds the mean of its mask-1 neighbours, and mask-0 texels touching none hold all zeros

### Requirement: Value encoding
Coefficients and visibility SHALL be binary16 with round-to-nearest-even, subnormals kept and finite values clamped to ±65504, exactly as the side file encodes luxels. Plane, rows and texel size SHALL be float32 stored as given.

#### Scenario: Same bits as the side file
- **WHEN** a float is encoded by the editor mapping writer and by the side-file writer
- **THEN** the two binary16 values are identical

### Requirement: Version rule
Each reader SHALL accept only its own magic and version 1 and reject every other version with a message naming it. Any change to a layout or to what its values mean SHALL take a new version.

#### Scenario: Other versions rejected
- **WHEN** a face-key or editor mapping file with version 0 or 2 is read
- **THEN** the reader returns no data and an error naming the version and saying only version 1 is supported

### Requirement: Writer refusals
Writers SHALL validate all input before writing and refuse, naming the field, value and index, with no file created: faces not in strictly ascending key order; a shader index out of range; an empty name or one holding NUL; a normal whose length differs from 1 by more than 1e-3; non-finite plane, row or texel-size values; a texture width or height of 0 or above 4096; non-finite coefficients; visibility outside [0, 1]; a mask value other than 0 or 1; a triangle face index out of range; per-surface counts not summing to the triangle count; a face no triangle references; and unknown flag bits.

#### Scenario: Unsorted faces refused
- **WHEN** the editor mapping writer is given two faces with keys (0, 5, 1) then (0, 2, 0)
- **THEN** it refuses with a message naming face index 1, and no file exists at the path

#### Scenario: Empty mapping accepted
- **WHEN** the editor mapping writer is given no faces and no shaders
- **THEN** it writes a 40-byte file that reads back with zero faces

### Requirement: Atomic write
Writers SHALL write to `<path>.tmp` and rename it over the path. On failure they SHALL remove the temporary file and leave any earlier file untouched.

#### Scenario: Failed write keeps the old file
- **WHEN** a write to an existing path fails partway
- **THEN** the old file is unchanged and no `.tmp` file remains

### Requirement: Readers reject malformed files
Readers SHALL check every size the header implies against the file length with overflow-safe arithmetic before allocating, and reject short or long files and anything the writer would refuse. They SHALL never abort, log or throw.

#### Scenario: Truncated file rejected
- **WHEN** a valid editor mapping file with its last byte removed is read
- **THEN** the reader returns no data and an error naming the expected and actual sizes

### Requirement: Self-contained module
Formats, readers, writers and the geometry hash SHALL live in the header-only `libs/sheditormap.h`, depending only on the standard library and `math/vector.h`, compiling under `-fno-exceptions -fno-rtti`, and usable by q3map2 and the editor alike.

#### Scenario: Module tests pass
- **WHEN** `make test-sh-editor-map` is run
- **THEN** it builds the test from the header, linking the side-file module only for the binary16 parity check, and every check passes, covering the golden bytes, refusals, reader checks and round trips of both files

### Requirement: Face-key file from -bsp
Every `-bsp` run that writes a BSP SHALL first remove an earlier `maps/<name>.srfm` and `maps/<name>/<name>.shem`, then write the face-key file to `maps/<name>.srfm` beside the `.srf`. A write failure SHALL warn and leave no `.srfm`. `-onlyents` SHALL leave both files untouched. The BSP SHALL be byte-identical to one written without this feature.

#### Scenario: BSP unchanged
- **WHEN** the town and the benchmark are compiled single-threaded with `-meta -keeplights` before and after this change
- **THEN** the BSPs are byte-identical, and `maps/town1.srfm` and `maps/bench.srfm` exist and read back

#### Scenario: Recompile removes the stale editor mapping file
- **WHEN** a map with a `.shem` from an earlier `-shbake` run is compiled again with `-bsp`
- **THEN** the `.shem` no longer exists

### Requirement: Which triangles are keyed
A triangle SHALL carry the key of the one brush face it came from, through face splitting, fog chopping, subdivision, meta merging and triangle reordering. Triangles from patches, models, decals, fog back sides and `_skybox` copies SHALL carry none.

#### Scenario: Every key resolves to its face
- **WHEN** the town is compiled and its face-key file is read
- **THEN** every keyed face names a face that exists in `town1.map` with the same shader and a plane within 1/8 unit and 1e-3 in normal, and every triangle of a keyed face lies on that face's plane within 1/8 unit

#### Scenario: Meta merge across brushes
- **WHEN** two coplanar abutting brushes with the same shader are compiled with `-meta` and their triangles merge into one draw surface
- **THEN** that surface's triangles carry the keys of both brushes' faces, each triangle lying within its own face's winding
