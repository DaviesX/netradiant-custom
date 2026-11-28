# Tasks

## 1. Inspector boolean default

- [x] 1.1 In `BooleanAttribute::apply`, write `0` when unchecked if the key's entity-class default (new `SelectedEntity_getDefaultValueForKey`, reading `g_selectedDefaultKeyValues`) is nonzero; otherwise keep erasing the key. Verify: the build is warning-free in `radiant/entityinspector.cpp`.
- [ ] 1.2 Check in the editor (scratch HOME, `q3dm7_full`, lighting mode): uncheck "Shadows" on a `light_spot` with no `_shadows` key. Verify: the key list shows `_shadows 0`, the box stays unchecked, the light stops casting on the next redraw, and undo restores the absent key and the shadows; checking the box again writes `_shadows 1`; unchecking `_proxy` (default 0) still erases it.
- [x] 1.3 Format the changed lines with `git clang-format`, build, and run the stock check on the benchmark and town maps. Verify: the stock check passes.
