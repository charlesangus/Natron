# M1111 - m404 Seek GUI Stall

**Goal:** `Tests/gui/m404_geo_solver.py`'s "[seek] the GUI thread never stalls for 100 ms or more" passes on CI runners on the first try.


Follow-up from M1015 - Gate Flakes Round 3. With the kept-frame sync fixed (a226fdb714), the M1015 gate (run 51993998431) showed the kept frame in 0.12 s, but the longest GUI heartbeat gap during [seek] was 119.4 ms against the 100 ms bound. The same check failed at 106 ms on main before the fix (M873 repro gate, run 51482684504), so the stall predates M1015. Locally under equal load the fixed build and a pre-F11 build (m577) stall about the same (320-630 ms on this slow host), so this host can't measure it; profile on CI or a quiet machine. Find what runs on the GUI thread during the seek back while the jump solve is cooking (viewport sync, stage lock, timeline) and move it off, keeping the 100 ms bound.

## Sightings (inbox, 2026-12-27 to 12-28)
- F35 - Pyro Feature gate (run 52127097020, 32247b13d7): [seek] failed at 145.6 ms; passed at 70.7 ms on 52007104960 and passed on 52048115633.
- F35 - Pyro final gate (cc3753c4f5, main up to M1130): run 52362994619 failed "[cancel] the GUI thread never stalls for 100 ms or more" at 108.2 ms; GUI-only rerun 52397658763 failed [seek] at 100.0 ms. One check per run, a different one each time; the other 152 passed. So the stall is not seek-only.
- Diagnostic run 52130774642 (P1.T1 at a3950815ee, from build 52110436151) passed 153/153; its stall log and phase NOTEs are in build/remote/fast/gui/m404_geo_solver of the m1111 worktree.

## Phase 1111.1: Attribute the stall on CI

- [x] M1111.P1.T1 Give m404 a stall log and phase timestamps
  - files: Tests/gui/m404_geo_solver.environment (new), Tests/gui/m404_geo_solver.py
  - approach: env file per the m364_cancel_responsiveness.environment pattern: NATRON_STALL_LOG=stderr, NATRON_STALL_THRESHOLD_MS=50, NATRON_STALL_STACKS=all (diagnostic only), NATRON_MAIN_HEARTBEAT=1. In [seek] and [cancel] print time.monotonic() NOTEs at heartbeat start, jump, seek back, sync seen; record when the longest Python gap happened; report the native heartbeat (natronMainGapMaxMs / natronMainGapsOver100, as m336_reopen_teardown.py:115-133) and the natronSceneMainWaitMaxMs change. Checks unchanged.
  - verify: py_compile; one GUI-only rerun `build.sh --from-run <id> --gui Tests/gui/m404_geo_solver.py --gui-ref <full sha>` shows StallMonitor lines with stacks and phase NOTEs.
  - size: M
- [x] M1111.P1.T2 Write up the attribution
  - files: .plan/PLAN/MILESTONES/M1111-m404-seek-gui-stall.md (Decisions)
  - approach: match StallMonitor stalls >= 50 ms to the phase NOTEs; name the main-thread frame and any lock holder; pick which of P2.T1-T4 applies, drop the rest.
  - verify: a Decisions entry naming the blocking frame with the run id.
  - size: M

## Phase 1111.2: Fix (only the candidate P1 points to)

- [x] M1111.P2.T1 (dropped: P1.T2 attribution) If it is TimeLineGui's cache-line rebuild: coalesce kept-frame refreshes and merge kept frames incrementally
  - files: Gui/TimeLineGui.cpp, Engine/Nodes/Loop/GeoSolverEnd.cpp
  - approach: rebuild at most once per refresh interval while a solve reports; a kept-frame signal adds its frame without rescanning the viewer cache.
  - verify: no StallMonitor stall over 50 ms in m404 [seek]; kept-frame markers still on the timeline (screenshot).
  - size: M
- [x] M1111.P2.T2 (dropped: P1.T2 attribution) If it is seek-time work in ViewerTab::onTimeLineTimeChanged waiting on a lock the solve holds: skip or make it lock-free
  - files: Gui/ViewerTab10.cpp, Gui/ViewerTab.cpp, Engine/ViewerInstance*.cpp
  - approach: chosen from the P1 stack (layer/alpha combo refresh for geometry inputs, outputKeptFrame, showGeometryFrame).
  - verify: as P2.T1, plus the [seek] kept-frame check passes.
  - size: M
- [x] M1111.P2.T3 (dropped: P1.T2 attribution) If it is the abort's main-thread tail (progressEnd / refreshViewersOfTheBody re-render): defer it and drop the re-render once the timeline left the solved frame
  - files: Engine/Nodes/Loop/GeoSolverEnd.cpp
  - approach: keep the queued-on-main rule (~487).
  - verify: as P2.T1.
  - size: M
- [x] M1111.P2.T4 (dropped: P1.T2 attribution) If it is onSynced or the first Storm draw: move that work onto the viewport's render-thread path
  - files: Gui/SceneViewport.cpp
  - approach: threading change; opus.
  - verify: as P2.T1.
  - size: L
- [ ] M1111.P2.T5 Drop NATRON_STALL_STACKS from the env file; keep the 100 ms bound (switch to the native heartbeat only if P1 shows the Python gap is GIL-only)
  - files: Tests/gui/m404_geo_solver.environment, Tests/gui/m404_geo_solver.py
  - approach: bound stays 100 ms either way.
  - verify: m404 passes in the gate.
  - size: M
  - depends: M1111.P1.T2

- [x] M1111.P2.T6 Pace Storm frames behind pending window repaints on software GL
  - files: Gui/SceneViewport.cpp (render-thread job start, ~16999-17140, 17700-17760), Gui/SceneRenderPaintGate.h, the top-level window repaint hook it needs
  - approach: on software GL only (llvmpipe/softpipe detected from the GL renderer string), before the render thread starts a Storm frame, wait while a top-level window repaint/present is pending, up to a cap (~30 ms) so renders are never starved; GPU path unchanged. The skydome pass is not the cost (it only clears when there is no dome light).
  - verify: syntax-check; gate m404 [seek] and [cancel] pass at 100 ms with no main-thread glXSwapBuffers stall >= 100 ms in the stall log; scene GUI scripts and ctest green.
  - size: L

**Verification gate:** P1: one GUI-only rerun from an existing build. Fix: one remote gate with `--gui Tests/gui/m404_geo_solver.py`; [seek] and [cancel] stall checks pass at 100 ms on the first try, no StallMonitor stall >= 100 ms in either section.

## Decisions
- Claimed 2026-12-27 by natron-executor-4 after M1015 merged. The [seek] heartbeat window spans the jump, the 3 s cook and the seek back, so the 119 ms gap is not yet attributed; existing StallMonitor (Gui/StallMonitor.h) and the native MainHeartbeat are used to attribute it on CI before any fix.
- 2026-12-29 attribution (P1.T2, diag run 52130774642, 153/153 pass, max 61 ms in checked windows): every main-thread stall >= 50 ms in [seek] and [cancel] is the GUI thread in state S waiting in glXSwapBuffers (QWidgetRepaintManager::paintAndFlush -> QRhi::endFrame -> gallium cond_wait), while the NatronSceneRndr thread runs a Storm frame (UsdImagingGLEngine::Render -> HdxSkydomeTask / HdSt_RenderPass -> HgiGL submit) in the same llvmpipe rasterizer. natronSceneMainWaitMaxMs stayed 0 (no Natron lock). 90–98 ms swap-wait stalls recur through the whole log, so the 100–145 ms CI failures are that distribution's tail. P2.T1–T4 dropped; new P2.T6. Bound stays 100 ms: these are real blocks, not preemption.
- 2026-12-29 (user): fix by pacing Storm frames behind pending window repaints on software GL only, with a cap; not a test-only llvmpipe tweak and not a cheaper/different viewer draw. (b) skydome skip was wrong: HdxSkydomeTask only clears AOVs without a dome light and must stay first in the graph.
- 2026-12-29 P2.T6 at d6687ca837 (milestone/m1111-m404-seek-gui-stall): WindowPresentPace posts a low-priority marker to the main thread before each software-GL Storm frame and waits (cap 30 ms, wakes on cancel/stop/main-thread waits) until it is delivered, so repaints queued before the frame present first. Gap: repaints requested mid-frame are not covered; the gate decides. Gate 1: run 52654109598.
- 2026-12-29 gate 1 (52654109598, d6687ca837): m404 153/153 (seek 78 ms), m364 and ctest 1862/1862 green, but m600 playback slowed to a 72.5 ms mean, because the wait ran during playback. Fix (HEAD of milestone/m1111-m404-seek-gui-stall): playback frames skip the wait. Gate 2 (52665025474): m404 and m364 pass; m600 at 58.0 ms. A consultant found no pacing left (render start ~12 ms after edit vs ~10 on main; main-thread waits 0); the gap is Storm render length, which varies 39–54 ms between gates. m600 already fails on main at ~50 ms, so it is judged under M1096 - Gate Flakes Round 4's measured-budget fix. M1111 rides M1096's gate and PR.
