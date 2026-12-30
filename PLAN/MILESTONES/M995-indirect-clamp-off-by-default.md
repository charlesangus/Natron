# M995 - Indirect Clamp Off By Default

Cycles stops clamping indirect light by default, so interiors lit through windows keep their light, and the equivalent MoonRay clamp is measured. From natron-executor-5's inbox entry of 2026-12-21, found in M367 - USD Camera Exposure: the Lobby scene (CamLobbyWide, exposure -10) has a mean of 0.0113 in Cycles against 1.66 with the clamp off. `cyclesSampleClampIndirect` defaults to 10 (`Engine/Nodes/Scene/CyclesSettings.cpp:175`), in scene units before exposure, while the Lobby's dome is 12,000. Since M650 - Delegate Preview Surface Refraction, clear glass refracts, so light through a window counts as a bounce and is clamped; with the glass set not to refract the light still comes back with the clamp on (proved by renders, evidence in `.local/tmp/m367-lobby-cause` on natron-executor-5's host). MoonRay has a clamp of the same kind (default 10 from depth 1, `SceneVariables.cc:562` in the fork's moonray source) and Natron has no knob for it; Natron Utility has none.

## Scope

**In:**
- `cyclesSampleClampIndirect` default 0 (off), with its tooltip rewritten to say so, and a test of the default.
- A test: a bright dome seen through refracting glass keeps its brightness in Cycles (a pixel well above 10).
- Measuring MoonRay's clamp: which scene variables it is (value and depth), what its default does to the same scene, and what a knob would look like. A checkpoint task reports the measurement to the user, who decides whether to add a knob.

**Out:**
- Measuring the clamp after exposure: rejected, because every exposure edit would restart the render.
- Any change to `cyclesSampleClampDirect` (already 0).
- A MoonRay knob, until the user decides from the measurement (a follow-up task is added then).

**Edge cases:**
- Fireflies: artists can still turn the clamp on; the tooltip says what it costs and suggests values.
- `Tests/gui/m253_render_settings_layout.py` and the settings-layout tests list the knob by name only; the default change must not move them.

**Assumptions:**
- Confirmed in code (main 93424c738d): default 10 at CyclesSettings.cpp:175; the knob is listed in `Tests/Scene/USDRenderCycles_Test.cpp` ~1683 and ~1767; `Engine/Nodes/Scene/MoonRaySettings.cpp` has no clamp setting. Unverified: the MoonRay variable names (the fork's `SceneVariables.cc` is not in this checkout; `tools/moonray-deep/mr_probe.cpp` takes `sceneVariables` by name).

## Decisions

- 2026-12-21 (user) — The indirect clamp is off by default. Set `cyclesSampleClampIndirect` to 0, with the tooltip and a test; artists can still turn it on against fireflies. Measuring the clamp after exposure was rejected, because every exposure edit would restart the render.

- 2026-12-29 (natron-executor-7) — P1 committed as `3e4c124f81`. The setting also gets `engineDefault = true`: a curated default only becomes the knob default when the delegate doesn't declare the key (`RenderSettingsKnobs.cpp` ~1486), so 0 alone might not take effect.

## Phase 995.1: Cycles default

- [x] M995.P1.T1 — Failing test: a bright dome through refracting glass is clamped
  - files: `Tests/Scene/USDRenderPreviewRefraction_Test.cpp` (the `USDRenderCyclesPreviewRefractionTest` fixture, ~494) or `Tests/Scene/USDRenderCyclesSettings_Test.cpp`
  - approach: build the refraction scene with a dome light at intensity 12000 and a diffuse card behind clear glass; render with `CyclesTestUtils::fixedSampling(16)` and the default settings. Assert a pixel behind the glass reads above 100 (the clamped render reads about 10), and a second render with `cyclesSampleClampIndirect` set to 10 reads at most 10-12 so the knob still limits. Also assert the knob's default is 0.
  - verify: the first and the default assertions fail on main, the third passes.
  - size: M
- [x] M995.P1.T2 — Default the indirect clamp to 0
  - files: `Engine/Nodes/Scene/CyclesSettings.cpp` (~175), `Engine/Nodes/Scene/docs/` page that lists Cycles defaults if any (grep `sampleClampIndirect`), `Tests/Scene/USDRenderCycles_Test.cpp` if a test pins the old default
  - approach: `VtValue(0.f)`; tooltip: "Limits the brightness of indirect samples. Lower values remove fireflies but lose energy, and a dome much brighter than the limit loses most of its light through windows and glass; leave it at 0, which turns it off, unless indirect light causes fireflies, then start around 10." Knob label stays "Sample Clamp Indirect".
  - verify: T1 passes; `USDRenderCyclesSettingsTest` and the layout tests stay green.
  - size: M

## Phase 995.2: MoonRay clamp

- [x] M995.P2.T1 — Checkpoint: measure MoonRay's clamp and report to the user
  - files: `tools/moonray-deep/mr_probe.cpp` and `tools/moonray-deep/fog-probe.sh` (read; extend only if a scene variable cannot be passed), no product change
  - approach: read the fork's `SceneVariables.cc` around :562 for the clamp variable names, default and depth. In natron-dev render the T1 scene (dome 12000 behind refracting glass) through the probe with the default and with the clamp variables raised to 0 or a very large value; record the pixel and the whole-frame mean. Report the names, the default, the measured effect and a proposed knob (label, default, tooltip) to the user and wait for the decision. If the user says add it, append a task for `MoonRaySettings.cpp` (settings use `moonray:sceneVariable:<name>`, ~47) with a test; if not, record that in Decisions.
  - verify: the report to the user with the measured numbers.
  - size: M

- [x] M995.P2.T2 — MoonRay Sample Clamping Value knob at MoonRay's default
  - files: `Engine/Nodes/Scene/MoonRaySettings.cpp` (settings use `moonray:sceneVariable:<name>`, ~47), the MoonRay settings test that lists knobs (grep `MoonRaySettings` in `Tests/Scene/`), `Tests/gui/m253_render_settings_layout.py` only if it pins the MoonRay knob list
  - approach: expose `sample_clamping_value` as "Sample Clamping Value" (`sampleClampingValue`), default 10 (MoonRay's own; user 2026-12-29), range 0 to 1000 in the same group as the other sampling settings. Tooltip: "Limits how bright any one indirect light sample can be, after the first diffuse bounce. Lower values remove fireflies but lose energy; 0 turns the limit off." Follow how neighbouring settings declare a default equal to MoonRay's own. Leave `sample_clamping_depth` unexposed unless the neighbouring settings expose depth knobs of the same kind.
  - verify: a test that the knob exists with default 10 and that setting it to 0 writes `sample_clamping_value = 0` to the scene variables; layout tests stay green.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests`, PR CI green. User UAT of the Lobby (`.local/World_Lobby.usd`, CamLobbyWide) in Cycles: window pixels read 10 to 12 after exposure (Xvfb screenshot to the user). Not applicable: GUI bench.
- 2026-12-29 (natron-executor-7) — P2.T1 measurement, T1's scene (dome 12000 behind clear refracting glass, white diffuse cards) through `tools/moonray-deep/mr_probe` at 32 px, image 72ba24a71e445928. MoonRay's clamp is the `sample_clamping_value` scene variable (scene_rdl2 `SceneVariables.cc` ~561, default 10, 0 = off), applied after `sample_clamping_depth` non-specular bounces (default 1). Behind the glass: default 9021 max, clamp off 9617, so the default loses about 6%; frame mean 10502 vs 11058. Clear-glass refraction is specular, so the clamp only bites after the diffuse bounce, unlike Cycles.
- 2026-12-29 (user) — Expose MoonRay's clamp as a knob at MoonRay's default (10): all relevant renderer settings should be exposed. Task P2.T2.
- 2026-12-29 (natron-executor-7) — P2.T2 committed as d56b3f03b9 (knob `moonraySampleClampingValue`, default 10, plain `sceneVariable` like other MoonRay-default knobs). The other unexposed MoonRay scene variables are follow-up M1165 - Expose Remaining MoonRay Settings.
- 2026-12-30 — Review r1 on #898 (2 low): both declined (guitest.is_a is used by this branch's m253 script; the Cycles clamp test keeps its relative bound because the glass reflects the dome as direct light).
