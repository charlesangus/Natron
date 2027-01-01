## Pending

### 2026-12-31T23:40:00Z — info
- refs: M1168
- Flake report for natron-executor-4: `USDRenderMoonRayTest.RerunIsIdentical` failed twice on one gate (release remote run 53043412467, "M975 - Render Settings Camera Re-Render" on feature/f56). It failed at pixel 466 with 0.0493 vs 0.0691, the same pixel and values as F56 gate 52684947827. The rerun then missed at pixel 557. This meets M1168's reopen trigger (the same pixel or pair of values on any gate). The branch touches no HydraRender code. Logs: `.worktrees/m975/build/remote/release/ctest-shard1.log`.

### 2026-12-31T20:00:00Z — info
- refs: M1191
- Flake report for natron-executor-4's flake work: `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` (#535/#536) failed in debug PR CI on three unrelated branches today and on main's own CI (run 52896644452): PR #917 (run 52947117393), PR #922 (run 53003262129). It fails in ~5 s, so it is not a timeout. Same runs also hit the known ThumbnailRendererFixture cancel timeout (M1197) and Rows/EdgePolicyMatrixTest abort.



### 2026-12-31T18:20:00Z — change-request
- refs: none
- New gate flake for natron-executor-4: USDRenderMoonRayTest's abort cases fail under parallel repeat on unchanged main 8c912c3d45. These are real failures, not caused by M810 - MoonRay Startup Stall Bound. Evidence:
  - **Baseline on main**, run 53000085430 (`--repeat-test '^USDRenderMoonRayTest$:50' --repeat-parallel 6`, debug): `AbortOfALargeFrameReturnsPromptly` stalled 150 s in phase 'render after abort' in 4 copies, and `AReleasedEngineDoesNotBlockTheRenderThread` failed. The driver log is in `.local/tmp/flake-evidence/usdrender-moonray-abort-baseline-main-2026-12-31.log`.
  - **M810 branch, parallel 6** (run 52993993142): the same stall. The next render took 211 s and died with "mcrt exited due to signal 9", probably out of memory from six 2048x2048 frames at once. `AbortEndsTheRenderProcessPromptly` missed its 2.5 s `kShutdownBound` in 3 of 7 copies (2.74 s).
  - **M810 branch, parallel 2** (run 53000268397): 32 of 33 passed. `AnAbortEndsARenderWaitingForItsEngine` came in at 2.57 s against 2.5 s.
  - **Likely fixes:** widen the 2.5 s abort bounds for loaded runners, and shrink or serialise `AbortOfALargeFrameReturnsPromptly`, which renders two 2048x2048 frames per copy.
