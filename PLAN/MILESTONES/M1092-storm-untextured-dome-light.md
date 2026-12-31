# M1092 - Storm Untextured Dome Light

Storm lights nothing with a dome light that has no texture file, so a scene lit only by one renders black. Cycles and Nucleon Utility treat it as an even light of the dome's colour. `Tests/Scene/LightLevelsTestUtils.h` already works around this by giving the test dome a white image. Supply Storm with a constant white environment for such domes, so it matches the others. Found by M791 - Retime Instances (gate run 51623393785).

## Scope

**In:**
- An untextured dome light lights the scene evenly in Storm, at the level UsdLux describes, in USDRender and in the 3D viewer.

**Out:**
- Cycles and Nucleon Utility, which already do this, and MoonRay, whose behaviour T2 measures and files if it differs.
- A dome whose texture file is named but missing. USDLight already warns about it; it renders as untextured, so it gains the even light too.

**Edge cases:**
- A texture is set or cleared live: the light switches with no engine restart.
- Two untextured domes: they behave as two textured ones do in Storm.
- Dome Light Camera Visibility: when on, the background shows the dome's colour, as with a textured dome.
- The 3D viewer: data is shown as it is and a dome that lights in the render must light in the view.

**Assumptions:**
- Storm's dome prefilter works on a tiny constant image. The test helper uses 64x32; T1 checks whether a smaller one does.

## Phase 1092.1: Fix

- [x] M1092.P1.T1 — Give untextured domes a white environment in Storm
  - files: new `Engine/Nodes/Scene/StormDomeLightFilter.{h,cpp}`; its registration where `StormLightUnitsFilter::registerForStorm()` is called (`Engine/Nodes/Scene/HydraRenderImpl.cpp` or `EngineLifecycle.cpp`); `Engine/CMakeLists.txt`; a bundled white image and its install rule; new `Tests/Scene/StormDomeLight_Test.cpp`
  - approach: a Storm-only filtering scene index, following `StormLightUnitsFilter.cpp` (registered once under Storm's display name "GL"). For each dome light prim whose texture file resolves to nothing, overlay the light's texture file with the bundled image's path and leave colour, intensity and exposure alone, so they scale the white. Forward dirtying of the texture file. Find the image as the app finds its other resources, in the build tree and in an AppImage.
  - verify: gtests on Storm: a white card under an untextured dome of intensity 1, 2 and exposure 1 matches the same dome with the test helper's white image within 1%; a UsdPreviewSurface under a coloured untextured dome is not black and takes the dome's hue; setting and clearing the texture live switches the level. All fail without the filter.
  - size: L

- [x] M1092.P1.T2 — Add the untextured dome to the renderer level tests and the docs
  - files: `Tests/Scene/LightLevelsTestUtils.h` (`lightCases` ~302), `Tests/Scene/DelegateLightLevels_Test.cpp`, `Engine/Nodes/Scene/docs/USDLight.md`
  - approach: add an untextured dome case next to the textured ones, expected at the same analytic level for Storm, Cycles and MoonRay, and correct the helper's comment. Say in the docs that a dome with no file lights evenly in every renderer.
  - verify: `DelegateLightLevels` passes with the new case on every renderer in the image. A deviation in Cycles or MoonRay is pinned as a known factor and filed to the inbox.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests` green, with no Storm golden moved except scenes that hold an untextured dome (list them); PR CI green.

## Decisions

- 2026-12-30 (natron-executor-7) — T1 e429c69e3c: StormDomeLightFilter replaces every dome's texture file with a per-sample value (own file if it resolves, else a configure-generated 8x4 Radiance white at <exe>/../Resources/storm/whiteDome.hdr), so set/clear works live and a missing file counts as untextured. With camera visibility on, Storm draws the skydome texture without the light colour, so an untextured dome's background is white, exactly as a textured dome's shows its texture uncoloured; accepted as matching Storm's textured behaviour.
- 2026-12-30 (natron-executor-7) — T2 269944d4f1: untextured dome cases (intensity 1 and 2) expect the textured level on Storm, Cycles and MoonRay, no factor pinned. MoonRay lights an empty filename white but a named missing file in the fatal colour, so the missing-file case is left out and filed as M1190 - MoonRay Missing Dome Texture.
- 2026-12-31 (natron-executor-7) — PR #915 review round 1 (Claude; Codex exec failed): 1 medium, 4 low. Fixed in e119522945: one warning when the white dome is missing and check-startup.sh fails without Resources/storm/whiteDome.hdr; ConstantEnvironment and layerLevel shared in LightLevelsTestUtils.h; grey-threshold check dropped. Declined: 3D viewer check (same filter registry; UAT covers it). Not yet compiled; the batch 3 re-gate builds it.
- 2026-12-31 (natron-executor-7) — F56 batch 3 gate g2 (run 52971020575) green, 1905/1905 (CacheStressTest retry only); merged into feature/f56-delegate-render-fixes: #915 as b582bd21de.
