## Pending

- **Retry-only failures in M201 - Trimap Removal gate 6 (run 50373192833, 3484ac2880), all green on retry:** `WarpChainAbortLatencyTest` (known flake), `NatronUtilityRasterPart3` and `NatronUtilityRasterPart4` (known raster stall). For M835 - Gate Flakes And Weak Checks.
  - refs: M201, M835 · type: change-request · from: natron-executor-5 · 2026-12-18

- **Test failures in M308 - Knob Label Cleanup gate 5 (run 50366898993, 3e8828033e):** `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both attempts (the known MoonRay deep flake, for M835 - Gate Flakes And Weak Checks). `Tests/gui/m80_raw.py` timed out at 900 s with the main thread blocked in a modal `QDialog::exec()`, and `Tests/gui/m76_write.py` failed "the Tab menu opens". The two GUI failures are being diagnosed on the M308 branch.
  - refs: M308 · type: change-request · from: natron-executor-5 · 2026-12-18

- **Info for M550 - Classic Graph Shift-Drop Creation's owner (user, 2026-12-18, from M491 - Extra Input Picker UAT):** once M550 merges, M491 turns its `ConnectorCycle` into a general post-connect cycle: after any pipe connect, shift-scroll (and Up/Down) cycles the connection through the inputs (or a port node's outputs, by the end connected), and the created-node case moves from plain scroll to shift-scroll. Nothing changes in M550 itself; M491 is blocked until it lands.
  - refs: M550, M491 · type: info · from: natron-executor-5 · 2026-12-18

- **Test failure in M201 - Trimap Removal gate 5 (run 50360887784), green on retry:** `RenderSchedulerConcurrentTest.AnAbortedRenderPublishesNothing` waited 120 s at `RenderSchedulerConcurrent_Test.cpp:887` with render() never entered and the scheduler idle. This is M201's own new test, failing again after gate 4's fix, and is being fixed on the branch.
  - refs: M201 · type: change-request · from: natron-executor-5 · 2026-12-18

- **Test failures in M201 - Trimap Removal gate 4 (run 50320804814), all green on retry:**
  - `RenderSchedulerConcurrentTest.AnAbortedRenderPublishesNothing` (`started` false at :841). This is M201's own new test and is being fixed on the branch.
  - `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort`, a known flake.
  - `USDRenderViewerRefineTest.AViewerRequestTakesPartialPassesUntilTheFinalSamples`, a refine-timing flake.
  - refs: M201 · type: change-request · from: natron-executor-5 · 2026-12-18

- **GUI flake: `Tests/gui/m211_retouch.py` heal-drag** (seen in M308 - Knob Label Cleanup gate run 50329899614). Two checks failed: "the source offset follows the pen during the drag" and "the healed pixels change while the pen is down". The cause is a timing race. The check measured the source outline before the second Retouch's viewer toolbar was added, which happens one frame after the panel opens (`Gui/NodeGui.cpp:990-1002`). Adding it re-fits the viewer zoom, so the press missed the handle. Fixed on the M308 branch: the check now waits for the "Reset Clone Offset" button. Any other GUI script that measures right after opening a node panel with a viewer toolbar can hit the same race.
  - refs: M308 · type: change-request · from: natron-executor-5 · 2026-12-18

- **Unpublished on-the-fly planes** (from M201 - Trimap Removal review, finding 8): planes a multi-plane effect allocates on the fly (`EffectInstance::allocateImageLayerAndSetInThreadLocalStorage` → `allocateImageLayer`, `Engine/EffectInstance.cpp` ~4410) still go through `getImageOrCreate` and are written straight into a published cache entry. Two renders of one key write the same buffer, and an aborted render leaves partial pixels cached. This predates M201, since the trimap never covered these planes. Route them through the private render + publish on success path that M201 added for the main output plane.
  - refs: M201 · type: change-request · from: natron-executor-5 · 2026-12-18

- Flake in the M491 - Extra Input Picker gate 3 (run 50186214249): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed at `WarpChainAbortLatency_Test.cpp:641` (`probe->units > 0`, actual 0), then passed on retry. The branch does not touch rendering. This is the known WarpChainAbortLatency flake, for M835 - Gate Flakes And Weak Checks.
  - refs: M491, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
- Dicing Camera motion samples for Natron Utility. Follow-up from M289 - Utility Adaptive Subdivision, review finding #10.
  - A named Dicing Camera dices from its current-frame transform only, because Hydra's `HdCamera` keeps no transform samples. The render camera already takes the maximum rate over the shutter.
  - Give the Utility delegate its own camera sprim that records transform samples (as `UtilityMesh` does for points), so a moving dicing camera also dices at the maximum over the shutter.
  - refs: M289 · type: change-request · from: natron-executor-5 · 2026-12-17
- Flake in the M289 - Utility Adaptive Subdivision gate 4 (run 50136106357): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed again, then passed on retry. It also failed in gate 3, so this subtest is now a repeat offender, for M835 - Gate Flakes And Weak Checks.
  - refs: M289, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
- Flake in the M289 - Utility Adaptive Subdivision gate 3 (run 50117267996): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed, then passed on retry. This is the known MoonRay deep fog flake, for M835 - Gate Flakes And Weak Checks.
  - refs: M289, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
- Test failures in the M289 - Utility Adaptive Subdivision gate 1 (run 50085967287), not from that branch:
  - `USDRenderMoonRayDeepTest` failed `OpacityOnlyGivesFogTheCoverageOfFull` and `VolumeCompressionResMergesFogSamples`, then passed on retry.
  - `NatronUtilityRasterPart4` failed, then passed on retry.
  - These are the known MoonRay deep tolerance flakes and raster stall, for M835 - Gate Flakes And Weak Checks.
  - refs: M289, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
### 2026-12-17T16:30:00Z — change-request
- refs: M875
- Flakes in PR CI of M875 - Groups As Attributes (run 50059964060, debug), which touches no render code: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore`, `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull`, `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (45.8 s; the branch predates M857 - MoonRay Deep Abort Timing Flake) and `USDRenderViewerRefineTest.AnEngineLostTwiceRendersTheFinalSamplesWithAWarning`. Add to the MoonRay deep tolerance work filed for M835 and the viewer refine flake already filed.

- Test failures in two release gates on 2026-12-17. None come from those branches' code: neither branch touches the MoonRay deep path.
  - M363 - Geometry Display Extras gate 15 (run 50038311954): `USDRenderMoonRayDeepTest` failed `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` (3.3 s). Its ctest retry then failed a different subtest, `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender`.
  - M491 - Extra Input Picker gate 1 (run 50039434306): the same test failed and passed on retry.
  - These belong with the MoonRay deep tolerance flakes in M835 - Gate Flakes And Weak Checks.
  - refs: M363, M491, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
### 2026-12-17T12:10:00Z — change-request
- refs: M875
- Flakes in the gate of M875 - Groups As Attributes (run 50035071323), unrelated to its change: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` and `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed and passed on the ctest retry. Gate 3 (run 50022853394) had `NatronUtilityRasterPart3` pass only on retry. Add them to the MoonRay deep tolerance flake work already filed for M835.

- New milestone (E9): UDIM Files In Cycles. A Read-based `<UDIM>` texture file on disk never reaches hdCycles' `ImageTextureNode::tiles`: the pinned fork has no UDIM handling under `src/hydra`, and `tiles` is only filled when a parameter of that name is authored. So Cycles renders UDIM files wrongly, and only live textures get the scene-index fix from M426 - UDIM Textures In Delegates. Fix it in the Cycles fork or a scene-index filter that sets `tiles` from the tiles found on disk.
  - refs: M426 · type: change-request · from: natron-executor-5 · 2026-12-17
### 2026-12-17T09:40:00Z — change-request
- refs: M875
- Flake: `Tests/gui/m337_spreadsheet_geo.py` failed one check, "[scene graph] the Scene Graph lists the grid's scene", in the gate of M875 - Groups As Attributes (run 50004385817). M875 changes no Gui files and nothing on that path; the step waits for the lazily filled Scene Graph tree to list rows, It also fails on a pre-M875 build (AppImage of run 49922113033 with main's scripts at 75f2add95b, control run 50033067255) and in M875's gate 3, so it is a consistent pre-existing failure, not a flake: find what stopped the Scene Graph listing the grid's scene and fix it.

- Test failures in the release gate of M290 - Native Cryptomatte Keyer (run 49972854380), none from that branch's code:
  - `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, and failed again on its ctest retry.
    - The abort took 1.051 s against 1 s, the known uncancellable first pass.
    - A new form appeared: the next render took 40.8 s with "3451 passes" although `pixelSamples(2)` was set. It came right after "oldRenderContextCleanup thread shutdown", so the reaped 4096-sample session was still tearing down (`ctest-shard1.log` ~2103-2117). Either the new engine kept the old sample setting, or `trace.passes` counts progress polls.
    - A consultant traced the branch's changes off this test's path: it calls `HydraRender::render` directly and never enters `USDRender`. Belongs with the MoonRay first-pass follow-up of M857 - MoonRay Deep Abort Timing Flake.
  - `NatronUtilityRasterPart4.FusedPassesShadedSeveralToABatchDrawWhatOneToABatchDraws` took 72 s with a watchdog stall dump and passed on retry. In the same shard `FusedShadingDrawsWhatTheUnfusedStagesDraw` took 49.7 s, which points to runner load. For M835 - Gate Flakes And Weak Checks.
  - refs: M290, M857, M835 · type: change-request · from: natron-executor-5 · 2026-12-17
### 2026-12-17T04:20:00Z — change-request
- refs: M857
- New milestone: MoonRay First Pass Blocks Cancel. A MoonRay render aborted during its first render pass returns only when the pass ends: the pass took 0.65-2.23 s on CI (gate run 49961979438, timings from `HydraRender::getStartupTiming()`), while the reaper wait was 0 s and `newEngine` at most 0.011 s. MoonRay has no stop for a pass in progress. `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` fail on it under load (PR CI of M834 and M836, the M857 gates). Options already put to the user in M857 - MoonRay Deep Abort Timing Flake (they chose to defer): (1) abandon the pass on cancel: `render()` returns at once, the pass runs to its end on the render thread and its result is dropped, which needs heap-held job state in `runAndWait` (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~1782-1805); the next render on that thread waits for it, cancellably; (2) a much shorter first pass (one sample, small buckets), which depends on hdMoonray honouring the settings; (3) both. Ask the user which before planning. Also in that gate: `USDRenderMoonRayDeepTest.FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` failed 2 of 12 repeat iterations, with `VolumeCompressionResMergesFogSamples` at 0.125 against 0.01; those belong with the MoonRay deep tolerance flakes for M835 - Gate Flakes And Weak Checks.

### 2026-12-17T03:30:00Z — change-request
- refs: M857
- Test failures in PR CI (debug) of M836 - GUI Watchdog Native Stacks (run 49943820036), a branch that changes only GUI test scripts: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` took 1.97 s against 1 s (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~639) and failed its ctest retry too; `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` worst 0.125 against 0.01 (~3532), passed on retry. The abort one is the uncancellable MoonRay startup M857 - MoonRay Deep Abort Timing Flake is measuring; the volume one belongs with the OpacityOnly flake in M835 - Gate Flakes And Weak Checks. The abort test also failed in PR CI of M834 - Background Render Of Grouped Writes (run 49951675597, 1.52 s then 1.74 s on retry), another branch that does not touch the renderer; main passed CI at the same base f0f9b544e1, so it is load-dependent (four runs sharing runners). Again in M834's PR CI after merging main (run 49967211393: 1.79 s, failed its retry too), alongside a one-off `Backends/NatronUtilityCancelLatency` timeout that passed on retry.

### 2026-12-17T03:10:00Z — change-request
- refs: M835
- Flake, seen again in the gate of M857 - MoonRay Deep Abort Timing Flake (run 49952618548, repeat iteration): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` worst 0.117872 against 0.01 (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~3540). Earlier inbox entries record 0.046 to 0.117 at changing pixels on branches that don't touch the engine; it is not in M835 - Gate Flakes And Weak Checks yet. Add it there: check the sample count and tolerance against the noise of two renders on one owner.

### 2026-12-17T01:20:00Z — change-request
- refs: M836
- Flake: `Tests/gui/m177_background_frozen.py` failed one check in M836 - GUI Watchdog Native Stacks' gate 2 (run 49940112049): "[background render] the pause stopped the render before the end (10 of 10)". The background render finished all 10 frames before the pause took effect. A re-run alone passed. The check races the render speed; make the render long enough, or the pause wait-for-start explicit, so a fast runner cannot finish first.

### 2026-12-17T00:40:00Z — change-request
- refs: M836
- Test failure: `Tests/gui/m114_rebuild_undo.py` fails 9 of 40 checks on the AppImage of run 49922113033 (M749 branch, base 965fcb2ffc), with both main's harness (control run 49938478749) and M836's. After the rebuild the first of four edits is missing (state `(False, True, True, True)`), and the undo/redo checks after it fail in turn. It is not on the list of known main failures (m286, m364, m381); find which change broke it and plan a fix.

### 2026-12-16T21:10:00Z — change-request
- refs: M749
- Test failure, found in the gate of M749 - USDRender Settings Freshness (run 49922113033, branch without M807's teardown rework). `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed in all 4 repeat iterations that ran: the progressive Natron Utility render on lavapipe never converged in 60 s (`Tests/Scene/USDRender_Test.cpp` ~5923), one detached worker was still ending after 60 s (~5832), then a SIGSEGV inside `libvulkan_lvp.so` killed the run in that test or in `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`. Plain ctest passed the same test once. A consultant found no M749 code on this path. Confirmed pre-existing: main f0f9b544e1 fails the same way (control run on a throwaway branch, 2 of 4 iterations, repeat stopped by the crash); M749 with main merged too (run 49934366451). Plan a fix (lavapipe GPU progressive convergence and worker teardown). Also seen in that M749 gate: `USDRenderViewerRefineTest` passed only on retry.

### 2026-12-16T17:40:00Z — change-request
- refs: M363
- Three findings from the review of M363 - Geometry Display Extras on PR #688 were deferred. Each is valid but too big for that PR.
  1. **Template prims block picking:** a click on a template wireframe can't pick through to the displayed geometry behind it. The renderer's pick pass should skip template prims. Today a click on the template picks nothing, which meets the spec.
  2. **Element order recomputed per sync:** `Gui/GeoDisplay.cpp` recomputes the per-partition element order on every sync. It could be cached per partition. This runs on the sync thread, so it costs time but doesn't stall the UI.
  3. **Missing renderers pass the gate silently:** GUI tests that need a renderer the build lacks report SKIP, so the gate passes. Add a gate-wide switch, set in `remote-build.yml`, that turns those SKIPs into failures when the renderer should be present.

### 2026-12-16T15:50:00Z — info
- refs: M363
- Flake: `USDRenderMoonRayDeepTest` failed once and passed on retry in M363 - Geometry Display Extras gate run 49855347701, ctest shard 2. M363 does not touch MoonRay.

### 2026-12-16T13:30:00Z — info
- refs: M363
- M363 - Geometry Display Extras gate 11, run 49832957050:
  - `Tests/gui/m376_geo_playback.py` run 1: "about one refresh per played frame" failed with 51 refreshes over 58 frames. Refresh gaps were p90 89 ms, max 90 ms.
    - It passed in gate 10 on nearly the same code. The dev image had just been rebuilt.
    - Likely a timing flake.
  - Root cause of the M363 heap-corruption crash: a stride bug in the Cycles fork's `ApplyPrimvars` (`src/hydra/util.cpp`).
    - Since the fork's "Use packed_float3 for arrays" change, `Attribute::data_sizeof()` for float3 is 12 bytes. Hydra still converted to 16-byte `float3` and copied `n*16` bytes.
    - So every non-normal float3 primvar that a Cycles material reads overran the heap in release builds; the size check was only an `assert`.
    - This also affects main whenever a material reads a float3 primvar.
    - Fixed on fork branch `natron/m363-primvar-size-check` (624bebc410). The image pin is bumped in M363 - Geometry Display Extras.
    - Other open Cycles fork branches (F24/F26) need this commit when they next bump the pin.

### 2026-12-16T10:40:00Z — change-request
- refs: M363
- New milestone: **Asynchronous Viewer Hover Picks**. The user decided on 2026-12-16 to make this a separate milestone, not part of M363 - Geometry Display Extras.
  - The problem: `SceneViewport::pickHover` → `pickPrimAt` → `runWithEngineContext` → `callOnRenderThread` blocks the GUI thread while `UsdImagingGLEngine::TestIntersection` renders the whole scene. On million-element scenes the M363 gate measured 150–300 ms main-thread gaps, with about 176 ms blocked on the render thread. `SceneHoverThrottle` in `Gui/SceneHover.h` accepts long picks by design, which conflicts with the rule that the UI never stalls.
  - Goal: post hover picks to the render thread (`postToRenderThread`) and deliver results through `postToView`, so the GUI never waits.
  - What it needs:
    - Snapshot the GUI-owned state `SceneViewportRenderer::pick` reads: frustum and camera, guides, volume and box picks, look-through.
    - Define how a click that arrives while a hover pick is in flight is ordered against it.
    - Drop stale results when the pointer has moved.
  - Gate: the M363 million-element windows, run *with* hovering, stay within 100 ms.

### 2026-12-16T01:20:00Z — info
- refs: M363
- Test failures in M363 - Geometry Display Extras full gate runs:
  - Run 49665198656: compile error, `TO_DPIX` undeclared in `Gui/GeoVisualiserPanel.cpp`.
  - Run 49669794811: compile error, `<QImage>` missing in `Tests/Scene/USDPreviewSurfaceStorm_Test.cpp`.
  - Run 49675738920: compile error, unqualified `GarchGLApiLoad`.
  - Run 49678721001: runner OOM at the `Tests` link (`ld` signal 9). A retry built.
  - Run 49681938388 ctest:
    - `GeoDetailTest.GeometryHeadersIncludeNoPxr`: `GeoAttribRamp.h` used `GfVec3f`.
    - `USDPreviewSurfaceStormTest` multiply-on: G and B 0.16, a specular highlight.
  - Run 49681938388 GUI:
    - `m363_visualisers` "Grey Colour visualiser repaints the grid": 0 surface-colour prims.
    - `m363_visualisers` "sizes change widths...": vectors re-authored on a colour change.
    - Million-point main-thread gaps over 100 ms: 194 ms in the template test, 153 ms in the visualiser test.
    - `m376_geo_playback` run 1: 2 refreshes two frames behind, ([(0.804, 21, 19), (1.047, 27, 25)]). This is a new shape, unlike the earlier wrap flake.

### 2026-12-15T23:30:00Z — change-request
- refs: none
- Fix a wrap flake in `Tests/gui/m376_geo_playback.py` (seen in M363 - Geometry Display Extras gate run 49628426895, run 1: `[(2.479, 1, 60)]`). When the sampler misses the timeline sitting on the last frame, the window ends on the loop wrap. `at_end` keeps the sample after the wrap, and the off check (`shown < frame - 1`) doesn't treat the last frame as the one before the first. The refresh was correct. Fix: count `frame == FIRST and shown == LAST` as one behind, or drop samples after the wrap. No product change.

### 2026-12-15T23:10:00Z — info
- refs: M363, F25
- Test failures: (1) M363 - Geometry Display Extras Phase 1 gate run 49628426895: `Tests/gui/m363_template_display.py` "the template draws as a wireframe" 2 fails (label kinds empty); `Tests/gui/m376_geo_playback.py` run 1 one refresh off the timeline frame ([(2.479, 1, 60)]) — being checked against the template per-frame hold. (2) F25 - Overlay Flow m435 GUI re-gate run 49657982490: `roto-splinewarp-panels` "found the rendered corner" fails with the redesigned test geometry (test-only).

### 2026-12-15T22:40:00Z — info
- refs: none
- Flaky test: `ParticleSolverGpuGraphTest` failed in ctest shard 1 of F25 - Overlay Flow gate run 49625592939 (release) and passed on rerun. F25 does not touch the particle solver.

### 2026-12-15T22:30:00Z — info
- refs: F25
- Test failures (F25 - Overlay Flow, GUI re-gate run 49654269618 against build run 49625592939): `Tests/gui/m435_overlays_through_warps.py` `roto-splinewarp-panels` 4 fails — clicks and rubber bands on Roto's drawn (warped) corner select nothing, both via fall-through and with Roto owning the slot; `roto-splinewarp` "drawn top edge within 1 px" missed by 1.6 px (passed 28/28 on the previous run of the same code, so possibly a flake). Being diagnosed on the Feature branch.

### 2026-12-15T21:45:00Z — info
- refs: F25
- Test failure (F25 - Overlay Flow, UAT round 1 gate run 49625592939, GUI group 4): `Tests/gui/m435_overlays_through_warps.py` section `roto-splinewarp-panels` failed "the rubber band start (751, -40) is in the viewer". It is a test-geometry bug in the newly added section: the band starts ~80 px above a corner sitting 42 px below the viewer's top edge. Every other section passed. A test-only fix is in progress on the Feature branch; no product code is implicated.

### 2026-12-15 — change-request — Backends/NatronUtilityCancelLatency passed only on retry
- **refs:** M835
- **from:** natron-executor-7

M783 - Scene Ray Cast's final PR CI (run 49462813286, 6b64c7eba6) passed `Backends/NatronUtilityCancelLatency` only on ctest retry. M783 touches no backend cancel code. Add to M835 - Gate Flakes And Weak Checks.

### 2026-12-09T17:30:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `PhotoFilterPerf.Query100kUnder200ms` (`Tests/PhotoFilter_Test.cpp:603`) fails in parallel ctest runs on CI runners and passes on the serial rerun. It failed in M861 - Photo Default Raw Take's gates 48320354000 and 48343612350: the unfiltered 100k query took 554 ms against a 200 ms budget, while the filtered query took 184 ms. A wall-clock budget on shared runners is a timing gate. Measure it in a bench instead, or check the query plan or complexity rather than milliseconds.

### 2026-12-10T00:30:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): the NatronUtility suites fail under parallel load and pass on rerun. Four gates or PR CI runs have hit this on 2026-12-08/09:
  - `NatronUtilityAovFilm` and `NatronUtilityCancelLatency` timed out at 300 s in F26 gate 48168001386.
  - `NatronUtilityRasterPart4` and `NatronUtilityAovFilm` timed out at 300 s in M545 gate 48319779093.
  - `NatronUtilityRasterPart4` timed out at 300 s in the F26 sync gate 48342902955.
  - `NatronUtilityCancelLatency.AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4` (RasterFilm, 68 s) failed in F26 PR CI 48392043841.
- Raise these suites' timeouts, run them serially (`RUN_SERIAL`), or make the latency bound load-independent.

- 2026-12-10 — **Flake (natron-executor-7):** `ParticleSolverGpuGraphTest` timed out (300 s) in PR #635 CI run 48392043841 attempt 2 after passing in attempt 1, same SHA (c4a5ed45b8). Load-dependent; alongside the known NatronUtilityCancelLatency timeout.

- 2026-12-10 — **Flake (natron-executor-7):** `Backends/NatronUtilityCancelLatency` in PR #635 CI run 48392043841 (c4a5ed45b8): failed in attempt 1 (279 s) and timed out in attempt 2 (300 s); both passed the job's serial re-run (131 s, 140 s). Already in M835 - Gate Flakes And Weak Checks. `ParticleSolverGpuGraphTest`'s attempt 2 timeout, filed above, also passed the serial re-run (87 s).

- 2026-12-10 — **Flake (natron-executor-7):** `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed (`Tests/Scene/USDRenderMoonRay_Test.cpp:3391`: worst pixel difference 0.0579 against 0.01, at pixel 9,5 — an image difference, not timing) in PR #652 CI run 48456722640 attempt 1 (a8a3c5f848, a CI-script-only change), then passed the job's serial retry. A different case from M857 - MoonRay Deep Abort Timing Flake, same suite.

- 2026-12-10 — **Flakes (natron-executor-7), M862 - Stills Crop Node's remote gate 48458643631 (release, ee710292d0):** all three passed the job's serial retry.
  - `PhotoFilterPerf.Query100kUnder200ms`: the unfiltered query took 678.3 ms against 500 (`Tests/PhotoFilter_Test.cpp:603`). Recurrence.
  - `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull`: worst pixel difference 0.0457 against 0.01, at pixel 20,19. Second time today at a different pixel (also PR #652's CI, 0.0579 at 9,5), so the render is not repeatable; likely a real nondeterminism in MoonRay deep fog coverage.
  - `NatronUtilityRasterPart4`: timed out at 300 s in the parallel run, 106 s alone.

### 2026-12-13T18:15:00Z — change-request
- refs: none
- Flake (for M835 - Gate Flakes And Weak Checks, which already lists this test): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed again, in M862 - Stills Crop Node's remote gate run 48478350326 (release "Test · 2 of 2", c0023a3f27), on the first run and on ctest's retry. Same symptom: `Tests/Native/WarpChainAbortLatency_Test.cpp:641`, "Roto never reached RotoFeatherRows" (`probe->units == 0`). M862 touches no Roto or abort code; every other test and all four GUI groups passed. Third recorded occurrence (after F24 and M445 - USDOpenPBR Node), and the retry did not save it, so it now fails gates outright.

### 2026-12-13T19:10:00Z — change-request
- refs: none
- Follow-up from M545 - Pyro Collisions' review (PR #655, e1f5af1cbe), for a later F35 - Pyro / E22 - Simulation And Solvers task:
  - Closed ground planes snap to the nearest velocity face (`pyroGroundPlaneWalls`, `Engine/Geo/Pyro/PyroCollision.cpp`), so a plane at index 3.2 makes cell 3 (70% fluid) fully solid and overrides the SDF's partial face. Closing only cells wholly past the plane (`lo = floor(index + 0.5)`, mirrored for Closed Above) would let the rasterised SDF handle the cut cell; it leaks at most one cell where no scalar tile exists.
  - In velocity face tiles with no scalar tile, velocity faces past a plane are never reset, so advection near the floor can sample tangential velocity from below the plane (pre-existing, not a pressure leak).
  - No test covers rejecting a scalar VDB under the collider velocity name (`vectorGridOf`, `PyroCollision.cpp:293`).

### 2026-12-13T19:55:00Z — change-request
- refs: none
- Follow-up from M545 - Pyro Collisions (gate 49178666363), possibly a design question for the user: after undo (or reconnecting an input) back to an earlier PyroSolver state, the viewer shows the smoke from the engine geometry cache but the Field/Collision guide is empty ("No guide: the frame is not solved, or no longer held in memory") until Reset Simulation. Cause: `PyroSolver::onNodeHashChanged` → `GeoSimCache::retainHash` drops other hashes' series, while the engine cache still answers for the old hash, so `renderGeometry` never runs. Options: let the guide read the field back from the engine cache, or keep a small number of recent hashes in the sim cache. Not blocking M545; the GUI check now resets explicitly.

### 2026-12-13T12:00:00Z — change-request
- refs: none
- Flakes (natron-executor-2, likely for M835 - Gate Flakes And Weak Checks), seen in M852 - Utility Renderer Points' remote gate 48484036067 (74dc20013a, 2026-12-10):
  - `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed in ctest shard 1 (another MoonRay deep case; `OpacityOnlyGivesFogTheCoverageOfFull` is already filed).
  - `Backends/NatronUtilityCancelLatency` timed out in ctest shard 2 (same pattern as the F26 / PR #635 entries).

### 2026-12-13T12:30:00Z — change-request
- refs: none
- Test failure (natron-executor-2): `USDRenderViewerRefineTest.AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass` failed at `Tests/Scene/USDRender_Test.cpp:4863` (57 samples instead of 64, same on ctest's retry) in M852 - Utility Renderer Points' gate 48484036067 (74dc20013a). The test renders only with Cycles and M852 touches no Cycles path, so it is likely on main too; check main before attributing it.

### 2026-12-14T03:10:00Z — change-request
- refs: none
- Follow-up from M841 - Pyro Timeline Cache Display's review (PR #656): `GeoSolverEnd` has the same commit race PyroSolver had. Its `_simCache` insert, `retainOnly` and `recordOutput` (`Engine/Nodes/Loop/GeoSolverEnd.cpp` ~890-894) are not synchronised with `resetSimulation` or `onNodeHashChanged`, so a reset or edit landing while a frame finishes can put the old series' frames back in the cache and on the timeline. PyroSolver's fix (778b5ca392 on milestone/m841-pyro-timeline-cache-display: `commitOutput` under a commit mutex, refusing stale generation/hash) carries over directly. Small E22 / E14 task with a native test via the triangle hook, as `PyroSolverTest.AResetDuringAFrameKeepsNoFrameOfTheOldSeries` does.

### 2026-12-13T23:10:00Z — change-request
- refs: M845
- Test failure (flake): `USDTexturePaintSyncTest.PenUpLandsIdleBeforeItsPagesSync` failed in remote run 49202647171 (fast, lavapipe, on milestone/m845-gpu-clone-and-smear-brushes 4f5e7d955c): `Tests/Scene/USDTexturePaint_Test.cpp:7941` expected millisSince(penUp) < 3000, actual 3410 ("the pen-up lands without waiting for its pages"). Wall-clock bound on a shared CI runner; the change under test (delivery counters) does not touch that path. Owner M845 - GPU Clone And Smear Brushes; consider a non-timing assertion.

### 2026-12-14T04:10:00Z — change-request
- refs: none
- New milestone for F35 - Pyro / E22 - Simulation And Solvers, from M547 - Pyro Look And Post-Process: "Pyro Volume Material Shadows And Create Material". (1) Add Shadow Color, Shadow Density and Ambient Shadow Scale controls to `USDVolumeMaterial` (`Engine/Nodes/Scene/USDVolumeMaterial.cpp`) with a mapping per renderer: Cycles (a light-path "is shadow ray" mix on density and colour), Storm (`natronVolume.glslfx`), MoonRay (check whether BaseVolume has a shadow-only input; unverified). (2) A Create Material button on PyroBakeVolume and PyroSolver's Look tab that creates a `USDVolumeMaterial`, fills Material Path (added in M547.P1.T3) and links the pyro shadow knobs to the material's by expression. Until this lands, the pyro shadow knobs are inert. Verify with Cycles/Storm renders of a shadowed smoke column.

### 2026-12-14T04:40:00Z — change-request
- refs: none
- New small milestone (user decision 2026-12-14, from M547 - Pyro Look And Post-Process): "Viewer Purpose Defaults". Change the scene viewer's purpose defaults to the M229 - 3D Viewer Guides And Display design: proxy on, render off, guide off (`Gui/SceneViewport.cpp` ~1545-1547 `showProxy`/`showRender`/`showGuidePurpose`; the menu ~21240-21256, `Gui/SceneDisplayBar.cpp` ~161). Today render and guide default on, against M229's "proxy on, render off, guide off" (`M229-3d-viewer-guides-and-display.md:47`). Motivation: M547's Max Vis Resolution now authors a render-purpose full volume plus a proxy-purpose preview; with render on by default the viewer draws both. It changes every scene's default display, so it lands and gets tested on its own. Check default-plus-proxy bounding-box caches (`SceneViewport.cpp` ~4860, `SceneDrawBoxes.cpp` ~1734) and any GUI test that relies on render-only prims showing by default.

### 2026-12-14T05:00:00Z — change-request
- refs: none
- New milestone (natron-executor-2, from M852 - Utility Renderer Points): **Cycles Coloured Points Heap Corruption**. The prebuilt hdCycles (Cycles fork, `.local/forks/cycles`, built into the dev image) corrupts the heap when it renders a UsdGeomPoints prim with vertex `primvars:displayColor` and a bound material: M852's gate 49208827588 (b9cf882e50) aborted with `malloc(): invalid size (unsorted)` inside hdCycles' rprim sync (`HdPrimvarsSchema::GetPrimvarNames` → `UsdGeomPrimvarsAPI::GetAuthoredPrimvars`), right after a plain-spheres case (no displayColor, no material) rendered and released cleanly; the earlier abort was `free(): invalid next size (fast)` in ~UsdStage at release. Suspects: vertex displayColor → `ATTR_STD_VERTEX_COLOR` in `src/hydra/pointcloud.cpp:148-150` / `src/hydra/util.cpp:283-284` (size checked only by assert), point-cloud attribute packing in `src/scene/geometry_attributes.cpp`. Users rendering coloured particles in Cycles hit this. Goal: find and fix it in the fork, rebuild the image, and restore colour parity in `Tests/Scene/NatronUtilityPointsParity_Test.cpp` (M852 narrowed it to uncoloured spheres, user decision 2026-12-13). Epic E19 or the Cycles epic.

### 2026-12-14T06:00:00Z — change-request
- refs: none
- Deferred review finding from M852 - Utility Renderer Points (PR #654, comment 4868025326, low): the GPU tracer's `entry.points` (host copy of each point's centre and radius, duplicating the shade table's rows) is not counted in the GPU memory budget checked in `GpuTracer::updateScene`. Count it, or read the shade table instead of keeping a copy. (`entry.boxes` staging is already released after the build.)

### 2026-12-14T07:00:00Z — change-request
- refs: none
- Flake (natron-executor-2, likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest` failed and passed on retry in M852 - Utility Renderer Points' remote gate 49216251270 (f08761c2f9, ctest shard 1).

### 2026-12-14T09:10:00Z — change-request
- refs: M835
- Flakes in M547 - Pyro Look And Post-Process's gate 49221137005 (release, both passed on ctest's retry): `NatronUtilityRasterPart4` timed out at 300 s once; `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` failed once (the known Roto abort flake, also in M862's gate 48478350326). M547 touches neither.

### 2026-12-14T11:40:00Z — change-request
- refs: M835
- Flake in M547 - Pyro Look And Post-Process's gate 49229751942 (release): `USDRenderMoonRayDeepTest` failed once and passed on ctest's retry. M547 does not touch MoonRay deep rendering.

### 2026-12-14T12:30:00Z — change-request
- refs: M835
- New flake: `USDRenderMoonRayLooksTest.GoldenProcedurals` failed once in M859 - MaterialX Translation Cost's release gate 49236266224 (shard 2) because MoonRay's render process crashed ("Arras session stopped, compExited: mcrt exited due to signal 11", after a clientSocketError), so `renderRoI` returned no plane; ctest's retry passed with the same golden. M859 changes only the in-process MaterialX document builder and its translation output is byte-identical (no fixture changed), so the crash is in mcrt. Worth a stack from mcrt if it recurs.

### 2026-12-14T13:20:00Z — change-request
- refs: M835
- `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed both attempts in M859 - MaterialX Translation Cost's debug gate 49236407784 (worst alpha difference 0.0587 at (10,19), then 0.0580 at (11,26), limit 0.01; ctest-shard1.log 2376 and 330391), and failed once (passed on retry) in M547 - Pyro Look And Post-Process's release gate 49229751942. The scene (`deepScene`, Tests/Scene/USDRenderMoonRay_Test.cpp ~2833-2875) uses `dwaLook` surfaces and a native MoonRay `BaseVolume` fog, nothing through the MaterialX translator, so neither branch causes it. Looks like a stochastic bias in the opacity-only deep render, worse in debug; check its sample count or tolerance against main. `NatronUtilityRasterPart4` also timed out at 300 s again in the same debug gate (passed on retry).


### 2026-12-14T09:40 — change-request — refs: M835
WarpChainAbortLatencyTest failed once and passed on ctest retry in M547 - Pyro Look And Post-Process gate g10 (release, shard 2, branch milestone/m547-pyro-look-and-post-process at 3b7915cd75). Same Roto abort-latency flake already filed from M862 - Stills Crop Node; add this occurrence to M835 - Gate Flakes And Weak Checks.

### 2026-12-14T12:00:00Z — info
- refs: M845
- Test failures in remote run 49257444584 (fast, lavapipe, milestone/m845-gpu-clone-and-smear-brushes 9dd570bbb7), all regressions from that branch's own changes and being fixed in M845 - GPU Clone And Smear Brushes: USDTexturePaintTest.DirectPenStrokeLaidBetweenPointsNeverRestarts (node stays baking while the pen is held; ctest timeout), USDTexturePaintTest.AMoveAfterTheLastPaintFinishedIsPaintedWithoutTheMainThread and .AnAbortEndsAnInStrokePaintWaitingForThePen (new tests of the in-stroke baker wait, c3e389136a); GUI m710_stale_cue_hud (3D view 132 px in a 200 px pane, cue not shown), m709_unthreaded_viewer_close (context loss sets no engines aside), scene_viewer_budget ("[out of view] Polygon Limit 5600, framed": a demoted unit nearer than a kept one; cause under investigation, may predate the branch).

### 2026-12-14T12:30:00Z — change-request
- refs: none
- Test failure (flake, passed on ctest's rerun): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` in remote run 49269360550 (fast, lavapipe, milestone/m845-gpu-clone-and-smear-brushes 64556ea9fa): `Tests/Native/WarpChainAbortLatency_Test.cpp:641` expected probe->units > 0, actual 0 — "Roto never reached RotoFeatherRows". The probe depends on the render reaching a stage before the abort; looks timing-dependent. Worth a milestone to make the probe deterministic.

### 2026-12-14T14:30:00Z — change-request
- refs: none
- Test failures predating M845 - GPU Clone And Smear Brushes' present work, seen on ship/f11-based builds (remote runs 49257444584, 49269360550, 49287161354 on d3cbd8f0a9 and later): `Tests/gui/m600_viewer_playback.py` "pass 1: no frame skipped" and "frames come at the project rate (mean ~56 ms, budget 46 ms)" on CI llvmpipe; `Tests/gui/scene_viewer_budget.py` "[out of view] Polygon Limit 5600, framed: no kept unit is farther than a demoted one" (fixed on main by #612; F11's branch needs main merged). The m600 rate miss needs a look at whether the budget suits llvmpipe or playback is slow on F11's branch.

### 2026-12-14T13:30 — change-request — refs: M835
USDRenderMoonRayDeepTest failed once and passed on ctest retry in M548 - Pyro Quick Setups And Checkpoints gate g2 (release, shard 1, run 49291897870, branch milestone/m548-pyro-quick-setups-and-checkpoints at ed424e6d83). Same MoonRay deep test already filed from M859 - MaterialX Translation Cost (debug, failed both attempts there); add this occurrence to M835 - Gate Flakes And Weak Checks.

### 2026-12-14T19:30:00Z — info
- refs: none
- Flake: `RenderIsolation` failed once and passed on ctest retry in M776 - Asset Cache Resilience gate run B (remote fast, shard 2, run 49316535667, milestone/m776-asset-cache-resilience at f8ca556563). The change under test only touches asset caching, so it is unrelated.

### 2026-12-14T17:10 — change-request — refs: M835
RenderIsolation failed once and passed on ctest retry in M548 - Pyro Quick Setups And Checkpoints gate g5 (release, shard 2, branch milestone/m548-pyro-quick-setups-and-checkpoints at 77cf52baa0). Add to M835 - Gate Flakes And Weak Checks.

### 2026-12-14T16:30:00Z — info
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both attempts in M776 - Asset Cache Resilience gate run C (remote fast, shard 2, run 49323580741, f26fb320b5): worstDeep 0.0807 vs bound 1.5*repeatDeep+2e-3 = 0.0231. The run only moved the lensfun pin; MoonRay is from the unchanged dev image.

### 2026-12-14T19:40 — change-request — refs: M835
USDRenderMoonRayDeepTest failed both attempts in M548 - Pyro Quick Setups And Checkpoints gate g6 (release, shard 1, run 49331553520, branch milestone/m548-pyro-quick-setups-and-checkpoints at de8002ed05; the branch touches no MoonRay code). Same test filed earlier from M859 - MaterialX Translation Cost (debug, both attempts) and M548 g2 (passed on retry); it is now failing outright in release too. Add to M835 - Gate Flakes And Weak Checks.

### 2026-12-14T17:40:00Z — info
- refs: none
- Flake, now frequent (likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both attempts again in M776 - Asset Cache Resilience's re-gate (run 49335287459, 7721deb93f, remote fast shard 2). The result is the same worstDeep 0.0807453 as in run 49323580741, against a bound of about 0.0231. M548 - Pyro Quick Setups And Checkpoints' run 49331553520 failed it as well. Gate runs A and B on the same M776 base passed it, so it varies by runner rather than by branch. `USDRenderViewerRefineTest` also failed once in this run and passed on retry.

### 2026-12-14T19:30:00Z — change-request
- refs: none
- Test failure (flake, again): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort`, "Roto never reached RotoFeatherRows" (`Tests/Native/WarpChainAbortLatency_Test.cpp:641`), remote run 49343117948 on milestone/m845-gpu-clone-and-smear-brushes 0756ae356b. The code under test hasn't changed there. Second sighting today after run 49269360550; see the earlier entry.

- 2026-12-14 — **Flake (natron-executor-7):** `GeoWrangleGpuTest` failed and then passed on retry in M548 - Pyro Quick Setups And Checkpoints' release gate 49343956030 (0f1437d142, shard 1). M548 touches no GeoWrangle code. For M835 - Gate Flakes And Weak Checks.

### 2026-12-14T10:00:00Z — change-request
- refs: M483, M485, M488
- Naming decision (user, 2026-12-14, recorded in M482 - Geometry VOP Node's Decisions): kernel graph containers are `<Context>KernelGraph` — `ParticleKernelGraph` (not PopVOP), `ImageKernelGraph`, `ChannelKernelGraph` — and inner nodes use plain names (Read Attribute, Write Attribute, Read From Input, Context, Code, Select, Group, If, For Loop, While Loop). Update M483 - Particle VOP Node, M485 - Image VOP Node and M488 - Channel Operators And Channel VOP (and consider renaming those milestones away from "VOP").

### 2026-12-14T00:00:00Z — change-request
- refs: M548
- Follow-up from M548 - Pyro Quick Setups And Checkpoints' review (PR #661, finding 5, deferred): the scope edge case "a Quick Setup run with no PyroSolver selected creates one" works only in the engine. `PyroQuickSetupCommand` accepts a null anchor, but the only way to run a setup is the menu on an existing PyroSolver, so nothing in the GUI reaches that path. Add a node-graph entry point, for example a Pyro Quick Setups submenu in the graph's right-click or Tab menu, that runs a setup with no solver selected. It needs UI screenshots for sign-off. Until then, `Engine/Nodes/Pyro/docs/PyroSolver.md` describes a path the GUI can't reach: fix the sentence or land the entry point. Belongs to F35 - Pyro, or a small follow-up after it.

### 2026-12-14T20:00:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: New milestone "NodeGroup Input Order Survives Load". A Group's input order comes from the order its Input nodes are activated, and projects save a group's nodes sorted by script name (Serialization/Yaml/NodeYaml.cpp `sortedByScriptName`/`readNodeMap`), so any Group whose Input nodes' names sort out of input order (e.g. "Source" then "Second") has its inputs swapped after save and load. Fix: serialise an explicit input index on Input nodes (or the group's input order) and restore it on load; regression test with a two-input group named out of alphabetical order. M482 - Geometry VOP Node works around it by naming its Input nodes Input1/Input2.

### 2026-12-14T20:30:00Z — change-request
- refs: none
- Node docs still name another application: `Engine/Nodes/Time/docs/TimeWarp.md` (~57-70) and `Engine/Nodes/Time/docs/Retime.md` (~94-113) carry "Port audit (every OFX and Nuke control)" tables and "Differences" paragraphs comparing with Nuke. Node docs must not mention it; port audits belong in reports. Found while M753 - Time Nodes On Geometry edited those pages. Remove the tables and comparison paragraphs (keep any default or behaviour fact as a plain statement), and grep `Engine/Nodes/**/docs/*.md` and tooltips for other such mentions in the same sweep.

### 2026-12-14T21:00:00Z — change-request
- refs: M845
- Test failure: `USDTexturePaintTest.PenStrokesTheGpuLaidCountAsFallbacksWhenTheStrokeFallsBack` failed twice in a row (once on its retry) in remote run 49360837743 on milestone/m845-gpu-clone-and-smear-brushes 86c5e202ff, at `Tests/Scene/USDTexturePaint_Test.cpp:2632`: gpuDabStrokes was 26, expected 25. One pen stroke was counted twice. M845 - GPU Clone And Smear Brushes is fixing it in-lane.

- 2026-12-14 — **Flake (natron-executor-7):** `USDRenderMoonRayDeepTest` failed and then passed on retry in M548 - Pyro Quick Setups And Checkpoints' gate 49359201667 (bf25803577). It also failed both attempts in that milestone's g6 earlier today. M548 touches no MoonRay code. For M835 - Gate Flakes And Weak Checks.

### 2026-12-14T23:30:00Z — change-request
- refs: M734
- from: natron-executor-2
- body: Flake: `USDComponentThumbnailTest` failed once and passed on retry in the M734 - Viewer Camera Controls gate (run for 2eca939661, ctest shard 2). Unrelated to M734 (viewer top bar only). Investigate if it recurs.

### 2026-12-14T20:55:00Z — info
- refs: none
- `USDRenderMoonRayDeepTest` failed again in M777 - Scalar Primvars And MoonRay Unwrap gate g3 (release shard 2, run 49367538927) and passed on retry. Same cross-branch flake as the two earlier entries today; this run used the new openmoonray pin 0e88b18.

### 2026-12-15T00:30:00Z — change-request
- refs: M734
- from: natron-executor-2
- body: Failure (not M734's — the branch changes no Engine code): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` and `.VolumeCompressionResMergesFogSamples` failed twice (incl. retry) in the M734 - Viewer Camera Controls gate on 15d8928edf (main dd30622e55 merged in): Tests/Scene/USDRenderMoonRay_Test.cpp:3391 worst 0.1166 vs 0.01. Earlier MoonRay deep failures passed on retry (flake); this one did not. Check main for a regression.

### 2026-12-14T21:50:00Z — info
- refs: none
- Flakes (natron-executor-6), both passed on ctest's serial retry, in M826 - Raster In The Region Recorder's remote gate 49362386837 (34e62deeb1, ctest shard 1). Neither suite is touched by M826 (GPU region recorder and StagedImageEffect only). (1) `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull`: worst pixel difference 0.117 against 0.01 at pixel 9,20 (`Tests/Scene/USDRenderMoonRay_Test.cpp:3391`), a third different pixel after the two already filed, so still a non-repeatable fog-coverage render. (2) `USDRenderViewerRefineTest.AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass`: 57 refinement samples instead of 64 (`Tests/Scene/USDRender_Test.cpp:4829`), the same 57 as natron-executor-2's entry for M852's gate, but here it passed on retry. Likely for M835 - Gate Flakes And Weak Checks.

### 2026-12-15T01:30:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: Flake: `USDRenderMoonRayDeepTest` failed once and passed on retry in the M664 - Delegate Light Unit Parity gate on e589f9ce44 (same suite as the main-side failure filed from the M734 gate).

### 2026-12-14T22:00:00Z — change-request
- refs: M845
- Test failures in remote run 49392396971 (milestone/m845-gpu-clone-and-smear-brushes adec3cfeb0):
  - `USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples` failed on the first run and again on its retry at `Tests/Scene/USDRenderRefine_Test.cpp:229`, with `result.engineLost` true. This branch didn't change MoonRay or that test.
  - `Tests/gui/m709_unthreaded_viewer_close.py` failed "[float] floatPane returns within 100 ms (113.0 ms)". It passed in earlier M845 gates; M845 - GPU Clone And Smear Brushes is checking whether its native-window change slowed the float.

### 2026-12-14T23:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Nodes built from a network of other nodes (NetworkBuilder, e.g. USDMaterialBuilder) open their properties panel on the Node tab, because their own knobs are created after the Node page. M482 - Geometry VOP Node fixed it for GeoKernelGraph only by moving its Controls page to index 0; apply the same to USDMaterialBuilder (or fix it once in Node::initializeKnobs).

### 2026-12-14T23:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Test failures in the M482 - Geometry VOP Node gate on 86ae4a08e4 (fixed on the branch): KernelContextNodesTest and KernelGroupTest (test expectations), GUI geo_kernel_graph_workflow.py, kernel_group_ports.py, geometry_toolbar_menu.py. Recorded per the file-every-failure rule; no main-side action.

### 2026-12-14T22:30:00Z — change-request
- refs: M845
- New milestone: **Live Paint Latency Targets** (Epic E9, Feature F11 or after it).
- **Goal:** every texture-paint brush meets the p95 targets on the per-brush GPU-VM bench (`Tests/gui/m819_paint_perf.py`, RTX 3060 at 60 Hz): pen-down ≤ 33 ms, move ≤ 33 ms, pen-up ≤ 50 ms. Smear's pen-down is exempt. The user's 2026-12-07 move target was 16 ms. M845 measured against 33 ms.
- **Where M845 left it** (bench 16, cloud-gpu-20261214T214526Z, see M845's Decisions):
  - Move p95 is 36-55 ms.
  - Pen-down is 34-41 ms on Eraser, Clone and Blur, and 68 ms on RevealBase.
  - Pen-up on ClonePaint is 51 ms.
- **Known causes:**
  - A one-sample stroke lag. The user decided to keep it: the curve's last segment needs the next sample.
  - A vsync wait of up to one period between a finished live frame and its swap.
  - Fresh-row strokes cost more.
  - RevealBase reads its base pages at pen-down. A hover-time warm-up needs the cursor's mesh position.
  - Smear still uses two submits per lay.
- **Candidates:**
  - Compose live frames just before vsync, letting a newer frame replace the waiting one.
  - Warm RevealBase's base pages on hover.
  - A single submit for Smear.
- **Constraints:** no swap-interval or vsync changes; no extra VRAM copies of the painted state; the viewer shows data exactly.

### 2026-12-15T00:40:00Z — info
- refs: none
- Flake (natron-executor-6), passed on ctest's serial retry in 49.75 s, in M826 - Raster In The Region Recorder's final gate 49401410152 (1b406a1f87, ctest shard 2): `NatronUtilityRasterPart3` hit the 300 s suite timeout. Its first four cases took 111 s, 30 s, 27 s and 39 s under 4-way ctest load, and the watchdog caught `AFirstRasterFrameWithShadowsOrBouncesTracesAsRayMode` inside lavapipe compiling the Wavefront kernel (`lvp_CreateComputePipelines` → `nir_opt_loop_unroll`, from `WavefrontGpu::WavefrontGpu`). A suite this close to its timeout under load should be split further or the Wavefront pipeline shared across cases. Likely for M835 - Gate Flakes And Weak Checks.

- 2026-12-14 — **Flake (natron-executor-7):** `USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples` failed and then passed on retry in F35 - Pyro's ship gate 49420331993 (91ce824768). F35 touches no MoonRay code. For M835 - Gate Flakes And Weak Checks.

### 2026-12-15T00:45:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Flake/regression: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed in the M482 - Geometry VOP Node gate on c7ad88725d (M482 touches no MoonRay code); same suite as the main-side failure filed from the M734 and M664 gates.

- 2026-12-14 — **Flake (natron-executor-7):** `USDRenderMoonRayDeepTest` failed and then passed on retry in F35 - Pyro's ship gate 49430526466 (756dd1efc2). It is the third Pyro gate today to hit it. For M835 - Gate Flakes And Weak Checks.

### 2026-12-15T02:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Flakes in the M482 - Geometry VOP Node gate on 96c668cd03 (passed on retry): `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` and `NatronUtilityRasterPart4`. Same gate also failed `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` on retry (main-side MoonRay deep failure already filed).

### 2026-12-15T01:30:00Z — change-request
- refs: none
- New milestone (natron-executor-6, from M467 - LensFlare GPU Ghosts, user decision 2026-12-15): **LensFlare GPU Depth Visibility.** Goal: when LensFlare's Depth input is connected (USD-light occlusion from M470 - LensFlare From USD Lights, read on the host in `LensFlare.cpp` ~1754-1785), keep the node on the GPU by reading the depth image in the same region and computing each light's visibility in a kernel, instead of refusing GPU placement. Context: M467 refuses the GPU when Depth is in use (`canRenderOpOnGpu`, `NoGpuPath`); the prepare hook from M826 - Raster In The Region Recorder (`prepareOpGpu`) runs before recording, and the aperture inputs already read on the GPU through `getOpGpuInputRoI`/`Layer` (M467.P3.T4). Deps: M467. Feature: F31 - Lens Flares or after it lands.

### 2026-12-14T23:30:00Z — change-request
- refs: M783
- Follow-up from M783 - Scene Ray Cast: its gate asked for a timing line on the full Island scene (build a caster plus 10k rays, cold and warm). The 15 GB dev host can't produce it: `Usd.Stage.Open` with every payload loaded was OOM-killed after about 2 minutes, before any ray-cast code ran. Run `tools/bench/scene_ray_caster_island.py` (set `BENCH_STAGE` to `island.usda`) under NatronRenderer on the GPU host, or on a high-RAM cloud VM, and add the line to PR #670 or the milestone's Decisions. That also tests the Assumption that per-prototype BVH sharing keeps memory proportional to unique prototypes. Partial results on the dev host, warm times 0.08-0.12 s: Lobby 5.17 s cold (270 BVHs), isDunesB 9.36 s cold (1392 BVHs), isCoastline 4.13 s cold (7 BVHs).

### change-request — 2026-12-15 — natron-executor-3
refs: M845
**3D View Shows Only Current-Camera Frames** — while a render for a new camera or viewport size is pending, the 3D view keeps the previous frame, stretches it to the current viewport (`presentRenderTarget`) and draws current-camera overlays on top. That is a display-only transform of stale data, against "the viewer shows data exactly". It predates M845 - GPU Clone And Smear Brushes (same on `ship/f11-texture-painting`); found in PR #671 review. Goal: never show a frame placed for another camera or size as the scene. Candidates: show the old frame only at its own camera with a stale cue (overlays drawn at that camera), or show the background until the new frame lands, without flashing on every tumble/resize frame. Needs a design decision.

### change-request — 2026-12-15 — natron-executor-3
refs: M845
**Sharpen Tool Button For Texture Paint** — no viewer toolbar action sets `eRotoToolSharpen` in 3D texture painting (also on `ship/f11-texture-painting`), so the user can't pick Sharpen there and the per-brush bench (`Tests/gui/m819_paint_perf.py`) can't cover it. Sharpen's GPU path landed in M845 - GPU Clone And Smear Brushes. Add the tool button (next to Blur, as the 2D roto toolbar does), then add Sharpen to the bench's brush map and its visibility and zero-fallback checks.

### 2026-12-15T09:00:00Z — info
- refs: none
- Flake (natron-executor-6), passed on ctest's serial retry, in M467 - LensFlare GPU Ghosts' remote gate 49486800093 (c7d8f277d7, ctest shard 1): `USDComponentThumbnailTest.AKnobChangeCancelsTheWriteThumbnailInFlight` saw 2 renders instead of 1 (`Tests/Scene/USDComponentThumbnail_Test.cpp:1267`), a cancellation race in the thumbnail write. M467 touches no USD code. Likely for M835 - Gate Flakes And Weak Checks.

### 2026-12-15T16:00:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: USDAssignMaterial with a blank Prim Pattern binds nothing and says nothing (`Engine/Nodes/Scene/USDAssignMaterial.cpp:780`, warnings at :953/:958 are inside the non-blank branch). Add a warning ("Prim Pattern is empty: the material is bound to nothing") and a test; consider a match-everything default. Found in M664 - Delegate Light Unit Parity UAT, where it made renderers look 1.5x/0.37x apart.

### 2026-12-15T16:00:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: New milestone candidate "Consistent No-Material Fallback": geometry with no bound material renders at different levels per renderer — Storm (≈0.5 grey, 2.7x a default PreviewSurface), Cycles (≈4x, hdCycles default surface from object colour) and Natron Utility (0.18 grey diffuse/π, matches a default USDPreviewSurface). Make Storm and Cycles fall back to the same 0.18 diffuse/π surface (Storm scene-index filter beside StormLightUnitsFilter; Cycles fork default or a Natron-side filter), plus a DelegateLightLevels unbound-card case.
- Flake (natron-executor-4, likely for M835 - Gate Flakes And Weak Checks): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed both attempts in M777 - Scalar Primvars And MoonRay Unwrap's PR CI (PR #664, run 49538740955, fda19b05fd, Test job): rmse 0.00142882 against 6e-4 (`Tests/Scene/USDRenderMoonRay_Test.cpp:3750`). Another case in the same nondeterministic MoonRay deep suite; M777's remote gate on the same pin passed this suite. Re-ran the failed job.

### test-failure — 2026-12-15 — natron-executor-3
refs: M878
Gate run 49544606585 (milestone/m878-scene-index-material-bindings at 646e044847: F11 + main merged + M878):
- `USDRenderMoonRayDeepTest` passed only on retry (flake).
- `USDComponentThumbnailTest` failed twice.
- `scene_live_texture_udim.py`: 2 checks failed (tile 1001 never green).
- `m361_geo_pick.py`: 1 check failed (hover highlight).
- `m878_scene_index_binding.py`: 2 checks failed (tilt, unbaked stroke).
- `node_icons_present.py`: 1 check failed (missing Modify icons; fixed in 357e8a2b02).

All except the flake are being fixed in M878 - Scene Index Material Bindings.

### 2026-12-15T19:30:00Z — info
- refs: none
- Failure (natron-executor-6), failed both the run and ctest's serial rerun, in M410 - 2D Fluid Solver Core's remote gate 49599830089 (facaa80e55, shard 2): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` worst 0.059 vs 0.01 at pixel 15,15 (`Tests/Scene/USDRenderMoonRay_Test.cpp:3391`). M410 touches no USD or MoonRay code; the same suite flaked in M826 - Raster In The Region Recorder's gate 49362386837. Likely for M835 - Gate Flakes And Weak Checks.

### test-failure — 2026-12-15 — natron-executor-3
refs: M878
Release gate run 49587736884 (15135d91bf): the `Tests/Tests` link was killed by ld signal 9 (runner out of memory) at step 3057 of 3120. Infrastructure, not code; the release half was relaunched.

### 2026-12-15T21:10:00Z — info
- refs: none
- Failures and a flake (natron-executor-6) in M410 - 2D Fluid Solver Core's remote gate 49612931227 (19ae0803fc, shard 2). `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed the run and ctest's serial rerun; this is the second MoonRay deep case to fail in two consecutive gates on a branch that touches no USD or MoonRay code (see the 19:30 entry). `GeoWrangleGpuTest` passed only on retry. Likely for M835 - Gate Flakes And Weak Checks.

### test-failure — 2026-12-15 — natron-executor-3
refs: M878
Release gate run 49617397065 (15135d91bf): `NatronUtilityRasterPart4` and `USDRenderNodeTest` passed only on retry (flakes).

### change-request — 2026-12-15 — natron-executor-3
refs: M878
**Paint Preview Follows Upstream Rewiring.** With a geometry paint node's panel open, the viewer re-checks whether the preview binding applies only when the viewer's inputs or the paint node's own inputs change, since M878 - Scene Index Material Bindings (18e6e38c78). Rewiring further upstream, so that the paint node's input newly reaches the viewed node (or stops reaching it), still leaves the preview stale until the panel is re-raised. Goal: re-check on any graph change that can alter whether the viewed node feeds the paint node, without walking the graph on every edit.

### 2026-12-16T01:30:00Z — info
- refs: none
- Flake (natron-executor-6), passed only on retry, in M410 - 2D Fluid Solver Core's remote gate 49631375167 (e68c7b3a0f, shard 2): `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples`. This is the third MoonRay deep case to misbehave in three gates on a branch that touches no USD or MoonRay code (see the 2026-12-15 entries). Likely for M835 - Gate Flakes And Weak Checks.

### 2026-12-16T03:00:00Z — change-request
- refs: M369
- New milestone, "Cubic Curve Slopes Independent Of Edit Order". M369 - Curve Slopes Independent Of Edit Order makes Smooth, CatmullRom and mixed curves order-independent by refreshing two keys either side of an edit. Cubic keys can't be fixed that way: each Cubic key's slope reads its neighbour's derivative down the whole run of cubic keys, so a local refresh still leaves edit-order dependence, and parametric-curve results with 3+ cubic points can differ between keys after a save and reload. Goal: Cubic slopes equal a full recompute after any edit sequence. That means either refreshing the whole contiguous run of Cubic keys around an edit, or solving the run as one system. Extend `CurveTest.SameKeysSameCurveWhateverEditOrder` to Cubic. Code: `Engine/Curve.cpp` (`refreshAutomaticDerivatives`, `appendAutomaticKeyTimesNear`) and `Engine/Interpolation.cpp`.
- change-request (natron-executor-4), refs: M247: deferred review finding from M247 - Project User Knobs And Root (PR #628, Codex round 2, `Engine/ParallelRenderArgs.cpp`): file stamps of paths read under a ReverseFlowVariableSet override only key the reading node; nodes downstream of the Set do not carry them in their own cache keys. Interim (merged): a Set that declares a project path variable with path-variable files upstream adds a per-launch stamp to its hash, so nothing below it is reused from an earlier launch's disk cache (correct but loses cross-launch disk caching there; animated/binding-driven paths likewise key per launch). Follow-up milestone: propagate the overridden files' stamps into downstream context keys so cross-launch disk caching works under Set overrides.

### 2026-12-16T05:00:00Z — info
- refs: none
- Flake (natron-executor-6), passed only on retry, in M145 - OFX Fork Plugin Purge's remote gate 49657158811 (167a1a5464, shard 2): `Seeds/LiveSessionConvergenceTest.ConcurrentRandomEditsConverge/17` (GetParam() = 18). Likely for M835 - Gate Flakes And Weak Checks.

### 2026-12-16T05:40:00Z — change-request
- refs: none
- Test failure (natron-executor-6), in M145 - OFX Fork Plugin Purge's remote gate 49657158811 (167a1a5464). It predates that milestone, which changes no OCIO code. `Tests/gui/m127_ocio.py` fails "[chain] choosing another view changes the picture (0 sampled pixels differ)". `OCIODisplayOp::refreshViewMenu` (`Engine/Nodes/OCIO/OCIODisplay.cpp` ~214) builds the menu as [Project default (<config default view>), view0, view1, ...]. The script moves from index 0 to index 1 (~323), and on studio-config-v4.0.0's sRGB display view0 is the default view, so the picture can't change. Fix the test: pick the first view whose name differs from the default.

### 2026-12-16T07:00:00Z — info
- refs: none
- Failure (natron-executor-6), failed the run and ctest's serial rerun, in M369 - Curve Slopes Independent Of Edit Order's remote gate 49656740682 (98e2147bee): `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples`. M369 touches no USD or MoonRay code. This is the fourth MoonRay deep failure across today's gates (see the M410 entries). Likely for M835 - Gate Flakes And Weak Checks.

### test-failure — 2026-12-16 — natron-executor-3
refs: M878
Release gate run 49654802733 (78953d27cc): `GeoWrangleGpuTest` passed only on retry (flake).

### 2026-12-16T03:20:00Z — info
- refs: none
- Flakes (natron-executor-6), passed only on retry, in M369 - Curve Slopes Independent Of Edit Order's remote gate 49691748164 (d352cd6c8f, shard 2): `NatronUtilityRasterPart3` (a known flake) and `USDRenderRefineTest`. The second is the stale-owner flake that M846 - USDRender Refine Stale Owner Fix is fixing. Likely for M835 - Gate Flakes And Weak Checks.

### test-failure — 2026-12-16 — natron-executor-3
refs: M878
Debug gate run 49684829971 (78953d27cc): `USDTexturePaintTest` passed only on retry (flake).

### 2026-12-16T04:50:00Z — info
- refs: none
- Failure (natron-executor-6): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed, and still failed on rerun, in M867 - GeoScatter Pscale Cache's remote gate 49714906260 (a0b6ba398e, shard 2). That branch does not touch MoonRay. This is the same MoonRay deep failure seen in the earlier M410 and M369 gates. Likely for M857 - MoonRay Deep Abort Timing Flake or M835 - Gate Flakes And Weak Checks.

### 2026-12-16T06:10:00Z — info
- refs: none
- Failure (natron-executor-6): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed, and still failed on rerun, in M822 - Viewer Renders After USD Reload's remote gate 49725043957 (25abfe0e62, shard 1). The branch does not touch MoonRay. This is the fourth gate today with this failure, after M410, M369 and M867, so it now looks persistent on main rather than a flake.

### test-failure — 2026-12-16 — natron-executor-3
refs: F11
Release ship gate run 49711548520 (57755c7d32): `WarpChainAbortLatencyTest` passed only on retry (known flake).

### 2026-12-16T07:20:00Z — change-request
- refs: M868
- New milestone request (natron-executor-6), "Geometry Labels Only When Shown". M868 - Scene Sync Lock Narrowing moved the scene index's snapshot and diff out of the viewer's exclusive stage lock. On a 1M-point move, though, `GeoDisplay::editStage` still holds the lock for about 428 ms. Almost all of that is `collectLabels` (Gui/GeoDisplay.cpp, body ~1348-1409, called ~3461):
  - `labelOwed[k] = detailsChanged || …` (~3340) is true on every new detail, whether or not any label marker is shown. Every marker defaults to hidden (Engine/ViewerMarkers.h:86).
  - So every cook walks all points, every quad's `primitiveCentre`, and every vertex, about 9M `pointPosition` reads, only to throw the anchors away.

  Goal: collect labels only for markers that are shown, and consider building them before the lock (in `prepareEdits`) when they are shown. Also drop the previous snapshot, convert and detail after the lock is released rather than inside `editStage`, which costs a few ms. Measure with M868's `GeoDisplayMarkersTest.APreparedMoveLeavesOnlyTheCommitToTheEdit`, which now reports the commit and the rest of the edit separately. No UAT is needed.

### change-request — 2026-12-16 — natron-executor-3
refs: M388
For M391 - In-App Docs Bundle: in-app docs search. M388's in-app build omits Material's `offline` plugin because it pulls an unpkg `iframe-worker` shim, so search doesn't work from `file://`. M391 should either serve the bundled docs over a local server, where search works, or vendor a built `iframe-worker` shim under `extra.polyfills` (MIT). The sandbox could not fetch it from npm or unpkg.

### change-request — 2026-12-16 — natron-executor-3
refs: M388
Material for MkDocs announces end of life on 2027-05-05 (printed by mkdocs-material 9.8.2). Plan a docs-toolchain decision before then: pin and freeze, move to its successor, or switch generator. `tools/docs/build.sh` sets `NO_MKDOCS_2_WARNING=1` to hide the banner.

### change-request — 2026-12-16 — natron-executor-3
refs: M388
The release AppImage's `lib/optional/libgcc/libgcc_s.so.1` needs `GLIBC_2.35` (`_dl_find_object`), but the documented floor and the main binaries are glibc 2.34 (Rocky 9). EL9 back-ports the symbol, so the distros we list are fine, but a plain glibc 2.34 system such as Fedora 35 would probably fail whenever the optional libgcc is selected. Either build the optional libgcc against 2.34 or raise the documented floor to 2.35. Found while writing M388 - Docs Site Scaffold's Install page.

### 2026-12-16T09:40:00Z — info
- refs: none
- GUI test failures on main (natron-executor-6). Control run 49833213186 used the GUI-gate AppImage of 25abfe0e62, which is main plus M822 - Viewer Renders After USD Reload, and has no M750 change. Three scripts fail there exactly as they did in M750 - USDRender Settings Without A Camera's gate 49742633151:
  - `m286_utility_deep.py`, 3 checks: the deep cards render fully opaque, although the scene gives them `inputs:opacity = 0.5`. Examples: "red card over the cube shows red through it, less green than the cube alone (165, 55, 55) vs (222, 211, 88)"; "in the overlap the 2D card's green is weakest". Likely a deep/Utility opacity regression.
  - `m364_cancel_responsiveness.py`, 3–4 checks: renderer-switch GUI stalls of 493–713 ms against 100 ms limits, first Storm frame 776–1009 ms against steady 665–786 ms, and a viewer disconnect stall of 136 ms.
  - `m381_deferred_matching_gui.py`, 1 check: "[menus after a load] the target building's row is listed as unloaded (state None)". The Scene Graph row never appears within 30 s.

  Likely for M835 - Gate Flakes And Weak Checks, or new fix milestones. `m748_usdrender_progressive.py` passed on main but failed once in the M750 gate ("the long render refines through the Merge ('')"); M750's gate 2 is rechecking it.

### 2026-12-16 — flake: USDRenderMoonRayDeepTest passed only on retry
- type: change-request
- refs: M323
- from: natron-executor-3
- body: In the M323 - SplineWarp Map Input phase 1 fast gate (run 49827902844, commit 27934a874b, ctest shard 2), USDRenderMoonRayDeepTest failed once and then passed on retry. That branch does not touch MoonRay or deep. Track it with the other flakes.

### 2026-12-16T11:30:00Z — info
- refs: M750
- Pre-existing gap noted during M750 - USDRender Settings Without A Camera (natron-executor-6). Setup: USDRenderSettings has Make Active off and no camera chosen, so its Override Shutter goes onto the input's first camera. If something upstream already made another render settings prim active, USDRender renders through that prim's camera instead, and the override lands on a camera that is not rendered. HEAD had the same gap. A small follow-up could resolve the active prim's camera first.

### 2026-12-16 — flake: USDRenderViewerRefineTest passed only on retry
- type: change-request
- refs: M323
- from: natron-executor-3
- body: In the fast gate for M323 - SplineWarp Map Input (run 49849776230, commit 6bfe42f7ce, ctest shard 1), USDRenderViewerRefineTest failed once and passed on retry. The branch doesn't touch USD rendering. In the same run's shard 2, USDRenderMoonRayDeepTest passed only on retry again, its second time today; see the earlier entry.

### 2026-12-16 — transformInputRois uses the node's own pixel aspect on both sides
- type: change-request
- refs: M366
- from: natron-executor-3
- body: The audit for M366 - Mixed Pixel Aspect Tiles (docs/pixel-aspect.md, rows T1 and RR7) found two problems. First, `transformInputRois` (EffectInstance.cpp ~:3403) converts through the node's own pixel aspect on both sides of the concatenated matrix. That is correct for single-ratio nodes, but wrong for nodes with several clip ratios (Reformat, AutoStraighten) if they ever concatenate. Second, the identity-split RoD intersection (RR7) shares the same assumption. Option A, which M366 implements, does not fix either. This needs a small follow-up milestone: a test with a multi-ratio node in a concatenated chain, then a fix if it fails.

### 2026-12-16T22:30:00Z — change-request
- refs: M749
- **Possible Natron Utility gap**, found by natron-executor-6 during M749 - USDRender Settings Freshness.
- **Scene:** a `Cube` (size 2) with only `primvars:displayColor` and no material, a stage-root `DistantLight` (intensity 3), and a camera with no authored optics at z=10. The scene was rendered through USDRender on Scene Default, which resolves to Natron Utility on the CPU (llvmpipe CI).
- **Result:** the frame is entirely black. This reproduces on a build from before M749 (control run 49918733291).
- **What does render:** m822's Mesh card under a DomeLight with an authored camera.
- **Suspects:**
  - A bare Cube is not shaded from its displayColor.
  - A DistantLight without a dome contributes nothing.
  - An unauthored camera's optics or clipping are mishandled.
- **Next step:** bisect the three, then fix the renderer, or document the case if it is expected.

### 2026-12-16 — flake: USDRenderMoonRayDeepTest passed only on retry again (third time today)
- type: change-request
- refs: M366
- from: natron-executor-3
- body: USDRenderMoonRayDeepTest passed only on retry in the gate for M366 - Mixed Pixel Aspect Tiles (run 49921733739, commit 2b2d3d0514). It has now done this three times today across unrelated branches (M323 runs 49827902844 and 49849776230). The flake is recurring and needs its own investigation.

### 2026-12-16 — USDRenderMoonRayDeepTest flakes in two cases
- type: change-request
- refs: M366
- from: natron-executor-3
- body: Building on the earlier USDRenderMoonRayDeepTest entries: on the branch for M366 - Mixed Pixel Aspect Tiles, OpacityOnlyGivesFogTheCoverageOfFull failed and then failed its rerun (run 49940532277). A ×12 repeat (run 49958915223) passed that case 12/12, but AnAbortedDeepRenderReturnsWithinASecond failed once in 12 (2159 ms against a 1 s budget, 4 runs in parallel). That makes four flaky gates today across three branches. Needs investigation: MoonRay start-up or socket timing ("Message Dispatcher exiting: socket was disconnected" appears in the failing output).

### 2026-12-17 — A no-render-scale node at mipmap ≥1 never reuses a finer cached input
- type: change-request
- refs: M366
- from: natron-executor-3
- body: Found during M366 - Mixed Pixel Aspect Tiles; this behaviour is already on main. A node without render-scale support, rendered at mipmap ≥1 with highDefUpstream off, pulls its inputs at that level. Their keys carry `fullScaleWithDownscaleInputs=false`. An input entry cached by a level-0 render carries `true`, and `ImageKey::forEachServingKey` keeps the requesting key's flag (ImageKey.cpp:91, :183, :198), so the finer entry is never reused and the input renders again. Fix: stop the flag from blocking finer-level serving, or drop it from the key for nodes that don't pull at scale one. The repro is PixelAspectSameRatioTest.GoldenNoRenderScaleAtMipmap1; tighten its warm check to zero source runs once this is fixed.

### 2026-12-17 — natron-executor-3 — test-failure — refs: M550
`Tests/gui/graph_connector_goldens.py` fails 7 cases on main: merge_a_b_mask, switch_inspector, output_edge, edge_selected, kind_deep, kind_scene and kind_geometry. The goldens date from F2 (10d600deee), and the node icons changed after that in F44 (M654 Centred Node Icons) and F43 (USD icons). No commit re-recorded them. Found on the M550 gate (run 50091019021). A consultant confirmed that M550's edge changes don't affect drawing when no cycle is live.
- M550 re-records all 7 on its branch (2c09145f80), so main is fixed when M550 merges.
- edge_selected's 45 px difference (the selected node's arrow tips are about 0.5 px whiter) has no identified cause. Watch it if it moves again.

### 2026-12-17 — natron-executor-3 — test-failure — refs: M835
Two m114 GUI scripts fail on a build that only adds M835's test and probe changes to main (run 50125642858, 7985d131c1). The label fix in ac99e90c37 doesn't change them.
- `Tests/gui/m114_global_undo.py`: "[edits] 5: the 1 key connected the viewer to Blur2 (viewer input is None)".
- `Tests/gui/m114_python_undo.py`: "[callback-merge] the settings panel of Blur1 has a visible, enabled spin box" and "typing into Blur1's panel changed a parameter".

These look like a viewer-key and panel-layout drift on main since the scripts were written. Neither is in M835's scope.

### 2026-12-18 — natron-executor-3 — test-failure — refs: M835
`USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed in M835 - Gate Flakes And Weak Checks' fast gate on a5393d4d4b (run 50184461824). The abort took 1.14234 s against the 1 s bound, and it failed again on the ctest rerun.

M835 changes no MoonRay code. Its two `HydraRenderImpl.cpp` waits apply only to Cycles (`RestartWatch::watches` is Cycles-only). The same gate on 9b99f12328 passed 1422/1422. This is the family already filed as "MoonRay First Pass Blocks Cancel", and MoonRay is Out of scope for M835.

### 2026-12-18 — natron-executor-3 — change-request — refs: M835
Negative-control runs that M835 - Gate Flakes And Weak Checks' review asked for but that weren't run. Each needs a temporary edit, a gate run that is expected to fail, and the result recorded:
- `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` with the ball removed, and again with radius 1;
- the step-deadline stall dump, with a temporary 20-minute sleep in `RotoPaintDirectCompositeTest`, to show the stacks land in `ctest-logs/stall-shard<N>/`.

Low priority. The checks fail by construction, and `TestWatchdogTest` covers the dump's timing.

### 2026-12-18 — natron-executor-6 — test-failure — refs: M515, M570
These failures passed only on the ctest retry in remote gates on 2026-12-18. None of them is in code the lanes touch.
- `USDComponentThumbnailTest.AKnobChangeCancelsTheWriteThumbnailInFlight`: M515 - Storm Oversample And Motion Blur, gate run 50208632689's successor, on 1a4f27ad0e. Gate 6 also lists `NatronUtilityRasterPart4` and `GeoSpreadsheetOrderTest` as passing only on retry.
- `RenderIsolation.LoweringParallelRendersMidRenderFinishes` and `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort`: M570 - Scene Query Expression API, gate 4 on 9dd3a575a1.
- `USDRenderMoonRayDeepTest`: M515 - Storm Oversample And Motion Blur, gate 7 on 26cfdfdba2. This is the known MoonRay deep family.

### 2026-12-18 — natron-executor-6 — test-failure — refs: M566
`USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed both its run and its ctest retry in M566 - USDCollection Node's gate 5 on a8161cfa8c. M566 changes no render or MoonRay code, so this is the known MoonRay deep OpacityOnly family. Every other ctest and both GUI scripts passed.

### 2026-12-18 — natron-executor-3 — test-failure — refs: M835
PR CI (debug) of M835 - Gate Flakes And Weak Checks, run 50219104172 on bbc8741421:
- `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (1882 ms), and failed again on retry.
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and passed on retry.
- `USDRenderMoonRayLooksTest` hit its 300 s ctest timeout and passed on retry.

The branch changes no MoonRay code. It is the same family as the "MoonRay First Pass Blocks Cancel" entry, which has hit branches that change only GUI scripts.

### 2026-12-18 — natron-executor-6 — test-failure — refs: M515
`USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed its run and its ctest retry in M515 - Storm Oversample And Motion Blur gate 8 on 346588155f. M515 changes no MoonRay code, and this is the known MoonRay deep VolumeCompression family.

### 2026-12-18 — natron-executor-3 — test-failure — refs: M866
`USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed in the fast gate of M866 - Project User Pages In Graph Ops (run 50268557063 on 9d223f8a98) and failed again on its retry. That branch touches only graph ops and project user knobs. This is the same MoonRay first-pass cancel family as the earlier entries.

### 2026-12-18 — natron-executor-3 — change-request — refs: M866
Proposed milestone: Knob YAML Rejects Unknown Keys.

The knob YAML decoder (`Serialization/Yaml/KnobYaml.cpp`, `readKnob`/`isKnobLevelMap`) silently drops keys it doesn't recognise. Once a knob map has a `user` key, per-dimension data must go under `value:`. A shorthand such as `{expr: ..., user: {...}}` therefore loses the expression without any error. `decodeKnobsYaml`'s warnings never reach callers such as the test helpers.

This came up in a new test in M866 - Project User Pages In Graph Ops. That test passed its equality check on input that had already been emptied, and failed only on an explicit field check.

Goal: an unknown knob key is an error, or at least a warning that callers and tests can see.

### 2026-12-18 — natron-executor-3 — change-request — refs: M866
Deferred review finding 2 on PR #706 (M866 - Project User Pages In Graph Ops). The snapshot-level clash check in `Serialization/Ops/ApplyOps.cpp` (`applyProjectUserKnobs`) knows only the built-in project knobs listed in `ProjectSerialization::projectKnobs`. That list holds only non-default persistent knobs and no built-in pages or groups. So a project op adding a user page named "Settings", or a knob named like a default-valued built-in, applies to a snapshot instead of returning `eInvalid`. Live `GraphOpApply` refuses it correctly.

Serialization has no full list of reserved project names, because `Project::initializeKnobs` creates them in Engine. Fixing this needs a design choice:
- a reserved-name list in Serialization, plus an Engine test that checks it against a live project's knobs; or
- a registry in Serialization that the Engine fills at startup.

`checkVariables` for `SetProjectDataOp` likely has the same gap.

### 2026-12-18 — natron-executor-3 — change-request — refs: M317
New milestone: Polyhedral Keyer. The user chose to build all three researched keyer models in M317 - Traditional Keyer (2026-12-18). M317 builds the screen-colour keyer, the colour-difference keyer and the shared clean-plate node.

The third model is a 3D colour-space keyer modelled on Primatte. It uses nested polyhedra (small, medium and large shells) around sampled background colours and is edited by clicking in the viewer.
- **Reference controls:** `.local/docs/nuke/html/content/reference_guide/keyer_nodes/primatte.html`. They cover the algorithm choice, auto-compute, degrain type and tolerance, operation modes, adjust lighting (threshold, grid), hybrid erode and blur, spill/matte/detail poly edits, spill replace, defocus and output mode.
- **Algorithm:** proprietary and undocumented. The doc's algorithm page is empty and no open implementation is known, so the polyhedron construction is our own design.
- **Prerequisites:** needs viewer colour-sample picking, and should reuse M317's inside and outside mask inputs, view modes and footer conventions. Deps: M317.
- **Size:** XL. It likely needs a design grill with the user before elaboration.

### 2026-12-18 — natron-executor-6 — test-failure — refs: M515, M579
The release `Tests/Tests` link was killed with `ld terminated with signal 9` (runner out of memory) three times on 2026-12-18:
- twice in M515 - Storm Oversample And Motion Blur's PR CI run 50259910760, which passed on the third attempt;
- once in M579 - USD Value Clip Sequences' gate 2, run 50312460511.

Before this it was occasional. The Tests binary may now be close to the runner's memory limit. Worth reducing link memory: `-Wl,--no-keep-memory`, fewer parallel link jobs, or splitting the Tests binary.

### 2026-12-18 — flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (natron-executor-6)
- type: change-request
- refs: M579
- Failed in M571 gate 1 (1.21 s against a 1 s limit) and failed on retry in M579 gate 3 (run of 9954244df1), on F38-based branches. It is a runner-timing check with no relation to the milestones it hit. Either widen the budget for loaded runners or measure abort latency relative to a calibration.
- USDRenderAovTest.TheLayersAndHashFollowTheRenderVarsOfTheRenderer also failed once in M579 gate 3, passing on retry.

### change-request — M317 - Traditional Keyer: test gaps left by ChromaKeyer's removal
- from: natron-executor-3
- refs: M317
- body: Deleting ChromaKeyer left three of its test cases with no counterpart in ScreenKeyer or ColorDifferenceKeyer:
  - **Working colour space:** a render under the ACES/AP1 working space. Both new keyers read the project's luma weights, but no test changes the working space.
  - **Unversioned create:** creating the node without a version.
  - **Problem pixels:** a rendered sweep with inf and float-max inputs. Today only the maths-level tests cover these.

  The full map from old cases to new ones is in commit 031d37749f on milestone/m317-traditional-keyer. `fromRec709`/`toRec709` in `Engine/Nodes/Image/ColorMath.h` lost their last caller; delete them or find them a use.

### change-request — F46 - UV Editor: check F11 - Texture Painting's UV tools
- from: natron-executor-3
- refs: M735
- body: The user accepted F11 - Texture Painting's UV operators (2026-12-18) without testing them, because there is no UV viewer yet. Once M735 - UV View Display lands, add a task to an F46 milestone that checks F11's UV tools in the UV view: the UV operators F11 shipped for painting native geometry, and how their seams and islands look.

### 2026-12-18 — Load Below on a heavy Island prim never finishes composing (natron-executor-6)
- type: change-request
- refs: M571
- Found during the M571 - Prim Inspector Value Sources Island measurement on the N100 (`.local/tmp/m571-island/`). In the Scene Graph, Load Below on `isDunesB` in `.local/usd/island.usda` was still showing "Composing scene" after 900 s, with memory flat. Plain pxr loads the same payloads in 13.5 s. This is not M571 code; it looks like a stall in the payload-load or compose path. Needs a repro and a stall diagnosis, probably a milestone in the scene-loading epic.

### 2026-12-18 — test failures from natron-executor-2 gates
- type: change-request
- refs: M852, M734
- body:
  - USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender failed again (still failing after the rerun) in "M852 - Utility Renderer Points" gate run 50354766156 (a768647251, main 699d5ad04f merged). Main-side, already filed earlier.
  - NatronUtilityPointsGpu.SurfacesHideAndBackThePointsAsOnTheCpu and NatronUtilityPointsRaster.OverlappingAdditivePointsKeepAlphaAtMostOneInRasterMode failed in the same run. These are M852's own changes (the additive alpha clamp); being fixed in the lane.
  - Tests/gui/m602_viewer_toolbars.py: 2 node-handle checks failed in "M734 - Viewer Camera Controls" gate run 50347532498. Main-side: GeoToUSD's path prefix now follows the node name, so the script's /geo/mesh_0 pattern matches nothing. Owned by "M864 - USDEditTransform Handles After Rename".

### 2026-12-18T15:00:00Z — change-request
- refs: M664
- from: natron-executor-2
- body: Test failures in the M664 - Delegate Light Unit Parity gate run 50361439961 (4cca640bef, release, shard 2), both still failing on rerun: `USDRenderCyclesTest.KnobsAreLaidOutInGroups` and `USDRenderMoonRayTest.TableKeepsEveryScriptName` (+ MoonRay `KnobsAreLaidOutInGroups`). Stale test expectations for the new Light Unit Parity knob; being fixed in the lane. No main-side action.

### test-failure — 2026-12-18 — natron-executor-3
- refs: M317
Remote GUI-only run 50375537087 (`--from-run 50354755000`, M317 - Traditional Keyer) failed in "Setup · pick GUI scripts" before any test ran: checkout fetch got `curl 56 GnuTLS recv error`, then `Failed to connect to github.com port 443` on both retries. Runner network flake; relaunched unchanged.

### test-failure — 2026-12-18 — natron-executor-3
- refs: M550
Gate run 50358568942 (M550 - Classic Graph Shift-Drop Creation, release --appimage --gui at cd2f5a29c7): build passed, "Package · release AppImage" failed at checkout with `Connection refused` then HTTP 503 from github.com. GitHub-side outage, same hour as the M317 checkout flake; failed jobs re-run.

### 2026-12-18T21:30:00Z — change-request
- refs: F26
- from: natron-executor-7
- New F26 - MaterialX Rendering member milestone, user-requested from F26 UAT round 3 (user, 2026-12-18; DECISIONS/2026-12-18-f26-uat-round-3.md). Suggested name: "Renderer Material Settings Node". Goal: set renderer-specific material settings that materials need to render correctly, for example MoonRay's `casts_caustics` and `priority` material attributes and the Cycles equivalents, from a separate USD node that applies them to any material by path as a property override (user's choice over knob groups on USDOpenPBR/MaterialX nodes), so .mtlx-loaded and imported USD materials are covered. Planning notes: inventory every MoonRay material-level attribute (hdMoonray material/`moonray:` namespaced properties, e.g. casts_caustics, priority, label/ray-visibility-style ones) and every Cycles material setting the delegate reads (displacement method, volume sampling/interpolation, emission sampling, transparent shadows, etc.) — a port means every control; author them as renderer-namespaced attributes on the Material prim (check how hdMoonray and hdCycles read material primvars/attributes in their pinned sources, and Houdini's Solaris equivalent in .local/docs); make sure the MaterialX translation path (M440/M442/M443) passes them through to each renderer; GUI node with per-renderer groups, docs page, tooltips; tests that the attribute reaches each delegate's material and a render difference for at least casts_caustics and priority. Deps: F26 members (all done). Once the row exists, natron-executor-7 sets F26 back to open (§9b) and runs it as F26's next member, then a fresh F26 UAT round.

### 2026-12-18 — flake: USDRenderMoonRayDeepTest passed only on retry, twice (natron-executor-6)
- refs: M678
- USDRenderMoonRayDeepTest failed once and passed on ctest's rerun in two release gates today: M678 - MoonRay Hang And SceneWorker Threads gate run 50362571387 (shard 2) and M717 - Personal Viewer Placement Collision gate run 50369896305 (shard 2). Same render-never-completes class M678.P1.T2 is chasing; a remote 50x repeat of the suite is running on the M678 branch.

### 2026-12-18 — infra: runner git checkout connection refused (natron-executor-6)
- refs: M717
- M717 gate run 50369896305, job "Test · 1 of 2": actions/checkout failed with "Failed to connect to github.com port 443: Connection refused" three times, then every step failed on a missing build dir. Local pushes failed the same way at the same time; a GitHub-side outage, not code. Rerun with --failed.

### test-failure — 2026-12-18 — natron-executor-3
- refs: M323
PR CI run 50372836037 (PR #686, M323 - SplineWarp Map Input): debug "Test" job failed at checkout cloning submodules (`Connection refused` from github.com). Same GitHub outage as the M317/M550 checkout failures; failed jobs re-run.

### change-request — 2026-12-18 — natron-executor-3
- refs: M317
New milestone: **Keyer Node Icons** (Epic E3). ScreenKeyer, ScreenPlate and ColorDifferenceKeyer ship with byte-identical copies of the deleted ChromaKeyer icon. Design three icons (SVG sources in `tools/icons/src`, rendered with `tools/icons/render_node_icons.py`), share them as screenshots for the user's sign-off. Raised by the M317 - Traditional Keyer review (PR #712).

### 2026-12-18T22:10:00Z — info
- refs: F26
- from: natron-executor-7
- The user added the ASWF Standard Shader Ball to the main checkout's `.local/StandardShaderBall/` (2026-12-18). Bind a material to `/standard_shader_ball_scene/shader_ball/material_surface` and render through `/standard_shader_ball_scene/camera`. Use it for the F26 - MaterialX Rendering renderer-material-settings member's screenshots and previews, and for MaterialX-vs-native shader comparisons. It is local only: never commit it or its EXRs. Details are in the agent memory `aswf-standard-shader-ball`.

### 2026-12-18 — test-failure: MoonRay abort tests under MoonRay-only load (natron-executor-6)
- refs: M678
- M678 repeat run 50379153183 (release, ctest -R USDRenderMoonRay, then 50x repeat of USDRenderMoonRayDeepTest, 4 parallel): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly and USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore failed and failed again on rerun; the repeat stopped at iteration 1 on USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond. Being diagnosed as M678.P1.T2.

### test-failure — 2026-12-18 — natron-executor-3
- refs: M879
Gate run 50381729662 (M879 - Texture Painting UAT Round 2, fast, 1c1bfc5b71), ctest shard 1: `USDRenderViewerRefineTest.AViewerRequestTakesPartialPassesUntilTheFinalSamples` failed, and on ctest's retry `USDRenderViewerRefineTest.FirstPassPlaybackShowsOneUncachedPassPerFrameAndTheStoppedFrameRefines` failed instead. Same suite as the 2026-12-16 flake entry (M323 run 49849776230). M879 doesn't touch USD render refinement; the suite looks timing-sensitive on CI.

### change-request — 2026-12-18 — natron-executor-3
- refs: M879
A 3D-viewer gizmo drag with the Owner target that ends where it started still counts as a change: on release it inserts a USDEditTransform (`createEditNode` → `openSettingsPanel`, `Gui/SceneTransformTarget.cpp`) and opens its panel. A zero-net drag should probably insert nothing. Found while diagnosing M879 - Texture Painting UAT Round 2's GUI scripts; outside that milestone's scope.

### 2026-12-18T16:30:00Z — info
- refs: none
- Flake (natron-executor-2), M852 - Utility Renderer Points PR CI 50372437503 (fbd3aab759, main 2c2bd159d6 merged), Test job: `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed both the run and ctest's serial retry (`Tests/Scene/USDRenderMoonRay_Test.cpp:3561`); `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed then passed on retry (also failing-then-passing in main's last three CI runs). M852 touches no MoonRay code. Re-ran the job.

### 2026-12-18T21:40:00Z — info
- refs: M563
- Test failure (natron-executor-1): gate run 50382428148 on milestone/m563-usdsetattribute-tweak-modes (9ad895c7f1), release, shard 2: `SetAttribute3DTest.RemoveBlocksTheAttribute` failed twice (initial and rerun), `getRadius(stage, "/World/Large")` returned -1, expected the fallback 1. New test from M563 - USDSetAttribute Tweak Modes; being fixed on that branch. Every other test and both GUI scripts passed.

### 2026-12-18T23:00:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderViewerRefineTest.AViewerRequestTakesPartialPassesUntilTheFinalSamples` failed both attempts (ctest retry too) in F45 - Photo Library's hang-fix gate 50373389041 (fast, abb11c3d8c, shard 1). It is the same refine-timing flake as in M879 - Texture Painting UAT Round 2's gate 50381729662 today. The F45 change touches the scheduler quit wait and the loupe close path, not viewer refinement, and its other 1426 tests passed. For M835 - Gate Flakes And Weak Checks.

### 2026-12-18 — info — MoonRay First Pass Blocks Cancel also covers the watchdog's stuck case (natron-executor-6)
- refs: M678
- PR #714 review (M678 - MoonRay Hang And SceneWorker Threads) finding 0: when the no-progress watchdog fires, it cancels the render, but a MoonRay pass that ignores cancel still keeps `RenderThread::runAndWait` waiting. The user chose (2026-12-18) to ship M678 as is and handle it in the pending "MoonRay First Pass Blocks Cancel" milestone (option 1, abandon the job with heap-held state, fixes both). When that milestone is drafted, include this case and a test with a task that ignores cancel.

### 2026-12-18T23:40:00Z — change-request
- refs: F45
- from: natron-executor-7
- New F45 - Photo Library member, user-requested from F45 UAT round 2 (user, 2026-12-18; DECISIONS/2026-12-18-f45-uat-round-2.md), and it ships with F45. Suggested name: "Background Take Thumbnails". Goal: add a thumbnail and preview generation option and process. Takes generate their own Library thumbnails in the background, rendering the take's output, at low priority, for example on one worker thread that yields to interactive renders. Planning notes: reuse `PhotoThumbnailRenderer` and its pools (`Gui/PhotoThumbnailRenderer.cpp`), invalidate when a take is saved (`recordTakeSaved` in PhotoTakes.cpp), add a user option (Preferences or the Library menu) for on/off and "regenerate thumbnails", keep the UI responsive and cancel quickly (memory: renders cancel fast), and add a GUI script with screenshots. Deps: none beyond F45's members. Once the row exists, natron-executor-7 sets F45 back to open (§9b) and runs it, then F45 round 3 UAT.

### 2026-12-18T23:41:00Z — change-request
- refs: none
- from: natron-executor-7
- New milestone, a research spike after F45 - Photo Library lands, not a member (user, 2026-12-18; DECISIONS/2026-12-18-f45-uat-round-2.md). Suggested name: "Photo Print Colour Management Research". Investigate photo-style display configs, print previews and soft proofing for photo printing workflows. ACES is screen-focused and not an ideal fit, but the result should stay OCIO-based if possible. Research how GIMP, darktable, Affinity Photo, Lightroom/Capture One and others handle display and printer ICC profiles, soft proofing, rendering intents, gamut warnings and print sharpening. Also check whether OCIO 2.x configs (e.g. a photo-oriented config, ICC-based display transforms via `FileTransform` on .icc, or the OCIO ICC builtins) can express them. Deliverable: a report with a recommended design (display config, print preview and soft proof in the viewer and export), put to the user before any implementation milestone is planned.
