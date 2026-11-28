# Proposal

## Why

Unchecking "Shadows" on a `light_spot` or `light_sun` in the entity inspector doesn't stop the light from casting. The checkbox erases the key when unchecked (`radiant/entityinspector.cpp`, `BooleanAttribute::apply`). An erased key reads as its entity-class default (`KeyValue`'s empty value in `libs/entitylib.h`), and `_pbr_lights.ent` declares `_shadows` with `value="1"`. So the light goes back to casting. This breaks the existing `pbr-light-entities` scenario "Key edited". Typing `_shadows 0` by hand works.

## What Changes

- A boolean checkbox in the entity inspector writes `0` when unchecked, if its key's declared default is nonzero. Booleans whose default is 0 or undeclared behave as before: unchecking erases the key.
- Checking still writes `1`. The checkbox's display is unchanged: it already shows the declared default when the key is absent.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `pbr-light-entities`: "Shadow casting key" gains a scenario that pins the inspector checkbox to `_shadows 0`.

## Impact

- `radiant/entityinspector.cpp`: `BooleanAttribute::apply` and a new `SelectedEntity_getDefaultValueForKey`.
- Every game's boolean attributes with a nonzero declared default now write `0` when unchecked, instead of reverting to the default. That is the only way unchecking such a box can mean "off".
- No entity, renderer, file format or gamepack change. Stock check: unaffected, run as the exit criterion.
