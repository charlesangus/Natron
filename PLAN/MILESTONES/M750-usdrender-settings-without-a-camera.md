# M750 - USDRender Settings Without A Camera

A render settings prim, or the RenderProduct it renders, that names no camera becomes an explicit
error on USDRender: the node shows a persistent error naming the prim or product path and renders
nothing. Today there are two silent behaviours. `USDRender::readRenderSetup`
(`Engine/Nodes/Scene/USDRender.cpp` ~2593-2602) quietly falls back to the scene's first camera. Then
`UsdRenderComputeSpec` drops the camera-less product and all its RenderVars, so the render
produces no AOVs, and the only sign is USD's "Could not find camera <> for the render product"
runtime error on the console. This came up while fixing a test in M285 - Utility Renderer AOVs
(inbox 2026-12-03T14:00:00Z, natron-executor-5). The user decided against any fallback camera.

## Scope

**In:**
- An error when the active settings prim names no camera. That covers a prim chosen on the node, the stage's `renderSettingsPrimPath` prim (Scene Default / Stage Default), and a prim authored by a USDRenderSettings node with no camera chosen. The same error fires when the first RenderProduct with RenderVars authors an empty camera relationship that overrides the prim's (`RenderSettingsPrim::standardAttributes` ~243-290 already resolves this override).
- The error is a persistent error message on USDRender naming the path: "The render settings prim at <path> names no camera to render through." or "The render product <path> of <settings path> names no camera to render through." The render returns failure and outputs nothing; no fallback camera.
- The same rule on the CPU `render()` path, the GPU path (`renderGpu`), and anything else that builds a `RenderSetup` through `readRenderSetup`.
- USDRender's documentation and tooltips: the Settings Prim tooltip (~245-250) and `Engine/Nodes/Scene/docs/USDRender.md` say a prim without a camera is an error. The USDRenderSettings doc says its Camera control must name a camera.
- Tests for every case, and updates to existing tests and fixtures that relied on the fallback.

**Out:**
- No settings prim at all (Scene Default / Stage Default on a scene with no active prim, no USDRenderSettings node): Natron authors no settings prim there. USDRender keeps rendering the scene's first camera at the project format with its existing warning (~2563-2566). This case is not a prim naming no camera (see Decisions).
- A camera the prim names but the scene lacks: already an error through `readSetupCamera` / `HydraRender::cameraFrustum`; unchanged.
- Natron Utility's UV Unwrap bake: it needs no camera and keeps baking without one (`utilityUvUnwrap` ~2591, test `AUvUnwrapBakesWithoutACameraAndFailsWithItsReasonOnTheNode` ~1626).
- The 3D viewport's camera choice: unchanged.
- Settings-summary staleness: M749 - USDRender Settings Freshness.

**Edge cases:**
- A USDRenderSettings node whose Camera menu has not been filled yet (`applyCameraMenu` ~405 picks the first camera once listed) authors no camera rel (`USDRenderSettings.cpp` ~566-576), so USDRender shows the error until the menu fills. Filling it moves the hash, which clears the error with the next render. A scene with no camera at all keeps the error.
- Two products with RenderVars where only the second names no camera: `aovRequests` (`RenderSettingsPrim.cpp` ~424-436) already refuses products that differ in camera. Keep that error. The new error is for the camera the render would use being empty.
- A product with no RenderVars is skipped, as `standardAttributes` skips it.
- A prim whose camera rel targets a non-camera prim: existing behaviour; unchanged.
- The error clears as soon as a camera is named (hash change → new render), with no stale message.
- Writers rendering through USDRender fail the frame with the same message.

**Assumptions:**
- `active.standard.camera` from `standardAttributes` is the camera the render uses, product override included. P1.T1 confirms it matches what `UsdRenderComputeSpec` uses for the first product with vars.

## Decisions

- 2026-12-04 — No camera is an error (user): a render settings prim or RenderProduct that names no camera makes USDRender show a persistent error naming the product or settings prim path and render nothing. There is no fallback to the scene's first camera or the viewer's camera.
- 2026-12-04 — Scene Default without any settings prim keeps the first-camera render: from the code, Natron authors no settings prim when there is no USDRenderSettings node. `readActiveSettings` (~860-870) resolves the renderer without a prim, and `readRenderSetup` renders the first camera at the project format with a warning. The user's rule is about a prim that names no camera, so this case is unchanged. Where Natron does author the prim (a USDRenderSettings node), it already authors the chosen camera (`USDRenderSettings.cpp` ~566-576), and the error applies only when none is chosen. Planner: confirm with the user that the no-prim case should keep its first-camera render.
- 2026-12-04 — The UV Unwrap bake stays exempt: a bake looks along surface normals and has never needed a camera (M285-era test ~1626). Erroring on it would break a working feature for no reason.

## Phase 750.1: Error on settings without a camera

- [x] M750.P1.T1 — Fail the render setup when the settings prim or product names no camera
  - files: `Engine/Nodes/Scene/USDRender.cpp` (`readRenderSetup` ~2505-2656, `render` ~2659, `renderGpu`), `Engine/Nodes/Scene/RenderSettingsPrim.cpp` / `.h` (`StandardAttributes` ~100-110, `standardAttributes` ~243-290), `Tests/Scene/USDRender_Test.cpp`
  - approach: have `standardAttributes` also record which prim supplied the camera: the settings prim, or the product path whose authored camera rel overrides it (a new `SdfPath cameraSource` field). In `readRenderSetup`, when `active.prim` is set, the resolved camera is empty, and the render is not a UV Unwrap bake, fail with the message naming the product path when a product's empty rel overrode the prim's: "The render product %1 of %2 names no camera to render through." Otherwise use "The render settings prim at %1 names no camera to render through." Use `tr()` like the neighbouring messages. Remove the first-camera fallback for the prim case only; keep it when `active.prim` is empty. `render()` already turns a failed setup into `setPersistentMessage(eMessageTypeError, …)` (~2661-2665); check that `renderGpu` does the same and the message clears on the next successful render. Name no other application in messages or comments.
  - verify: new test `USDRenderRendererTest.SettingsWithoutACameraIsAnErrorNamingThePath`, cases: (a) a file prim made active by `renderSettingsPrimPath` metadata with no camera rel, Scene Default renderer → render fails, the node's persistent message contains the prim path, the output is empty; (b) the prim names `/World/Cam` but its product authors an empty `rel camera = None` (or an empty target list) → the message names the product path; (c) a USDRenderSettings node on a scene with no camera → the message names `/Render/rendersettings`; (d) the same scene with a camera added and chosen → renders, message cleared; (e) no settings prim at all → renders the first camera with the existing warning; (f) a Utility UV Unwrap bake with no camera still bakes. Run the whole `USDRender_Test` binary.
  - size: M

- [x] M750.P1.T2 — Update tests and fixtures that relied on the fallback camera
  - files: `Tests/Scene/USDRender_Test.cpp` (e.g. `kUtilityAovWorld` ~3188 and the tests that patch it ~3391-3511), `Tests/Scene/USDRenderMoonRay_Test.cpp` (~1251), `Tests/Scene/USDRenderCycles_Test.cpp`, `Tests/Scene/RenderSettingsPrim_Test.cpp`, `Tests/fixtures/*.usda`, `Tests/gui/*.py` that build USDRenderSettings without a camera
  - approach: run `git grep -n "def RenderSettings" Tests` and `git grep -n "RenderSettingsTestUtils::configure" Tests`. For every settings prim that names no camera, decide from the test's intent: if it renders, add `rel camera = </World/Cam>` (or the fixture's camera); if it was testing the silent-drop behaviour, assert the new error instead. Do not weaken unrelated assertions. Check the GUI scripts that create a USDRenderSettings node on a camera-less scene the same way.
  - verify: the full ctest passes in the gate, and a grep of every `def RenderSettings` in `Tests/` shows each either has a `rel camera` or belongs to a test asserting the new error (list them in the PR description).
  - size: M

- [x] M750.P1.T3 — Document the rule
  - files: `Engine/Nodes/Scene/USDRender.cpp` (Settings Prim tooltip ~245-250), `Engine/Nodes/Scene/docs/USDRender.md`, `Engine/Nodes/Scene/USDRenderSettings.cpp` (Camera tooltip ~91-92), `Engine/Nodes/Scene/docs/USDRenderSettings.md`
  - approach: in the Settings Prim tooltip and the USDRender doc, say that a settings prim, or the product it renders, that names no camera is an error naming its path, and that with no settings prim the scene's first camera renders the project's format. In the USDRenderSettings Camera tooltip and doc, say that with no camera chosen the render downstream fails until one is. Mention no other application.
  - verify: `git grep -n "names no camera" Engine/Nodes/Scene/docs/USDRender.md Engine/Nodes/Scene/docs/USDRenderSettings.md` finds both; tooltips read correctly in `USDRender_Test`'s existing knob-tooltip checks if any, else by review.
  - size: M

**Verification gate:** PR CI green; a remote gate passes the full ctest including `USDRenderRendererTest.SettingsWithoutACameraIsAnErrorNamingThePath`, the MoonRay and Cycles USDRender suites, and every GUI script that builds render settings.
- **Gate (2026-12-16):**
  - **Gate 1 (49742633151):** ran the full ctest and all 17 GUI scripts that build render settings. Of those, 13 passed. The new test's Storm case failed because CI has no EGL; it now picks Natron Utility (c756951156).
  - **Gate 2 (49833095358):** passed ctest 1411/1411. `NatronUtilityRasterPart4` and `USDRenderMoonRayDeepTest` passed only on retry. m748 and m253 passed.
  - **m286, m364 and m381 also fail on main:** control run 49833213186 used the main-based AppImage of 25abfe0e62 and showed the same failures. They are filed to the inbox and are not caused by M750.
- **USD's empty product camera rule (2026-12-16, PM).** Disassembling the bundled USD 26.08 `libusd_usdRender.so` shows how `UsdRenderComputeSpec` treats a product camera relationship: when it has no targets, it skips the store, so the product keeps the settings prim's camera. M750 follows the same rule, so the only error is "The render settings prim at %1 names no camera to render through." `cameraSource` was removed.
- **Unloaded payloads.** Cameras that sit inside unloaded payloads count as no camera, and the error stays until the payload is loaded or a camera is chosen. This is consistent with deferred matching: payloads are never loaded without user action.
- **Shutter override.** The override goes onto the camera USDRender renders through:
  - the chosen Camera knob camera;
  - otherwise, only with Make Active off, the stage's first camera;
  - with Make Active on and no camera, nothing.
- **Pre-existing USD behaviour, unchanged:** when the prim names no camera, the first product names one and a later product authors an empty camera, USD drops the later product and only logs to the console.
- **Shipped (2026-12-16):** PR #685 was squash-merged as 965fcb2ffc.
