# M945 - Consistent No-Material Fallback

Candidate from natron-executor-2 (change-request, 2026-12-15, refs M664 - Delegate Light Unit Parity).

Geometry with no bound material renders at different levels per renderer: Storm (about 0.5 grey, 2.7x a default PreviewSurface), Cycles (about 4x, hdCycles default surface from object colour) and Natron Utility (0.18 grey diffuse/pi, which matches a default USDPreviewSurface). Every renderer falls back to the same surface at Storm's current fallback level (user, 2026-12-29).

Acceptance sketch:
- Unbound geometry renders at the same level in Storm, Cycles and Natron Utility.
- A DelegateLightLevels unbound-card case covers it.

## Scope

**In:**
- Storm: a scene-index filter beside `StormLightUnitsFilter`.
- Cycles: the fork's default surface, or a Natron-side filter.
- A DelegateLightLevels unbound-card case.

**Out:**
- Volumes; StormVolumeDefaultMaterial owns them.
- Bindings to materials that fail to translate.
- Storm's untextured dome (M1092 - Storm Untextured Dome Light).

**Edge cases:**
- A binding for any purpose counts as bound, as in `StormVolumeDefaultMaterial::hasBinding`.
- Curves and points that `StormPtexBindingFilter` unbinds get the fallback: the new filter sits downstream of it.
- Authored displayColor/displayOpacity drive the fallback, as in Utility; a constant displayColor in Cycles must reach the primvar reader (P2.T2).
- Viewer-painted meshes are already bound on the stage (SceneDisplayBinding) and are left alone.
- Material ID/cryptomatte AOVs now name the fallback material for unbound geometry.

**Assumptions:**
- The target level is Storm's current fallback (user, 2026-12-29): about 0.5 grey from displayColor's fallback; P1.T1 confirms the exact value and lighting model in the USD source (HdSt fallback surface). The shared network is a default UsdPreviewSurface (specular ior 1.5, roughness 0.5) whose diffuseColor reads displayColor with that fallback, and Natron Utility's fallback (`UtilityMaterialDesc::fallback()`, `Utility/UtilityMaterial.cpp` ~567-579, 0.18 at `Utility/UtilityMaterial.h` ~127) moves to the same value.
- hdMoonray translates UsdPrimvarReader_float3/_float (unchecked).

## Phase 945.1: Shared fallback filter

- [x] M945.P1.T1 — Add the NoMaterialFallback scene-index filter and register it for Storm, Cycles and MoonRay
  - files: `Engine/Nodes/Scene/NoMaterialFallback.{h,cpp}` (new), `Engine/Nodes/Scene/EngineLifecycle.cpp`, `Engine/Nodes/Scene/Utility/UtilityMaterial.{h,cpp}`
  - approach: an `HdSingleInputFilteringSceneIndexBase` modelled on `StormVolumeDefaultMaterial.cpp`. It holds one material prim at its own scope `/__NatronSurfaceDefaults/NoMaterial` (never `/__NatronDefaults`, whose children the volume filter answers alone). Network: UsdPreviewSurface with no constants authored; diffuseColor <- UsdPrimvarReader_float3 (varname displayColor, fallback = Storm's current fallback grey, confirmed from the USD source's HdSt fallback surface and recorded in Decisions); opacity <- UsdPrimvarReader_float (displayOpacity, fallback 1), and change `UtilityMaterialDesc::fallback()`'s default diffuse (`Utility/UtilityMaterial.h`) to the same value so Utility matches. `GetPrim` overlays an allPurpose + preview `materialBindings` on mesh/basisCurves/points/nurbs prims with no non-empty binding. Announce the scope and material after the first such rprim in `_PrimsAdded` (same ordering as the volume filter, `StormAddedPrimDedupe.h`). Widen materialBindings dirties. Merge root children in `GetChildPrimPaths`. `registerForRenderers()`: once_flag, InsertionOrderAtStart for "GL", `kRenderDelegateCyclesDisplayName` and "Moonray", not Utility, on its own line before `StormPtexBindingFilter::registerForStorm()` (`EngineLifecycle.cpp` ~178-190). Sources are globbed, so no CMake edit.
  - verify: `tools/ci/local/syntax-check.py --root <wt>` on the new files and EngineLifecycle.cpp
  - size: L
- [x] M945.P1.T2 — Unit-test the filter on a retained scene index
  - files: `Tests/Scene/NoMaterialFallback_Test.cpp` (new)
  - approach: an `HdRetainedSceneIndex` holding an unbound mesh, a bound mesh, a volume and a points prim. Expect the unbound mesh and points bound to the fallback path, the bound mesh and the volume untouched, the material listed under the root and announced, and a materialBindings dirty forwarded. Old gtest: no GTEST_SKIP; `ASSERT_TRUE(ptr != nullptr)`.
  - verify: syntax-check; runs in the gate
  - size: M

## Phase 945.2: Level parity tests

- [x] M945.P2.T1 — Add the unbound-card case to DelegateLightLevels
  - files: `Tests/Scene/LightLevelsTestUtils.h`, `Tests/Scene/DelegateLightLevels_Test.cpp`
  - approach: give `litCard()` a material parameter (current Grey by default; "none" drops the binding and the Material; "default" binds a PreviewSurface with only `info:id` authored), threaded through `meanLevel()`. A test per delegate (Storm via `stormOrSkip`, Cycles via `cyclesSettings(true)`, MoonRay via `moonRayOrSkip`, plus Utility) under the white dome: unbound vs default-bound within `kTolerance`, and each delegate's unbound vs Utility's unbound within `kTolerance`, printing ratios like `expectUsdLuxLevels`.
  - verify: syntax-check; ratios printed in the gate log
  - size: M
- [x] M945.P2.T2 — Cover authored constant displayColor on unbound geometry
  - files: `Tests/Scene/LightLevelsTestUtils.h`, `Tests/Scene/DelegateLightLevels_Test.cpp`
  - approach: an unbound card with constant `primvars:displayColor` (0.5, 0.25, 0.1); each delegate's per-channel means vs Utility's within `kTolerance`. If Cycles misses a constant displayColor through the primvar reader, report it rather than widening the tolerance.
  - verify: syntax-check; runs in the gate
  - size: M

## Phase 945.3: Fallout

- [x] M945.P3.T1 — Update existing tests and goldens that render unbound geometry at the old level
  - files: those the gate fails (candidates: `Tests/Scene/USDRenderStorm_Test.cpp` ~1509, `USDRender_Test.cpp`, Tests/gui GL goldens)
  - approach: change expected values to the new fallback and re-record GL goldens in the published image; never `git add -A Tests`.
  - verify: the failing cases pass in the re-run gate
  - size: M
- [x] M945.P3.T2 — State the fallback in the USDRender doc
  - files: `Engine/Nodes/Scene/docs/USDRender.md`
  - approach: one sentence: geometry with no material renders as a default UsdPreviewSurface reading displayColor (Storm's fallback grey without it) in every renderer.
  - verify: read back
  - size: S

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, including NoMaterialFallback_Test and the DelegateLightLevels unbound cases for Storm, Cycles, MoonRay and Utility; no GUI script needed.

## Decisions

- 2026-12-29 (opus consultant, natron-executor-7) — One Natron-side scene-index filter for Storm, Cycles and MoonRay binds unbound geometry to a default UsdPreviewSurface reading displayColor (0.18 fallback), the network Natron Utility's fallback already uses. No fork change or pin bump: Cycles' default (`src/hydra/session.cpp` ~74-87, ObjectInfo colour into a Diffuse BSDF) and hdMoonray's (`RenderDelegate.cc` ~654-679, 0.5 grey, roughness 0.3) would each need one, and Storm would still need a filter. MoonRay differs today too and is included. The filter has its own scope path and registration line, so M1092 - Storm Untextured Dome Light won't collide with it.
- 2026-12-29 (user) — Use the current Storm fallback value: the shared fallback applies always, in every renderer and the viewer, at Storm's current level rather than 0.18, so the Storm viewer's unbound geometry keeps its look and Cycles, MoonRay and Natron Utility move to it.
- 2026-12-29 (natron-executor-7) — Committed as e80fd20a62. Storm's current fallback is 0.5 grey (`hdSt/shaders/mesh.glslfx` ~1486, `usdImaging/gprimAdapter.cpp` ~816) lit by `simpleLightingMaterial` (diffuse plus a small Blinn-Phong term), so under the dome a 0.5 PreviewSurface matches within a few percent, but front-lit unbound cards in the viewer lose that small highlight. Two fallback materials: prims with displayOpacity bind `NoMaterialOpacity`, the rest one with opacity unconnected, because Storm puts any material with a connected opacity in the translucent pass. Utility's grey is set in `UtilityMaterialDesc::fallback()`; the struct default stays 0.18, because the PreviewSurface spec default must hold for authored materials. P2.T1 compares unbound against a PreviewSurface with `diffuseColor = 0.5` authored, since a default one is 0.18.
- 2026-12-30 — Review r1 on #898 (2 medium, 5 low): fixed in 3344c5e6bd. Storm reads per-instance displayColor/displayOpacity from instancers again (Cycles and MoonRay keep the per-prim choice: hdCycles drops per-instance primvars); extra materialBindings dirties go only to prims given a fallback binding.
- 2026-12-30 (natron-executor-7) — F56 g7 fix a4381edf08: the review fix that widened dirties only for fallback-shown prims also filtered binding dirties, but a binding change can move a prim off the fallback, so every binding dirty is widened again; primvar dirties stay filtered.
