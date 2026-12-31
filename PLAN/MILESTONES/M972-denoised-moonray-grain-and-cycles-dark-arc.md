# M972 - Denoised MoonRay Grain And Cycles Dark Arc

Raised by natron-executor-7, 2026-12-20 (refs F26 - MaterialX Rendering), from the F26 shader-ball screenshots taken on natron-executor-7's host (`.local/tmp/f26-shots/`, not on this host). The inbox entry says they were taken in the 3D viewer, with the renderer switched there.
- The MoonRay render with denoise on still looks grainy at 3 pixel samples. Check that the denoiser is actually applied (M513 - MoonRay OIDN Denoiser is the denoiser work).
- The Cycles shader-ball render with camera visibility off has an unexplained dark arc at the top right (`f26_geomsettings_cycles_camera_off_render.png`, from `Tests/gui/usd_rendergeometrysettings.py` with `NATRON_SHADER_BALL` set).

Scouting (2026-12-30, main 46cdb51b66):
- The final-frame USDRender path is already tested: `USDRenderMoonRayTest.DenoisingReducesTheNoiseOfAFlatRegion` (`Tests/Scene/USDRenderMoonRay_Test.cpp:1873`) checks that variance at least halves at 2 pixel samples.
- Nothing tests denoise on the progressive (viewer) path, `ProgressiveRender` (`Tests/Scene/ProgressiveRender_Test.cpp:2664` onwards has no denoise case). MoonRay's own help text says the first image of a frame is never denoised (`Engine/Nodes/Scene/MoonRaySettings.cpp:147,185`).
- hdMoonray denoises in `ClientReceiverFb::getBeautyMTSafe`, called from `ArrasRenderer::resolve`. `resolve` only re-reads when `getFbActivityCounter()` changes (`.local/forks/hdMoonray-f26-main/plugin/hd_moonray/ArrasRenderer.cc:541-560`).
- Leading lead for the arc: hiding `/standard_shader_ball_scene/shader_ball/material_surface` from the camera uncovers `neutral_objects/sss_bars`. This is a near-black (displayColor 0.0125) curved bar at +x/+z, y 5-8 (`.local/StandardShaderBall/layers/shaderball.usda:592-649`). It sits inside the shell, which still casts shadows. The Camera tooltip already says this happens (`Engine/Nodes/Scene/USDRenderGeometrySettings.cpp:143-146`).

Acceptance sketch:
- A denoised MoonRay render at low samples is visibly denoised, and a test checks that the denoise pass ran.
- The dark arc is explained, and fixed if it is a bug.

## Scope

**In:**
- Diagnose and fix (or explain) the missing denoise on the MoonRay progressive/viewer path.
- A ctest proving that denoise ran on the progressive path.
- A GUI script with denoise off/on viewer shots for the F55 UAT.
- An explanation of the Cycles dark arc, with a regression test and a fix only if it is a bug.
- UAT shots that show the cause of the arc.

**Out:**
- Tuning the denoiser's quality, or new denoise knobs.
- Cycles denoise.
- The viewer freeze on renderer switch from the same inbox entry. That is a separate item and is not part of this milestone.
- Committing the shader ball or any F26 screenshot to the repo (LFS quota; the asset is never part of the repository).

**Edge cases:**
- A frame that arrives as a single image at low samples. That image is also the "first image", so it is never denoised. Settled by P1.T1.
- Guided denoise (albedo/normal) on the viewer path. The guides come from hdMoonray's hidden outputs, so no Natron AOV is needed. Cover it in P2.T2.
- A build without MoonRay or Cycles. Tests use `moonRayOrSkip()`/the existing Cycles skip and return early. No `GTEST_SKIP`.

**Assumptions:**
- `ClientReceiverFb` denoises on every resolve after the first image, not only at convergence. The `mcrt_dataio` submodule is not checked out in `.local/forks/openmoonray-*`, so this is unverified.
- With `internal_emitter = "off"` (the default), the shader ball has no `core` mesh, only an `over` with an extent. So `sss_bars` and `base` are what remain inside the hidden shell.
- The F26 shot used the default variants and the `usd_rendergeometrysettings.py` shader-ball mode.

## Phase 972.1: Diagnose

- [ ] M972.P1.T1 — Find why the MoonRay render looks grainy with denoise on at 3 pixel samples
  - files: Engine/Nodes/Scene/HydraRenderImpl.cpp (moonRaySamplesOf ~558, refine/convergence loop ~4338-4470), Gui/SceneViewport.cpp (sceneSettingsFor ~2469, progressive.setSettings ~11491, setMaxSamples ~12342), Engine/Nodes/Scene/RenderSettingsPrim.cpp (settings ~166), .local/forks/hdMoonray-f26-main/plugin/hd_moonray/ArrasRenderer.cc (resolve ~541); mcrt_dataio ClientReceiverFb from the pinned openmoonray (check out the submodule read-only)
  - approach: Write a scratch ProgressiveRender case (not committed) that renders kLooksPlane with MoonRay at viewer cap 9 (3 pixel samples) twice, with `enableDenoise` off and then on. Print each published frame's samples, converged flag and centre-region variance. Run the same at the USDRender final-frame path at the same size. Settle which hypothesis holds: (a) the frame arrives as one image, so it is never denoised; (b) the viewer publishes the converged frame before a denoised resolve, because the activity counter is unchanged; (c) `enableDenoise` never reaches the viewer's engine (prim namespace or viewer cap path); (d) denoise runs and the residual grain at 9 spp on the ball is OIDN's real limit. Read ClientReceiverFb to confirm when it denoises. Record the cause in `## Decisions`.
  - verify: the Decisions entry names one hypothesis, backed by the per-frame variance printout and the code lines that prove it
  - size: L

- [ ] M972.P1.T2 — Reproduce the Cycles dark arc and name the prim and light path that make it
  - files: Tests/gui/usd_rendergeometrysettings.py (read only), .local/StandardShaderBall/standard_shader_ball_scene.usda, .local/tmp/tools/gui-local.sh
  - approach: Run `usd_rendergeometrysettings.py` with `NATRON_SHADER_BALL=.local/StandardShaderBall/standard_shader_ball_scene.usda` through gui-local.sh against a current main AppImage, and confirm the arc is there. Then, in a scratch project, add a USDRender `primId` plane (CyclesAovs.cpp:704 lists it) to name the prim under the arc. Re-render with one change at a time: (1) Shadow off on material_surface; (2) Camera off on `neutral_objects/sss_bars` as well; (3) the same scene in MoonRay (`moonray:visible_in_camera`). Expected if the lead holds: the arc is sss_bars in the shell's shadow. It gets lighter with the shell's Shadow off and is gone with sss_bars hidden, and MoonRay shows the same. A Cycles-only difference, or a prim that should not be there, means it is a bug. Record the verdict and the crops (kept in .local/tmp) in `## Decisions`.
  - verify: the Decisions entry names the prim under the arc, from primId, says whether each change moved the arc, and says expected or bug
  - size: M

## Phase 972.2: MoonRay denoise on the progressive path

- [ ] M972.P2.T1 — Make the progressive path publish the denoised MoonRay image (per P1.T1's cause)
  - files: as P1.T1 found. Likely Engine/Nodes/Scene/HydraRenderImpl.cpp (refine/convergence loop) or Gui/SceneViewport.cpp; the hdMoonray fork only if the cause is there (pin per the board's MoonRay branch note)
  - approach: Fix the cause P1.T1 recorded. For (a) or (b): after hdMoonray reports converged with denoise on, read the beauty once more and publish that frame as the converged one, without stalling cancel ("UI stays responsive"). For (c): carry the setting through. For (d): there is no code change. Note that in Decisions, and make the MoonRay denoise help text say the grain left at very low samples is expected.
  - verify: the P1.T1 scratch run shows the converged frame's variance under half of the denoise-off run, or for (d) the Decisions note and help-text change are in the diff
  - size: L

- [ ] M972.P2.T2 — Test that a denoised MoonRay progressive render's converged frame is denoised
  - files: Tests/Scene/ProgressiveRender_Test.cpp
  - approach: Add `ProgressiveRenderTest.AMoonRayDenoisedRenderConvergesToADenoisedFrame`, modelled on `AMoonRayRenderCountsItsSamplesToConvergence` (start(settings, kMoonRayRendererId), setMaxSamples, collectUntilDone). Render a flat lit card at cap 9 three ways: denoise off, on, and on with albedo+normal guides. Take the last converged frame's half-float `rgba`, compute centre-region luma variance and mean, and assert variance on < variance off / 2 and mean within 25% (same thresholds as USDRender_MoonRay_Test.cpp:1951-1956). Use `moonRayOrSkip()`. No GTEST_SKIP. If it needs more than 300 s, add a timeout in Tests/SuiteProperties.cmake.
  - verify: the new case passes locally against P2.T1, and fails with P2.T1's change reverted (cases a-c)
  - size: M

- [ ] M972.P2.T3 — GUI script: MoonRay denoise off/on in the 3D viewer, with UAT shots
  - files: Tests/gui/moonray_denoise_viewer.py (new); reuse guitest helpers as Tests/gui/scene_material_settings_moonray.py does
  - approach: USDRead of the Tests/fixtures looks plane (or `NATRON_SHADER_BALL`), into USDRenderSettings (MoonRay, pixel samples 3), into the 3D viewer. Wait for convergence, shoot with denoise off, turn Enable Denoise on, wait again, shoot. Check that the centre area's pixel-to-pixel variance from the screen grab drops. SKIP cleanly without MoonRay. Shots `moonray_denoise_viewer_off.png` / `_on.png`, plus cropped `_render.png`.
  - verify: passes under gui-local.sh against an AppImage with P2.T1; a run with NATRON_SHADER_BALL gives the UAT pair
  - size: M

## Phase 972.3: Cycles dark arc outcome

- [ ] M972.P3.T1 — Lock in the arc's behaviour with a Cycles render test
  - files: Tests/Scene/USDRenderGeometrySettings_Test.cpp, Tests/fixtures/scene-geometry-settings-shell.usda (new, a few lines of text)
  - approach: If P1.T2 says expected: build a fixture with a grey card inside an open shell under a sphere light, and set Camera off on the shell. Assert that the card's centre is darker than with the shell's Shadow also off, and close to the shell-removed render with Shadow off. This pins "hidden from camera still casts shadows". If P1.T2 says bug: write the same fixture as a failing regression test of the wrong behaviour, then fix it in this task's change (primvar path in USDRenderGeometrySettings.cpp or the Cycles fork pin). Skip without Cycles, using the existing helper.
  - verify: the test passes. For the bug branch it also fails with the fix reverted.
  - size: M

- [ ] M972.P3.T2 — Add a "Shadow off too" shot to the geometry-settings GUI script for the UAT
  - files: Tests/gui/usd_rendergeometrysettings.py
  - approach: After the Camera-off shot, turn Shadow off as well, wait for convergence and shoot `usd_rendergeometrysettings_hidden_noshadow.png`. In shader-ball mode, also shoot with `neutral_objects/sss_bars` hidden if P1.T2 found it. Check that the area changes. Update the docstring.
  - verify: passes under gui-local.sh on the fixture; a NATRON_SHADER_BALL run gives the shots that show what causes the arc
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/moonray_denoise_viewer.py Tests/gui/usd_rendergeometrysettings.py"` is green, including `ProgressiveRenderTest.AMoonRayDenoisedRenderConvergesToADenoisedFrame`, `USDRenderMoonRayTest.DenoisingReducesTheNoiseOfAFlatRegion` and the new USDRenderGeometrySettings test. Both GUI scripts pass locally under gui-local.sh first. The UAT inputs are collected once at F55's UAT: the shader-ball denoise off/on viewer pair and the camera-off / shadow-off arc shots, taken locally with `NATRON_SHADER_BALL`, staged with an AppImage and steps .md.

## Decisions
