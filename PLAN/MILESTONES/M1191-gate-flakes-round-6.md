# M1191 - Gate Flakes Round 6

Fix the tests that still pass only on retry, or time out, after M1168 - Gate Flakes Round 5. Start with a scan of gate and PR CI logs since M1168 merged and work only on what still fails.

Follow-up of M1168 - Gate Flakes Round 5.

## Sightings
- (inbox, 2026-12-31) PR #896 CI, run 52818495763, debug leg, job 163617467593: `ParticleGpuBirthTest` (#999) and `PyroCollisionTest` (#1010) both hit the 300 s ctest timeout. The branch (F59 batch 2: viewer purposes, Sharpen brush, paint preview rewiring) touches neither particles nor pyro, and both passed in the branch's release remote gate (run 52800390006). M1168.P1.T1 gave PyroCollisionTest a long-suite timeout; check whether the debug leg picks that property up.
- (natron-executor-4, 2026-12-31) PR #911 CI, run 52908958820, debug, job 163828065462: `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387) timed out at 300 s and failed again on rerun. `LiveSessionPersonalViewerTest`, `USDTexturePaintPrepareTest` and `Backends/NatronUtilityCancelLatencyPoints` (timeout) passed only on retry. This is the same set as PR #908 (inbox 08:00Z); the branch touched none of these areas.
- (inbox, 2026-12-31, filed 14:30Z) `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387) now fails on ctest's retry as well, on main and on branches, so it blocks every PR's green CI. It is an assertion failure, not a timeout: `Tests/PhotoThumbnailRenderer_Test.cpp:1391`, `cancelMs` 12976 vs `kCancelTimeoutMs` 3000. Seen in main's nightly debug CI on 46cdb51b66 and in PR #870 CI (run 52932715333, Test job). `Rows/EdgePolicyMatrixTest` (GPU dispatch HANG at `ReadsPastTheBoxByItsMode/15`) failed first-pass on both runs and passed on retry.
- (inbox, 2026-12-31, filed 08:00Z) PR #908 CI, run 52883174532, debug, job 163774590810 (M1163 - Node Transforms In Viewer, viewer transform handles): five failures in untouched areas, all passing in the branch's release remote gate on the same code. `Rows/EdgePolicyMatrixTest` (#1611) subprocess aborted at 300 s; `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (#387) timed out at 300 s; `CacheStressTest.Mip0AndMip1Requests` (#18) failed; `LiveSessionPersonalViewerTest.ADuplicateOwnerPicksTheFirst` (#292) failed after 126 s; `USDTexturePaintPrepareRace.RequestRacingAStopEndsPrepared` (#1566) failed.
- (inbox, 2026-12-31, filed 23:40Z) `USDRenderMoonRayTest.RerunIsIdentical` failed twice on one gate (release remote run 53043412467, branch feature/f56 "M975 - Render Settings Camera Re-Render", no HydraRender changes): pixel 466, 0.0493 vs 0.0691, the same pixel and values as F56 gate 52684947827; the rerun then missed at pixel 557. This meets M1168 - Gate Flakes Round 5's reopen trigger, so fix it here. Log: `.worktrees/m975/build/remote/release/ctest-shard1.log`.

## Phase 1191.1: Scan and fix

- [ ] M1191.P1.T1 — Scan CI since M1168 merged and list what still flakes
  - files: none committed; the result goes into this file's `## Sightings`
  - approach: list `ctest case passed only on retry` warnings and `***Timeout` lines across gate runs and PR CI (debug and release) since M1168 - Gate Flakes Round 5 merged (`gh api .../actions/jobs/<id>/logs`, since `gh run view --log` can come back empty). Group by test case, count failing iterations (grep FAILED, not PASSED), and mark branch-only failures and infra failures (runner disk, Docker pulls) as not taken. Add one task per flake still failing on main, each with its cause if the logs show one.
  - verify: `## Sightings` lists every test with its runs and counts, and each taken flake has a task.
  - size: M

- [ ] M1191.P1.T2 — Keep ParticleGpuBirthTest and PyroCollisionTest inside the debug-leg timeout
  - files: `Tests/SuiteProperties.cmake`, `Tests/Native/PyroCollision_Test.cpp`, the ParticleGpuBirth test sources, `.github/workflows/ci.yml` only if the debug leg sets its own timeout
  - approach: find why both reached 300 s on the debug leg when M1168.P1.T1 gave PyroCollisionTest a ~900 s long-suite timeout (property not applied on that leg, or the debug leg overrides it). Fix the property path first; if a suite is simply too slow under debug, cut its work (fewer frames or a smaller grid with the same assertions) rather than loosening a tolerance.
  - verify: debug PR CI runs both suites under their intended timeout, first try; the release gate is unchanged.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests` green with no retry of the taken flakes; then PR CI (debug + release GPU-off) green first try.
