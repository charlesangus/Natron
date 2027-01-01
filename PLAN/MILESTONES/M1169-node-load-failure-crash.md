# M1169 - Node Load Failure Crash


Found in M1166 - Material Graph Names And Layout (gate run 52697841842, 2026-12-30). When `Node::load` throws, for example because `Node::setNameInternal` refuses a Python keyword as a script name (`Engine/NodeName.cpp` ~457-459, thrown even on the no-error-check path via `initNodeScriptName` ~70), `AppInstance::createNode` removes the half-built node and returns null (`Engine/AppInstance.cpp` ~1826-1840). In that gate the test process then segfaulted, apparently while tearing down the half-built node; the loader itself guards every missing connector. M1166 stopped its own trigger (keyword names get a trailing underscore), but any other throw inside `Node::load` would still crash the app instead of reporting the error.

## Scope

**In:**
- Reproduce with a node whose creation throws in `Node::load` (a keyword script name is one way), find the crash in the teardown path, and make creation fail cleanly with the error reported.
- A gtest that creates such a node and checks createNode returns null and the app keeps working.


## Phase 1169.1: Clean failure when Node::load throws

- [x] M1169.P1.T1 — Regression test for a throwing Node::load
  - files: a new Tests/NodeLoadFailure_Test.cpp (registered in Tests/CMakeLists.txt)
  - approach: create a node whose `Node::load` throws. A script name that is a Python keyword still throws in `initNodeScriptName`, if M1166's trailing-underscore fix leaves a path that reaches it; otherwise use a test-only hook or another real throw. Assert `createNode` returns null, the project has no half-built node left, and creating and rendering another node afterwards still works. Add a second case where the failing node is created inside a Group and with inputs connected, if teardown differs there.
  - verify: the test runs in the gate. Before the fix it crashes or fails; after it, it passes.
  - size: M
- [x] M1169.P1.T2 — Make the teardown of a half-built node safe
  - files: Engine/AppInstance.cpp (`createNode` failure path), Engine/Node.cpp / NodeMain.cpp (`load`, destroy/deactivate of a node whose load threw), as the trace shows
  - approach: from the code, trace what `createNode`'s catch path does with a node whose `load` stopped part way (knobs partly created, effect not set, not yet in the collection, Python attribute not set, and so on). Find every member the teardown reaches that may be null or half-initialised, and make creation fail cleanly with the error reported.
  - verify: the T1 test passes in the gate; the rest of the suite stays green.
  - size: L

**Verification gate:** remote `tools/ci/remote/build.sh release --tests` green; then PR CI green.

## Decisions

- 2027-01-01 — P1 landed as 862c67ec6f on milestone/m1169-node-load-failure-crash. Root cause: a throw at `initNodeScriptName` skips `initializeData()`, so the render engine is never created. `~Node` → `quitAnyProcessing_blocking` then dereferenced the null engine. Fixes: null-guard the engine (5 sites) and the roto context (2); `createNode`'s failure path destroys the node while it is still owned (as the createNodeGui failure path does); a new `activationPending` flag stops `deactivate` notifying a group that never tracked the node (NodeGroup.cpp assert(found)). Trigger: a keyword script name via `kCreateNodeArgsPropNodeInitialName` ("class"/"in").
- Gate 2 segfault in RotoNodesFailCleanly: RotoPaint::clearLastRenderedImage dereferenced a null roto context on a node that failed before naming; guarded in e8d890f91b (milestone/m1169-node-load-failure-crash).
