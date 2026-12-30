# M1160 - Curve Cook Test Flakes

Two curve network tests failed and passed on retry in M489 - Curve Sources From Shapes, Tracks And Cameras' gate 14 (run 52257498996, shard 2). Find out whether each is a product bug before touching its assertion. All paths are on `feature/f32-channel-networks`.

- `CurveNetCookSchedulerTest.FlippingExpressionFailureStands` (`Tests/Network/CurveNetCookScheduler_Test.cpp:936`): `gate->started()` was 6, expected 4. Extra cooks started after the node first looked idle.
- `CurveNetImageSample.ForeignDriverCookedFirst` (`Tests/Network/CurveNetImageSample_Test.cpp:865`): `rendersBeforeDependencies` was 1, expected 0. A render ran before one of its foreign dependencies had a published set.

## Scope

**In:**
- The cause of each, a product fix where the scheduler is wrong, and a deterministic test.

**Out:**
- The `CurveNetCookSchedulerTest` sighting with no captured case in M1096 - Gate Flakes Round 4 (run 51782016387), unless it turns out to be the first one here.

## Phase 1160.1: Diagnose and fix

- [x] M1160.P1.T1 — Image Sample renders only after its foreign dependencies cook
  - files: `Engine/Nodes/Network/CurveNet/` (cook scheduler, Image Sample), `Tests/Network/CurveNetImageSample_Test.cpp` (809-869)
  - approach: reproduce with `--gtest_repeat` under CPU load and log cook order. Tell apart a cook that starts before the driver or read node publishes (a product race: fix the ordering in the scheduler) from a set evicted or superseded between its cook and the hook's `lookup()` (a test artefact: record that each dependency cooked rather than looking it up).
  - verify: 200 repeats under load pass; the cause is recorded in this file's Decisions.
  - size: L
- [x] M1160.P1.T2 — A failing expression settles after a bounded number of cooks
  - files: `Engine/Nodes/Network/CurveNet/` (cook scheduler), `Tests/Network/CurveNetCookScheduler_Test.cpp` (920-942)
  - approach: find what starts the two extra cooks after `isIdle()` first holds. If the scheduler retries a failure whose inputs have not changed, fix it. If `isIdle()` is true for a moment between two queued cooks, make the test wait for a settled state. Don't raise the expected count.
  - verify: 200 repeats under load pass; the cause is recorded in this file's Decisions.
  - size: M

## Decisions

- 2026-12-29 — ForeignDriverCookedFirst was a product race: a worker started a dependent as soon as its cook dependency finished, before the dependency's set was cached on the main thread, so the render could read an empty set or wait on the main thread. Fix (fe3a4e40a7): jobs with cook dependencies start from the main thread only after every dependency's set is published; a stale or unpublished dependency cancels the job and the next refresh cooks again.
- 2026-12-29 — FlippingExpressionFailureStands was a test artefact: a cancelled cook still running can flip the expression's validity after the node first looks idle, moving its hash to a key that has failed only once, which is cooked again by the documented rule. The test now waits for a settled state (no cook of the node running across an event-loop pass); expected count unchanged.

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test CurveNetImageSample:40` green with no retries, and the same repeat for `CurveNetCookSchedulerTest` (one case per run; the second can be local), on top of `feature/f32-channel-networks`. May share one gate with M1159 - Curve Kernel Rename. No UAT of its own.

**Shipped:** 2026-12-30 — PR #887 (squash d1907913c2) into `feature/f32-channel-networks`, together with M1159 - Curve Kernel Rename. Gate 7: ctest 1942/0, CurveNetCookSchedulerTest 40/40; gate 6b: CurveNetImageSample 40/40; PR CI 52741759270 green.
