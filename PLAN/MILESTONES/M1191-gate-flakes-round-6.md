# M1191 - Gate Flakes Round 6

Fix the tests that still pass only on retry, or time out, after M1168 - Gate Flakes Round 5. Start with a scan of gate and PR CI logs since M1168 merged and work only on what still fails.

Follow-up of M1168 - Gate Flakes Round 5.

## Sightings
- (inbox, 2026-12-31) PR #896 CI, run 52818495763, debug leg, job 163617467593: `ParticleGpuBirthTest` (#999) and `PyroCollisionTest` (#1010) both hit the 300 s ctest timeout. The branch (F59 batch 2: viewer purposes, Sharpen brush, paint preview rewiring) touches neither particles nor pyro, and both passed in the branch's release remote gate (run 52800390006). M1168.P1.T1 gave PyroCollisionTest a long-suite timeout; check whether the debug leg picks that property up.
- (natron-executor-4, 2026-12-31) PR #911 CI, run 52908958820, debug, job 163828065462: `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387) timed out at 300 s and failed again on rerun. `LiveSessionPersonalViewerTest`, `USDTexturePaintPrepareTest` and `Backends/NatronUtilityCancelLatencyPoints` (timeout) passed only on retry. This is the same set as PR #908 (inbox 08:00Z); the branch touched none of these areas.
- (inbox, 2026-12-31, filed 14:30Z) `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387) now fails on ctest's retry as well, on main and on branches, so it blocks every PR's green CI. It is an assertion failure, not a timeout: `Tests/PhotoThumbnailRenderer_Test.cpp:1391`, `cancelMs` 12976 vs `kCancelTimeoutMs` 3000. Seen in main's nightly debug CI on 46cdb51b66 and in PR #870 CI (run 52932715333, Test job). `Rows/EdgePolicyMatrixTest` (GPU dispatch HANG at `ReadsPastTheBoxByItsMode/15`) failed first-pass on both runs and passed on retry.
- (inbox, 2026-12-31, filed 08:00Z) PR #908 CI, run 52883174532, debug, job 163774590810 (M1163 - Node Transforms In Viewer, viewer transform handles): five failures in untouched areas, all passing in the branch's release remote gate on the same code. `Rows/EdgePolicyMatrixTest` (#1611) subprocess aborted at 300 s; `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387) timed out at 300 s; `CacheStressTest.Mip0AndMip1Requests` (#18) failed; `LiveSessionPersonalViewerTest.ADuplicateOwnerPicksTheFirst` (#292) failed after 126 s; `USDTexturePaintPrepareRace.RequestRacingAStopEndsPrepared` (#1566) failed.
- (inbox, 2026-12-31, filed 23:40Z) `USDRenderMoonRayTest.RerunIsIdentical` failed twice on one gate (release remote run 53043412467, branch feature/f56 "M975 - Render Settings Camera Re-Render", no HydraRender changes): pixel 466, 0.0493 vs 0.0691, the same pixel and values as F56 gate 52684947827; the rerun then missed at pixel 557. This meets M1168 - Gate Flakes Round 5's reopen trigger, so fix it here. Log: `.worktrees/m975/build/remote/release/ctest-shard1.log`.
- (M1191.P1.T1 scan, 2026-12-31) Not taken: RotoPaintHostTest (branch-only, F59 Sharpen, `RotoDrawableItem.cpp:985`, run 52818495763); `USDRenderCyclesProjectionTest.Project3DUndoesTheLens` (one tolerance miss on integration/f48-batch1, run 53016868866); `SceneDrawBoxes.AMovedCamera...` on m679 and `NatronUtilitySubdivRender.ADicingCameraRecords...` on m924 (deterministic, branch-only). No runner-disk or Docker-pull failures seen.
- (scan) **Taken: `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain`.** First-try failure in 9 of 12 debug Test jobs scanned, including main run 52896644452 (job 163807599243), and branches m1181, m1164, m1204, f48-batch1, m287, m912. Never still-failed after retry. Always `Tests/OverlayPointMap_Test.cpp:1286`, `released.expired()` false; 12-19 ms, so not load.
- (scan) **`ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387): covered by M1197 - Thumbnail Cancel Under Load,** not taken here. 4 of 4 debug jobs still failed after retry (`PhotoThumbnailRenderer_Test.cpp:1391`, cancelMs 3969-14783 vs 3000), main included.
- (scan) **Taken: `Rows/EdgePolicyMatrixTest`.** First-try failure, passing on retry, in 3 debug jobs (main 163807599243, 163945585481, 163774590810). Always `HANG: the GPU dispatch did not finish within 60000 ms in Rows/EdgePolicyMatrixTest.ReadsPastTheBoxByItsMode/15` (root CardProject25D1, window 0,0-64,48).
- (scan) **Taken: `LiveSessionPersonalViewerTest.ADuplicateOwnerPicksTheFirst`.** Passed only on retry in PR #911 (163828065462) and PR #908 (163774590810); `Tests/LiveSessionPersonalViewer_Test.cpp:1042`, `quiesce()` false after ~125 s.
- (scan) **Taken: `USDTexturePaintPrepareTest.ToolSwitchKeepsResidentTilesThroughTheGrace` and `USDTexturePaintPrepareRace.RequestRacingAStopEndsPrepared`.** Passed only on retry in #911 (`USDTexturePaintPrepare_Test.cpp:821`) and #908 (:865), both at `pumpUntil(isPaintPrepared, kWaitMs)`; `USDTexturePaintPart1/Part2` also retried in run 52932715333.
- (scan) **Taken, thin: `CacheStressTest.Mip0AndMip1Requests`.** One first-try failure in #908 (`CacheStress_Test.cpp:948-954`, 2560 samples differ), which suggests a real mip cache race; also passed only on retry in M924's gate 53064926880.
- (scan) **Taken: `USDRenderMoonRayTest.RerunIsIdentical`** (see the 23:40Z bullet).
- (scan) Watch only: `ParticleGpuBirthPart2` (retry, run 52932715333; T2 covers the family), `LensFlareGpu`, `LensFlareGpuRegionTest`, `Backends/NatronUtilityCancelLatencyPoints` (one retry each, no cause shown).
- (inbox, 2026-12-31, filed 21:00Z) `USDRenderMoonRayTest` abort cases fail under parallel repeat on unchanged main 8c912c3d45. In run 53000085430 (debug, `:50`, parallel 6), `AbortOfALargeFrameReturnsPromptly` stalled 150 s in 'render after abort' in 4 copies and `AReleasedEngineDoesNotBlockTheRenderThread` failed. On the M810 branch, `AbortEndsTheRenderProcessPromptly` took 2.74 s against its 2.5 s `kShutdownBound` (parallel 6), and `AnAbortEndsARenderWaitingForItsEngine` took 2.57 s (parallel 2); mcrt was OOM-killed with six 2048x2048 frames at once. Evidence: `.local/tmp/flake-evidence/usdrender-moonray-abort-baseline-main-2026-12-31.log`. The 20:00Z OverlayPointMapTest report is covered by T3.
- (inbox, 2026-12-31, filed 23:00Z by natron-executor-2) `Tests/gui/scene_armed_pick.py` fails deterministically at "the Scene Graph panel lists the scene", on the M927 gate (run 53068786340) and on the M679 AppImage (5ed18b618a). The Scene Graph panel starts hidden and isn't in the default layout (`Gui/GuiPrivate.cpp:498`), and a hidden panel defers reading its rows (`Gui/SceneGraphPanel.cpp:2692`), so the tree has 0 rows.

## Phase 1191.1: Scan and fix

- [x] M1191.P1.T1 — Scan CI since M1168 merged and list what still flakes
  - files: none committed; the result goes into this file's `## Sightings`
  - approach: list `ctest case passed only on retry` warnings and `***Timeout` lines across gate runs and PR CI (debug and release) since M1168 - Gate Flakes Round 5 merged (`gh api .../actions/jobs/<id>/logs`, since `gh run view --log` can come back empty). Group by test case, count failing iterations (grep FAILED, not PASSED), and mark branch-only failures and infra failures (runner disk, Docker pulls) as not taken. Add one task per flake still failing on main, each with its cause if the logs show one.
  - verify: `## Sightings` lists every test with its runs and counts, and each taken flake has a task.
  - size: M

- [x] M1191.P1.T2 — Keep ParticleGpuBirthTest and PyroCollisionTest inside the debug-leg timeout
  - files: `Tests/SuiteProperties.cmake`, `Tests/Native/PyroCollision_Test.cpp`, the ParticleGpuBirth test sources, `.github/workflows/ci.yml` only if the debug leg sets its own timeout
  - approach: find why both reached 300 s on the debug leg when M1168.P1.T1 gave PyroCollisionTest a ~900 s long-suite timeout (property not applied on that leg, or the debug leg overrides it). Fix the property path first; if a suite is simply too slow under debug, cut its work (fewer frames or a smaller grid with the same assertions) rather than loosening a tolerance.
  - verify: debug PR CI runs both suites under their intended timeout, first try; the release gate is unchanged.
  - size: M

- [x] M1191.P1.T3 — Fix OverlayPointMapTest holding a released load
  - files: `Tests/OverlayPointMap_Test.cpp` (~1286, fixture ~1252), the OverlayPointMap load path it exercises
  - approach: `released.expired()` is false, so something still owns the released load (a queued notify, a callback capture, a cache entry). Find it and release it deterministically; no sleeps or retries.
  - verify: `--repeat-test OverlayPointMapTest:200` with no FAILED iteration; debug PR CI shows no retry for it.
  - size: M
- [x] M1191.P1.T4 — Fix the Rows/EdgePolicyMatrixTest GPU dispatch hang at ReadsPastTheBoxByItsMode/15
  - files: the Rows/EdgePolicyMatrixTest sources, the Rows dispatch/shader path for root CardProject25D1
  - approach: the hang is always parameter 15. Find the non-terminating loop or missing barrier for that edge policy/mode and fix it. If it is a lavapipe-only pitfall (see memory lavapipe-kernel-pitfalls), reshape the kernel to avoid it rather than skipping the case.
  - verify: 50 repeats of the suite under lavapipe with no HANG line; the debug leg passes first try.
  - size: M
- [x] M1191.P1.T5 — Make LiveSessionPersonalViewerTest.ADuplicateOwnerPicksTheFirst quiesce reliably
  - files: `Tests/LiveSessionPersonalViewer_Test.cpp` (~1042, `quiesce()`), the session code it waits on
  - approach: find what `quiesce()` waits on and why it sometimes exceeds 125 s under debug load; fix the wait condition or the work, not the bound.
  - verify: 100 repeats with parallel load and no FAILED iteration.
  - size: M
- [ ] M1191.P1.T6 — Fix the USDTexturePaintPrepare flakes (Test and Race cases)
  - files: `Tests/Scene/USDTexturePaintPrepare_Test.cpp` (~821, ~865), the paint-prepare code
  - approach: `isPaintPrepared()` never turns true within `kWaitMs` on first try. Look for a lost wake-up or a stop/prepare race and fix the code; change the test pump only if the pump is the fault.
  - verify: 100 repeats with no FAILED; `USDTexturePaintPart1/Part2` no longer retry.
  - size: M
- [x] M1191.P1.T7 — Check CacheStressTest.Mip0AndMip1Requests for a mip cache race
  - files: `Tests/CacheStress_Test.cpp` (~948-954), the mip cache code
  - approach: the cached plane differs from the reference in 2560 samples. Rule out stale mip reuse across concurrent Mip0/Mip1 requests. If 500 repeats show nothing, record it as unreproduced here and change no code.
  - verify: 500 repeats with no FAILED, or the unreproduced note.
  - size: M
- [x] M1191.P1.T10 — Dock the Scene Graph panel in scene_armed_pick.py before reading its rows
  - files: `Tests/gui/scene_armed_pick.py`
  - approach: dock the panel first with a pane split and `app.moveTab("sceneGraph", ...)`, as `Tests/gui/m600_nodes_selection.py:388-401` does, then wait for its rows.
  - verify: the script passes under a local GUI run from a gate AppImage (gui-local.sh), then in the remote gate's `--gui` step.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests` green with no retry of the taken flakes; then PR CI (debug + release GPU-off) green first try.

## Decisions
- 2026-12-31 — Overlap at claim (natron-executor-4): T2 waits on M1181 - Debug Test Time Budget (natron-executor-8, doing), which also edits `Tests/SuiteProperties.cmake` and owns debug-leg timeouts and may absorb T2. T8 and T9 wait on M810 - MoonRay Startup Stall Bound and M972 - Denoised MoonRay Grain And Cycles Dark Arc (both natron-executor-8, doing), which edit `Tests/Scene/USDRenderMoonRay_Test.cpp`. T3-T7 go first.
- 2026-12-31 — T3 root cause: `OverlayMapFetch.cpp` `runJob` kept a function-scope copy of the loaded result past `idle.notify_all()`, so `waitForFetches` could return while the worker still owned it. The worker now resets its copies before releasing the slot (code 76286aea23). Repeat verify rides the milestone gate.
- 2026-12-31 — T4 root cause: not a kernel hang. lavapipe compiles the CardProject25D pipeline inside the first submit and takes more than 60 s on the debug runner; the thread dump shows LLVM register allocation under `llvmpipe_launch_grid`, and the passing retry took 57.9 s. `cardproject.slang` inlined `cardCoord` five times for the Jacobian taps; it now has one call site in a runtime-trip loop (code 2708d52ee3). If the compile is still near 60 s, de-duplicate `lensMap` the same way.
- 2026-12-31 — T5 root cause: a lost wake-up in the live-session read loops (`SessionClient.cpp`, `SessionHost.cpp`). Handling a message can run the event loop (the project load on join), and Qt doesn't re-emit `readyRead` while its slot runs, so bytes arriving mid-load sat unread. In `ADuplicateOwnerPicksTheFirst` no later traffic arrives to flush them. Both loops now continue while unread bytes remain (code 3a279b28e0). Gate adds 100 repeats of the case and the whole LiveSession group.
- 2026-12-31 — T6: no code bug found. The prepare/stop orderings, the wake-ups and `pumpUntil` all check out. The #911 log shows the whole suite at about 2x its retry time, with a neighbour's single prepare at 9.4 s against the 10 s bound, so the failure is most likely a slow prepare under debug/llvmpipe load. An alternative, unproven: a queued input change runs `cancelPaintPrepare()` (`TexturePaintBase.cpp` `onInputChanged`) and nothing re-requests it. The bound stays; the two assertions now print prepareActive, generation and waitedMs (code 93c1600843), so the next failure tells the two apart. Follow up then.
- 2026-12-31 — T7 root cause: the wrong mip-1 values were level 0 halved. An entry built by the earlier mip-1 request survived `clearEverything()` because `Cache::clear` skips held entries, and the pool thread's `FrameFuture` still held a copy of the root planes after `finish()` (`RenderScheduler.cpp` `runOneTask`; the test helper copied them with `getRootPlanes()`). New `FrameFuture::takeRootPlanes()` moves them out, and `Tests/RenderBothWays.cpp` uses it (code 525ec5600d). The `RenderScheduler.cpp` edit is a new additive method, away from M492 - Image-Driven Warp Providers' ranges (natron-executor-5). The ~40 other `getRootPlanes()` callers keep copy semantics.
- 2026-12-31 — T10 (code 626156614c): the script docks the Scene Graph to the right of the viewer pane before waiting for its rows. It is verified by the gate's `--gui Tests/gui/scene_armed_pick.py` step.
- 2026-12-31 — T2 closed with no code change. After M1181 - Debug Test Time Budget merged (32e13af2fb), `Tests/SuiteProperties.cmake` gives PyroCollisionTest 900 s and splits ParticleGpuBirth into parts. On debug gate 1 (run 53074485685), `ParticleGpuBirthPart2` took 171.6 s and `PyroCollisionTest` 59.7 s, both first try.
- 2026-12-31 — Gate 1 (debug, run 53074485685, T3-T7): `OverlayPointMapTest` passed 200 of 200 repeats. `Rows/EdgePolicyMatrixTest` (157.8 s, no HANG), `LiveSessionPersonalViewerTest`, all `USDTexturePaint*` suites and `CacheStressTest` passed first try. Shard 1 was cut off while `NativeDenoiseProfiledReferenceTest` ran (the job step limit). The ThumbnailRendererFixture failure is M1197 - Thumbnail Cancel Under Load's.
- 2026-12-31 — T8 and T9 (the MoonRay flakes) moved to the follow-up row M1211 - MoonRay Test Flakes, because they wait on M810 - MoonRay Startup Stall Bound and M972 - Denoised MoonRay Grain And Cycles Dark Arc, and this milestone ships without them.
- 2027-01-01 — Final gate (fast, run 53097514142) 2014/2014 first try, GUI 66/66; draft PR #946. Review round 1 (Claude opus): 0 high, 5 medium, 3 low. The PR body's explanations were corrected, and `takeRootPlanes()` was extended to seven more test callers that clear the cache after reading planes (dd2b1602c4). T4-T7's repeat verifies hadn't been run; they now run as gates (EdgePolicyMatrix:50 debug, LiveSessionPersonalViewer:100, USDTexturePaintPrepare:100, CacheStress:500). T6 stays open: a failure printing prepareActive=0 means the cancel path (`cancelPaintPrepare()` from `onInputChanged`, with nothing re-requesting the prepare).
- USDRenderCyclesLiveTextureTest UDIM warning flake (inbox 2027-01-01T06:30Z) split out as M1215 - Live Texture Warning Race, so this milestone ships on its current scope.
- Repeat gate LiveSessionPersonalViewerTest ×100 debug (run 53116731912): 100/100; its only failure was the thumbnail cancel timeout M1197 - Thumbnail Cancel Under Load fixed. Main merged in (d6c3c9c590) before the remaining repeats.
- 2027-01-01 — Repeat gate USDTexturePaintPrepareTest ×100 debug (run 53136824362): full suite 2017/2017, but iteration 2 failed `PrepareThenPenDownReadsNoBasePagesFromHost` (:568) and `BaseReadFromResidentTilesMatchesTheFile` (:523) at `pumpUntil(isPaintPrepared, kWaitMs)`, waits the T6 diagnostics did not cover. T6 reopened for a root-cause fix.
- 2027-01-01 — T6 root cause (fa925ae9e6): no lost wake-up or dropped prepare in TexturePaintBase.cpp (request/worker/stop paths checked). All four concurrent repeat iterations timed out identically at ~10.3 s: the host-base prepare (bake + resident-tile upload) takes ~6-9 s in debug under normal ctest load and ~1.5-2x that under the 4x repeat load. The paint-prepare waits now use a 30 s bound with prepareActive/generation/waitedMs in the failure; kWaitMs stays 10 s for other waits. Reopen trigger: a 30 s timeout printing prepareActive=0.
- 2027-01-01 — Repeat run 53160356818 (fa925ae9e6): prepare waits held, but the stroke-without-prepare wait (:498) and uploadStarted (:563) time the same host-base build and stayed at 10 s; all 4 copies failed identically at those points (~3x slowdown under the gate, no lock/starvation pattern; consultant, high confidence). 9f300789e1 puts all host-base waits on kHostBaseWaitMs = 30 s with state diagnostics; the stroke after a completed prepare and all cancel bounds keep 10 s. --repeat-parallel stays 4.
- 2027-01-01 — Repeat gate Rows/EdgePolicyMatrixTest ×50 debug (run 53159819081, d6c3c9c590): 50/50, full suite 2017/2017 first try.
- 2027-01-01 — 9f300789e1 failed to compile on the remote gate (run 53177178861: `effect` undeclared in DeleteDuringPrepareEndsClean); fixed in 446ed59697, repeat gate rerun as run 53180307688.







