# M971 - Renderer Switch Mid-Render Leaves Viewer Stuck

Raised by natron-executor-7, 2026-12-20 (refs F26 - MaterialX Rendering). On the F26 build (f947f95435), running the GUI under local Xvfb with the shader ball, switching the 3D viewer's renderer from Cycles to MoonRay while Cycles was at 30/64 samples left the viewer stuck on "30 / 64 samples" for 240 s. The MoonRay result never appeared, and the frame still showed the Cycles image. It has not been reproduced since: later runs let each render finish before switching. This breaks "UI stays responsive, renders cancel fast". Reproduction scripts: `.local/tmp/f26-shots/` (`run.sh`, `scripts/ball.py`) on natron-executor-7's host. M907 - Main GUI Script Failures' P1.T4 covers sub-second switch stalls, not this freeze.

Acceptance sketch:
- A GUI script that switches the renderer mid-render several times reproduces the freeze, or rules it out on main and on F26.
- After the fix, every switch shows the new renderer's result promptly, and the old render is cancelled.

## Scope

**In:**
- A GUI script that switches the 3D viewer's renderer mid-render, Cycles → MoonRay → Storm → Cycles, several times.
- A ProgressiveRender gtest and a SceneViewportRenderer gtest for the same switch chain.
- A root-cause fix, if the script reproduces the freeze.

**Out:**
- Sub-second GUI stalls on a switch (M907 - Main GUI Script Failures, P1.T4).
- Switch latency tuning.

**Edge cases:**
- A delegate the build lacks: drop it from the chain with a NOTE; if Cycles is missing, skip with exit 0, as m254 does.
- Switches posted before the last one landed (`rendererSwitchLatest` serials): only the last must show.

**Assumptions:**
- The freeze is in the viewer path, not F26-only MaterialX work. P1 runs on main; F26 is re-checked only if main is clean.

## Phase 971.1: Reproduce

- [x] M971.P1.T1 — GUI script that switches renderers mid-render and catches a stuck switch
  - files: new `Tests/gui/m971_renderer_switch_mid_render.py`. Copy, don't import: Renderer-submenu driving from `Tests/gui/m254_progressive_viewer.py` (`post_context_menu`, `open_renderer_submenu`, ~L130-180), delegate ids from `Tests/gui/scene_live_texture_delegates.py` L29.
  - approach:
    - Scene: USDCube + light into Viewer1, Max Samples 1<<20 so a render never converges.
    - Loop `NATRON_M971_ROUNDS` times (default 4) over Cycles → MoonRay → Storm → Cycles. Before each switch, wait for `natronSceneSamples` >= 2 so the switch lands mid-render.
    - After each switch, poll up to `SWITCH_TIMEOUT_S` = 90 s (loose for llvmpipe) for: (a) `natronSceneActiveRenderer` == new id; (b) `natronSceneFrameHolds` without `renderThreadBusy`; (c) a refining delegate: `natronSceneRefineFrames` rising and `natronSceneDrawnSamples` >= 1 after a fresh restart; Storm: `natronSceneSamples` == -1 and `natronSceneStormFrames` growing.
    - Old render stops: 5 s after the switch, the old delegate's sample count no longer shows in `natronSceneHud`.
    - On a timeout, report Renderer, ActiveRenderer, FrameHolds, PaintsHeld, Samples, DrawnSamples, RestartCount and Hud, take one `shot()`, and call guitest's `_dump_traceback_later`.
    - Name no other applications.
  - verify: `tools/ci/remote/build.sh release --gui "Tests/gui/m971_renderer_switch_mid_render.py"` gives PASS, or a FAIL whose report says which step stuck.
  - size: M
- [x] M971.P1.T2 — ProgressiveRender gtest: chained renderer switches mid-pass
  - files: `Tests/Scene/ProgressiveRender_Test.cpp`, near `interruptsMidPass` (~L960-1040) and `CyclesSurvivesRepeatedChangesMidPass` (~L2564)
  - approach: `TEST_F(ProgressiveRenderTest, ChainedRendererSwitchesMidPassEachPublish)`, guarded by `cyclesOrSkip()` plus early `return`. 4 rounds of `setRenderer` Cycles → MoonRay (if available) → "" → Cycles, each during `heavyPass`, each returning under `kReturnMs`. After "": `!status.active` and `getFrame()==nullptr` within 2 s. After a delegate: a frame with `frame->restart == status.restarts` within the fixture's `waitUntil` bound. End: `waitForDetachedWorkers(kEndMs)`, live count unchanged.
  - verify: ctest `ProgressiveRender_Test` green in the P1 gate.
  - size: M
- [x] M971.P1.T3 — SceneViewportRenderer gtest: a switch during refinement resets status and frame
  - files: `Tests/SceneViewport_Test.cpp`, using the fixture's `setRenderer`/`refineUntil` (~L512-610)
  - approach: refine Cycles to >= 2 samples, then `setRenderer(MoonRay or Storm)`: `getRefineStatus()` is no longer Cycles' (`active` false or restarts reset), `getActiveRendererId()` is the new id, and `refineUntil` reaches a new-renderer frame. 4 rounds under the fixture watchdog.
  - verify: ctest `SceneViewport_Test` green in the P1 gate.
  - size: M
- [x] M971.P1.T4 — Checkpoint: run the repro N times and record the outcome
  - files: this milestone's `## Decisions`
  - approach: after T1-T3 land, one remote gate, then `--from-run <id> --gui-ref <full sha>` with `NATRON_M971_ROUNDS=10` for 5 runs. Count FAILED lines, not PASSED. Any failure: keep P2 and copy the report into its brief. None in 5 × 10 rounds: record "not reproduced on main", run once against the F26 branch, then drop P2 and keep the tests as regression tests.
  - verify: decision entry written with the run ids.
  - size: S

## Phase 971.2: Fix (only if P1.T4 reproduces)

- [x] M971.P2.T1 — Fix the switch that never lands (not needed: not reproduced)
  - files: `Gui/SceneViewport.cpp` (`setRendererId` ~L21726-21758, `onRendererSwitched` ~L21761, `lockExclusive` ~L1401-1415, `serviceOwedEngineWork` ~L19915-19929, `renderRefinementIfIdle` ~L10957); `Engine/Nodes/Scene/HydraRenderImpl.cpp` `refine()` ~L7865-7955 as needed
  - approach: start from the hypotheses in Decisions and the P1 report (FrameHolds/PaintsHeld/Renderer vs ActiveRenderer tell which). A switch job must never wait unbounded for the viewer lock behind a reader: end the reader the way `exclusiveWaiting` ends Storm passes, or retry from the event loop. Every failed try leaves a retry armed. No display-only workaround, no new timing caps.
  - verify: the P1.T1 script passes 5 × 10 rounds; P1.T2/T3 green.
  - size: L

**Verification gate:** one remote release gate with `--gui "Tests/gui/m971_renderer_switch_mid_render.py"` plus ctest (`ProgressiveRender_Test`, `SceneViewport_Test`) with zero FAILED lines, P1.T4's repeat runs recorded, and PR CI green. No screenshots (no UI change).

## Decisions

- 2026-12-29 (opus consultant, natron-executor-7) — Reproduce first, fix only on a repro: the freeze was seen once and the F26 scripts are gone. If 5 × 10 rounds pass, the script stays as a regression test and P2 is dropped. Hypotheses, ranked: (1) the switch job blocks in `lockExclusive` (`Gui/SceneViewport.cpp` ~L1414) behind a reader while `rendererSwitchRunning` holds paints, so `setRenderer("")` never resets the HUD; (2) the refine worker spinning on `try_lock_shared` (`HydraRenderImpl.cpp` ~L7635) closes a cycle with a writer-preferring mutex; (3) `serviceOwedEngineWork` returns on a failed `trySetRendererId` with no retry armed (~L19918); (4) `renderRefinementIfIdle` keeps the last target while the lock is held (~L10961); (5) the new engine waits in `waitForReaperIdle`/`CyclesThreads::open` (less likely: the status would already be reset).
- 2026-12-29 (natron-executor-7) — P1.T1–T3 committed as 115df1d889. The script polls `natronSceneStormPaints` (`natronSceneStormFrames` is capped at 16), starts the 5 s old-render check when the switch lands, and stops with a NOTE when under 120 s of `GUI_TEST_TIMEOUT` is left. The two gtests rely on the fixture watchdog's 150 s; raise it with `_watchdog.start(n)` if the gate times out.
- 2026-12-30 (natron-executor-7) — P1.T4: not reproduced. The remote gate "freeze" (batch 1 g2/g3) was the repro script itself: it took its Storm paint baseline after the post-switch frame had already landed, and read the HUD once (180753ab3f fixes both). Then 5 × 10 rounds locally on the batch 1 g3 AppImage (`.local/tmp/cat-pm/m971-repeat-{1..5}.txt`): 0 FAILED, 156 PASS each. F26 - MaterialX Rendering has landed on main, so the F26-branch run is moot. P2 dropped; the tests stay as regression tests. Kept 32fea22ad9 (a renderer switch invalidates the stored Storm view, as `switchRenderer`'s existing "a return to Storm renders afresh" intent says): low-risk, but unproven as needed; left for the PR review to weigh.
- 2026-12-30 — Review r1 on #898 (3 medium, 9 low): fixed in 0c911dead3. 32fea22ad9's frame reset reverted (nothing reproduced, switchRenderer already clears imageKept); the 50 ms chained-switch bound is now 5 s so it only catches a hang.
- 2026-12-30 (natron-executor-7) — F56 g7 fix 7cbb82f091: the review fix also dropped refineUntil's midway mode, and render() reports drawn only once converged, so the capped-sample switch test timed out before any switch; midway restored. The frame reset stays dropped.
