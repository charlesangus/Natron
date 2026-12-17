# M857 - MoonRay Deep Abort Timing Flake

`USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~3604-3624, from F24 - Deep Rendering) took 1.23 s against its 1 s limit in remote gate run 48274597761 (M856 branch, 2026-12-09), then passed on ctest's rerun; it retry-passes on most gates since. Fix the cause rather than widening the limit (renders must cancel fast).

Diagnosis (consultant, 2026-12-17): the window runs from the abort to `render()` returning, and `render()` waits for its job on the CPU render thread (`runAndWait`, `Engine/Nodes/Scene/HydraRenderImpl.cpp` ~1782-1805). Each test ends with `HydraRender::release(&owner)`, which queues `cpu.releaseEngine(owner)` (~5431); `releaseEngine` (~2081-2108) erases the entry, so the MoonRay engine — whose Arras session end takes a second or more (~1919-1921) — is destroyed inline on the render thread. M807 - Cycles Cancel Without Blocking Teardown moved destruction to the `EngineReaper` only for `forgetOwner` (~2113-2121) and cancelled passes (`discardEngine` ~1908-1917); plain release and LRU eviction (~2242) still destroy inline. The next test's render job queues behind that teardown (the `{dispatcherExit} ... socket was disconnected` line). The same stall hits users: releasing or evicting one MoonRay/Cycles engine blocks another node's cancel for the session shutdown.

## Scope

**In:**
- Released and evicted Cycles/MoonRay engines are destroyed on the reaper, not inline on the render thread.
- A regression test: a render aborted right after another owner's engine release returns within 1 s.
- Abort-latency output in the deep abort test.

**Out:**
- Widening the 1 s bound.
- Making `newEngine` or MoonRay's first `Render()` cancellable (file a follow-up if the new output shows them).
- Storm/GL release; the Utility renderer (M852 - Utility Renderer Points).

**Edge cases:**
- Reaper full (capacity 8, `Engine/Nodes/Scene/EngineReaper.cpp` ~39) still destroys inline; acceptable.
- Release while `mustRetireEngines` holds; the Cycles thread-count drop of all engines (~2153+); process exit drains the reaper (`releaseAllCpuEnginesAndWait` ~5650-5657).

## Phase 857.1: Reap released engines

- [x] M857.P1.T1 — Released Cycles/MoonRay engines end on the reaper
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`releaseEngine` ~2081-2108, `forgetOwner` ~2113-2121)
  - approach: in `releaseEngine` (non-GL path, before the erase at ~2106), call `reapEngine(found->second)` when `reapsEngine(renderer)`, as `forgetOwner` does; drop `forgetOwner`'s now-duplicate reap. This covers `releaseAllEngines`, eviction (~2242) and the cross-thread release (~4813). Keep `mustRetireEngines` first. The next build already waits cancellably for the reaper (~2965).
  - verify: review that `releaseAllCpuEnginesAndWait` still drains the reaper; the remote gate below.
  - size: M

- [x] M857.P1.T2 — Regression test and abort timing output
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp`, `Tests/Scene/CancelLatencyTestUtils.h` (read)
  - approach: new `USDRenderMoonRayTest` test: render owner A at 2 samples, `HydraRender::release(&A)`, then straight away render owner B aborted early (`CancelLatencyTestUtils::renderAbortedIntoFirstPass`, or abort at 100 ms); expect under 1 s and the reaped count (`EngineReaper::getReapedCount`) to rise. In `AnAbortedDeepRenderReturnsWithinASecond`, print an `[ ABORT    ]` line (seconds, engine build count delta) like the existing one near ~638. Keep the 1 s bound. Old gtest only (no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`).
  - verify: the remote gate below.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --repeat-test '^USDRenderMoonRayDeepTest$:20'` plus repeats of `^USDRenderMoonRayTest$` and `^USDRenderCyclesDeepTest$` (as many as build.sh accepts in one run, else follow-up runs); no FAILED iteration and printed abort seconds under 1; PR CI green.

## Decisions

- Overlap with M852 - Utility Renderer Points (natron-executor-2) on `HydraRenderImpl.cpp` judged non-conflicting: one small hunk in the engine-cache release path (~2081-2121), away from the Utility code M852 changes. Rebase onto whichever lands first.
- Implemented in f3653b0c14 on milestone/m857-moonray-deep-abort-timing-flake. `build.sh` takes one `--repeat-test`, so the gate repeats `USDRenderMoonRayDeepTest` and the full ctest covers the other suites once.
- Startup timing (3fd7bb12c2, gate run 49961979438): on an abort during startup the reaper wait was 0 s and `newEngine` 0.004-0.011 s; MoonRay's first render pass took 0.65-2.23 s and the cancel arrived during it. MoonRay cannot stop a pass part-way, so `render()` waits for the pass to end. The deep abort test still took 0.2-1.8 s; the "after a release" test 0.36-0.65 s.
- Release fix only (user, 2026-12-17): ship the reaper release fix and the timing output; the first-pass wait goes to a follow-up milestone (inbox). Options put to the user: abandon the pass on cancel (render() returns at once, the next render waits for the abandoned pass), a shorter first pass, both, or this. `AnAbortedDeepRenderReturnsWithinASecond` and `AbortOfALargeFrameReturnsPromptly` stay known flakes until the follow-up lands.
- Review round 1 (PR #693): 6 findings fixed. The new test became `AReleasedEngineDoesNotBlockTheRenderThread` (b16aeb2057): the render thread handles a release in 0.001-0.004 s on CI (bound 0.25 s); asserting B's abort latency whenever the fallback fired measured the deferred first-pass wait instead. `AbortOfALargeFrameReturnsPromptly` still fails under load: reaper wait 0 s, `newEngine` at most 0.015 s, first pass 1.7-3.7 s under repeat load.

Shipped: PR #693 squash-merged as 75f2add95b on 2026-12-17.
