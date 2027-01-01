# M1197 - Thumbnail Cancel Under Load


Regression after M1134 - Faster Stills Thumbnails (bbb83d0dc3), filed by natron-executor-8 on 2026-12-31. `ThumbnailRendererFixture.TheChildCancelsTheJobItRendersAndRendersTheNextOne` (`Tests/PhotoThumbnailRenderer_Test.cpp:1391`) failed in a debug remote run on a branch identical to main 46cdb51b66: `cancelMs < PhotoThumbnailRenderer::kCancelTimeoutMs`, 3940 vs 3000 ms. The suite also hit the 300 s ctest timeout on its first pass, and the rerun failed again. Run 52906078543, shard 1 (debug, under `--repeat-test` background load). Evidence: `.local/tmp/flake-evidence/thumbnail-cancel-timeout-2026-12-31.txt` on the natron-executor-8 host.

Goal: find whether the child's cancel of an in-flight render is genuinely slower since M1134 (for example a decode step that no longer checks for cancellation) or the test's bound doesn't hold for a debug build under load, and fix the cause rather than widening the bound. The suite must also finish well inside its ctest timeout.

## Decisions

- 2026-12-31 — Elaborated at claim by natron-executor-4 from an opus diagnosis.
  - **Root cause:** `PassExecutor.cpp` `runRowPass` and the LineX loop in `runLinePass` check for cancel only every 16 lines, whatever a line costs. For the test's Median of size 60 on a 512x512 take, one row costs about 278 ms at -O0, and pool threads see a cancel only at the owner's next check, so the wait is up to about 9 s. M1134 - Faster Stills Thumbnails didn't add the interval; it added the test, which now cancels rather than kills the child.
  - **The 300 s suite:** M1134 moved four preemption tests to a 512x512 take with a Median of size 20, about 35-39 s each in debug and 95-117 s under load.
  - **Fix:** `PassExec::abortCheckLines(samplesPerLine)` checks more often as lines get costlier, down to every line, with about 262k samples between checks. The four tests use `kBackgroundMedianSize = 8`. Neither `kCancelTimeoutMs` nor the ctest timeout changes. Code a562b0339b.
- Merged to main as 147f796fb7 (PR #943): abort checks scaled by samples per line in PassExec; release repeat 20/20 (run 53104317124), PR CI 53117838287 green. Kernel-loop abort costs deferred to M1213 - Cost-Aware Abort Checks In Kernel Loops.

## Phase 1197.1: Fix and verify

- [x] M1197.P1.T1 — Cost-weighted abort checks in the pass executor
  - files: `Engine/Nodes/Image/PassExecutor.{h,cpp}`, `Tests/Native/NativePassScratch_Test.cpp`
  - approach: `abortCheckLines()` scales the 16-line interval by pixels × taps per sample; `runRowPass` and the LineX path use it.
  - verify: `PassAbortCheckTest.CostlierLinesAreCheckedMoreOftenDownToEveryLine`; `TheChildCancelsTheJobItRendersAndRendersTheNextOne` well under 3000 ms on the debug leg.
  - size: M
- [x] M1197.P1.T2 — Cheaper background take in the four preemption tests
  - files: `Tests/PhotoThumbnailRenderer_Test.cpp`
  - approach: Median size 20 becomes 8 through `kBackgroundMedianSize`, still long enough to be rendering when the visible request arrives.
  - verify: each under about 10 s in debug; none fails with "rendered before ... could arrive" in release.
  - size: M
- [ ] M1197.P1.T3 — Gate on both legs
  - files: none
  - approach: run a debug remote gate with `--repeat-test ThumbnailRendererFixture:20` under load, plus PR CI for release. If release finishes a preemption test too early, use size 10.
  - verify: no FAILED iteration; the ThumbnailRendererFixture suite total is well inside 300 s.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh debug --tests --repeat-test ThumbnailRendererFixture:20` green; then PR CI (debug + release) green first try.

