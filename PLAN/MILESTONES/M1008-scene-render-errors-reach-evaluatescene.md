# M1008 - Scene Render Errors Reach evaluateScene

A Scene node's `renderScene` failure message reaches the `error` out-parameter of `EffectInstance::evaluateScene`. From natron-executor-6's inbox entry of 2026-12-22, found in the M577 - USDConstraint Node gate: when `USDConstraint::renderScene` failed with a message, the `error` string returned by `evaluateScene` (`Engine/EffectInstanceRenderScene.cpp`) was empty, as the test output showed. The message is lost somewhere between the node's failure and the caller.

## Scope

**In:**
- Tracing where the message is dropped, for a node that fails in `renderScene` with a known message.
- Propagating it into `evaluateScene`'s `errorMessage`, and a gtest with a test node that fails with a known message.

**Out:**
- The node-level error UI (persistent messages); only the out-parameter is in scope.
- Changing the message text of existing nodes.

**Edge cases:**
- A failing node upstream of another must hand its message to the caller of the downstream `evaluateScene` (the input loop forwards `errorMessage`, ~line 385-390).
- Paths that return before `renderScene` (identity, `prepareSceneSources`, abort) set their own messages; an abort must not overwrite a real message with an empty one.
- A cached or memoized failure (a second evaluation of the same hash) must repeat the message.

**Assumptions:**
- Confirmed in code (main 93424c738d): `evaluateScene` sets the message after `renderScene` at ~423-441 (`renderError` or "scene evaluation failed") but only if `aborted()` is false first (~428: `if (aborted()) return eRenderRoIRetCodeAborted;` runs before the check, so a node that fails and flags abort, or a cancelled job, returns no message); callers include `SceneNodeAuthoring.cpp` ~2259 and `USDComponentOutput.cpp` ~1084. `USDConstraint` is not on main yet (M577 is unmerged), so the loss is not reproduced; the abort ordering is one candidate, a node that returns `eStatusFailed` with the message in a different out-param is another.

## Phase 1008.1: Trace and fix

- [x] M1008.P1.T1 — Failing test: a failing Scene node's message reaches the caller
  - files: `Tests/Scene/EvaluateSceneError_Test.cpp` (new), `Tests/CMakeLists.txt`; a test effect in the test file that overrides `renderScene` to return `eStatusFailed` with `*errorMessage = "known failure"` (copy the fixture style of `Tests/Scene/EditPrim3D_Test.cpp` for building the graph and calling `evaluateScene`)
  - approach: cases (a) the node itself fails, (b) the failing node is one input upstream of a pass-through node, (c) evaluate twice (cached failure), (d) a node that flags abort while failing. Assert the returned code is `eRenderRoIRetCodeFailed` and `error` contains "known failure" for (a)-(c); record what (d) returns.
  - verify: the cases that lose the message fail on main, naming which.
  - size: M
- [x] M1008.P1.T2 — Propagate the message
  - files: `Engine/EffectInstanceRenderScene.cpp` (the render block ~410-441 and the input loop ~380-395), and the cache/memo path it calls if (c) fails
  - approach: set the error before the `aborted()` early return when `st != eStatusOK` and `renderError` is non-empty; if the T1 trace shows the loss is elsewhere (an input path, the cache), fix there. Keep `eRenderRoIRetCodeAborted` for a pure abort.
  - verify: the T1 cases pass; the existing scene evaluation tests (`ComponentBuilder_Test`, `GeoRoundTrip_Test`) stay green.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests`, PR CI green. M577's `USDConstraint` failing case, once merged, shows its message through `evaluateScene`. Not applicable: GUI bench.

## Decisions

- 2026-12-31 — Trace (natron-executor-4): the message was lost only when a failing node also flags abort. `EffectInstanceRenderScene.cpp` returned `eRenderRoIRetCodeAborted` before copying `renderError`. Cases (a)-(c) already passed on main; `SceneAction_Test.FailureReachesTheConsumerWithItsMessage` covers (a)/(b). Fix: copy a non-empty `renderError` in that abort branch. The return code stays `Aborted`, so callers treating abort as a quiet cancel are unchanged. The test reuses `SceneTestSource` (`Tests/SceneTestEffect.h`). Code 7313dfa087.
- 2027-01-01 — Merged to main as 2baf48ee21 (PR #937). Gate fast --tests 1933/1933 (run 53071153014); PR CI green on 9af35759cd (run 53085953983). Review round 1 (Claude opus): 3 low; the comment fixed, 2 declined (callers that already treat an abort as a failure predate this change and are node-level error UI, out of scope; the pure-abort test kept as a regression guard).
