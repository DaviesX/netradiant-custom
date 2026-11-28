# Spec Delta

## ADDED Requirements

### Requirement: Light pass order does not change the image
The renderer MAY draw the additive light passes of a frame in any order. The tonemapped image SHALL equal the image produced by drawing them face by face, each face's lights in turn, within 1 in each 8-bit channel. The only permitted difference is the rounding of a different summation order in the HDR target.

#### Scenario: Reordered light passes
- **WHEN** a lighting-mode view of a map with overlapping point, spot, area and sun lights is captured before and after the light passes are reordered
- **THEN** no pixel differs by more than 1 in any channel

#### Scenario: Model with a transform
- **WHEN** a lit `misc_model` with a non-identity transform (rotated or scaled) and a worldspawn brush are lit by the same lights
- **THEN** both are lit as if each surface had its own light passes in face-by-face order, within 1 in each channel

### Requirement: Lighting statistics
When "Show stats" is on and the camera is in lighting draw mode with the PBR lighting preview active, the camera's stats line SHALL also report, for the frame shown, the number of light-pass draws, the number of times light parameters were uploaded, and the number of shadow regions rendered (sun cascades plus spot and area tiles; 0 when the shadow maps were reused). Outside lighting mode the stats line SHALL be unchanged.

#### Scenario: Still camera
- **WHEN** the camera redraws a lighting-mode view with nothing changed since the previous frame
- **THEN** the stats line reports 0 shadow regions rendered, along with the frame's light-pass draws and light uploads

#### Scenario: Textured mode
- **WHEN** "Show stats" is on in textured draw mode
- **THEN** the stats line shows only the existing fields
