# M856 - MoonRay Volume Compression Knob

Expose MoonRay's `deep_vol_compression_res` scene variable (scene_rdl2 `SceneVariables.cc:640`, Int, default 10, "Volume opacity compression resolution. Lower values gives higher compression.") as a knob in the MoonRay settings' deep group (`Engine/Nodes/Scene/MoonRaySettings.cpp` ~203-209, beside Deep Z Tolerance). F24 - Deep Rendering added Cycles' Volume Compression (0-10, default 4, higher merges more) but left MoonRay's own control unmapped because its metric differs (user, 2026-12-09: yes, its own knob). Lands on main; F24 has landed.

## Scope

**In:**
- A `volumeCompressionRes` knob (label "Volume Compression Res") sent as `moonray:sceneVariable:deep_vol_compression_res` through the existing `sceneVariable` helper, default 10 (MoonRay's own), range read from how MoonRay uses it (the implementer checks the openmoonray deep volume code).
- Tooltip that says lower merges more and that it changes deep output only, in the deep group's style.
- `docs/USDRender.md` MoonRay deep settings entry.
- A test that a deep MoonRay render of a fog volume gives fewer deep samples at a low setting than at a high one.

**Out:**
- Mapping Cycles' Volume Compression onto it, or one shared knob for both renderers.
- Any MoonRay fork change.

**Edge cases:**
- The setting must reach MoonRay on an edit without a stale render (the deep group's other scene variables already do; follow them).
- Flat output is unchanged by the knob.

## Phase 856.1: Knob and test

- [ ] M856.P1.T1 — Add the knob, docs and test
  - files: `Engine/Nodes/Scene/MoonRaySettings.cpp`, `docs/USDRender.md`, the MoonRay deep test file that already renders `veil-back-lit.usda` or a fog volume (find it under `Tests/`)
  - approach: add `sceneVariable("deep_vol_compression_res", "volumeCompressionRes", ..., VtValue(10), lo, hi)` to the deep group after Deep Z Tolerance, confirming the helper sends ints correctly (check an existing int scene variable). Pick the range from MoonRay's use of the value. Test: render the same fog deep at a low and a high value and assert the low one has fewer total deep samples, with the flat alpha within the existing tolerance.
  - verify: the new test passes in the remote gate and fails if the knob's key is misspelled (check by reading the test's sample count source, not by a second gate).
  - size: M

**Verification gate:** full ctest in the remote release gate.
