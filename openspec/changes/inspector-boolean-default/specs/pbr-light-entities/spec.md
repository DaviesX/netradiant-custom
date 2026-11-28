# Spec Delta

## MODIFIED Requirements

### Requirement: Shadow casting key
A `light_spot` or `light_sun` entity SHALL read `_shadows` (boolean, default 1). When it is 0 the light SHALL be reported to the renderer as non-casting and SHALL generate no shadow map. A `light` entity SHALL ignore the key, because point lights do not cast shadows. A `light_area` entity SHALL ignore the key, because `_frustum` alone decides whether it casts. Unchecking the key's checkbox in the entity inspector SHALL set `_shadows` to `0`, not erase it, because an erased key reads as the default 1.

#### Scenario: Casting disabled
- **WHEN** a `light_spot` sets `_shadows 0`
- **THEN** it lights surfaces through occluders and no shadow map region is allocated for it

#### Scenario: Default casts
- **WHEN** a `light_sun` is placed with no `_shadows` key
- **THEN** it casts shadows

#### Scenario: Key edited
- **WHEN** `_shadows` is changed from 1 to 0 in the entity inspector
- **THEN** the camera redraws without that light's shadows

#### Scenario: Checkbox unchecked
- **WHEN** the "Shadows" checkbox of a `light_spot` with no `_shadows` key, shown checked, is unchecked in the entity inspector
- **THEN** the entity gets `_shadows 0`, the light stops casting, and undo restores the absent key and the shadows
