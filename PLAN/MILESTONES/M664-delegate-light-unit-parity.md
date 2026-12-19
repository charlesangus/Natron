# M664 - Delegate Light Unit Parity

Three light-level mismatches outside Cycles, found while matching Cycles to Storm and MoonRay in M365 - Delegate Display Transform. UsdLux is the reference (the 2026-11-27 PM call in M365):

1. MoonRay renders a **normalized distant light** π times brighter than UsdLux and Storm. Unnormalized, all three agree. This is in the hdMoonray fork's light translation. `Tests/Scene/CyclesLightLevels_Test.cpp` leaves this case out of its MoonRay comparison (`LightCase::moonRay = false`).
2. Storm treats a **normalized sphere light** as a point light, which gives 4× the UsdLux level.
3. hdCycles does not scale the **sphere light radius** by metersPerUnit, so unnormalized sphere lights have the wrong size in centimetre stages.

This milestone fixes each where it lives and adds a per-light-type level test for every delegate, modelled on `CyclesLightLevels_Test.cpp`. The test uses a card at a known distance, analytic UsdLux irradiance, and the mean level within 5%.

Where each fix lives:
- **MoonRay:** Natron's fork of openmoonray, `github.com/charlesangus/openmoonray`, branch `natron/v2026.29.1`. It is a super-repository whose `hdMoonray` submodule is also a Natron fork. It is pinned by `ARG NATRON_MOONRAY_COMMIT` in `tools/ci/local/Dockerfile` (~70) and built by `tools/ci/local/build-moonray.sh`. The re-pin steps are in `tools/ci/local/README.md` (~108-130).
- **Cycles:** Natron's fork `github.com/charlesangus/cycles` (the Natron branch on v5.2.0; hdCycles is under `src/hydra/`). It is pinned by `ARG NATRON_CYCLES_COMMIT` / `NATRON_CYCLES_SHA256` in `tools/ci/local/Dockerfile` (~46-47) and built by `tools/ci/local/build-cycles.sh`. The re-pin steps are in `tools/ci/local/README.md` (~190).
- **Storm:** OpenUSD comes from the ASWF base image and is not forked. The fix is a Natron-side Storm-only filtering scene index, registered for Storm the way `Engine/Nodes/Scene/StormPtexBindingFilter.cpp` (~356, `RegisterSceneIndexForRenderer` with display name "GL") registers its filter.

## Scope

**In:**
- A shared level-test helper and a per-light-type, per-delegate level test (dome, sphere, rect, disk, distant; normalize on and off; metres and centimetre stages) against analytic UsdLux levels.
- The three fixes above, each flipping its test case from "known deviation" to "matches".

**Out:**
- Any other mismatch the new test turns up. It is recorded in `## Decisions` and filed to the inbox, not fixed here.
- Cycles' own Match Light Levels setting (M365, done) and the Natron Utility renderer (`Tests/Scene/NatronUtilityLights_Test.cpp` covers it).
- IES profiles, shaping and light filters.

**Edge cases:**
- **Live edits of `inputs:normalize`, `inputs:radius` or the intensity** on a Storm light must reach the filter's output (dirty locators forwarded), so the viewer updates without an engine rebuild.
- **Animated intensity:** the Storm correction is a per-sample scale, so it applies at every time sample.
- **Centimetre stage with an unnormalized sphere:** the radius must be in stage units, consistently with the light's transform, on every delegate.
- **Lights inside native instances or point instancers:** the Storm filter sees them as instanced light prims and must scale them the same way.

**Assumptions:**
- Storm's normalized sphere factor is a constant 4 (irradiance I/d² instead of UsdLux's I/(4d²)), independent of the radius. P1.T2's test measures it at two radii before P2.T1 hard-codes any factor.
- The Cycles radius bug is in hdCycles' light sync (`src/hydra/light.cpp`), not in Natron's own `stageMetersPerUnit = 1.0` (`Engine/Nodes/Scene/CyclesAovs.cpp` ~730, `CyclesAovs::configureEngine`). P2.T3 decides which, before changing anything.
- A Dockerfile pin bump publishes a new natron-dev image for remote gates, which `tools/ci/local/check-image-pins.sh` checks.

## Phase 664.1: Level tests

- [x] M664.P1.T1 — Move the light-level scene and measurement helpers into a shared test header
  - files: `Tests/Scene/LightLevelsTestUtils.h` (new), `Tests/Scene/CyclesLightLevels_Test.cpp`, `Tests/CMakeLists.txt` if headers are listed
  - approach: Move `WhiteEnvironment`, `meanLevel`, `stormOrSkip`, `moonRayOrSkip`, `pointEGLAtMesa`, `moonRaySettings`, `LightCase` and `lightCases` from `CyclesLightLevels_Test.cpp` into the header, under a `LightLevelsTestUtils` namespace. Extend `lightCases` with a stage `metersPerUnit` parameter and normalized variants of sphere, rect and disk. CyclesLightLevels keeps its two tests and the cases it runs today, unchanged. The bundled gtest is old: no GTEST_SKIP (keep the `...OrSkip` print-and-return pattern) and no ASSERT_TRUE on a raw pointer.
  - verify: ctest CyclesLightLevels passes with the same printed levels as before the move.
  - size: M
- [x] M664.P1.T2 — Per-delegate light-level test with the three known deviations pinned
  - files: `Tests/Scene/DelegateLightLevels_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: For Storm, Cycles (Match Light Levels on) and MoonRay, render every light case at normalize on and off, at metersPerUnit 1 and 0.01. In the centimetre stage, the light, card and distances are scaled by 100, so the expected irradiance is unchanged. Compare each case's mean level with the analytic UsdLux level within 5%. Write the cases as a table with a per-delegate `knownFactor` (default 1):
    - MoonRay normalized distant π;
    - Storm normalized sphere 4 (measured at radius 2 and 4 to confirm it is constant);
    - the Cycles centimetre-stage unnormalized sphere at the factor measured here.
    Each pinned case asserts it still deviates by that factor, so its fix task flips it to 1. Print every level. MoonRay and Storm skip as `CyclesLightLevels` does. Any unexpected deviation beyond 5% fails, and is recorded in `## Decisions` and filed to the inbox (Scope Out).
  - verify: ctest DelegateLightLevels passes locally (Storm on llvmpipe, Cycles CPU, MoonRay where the image has it), with the three known factors measured and recorded in `## Decisions`.
  - size: M

## Phase 664.2: Fixes

- [x] M664.P2.T1 — Storm: light a normalized sphere at the UsdLux level
  - files: `Engine/Nodes/Scene/StormLightUnitsFilter.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/Scene/DelegateLightLevels_Test.cpp`
  - approach: Add a filtering scene index that Storm alone loads, following `StormPtexBindingFilter.cpp`: registered in a static initialiser through `HdSceneIndexPluginRegistry::RegisterSceneIndexForRenderer` for Storm's display name. For each sphere light whose `normalize` is true, it serves the light's `intensity` scaled by the factor P1.T2 measured (expected 1/4) through an overlay data source. It forwards dirtying of `intensity`, `normalize` and `radius` as a dirty `intensity` locator. Other lights and non-light prims pass through untouched. No change to unnormalized lights.
  - verify: DelegateLightLevels' Storm normalized-sphere case is flipped to factor 1 and passes at both radii. A live edit of `normalize` on the stage changes the Storm level by the factor without a fresh engine. StormPtexBindingFilter_Test and USDRenderStorm tests pass.
  - size: M
- [x] M664.P2.T2 — MoonRay: render normalized distant and area lights at the UsdLux level
  - files: hdMoonray fork (light translation of `DistantLight`, under the openmoonray super-repo's `hdMoonray/` submodule), the super-repo's submodule pointer, `tools/ci/local/Dockerfile` (`NATRON_MOONRAY_COMMIT`), `Tests/Scene/DelegateLightLevels_Test.cpp`, `Tests/Scene/CyclesLightLevels_Test.cpp`
  - approach: Find where hdMoonray maps UsdLux `normalize` on a distant light onto MoonRay's DistantLight attributes, and correct the π so the irradiance is the intensity, as UsdLux defines it. Commit it to the hdMoonray fork's Natron branch, bump the submodule in `charlesangus/openmoonray` `natron/v2026.29.1`, and re-pin `NATRON_MOONRAY_COMMIT` per `tools/ci/local/README.md`. Flip DelegateLightLevels' MoonRay normalized-distant case to factor 1, and set CyclesLightLevels' normalized-distant `moonRay` flag to true with its comment removed.
  - verify: On the rebuilt image, DelegateLightLevels and CyclesLightLevels pass with MoonRay present (`NATRON_TEST_REQUIRE_MOONRAY=1`). MoonRayDelegate and USDRenderMoonRay tests pass.
  - size: M
- [x] M664.P2.T3 — Cycles: size sphere lights in stage units in centimetre stages
  - files: Cycles fork `src/hydra/light.cpp` (sphere radius sync) or `Engine/Nodes/Scene/CyclesAovs.cpp` (`configureEngine`, ~730), `tools/ci/local/Dockerfile` (`NATRON_CYCLES_COMMIT`, `NATRON_CYCLES_SHA256`) if the fork changes, `Tests/Scene/DelegateLightLevels_Test.cpp`
  - approach: First find where the scale is lost. With `stageMetersPerUnit` forced to 1 by Natron, check whether hdCycles scales a light's transform, its size or its strength by a unit factor that the radius misses. Trace one centimetre-stage sphere through hdCycles' light sync, and record the cause in `## Decisions`. Fix it where it lives:
    - if in the fork, scale the radius consistently with the light's transform on the fork's Natron branch, then re-pin `NATRON_CYCLES_COMMIT` and `NATRON_CYCLES_SHA256` per `tools/ci/local/README.md`;
    - if in Natron, correct the setting there.
    Flip the Cycles centimetre-stage sphere case to factor 1.
  - verify: On the rebuilt image (or the local build if Natron-side), DelegateLightLevels' Cycles centimetre-stage sphere case passes, and CyclesLightLevels, CyclesDelegate and USDRenderCycles tests pass.
  - size: L

**Verification gate:** on the image with both new pins, ctest DelegateLightLevels, CyclesLightLevels, CyclesDelegate, MoonRayDelegate, USDRenderStorm, USDRenderMoonRay, USDRenderCycles and StormPtexBindingFilter pass with `NATRON_TEST_REQUIRE_MOONRAY=1`, with no known-factor cases left other than ones filed under `## Decisions`.

## Decisions
- 2026-12-14 — UsdLux `normalize` divides by the light's world-space area with no π (usdLux schema.usda); the shared header scales normalized-case intensity by the area in stage units. A delegate normalizing in metres would show as an unexpected deviation in the centimetre cases.
- 2026-12-14 — Phase-1 gate 49356036434 (a180316cf6) measured: Storm normalized sphere 3.987× at radius 2 and 4 (constant, confirms 4); MoonRay normalized distant π; **Cycles centimetre-stage unnormalized sphere 0.997× — no deviation** (Natron forces stageMetersPerUnit = 1 and the test scales the scene consistently), so P2.T3 has no bug to fix: it becomes "confirm and pin factor 1". MoonRay also ignores `normalize` on sphere/rect/disk lights (a constant ≈3170× for every area shape and both stage scales — not the light's area, cause to be found in P2.T2): an unexpected deviation.
- 2026-12-14 — (user) MoonRay's area-light `normalize` fix is folded into P2.T2 (same hdMoonray light translation, one fork commit and one image re-pin).
- 2026-12-14 — Gate g7: Storm, Cycles and MoonRay all match UsdLux (DelegateLightLevels.*MatchesUsdLux pass). The MoonRayLiveTexture golden darkens by 1/π because its default USDLight is a normalized DistantLight — the intended fix (189 differing channel values = exactly the pixels a 1/π scale moves past tolerance); re-recorded on the gate. Other MoonRay goldens use unnormalized lights and are unaffected. The Hydra render trace now reports `freshEngine` for every renderer (Storm never set it).
- 2026-12-14 — The pinned hdMoonray fix forces `apply_scene_scale` off unconditionally (fork f44a6f6), rather than honouring a `moonray:apply_scene_scale` opt-in. UsdLux has no scene-scale concept, so there is no opt-in today.
- 2026-12-14 — P2.T3: no Cycles fix. The centimetre-stage sphere light measured 0.997 of the UsdLux level in the phase-1 gate, so hdCycles already sizes sphere lights in stage units; the case is pinned at factor 1 and passes. No Cycles re-pin.
- 2026-12-14 — Verification gate green (g8, 663a572c4d): 39/39 ctest across the gate suites with MoonRay required, plus m256_delegate_aovs and scene_live_texture_delegates GUI scripts. No known-factor cases remain. Only MoonRayLiveTexture's golden was kept from the recording run; the other re-recorded goldens were noise from unchanged scenes and were discarded.
- 2026-12-15 — (user, UAT round 1) Storm's rect/disk/cylinder lights are a single two-sided point light in Storm itself (hdSt light.cpp `_ApproximateAreaLight`), so they are too bright near or large lights; no action — left as is. Cycles stays ~1.5x bright vs Storm with Max Bounce 0, and the Natron Utility renderer ~3x dark with a bound material, in the user's scene `.local/test-m664.ntpz`; being diagnosed on that scene.
- 2026-12-15 — UAT round 1 diagnosis on `.local/test-m664.ntpz`: USDAssignMaterial1's Prim Pattern is empty, so nothing is bound and each renderer draws its own no-material fallback (Storm 1x, Cycles bounce 0 1.53x, Utility 0.37x). With `/USDSphere1 /USDCard1` bound, Storm, Cycles and Utility agree within 1%. No light-unit change needed.
- UAT accepted 2026-12-18 (user), with one addition: a per-renderer render setting that enables/disables light unit parity (off = a Natron render matches the same scene rendered outside Natron by that renderer). No further UAT; verify mechanically that the setting works.
- Parity toggle design (PM, 2026-12-18): knob `lightUnitParity` ("Light Unit Parity", default on) on Cycles, MoonRay and Storm, all mapped to the delegate key `natron:matchLightLevels`. Cycles renames its existing Match Light Levels knob (key unchanged, no Cycles fork change). MoonRay reads the key in a new hdMoonray branch natron/m664-light-parity off main's 81e0333 with the normalize fix cherry-picked (main's M777 pin and this branch's pin conflicted). Storm's filter becomes per render instance. Utility has no correction, so no knob.
- 2026-12-18 — Gate g13b green on 81a352c655 (main 2c2bd159d6 merged, M515 Storm settings conflict resolved into one Storm table): 1436/1436 ctest (MoonRay passed on retry), 4 GUI scripts incl. m515_storm_oversample. Knob-layout test expectations updated for Light Unit Parity (0aa34a052a).
- 2026-12-19 — Merged as 80c3092f4f (PR #663) after PR CI green on 08d1c03543 (main a076088166, current at merge).
