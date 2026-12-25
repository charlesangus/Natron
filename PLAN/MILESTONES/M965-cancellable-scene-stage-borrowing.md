# M965 - Cancellable Scene Stage Borrowing

M965 - Cancellable Scene Stage Borrowing makes `SceneQueryPool::borrow` respect the render's abort. Raised in the PR #728 review of M498 - LensDistortion From Scene. Today a render aborted while its stage composes or loads payloads waits for the whole compose (`SceneQueryPool.cpp` ~214-218): `borrow` only hands out idle stages, and on a miss it runs `sync` and `applyLoadSet` on the borrower's own thread. Renders borrow LoadAll stages, whose payload compose runs inside one `SdfChangeBlock` in `SceneStage::sync` (`SceneStage.cpp` ~634-651) that cannot be interrupted, so checkpoints alone cannot meet the cancel bound. The fix moves the build onto a worker that the borrower waits on and can abandon, adds abort checkpoints between sublayer transfers and between `LoadAndUnload` batches, and makes a stage stopped mid-build report what it actually holds. Consumers: USDRender, GeoCameraProjection, USDLensDistortion, and LensDistortion/CardProject25D through SceneLensSource. Project rule: renders cancel fast.

## Scope

**In:**
- `borrow(payload, loadSet, errorMessage, const std::function<bool()>& aborted = {})`, plus an aborted result callers can tell apart from an error.
- Building the stage on a worker; borrowers of the same (stack, load set) share one in-flight build.
- Checkpoints in `SceneStage::sync` and `SceneOps::applyLoadSet`.
- Passing the abort through at the four consumers' render-time borrows.
- A latency test.

**Out:**
- Interrupting a single USD call (`SdfChangeBlock` close, one `LoadAndUnload`).
- The ReadScope wait behind a pending layer-reload writer (`SceneWriteBarrier.h` ReadScope).
- Authoring and menu borrows: the other ~35 call sites keep the default "never aborted".

**Edge cases:**
- A borrower holding a ReadScope while it waits must hold a `WaitScope` (`SceneWriteBarrier.h` WaitScope doc), or a pending writer deadlocks against the worker's own ReadScope.
- `SceneStage::applyLoadSet` sets `_appliedLoadSet` before applying (`SceneStage.cpp` ~1715-1717); an early stop stores the actual `getLoadSet()` (~1709) instead.
- An early stop inside the `transfers` loop leaves shared lineage layers half-filled (`SceneStage.cpp` ~636-641): check before the change block only, or mark the stage for teardown.
- An aborted resolve is not cached as a failure (`SceneLensSource.cpp` ~357-366) nor posted as "could not compose" (`USDRender.cpp` ~1104-1110, ~1165-1172).
- Repeated scrubs: at most one in-flight build per key, so builds don't pile up.
- An abandoned build (its starting render aborted, no waiter left) finishes in the background and its complete stage goes back to the pool; at most one in-flight build per key bounds the cost.

**Assumptions:**
- The abort source is the existing `aborted()` lambda pattern (`USDRender.cpp` ~2707, ~2734; `EffectInstance::aborted`, `EffectInstance.cpp` ~911).
- The worker needs no `SceneEvaluationContext`: payload and load set are passed in explicitly.
- Not measured: whether a LoadAll stage spends its time in the change-block close or in payload loads. If payload loads dominate, LoadNone + batched loads (P1.T1) might meet the bound without the worker; check the T1 test's timings before T2.

## Phase 965.1: Abortable build in the pool

- [x] M965.P1.T1 — Make a stage stopped mid-build report what it holds
  - files: `Engine/Nodes/Scene/SceneStage.{h,cpp}` (`sync` ~563, `applyLoadSet` ~1715), `Engine/Nodes/Scene/SceneOps.cpp` (`applyLoadSet` ~2675, `LoadAndUnload` loops ~2730-2790)
  - approach: add an optional `const std::function<bool()>& stop` argument. In `sync`, check it before the `SdfChangeBlock` and nowhere inside; return without touching `_payload`/`_subLayerPaths`. In `applyLoadSet`, check between `LoadAndUnload` calls. On a stop, set `_appliedLoadSet = getLoadSet()` and return a stopped flag.
  - verify: new `Tests/Scene/SceneQueryPool_Test.cpp` `SceneStageStop.*`: stop after the first batch, then `getAppliedLoadSet()` equals `getLoadSet()` and a re-borrow loads the rest. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`. Remote `build.sh fast --tests --ctest-regex SceneQueryPool`.
  - size: M

- [x] M965.P1.T2 — Build missing stages on a worker and let `borrow` wait abortably
  - files: `Engine/Nodes/Scene/SceneQueryPool.{h,cpp}` (h ~119-121, cpp ~156-221, `giveBack` ~223)
  - approach: keep in-flight builds in a list under `_mutex`, keyed by (`isSameStack`, `isSameLoadSet`). A borrower joins a matching in-flight build only if every waiter on it has aborted; otherwise it starts its own, as today (live concurrent borrowers keep parallel builds). The worker takes its own ReadScope, builds with `stop`, then hands the stage to the first live waiter, or to `giveBack` (pooled, complete) when no waiter is left; a build that was stopped early goes to `SceneTeardown` instead. The borrower waits on a condvar in ~10 ms slices that poll `aborted`, holding a `WaitScope`. On abort it returns an invalid lease with `Lease::wasAborted()` true and no error message. An empty `aborted` keeps today's synchronous path. Watch the worker + `WaitScope` interaction with `runExclusive`.
  - verify: `SceneQueryPoolAbort.*` with a payload of many payload arcs, timed with `steady_clock` against a `kCancelBound` of 500 ms (as `Tests/Scene/NatronUtilityCancel_Test.cpp` ~114-117): the abort returns within the bound; the next borrow of that key gets a complete stage; a later borrower of the key adopts an abandoned in-flight build (build counter 1). Same gtest constraints. `--ctest-regex SceneQueryPool`.
  - size: L

## Phase 965.2: Consumers pass the abort

- [x] M965.P2.T1 — Pass `aborted()` at render-time borrows and treat an abort as an abort
  - files: `Engine/Nodes/Scene/USDRender.cpp` (~1104-1110, ~1163-1172, ~2431), `GeoCameraProjection.cpp` (~63, ~174), `USDLensDistortion.cpp` (~438), `SceneLensSource.{h,cpp}` (~114, ~128, ~362; add an `aborted` argument, skip the cache on abort), `Engine/Nodes/Transform/LensDistortion.cpp` (~1196), `Engine/Nodes/Transform/CardProject25D.cpp` (~1266)
  - approach: pass `[this]() { return aborted(); }`. When the lease was aborted, return the render's aborted status with no persistent message and no cached `Resolved`.
  - verify: USDRender and LensDistortion tests that abort a render during a slow stage load and check it returns within the bound and posts no error. Same gtest constraints. `--ctest-regex "SceneQueryPool|USDRender_|LensDistortion"`.
  - size: M

- [x] M965.P2.T2 — Remaining render-time borrows pass `aborted()`
  - files: `Engine/Nodes/Scene/DeepWorldPosition.cpp`, `GeoUVProject.cpp`, `ParticleRender.cpp`, `USDProjectUV.cpp`, `Engine/Nodes/Transform/CardProject25D.cpp` (other `worldToFrame`/`cameraMatrices` callers, ~849, ~2672), `GeoCameraProjection::cameraPaths` if a render calls it
  - approach: same as P2.T1 — pass the render's `aborted()` into each render-time `borrow` (directly or via the GeoCameraProjection/SceneLensSource `aborted` arguments); on an aborted lease return the aborted status, post no message, cache nothing. Authoring/menu borrows keep the default.
  - verify: P2.T1's gate; syntax check of touched TUs.
  - size: M

**Verification gate:** one remote `build.sh fast --tests --ctest-regex "SceneQueryPool|SceneLoadSet|SceneStage|USDRender|LensDistortion|GeoCameraProjection|USDLensDistortion|LiveTexture|USDWrite|CardProject|DeepWorldPosition|GeoUVProject|ParticleRender|USDProjectUV"` green, then PR CI green (debug asserts).

## Decisions
- 2026-12-24: gate 2 (run 51673113391) failed 3 tests. USDLensDistortionMapTest and USDWriteProjectionTest were stale expectations from the main→F34 merge (`<file>_textures` layout). LensDistortion_StageAbort: buildArgsMap derived metadata (isIdentity → route() → sceneModel → borrow) before the render's abort was installed, so the borrow waited out the build; buildArgsMap now lends the render's abort. Aborted derivations (metadata, time-invariant metadata, identity, RoD, frames-needed) are no longer cached; new test LensDistortion_StageAbort.AbortWhileComposingKeepsNoIdentityAnswer. borrow() checks abort before its first poll. Commit a4a30e501e; gate 3 runs full fast ctest (run 51695293890).

- 2026-12-24 — Claimed by natron-executor-4 (F34 - Scene Lens Distortion member) and elaborated from an opus scout: the blocking case is the borrower composing itself inside one uninterruptible `SdfChangeBlock`, not waiting on another borrower, so the build moves to a worker.
- 2026-12-24 — **An abandoned build finishes and is pooled** (user): the re-render after a scrub or knob change reuses the stage; only the abort latency is bounded. Rejected: stop at the next checkpoint and drop the half-built stage.
- 2026-12-24 — P1.T1 ad122699f1 on milestone/m965-cancellable-scene-stage-borrowing (`sync`/`applyLoadSet` take `stop` + `bool* stopped`; tests SceneStageStop.*; syntax-checked). Its ctest runs in the same remote gate as P1.T2's to save a runner build.
- 2026-12-24 — **Borrowers join only abandoned builds** (user): a lease is exclusive, so sharing one build between live borrowers would serialise parallel cold renders. A borrower adopts an in-flight build only when all its waiters aborted; builds per key ≤ peak live borrowers. Rejected: waiting for the winner's stage; queueing builds per key.
- 2026-12-24: main merged into the F34 branch as a8a2fe67de (10 conflicts, opus-resolved, syntax-checked; touches LiveTextureStore, USDWriteFiles, SceneViewport, natronProject3D.glslfx). No gate of its own: merge the F34 branch into this lane before P1/P2 gates and add `LiveTexture|USDWrite` to the ctest regex so the merge rides this lane's gate.
- 2026-12-24: P1 gate (run 51642705335, 953fee7a9a) green: 6 new SceneStageStop/SceneQueryPoolAbort tests pass (AbortReturnsWithinBound 6.7 s incl. calibration). P1.T1 ad122699f1, P1.T2 953fee7a9a checked off.
