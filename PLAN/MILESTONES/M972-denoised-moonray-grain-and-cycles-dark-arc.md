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

- [x] M972.P1.T1 — Find why the MoonRay render looks grainy with denoise on at 3 pixel samples
  - files: Engine/Nodes/Scene/HydraRenderImpl.cpp (moonRaySamplesOf ~558, refine/convergence loop ~4338-4470), Gui/SceneViewport.cpp (sceneSettingsFor ~2469, progressive.setSettings ~11491, setMaxSamples ~12342), Engine/Nodes/Scene/RenderSettingsPrim.cpp (settings ~166), .local/forks/hdMoonray-f26-main/plugin/hd_moonray/ArrasRenderer.cc (resolve ~541); mcrt_dataio ClientReceiverFb from the pinned openmoonray (check out the submodule read-only)
  - approach: Write a scratch ProgressiveRender case (not committed) that renders kLooksPlane with MoonRay at viewer cap 9 (3 pixel samples) twice, with `enableDenoise` off and then on. Print each published frame's samples, converged flag and centre-region variance. Run the same at the USDRender final-frame path at the same size. Settle which hypothesis holds: (a) the frame arrives as one image, so it is never denoised; (b) the viewer publishes the converged frame before a denoised resolve, because the activity counter is unchanged; (c) `enableDenoise` never reaches the viewer's engine (prim namespace or viewer cap path); (d) denoise runs and the residual grain at 9 spp on the ball is OIDN's real limit. Read ClientReceiverFb to confirm when it denoises. Record the cause in `## Decisions`.
  - verify: the Decisions entry names one hypothesis, backed by the per-frame variance printout and the code lines that prove it
  - size: L

- [x] M972.P1.T2 — Reproduce the Cycles dark arc and name the prim and light path that make it
  - files: Tests/gui/usd_rendergeometrysettings.py (read only), .local/StandardShaderBall/standard_shader_ball_scene.usda, .local/tmp/tools/gui-local.sh
  - approach: Run `usd_rendergeometrysettings.py` with `NATRON_SHADER_BALL=.local/StandardShaderBall/standard_shader_ball_scene.usda` through gui-local.sh against a current main AppImage, and confirm the arc is there. Then, in a scratch project, add a USDRender `primId` plane (CyclesAovs.cpp:704 lists it) to name the prim under the arc. Re-render with one change at a time: (1) Shadow off on material_surface; (2) Camera off on `neutral_objects/sss_bars` as well; (3) the same scene in MoonRay (`moonray:visible_in_camera`). Expected if the lead holds: the arc is sss_bars in the shell's shadow. It gets lighter with the shell's Shadow off and is gone with sss_bars hidden, and MoonRay shows the same. A Cycles-only difference, or a prim that should not be there, means it is a bug. Record the verdict and the crops (kept in .local/tmp) in `## Decisions`.
  - verify: the Decisions entry names the prim under the arc, from primId, says whether each change moved the arc, and says expected or bug
  - size: M

## Phase 972.2: MoonRay denoise on the progressive path

- [ ] M972.P2.T1 — Force a final denoise on MoonRay's FINISHED image
  - files: mcrt_dataio fork (charlesangus/mcrt_dataio, branch natron/v2026.29.1): lib/client/receiver/ClientReceiverFb.cc (Impl::runDenoise ~2773-2784), lib/client/receiver/ClientReceiverDenoiser.cc (denoiseBeauty ~41, denoiseBeauty888 ~94, denoiseActionIntervalTest ~260-272); the openmoonray super-repo submodule bump; tools/ci/local/deps/pins-image.json (openmoonray commit, mcrt_dataio sha, asset tarball, sha256); optionally Engine/Nodes/Scene/MoonRaySettings.cpp:147,185 help text
  - approach: When the frame status is FINISHED, bypass `denoiseActionIntervalTest()` through an explicit `force` argument, so the last image is always denoised rather than handing back the previous `mDenoisedResult`. Partial images keep the paced denoise (UI stays responsive, cancel bounded by one denoise). Commit on the fork branch, bump the submodule in charlesangus/openmoonray (mind the diverged super-repo branches in the board context), update the pin and rebuild the image. Correct the help text: a frame that arrives as one FINISHED image is denoised.
  - verify: P2.T2's test passes on the rebuilt image; the scratch probe (gate/m972-probe) shows the FINISHED frame's `from previous` > 0 with denoise on at 640 px
  - size: L
  - Blocked on: M1173 - MoonRay Closure Shaders merging, since it moves the same openmoonray pin; rebase the fork work on its pin.

- [ ] M972.P2.T2 — Test that the converged frame of a denoised MoonRay progressive render is a fresh denoise
  - files: Tests/Scene/ProgressiveRender_Test.cpp
  - approach: Add `ProgressiveRenderTest.AMoonRayDenoisedRenderConvergesToADenoisedFrame`, modelled on `AMoonRayRenderCountsItsSamplesToConvergence`. Render the looks plane at about 640 px (at 32 px the frame arrives as one FINISHED image and the bug never shows) at viewer cap 9, three ways: denoise off, on, and on with albedo+normal guides. The check that can fail: in the on and guided runs, the frame published for the FINISHED image (first frame with image count -1) differs from the frame before it (largest pixel difference > 0); the bug gives exactly 0. Keep "variance on < off / 2, mean within 25%" as a sanity check. Say in one comment that the stale denoise depends on OIDN cost against the image interval, so the revert check may not reproduce on a fast host. Use `moonRayOrSkip()`, no GTEST_SKIP. The probe's six runs took 62 s, so no extra timeout.
  - verify: the new case passes against P2.T1, and fails with P2.T1 reverted on the remote fast runner
  - size: M

- [ ] M972.P2.T3 — GUI script: MoonRay denoise off/on in the 3D viewer, with UAT shots
  - files: Tests/gui/moonray_denoise_viewer.py (new); reuse guitest helpers as Tests/gui/scene_material_settings_moonray.py does
  - approach: USDRead of the Tests/fixtures looks plane (or `NATRON_SHADER_BALL`), into USDRenderSettings (MoonRay, pixel samples 3), into the 3D viewer. Wait for convergence, shoot with denoise off, turn Enable Denoise on, wait again, shoot. Check that the centre area's pixel-to-pixel variance from the screen grab drops. SKIP cleanly without MoonRay. Shots `moonray_denoise_viewer_off.png` / `_on.png`, plus cropped `_render.png`.
  - verify: passes under gui-local.sh against an AppImage with P2.T1; a run with NATRON_SHADER_BALL gives the UAT pair
  - size: M

## Phase 972.3: Cycles dark arc outcome

- [x] M972.P3.T1 — Lock in the arc's behaviour with a Cycles render test
  - files: Tests/Scene/USDRenderCyclesGeometrySettings_Test.cpp (with Tests/Scene/GeometrySettingsRenderTestUtils.h helpers), Tests/fixtures/scene-geometry-settings-shell.usda (new, a few lines of text)
  - approach: If P1.T2 says expected: build a fixture with a grey card inside an open shell under a sphere light, and set Camera off on the shell. Assert that the card's centre is darker than with the shell's Shadow also off, and close to the shell-removed render with Shadow off. This pins "hidden from camera still casts shadows". If P1.T2 says bug: write the same fixture as a failing regression test of the wrong behaviour, then fix it in this task's change (primvar path in USDRenderGeometrySettings.cpp or the Cycles fork pin). Skip without Cycles, using the existing helper.
  - verify: the test passes. For the bug branch it also fails with the fix reverted.
  - size: M

- [x] M972.P3.T2 — Add a "Shadow off too" shot to the geometry-settings GUI script for the UAT
  - files: Tests/gui/usd_rendergeometrysettings.py
  - approach: After the Camera-off shot, turn Shadow off as well, wait for convergence and shoot `usd_rendergeometrysettings_hidden_noshadow.png`. In shader-ball mode, also shoot with `neutral_objects/sss_bars` hidden if P1.T2 found it. Check that the area changes. Update the docstring.
  - verify: passes under gui-local.sh on the fixture; a NATRON_SHADER_BALL run gives the shots that show what causes the arc
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/moonray_denoise_viewer.py Tests/gui/usd_rendergeometrysettings.py"` is green, including `ProgressiveRenderTest.AMoonRayDenoisedRenderConvergesToADenoisedFrame`, `USDRenderMoonRayTest.DenoisingReducesTheNoiseOfAFlatRegion` and the new USDRenderCyclesGeometrySettings test. Both GUI scripts pass locally under gui-local.sh first. The UAT inputs are collected once at F55's UAT: the shader-ball denoise off/on viewer pair and the camera-off / shadow-off arc shots, taken locally with `NATRON_SHADER_BALL`, staged with an AppImage and steps .md.

## Decisions

- **P1.T1 cause: (e), the denoiser's own pacing hands back a stale denoise (2026-12-31).** On the viewer path MoonRay is resolved once per image it sends (`colourSized()` → `moonRayColourIsOfSize` → `Resolve`, HydraRenderImpl.cpp:3307, 4425-4427, 4541, 4546). At 640 px OIDN takes longer than the gap between images, so `denoiseActionIntervalTest` returns false (mcrt_dataio ClientReceiverDenoiser.cc:269-272) and `denoiseBeauty` copies out the previous `mDenoisedResult` (ClientReceiverDenoiser.cc:69-85, 233). The FINISHED image falls into that skip and its count never changes again, so the converged frame is the denoise of an earlier image.
  - Probe (scratch branch gate/m972-probe, output `.local/tmp/cat-pm-ne8/m972-probe-out.txt` on natron-executor-8's host): at 640 px with denoise on, the last real change is frame 127 (image 177, from previous 0.116); frames 128, 129 (FINISHED) and 130 (converged) are all from previous 0. In the off run the FINISHED image does change the picture (0.047). With guides the same: last change at image 192, then 0.
  - Variance: at 640 off 1.53e-5, on 7.20e-7, guides 1.57e-6; at 32 off 2.01e-5, on 3.31e-6; final-frame path off 1.72e-5, on 3.52e-6. So a variance threshold cannot catch the bug; P2.T2 checks the FINISHED frame differs from the one before.
  - Ruled out (c): `enableDenoise=1` reaches the engine. Ruled out (a) and (b): a single-image frame is denoised at 32 px and the FINISHED image is resolved. The help text's "first image is never denoised" is wrong for a frame that arrives as one FINISHED image.
  - (d) not settled: on the looks plane the stale input is 8 of 9 samples; on the heavier shader ball the stale image can be much earlier, which fits the F26 shots. Residual grain after the fix is OIDN's limit.
- P2.T1 fix direction (2026-12-31): force a final denoise of the FINISHED image in the mcrt_dataio fork, not skip the per-image resolves while denoise is on. Skipping would leave the viewer blank until convergence (UI responsiveness) and only works by accident, since `resetTimingInfo` runs only on a STARTED resolve. P2.T1 waits for M1173 - MoonRay Closure Shaders, which moves the same openmoonray pin.
- 2026-12-31 (M972.P1.T2): The Cycles camera-off dark arc is expected, not a bug. The prim is `/standard_shader_ball_scene/shader_ball/neutral_objects/sss_bars`, the far one of its two near-black curved bars (displayColor 0.0125). It sits inside `material_surface`, so the shell hides it until the shell is hidden from the camera. The shell still casts shadows while hidden, so the bar sits in its shadow and renders black. It was named by hiding candidates, not by a primId plane: a hide/unhide test is unambiguous here and needs no id-to-path lookup.
  - Camera off on material_surface (baseline): a black arc at the top right, plus the near bar as a dark band on the left of the core.
  - Plus Shadow off on material_surface: the arc gets lighter and its "SUB-SURFACE BAR" label shows. It stays dark grey because the bar's albedo is near black. The core's shadowing is gone too.
  - Plus Camera off on sss_bars (shell Shadow back on): the arc is gone.
  - MoonRay, same three states: the same arc, the same lighter arc with its label, then gone.
  - Run: scratch GUI script `.local/tmp/m972-arc/scratch_m972_arc.py` through gui-local.sh with NATRON_SHADER_BALL, against main's release AppImage. Cycles ran at 32 samples, MoonRay at 4/4/4. Three MoonRay states hit the 600 s settle timeout at 5 to 15 of 16 samples, so those shots are noisier, but the arc reads clearly in all of them.
  - Stock `Tests/gui/usd_rendergeometrysettings.py` in shader-ball mode times out on this host (300 s limit; the visible render reached only 88 of 128 samples), so P3.T2's shader-ball shots will need fewer samples or a longer timeout.
  - Crops: `.local/tmp/m972-arc/crops/m972_{cycles,moonray}_{visible,camoff,camoff_noshadow,camoff_barshidden}_render.png`.
- P3.T2 note (2026-12-31): the stock `usd_rendergeometrysettings.py` shader-ball mode reached only 88 of 128 samples in 300 s on natron-executor-8's host before the camera-off shot, so the shader-ball shots need fewer samples (32 cleared it) or a longer wait.
- 2026-12-31 (M972.P3.T2): The script passes in fixture mode under gui-local.sh (Shadow-off area difference 0.217 against a 0.02 threshold).
  - Shader-ball mode drops to 32 samples. It produced the visible, hidden and hidden_noshadow shots, which with P1.T2's crops show the arc's cause.
  - Both ball runs hung the UI thread after a geometry-settings change, so the bars-hidden shot never rendered. That is a product bug, filed as follow-up row M1203 - Shader Ball Geometry Settings UI Hang.
  - The gate's GUI runs use the default fixture mode.
