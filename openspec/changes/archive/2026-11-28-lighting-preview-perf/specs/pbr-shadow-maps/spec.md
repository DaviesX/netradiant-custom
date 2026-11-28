# Spec Delta

## MODIFIED Requirements

### Requirement: Shadow map caching and invalidation
Shadow maps SHALL persist between frames and SHALL be regenerated only when their inputs change. The spot atlas SHALL be regenerated when the scene graph changes or any light changes. The sun cascades SHALL additionally be regenerated when the camera's position, orientation or viewport changes, because they are fitted to the camera frustum.

While more shadow-casting spot and area lights exist than the atlas holds, the spot atlas SHALL additionally be regenerated when the set of lights that would be assigned regions changes, which depends only on the camera's position. A camera change that leaves that set unchanged, including any pure rotation, SHALL NOT regenerate the spot atlas. Lights at equal distance from the camera SHALL be ranked in a fixed order, so the set does not change while the camera is still.

#### Scenario: Camera orbit with a static scene
- **WHEN** the camera orbits a scene with one spot light and nothing is edited
- **THEN** the spot's shadow map is generated once and only sampled on later frames

#### Scenario: Brush moved
- **WHEN** a brush is dragged in the 2D view
- **THEN** the camera's shadows update to match on the next redraw

#### Scenario: Light key edited
- **WHEN** a `light_spot`'s `cone` is changed in the entity inspector
- **THEN** its shadow map is regenerated with the new frustum

#### Scenario: Camera rotation with an oversubscribed atlas
- **WHEN** a map has more shadow-casting spot lights than the atlas holds and the camera rotates in place
- **THEN** the spot atlas is not regenerated, and only the sun cascades are refitted

#### Scenario: Camera moves past a spot light
- **WHEN** with an oversubscribed atlas the camera moves so that an unshadowed spot becomes nearer than a shadowed one
- **THEN** the spot atlas is regenerated on that frame, and the newly nearer spot casts shadows
