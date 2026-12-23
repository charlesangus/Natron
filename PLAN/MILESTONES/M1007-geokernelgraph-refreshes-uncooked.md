# M1007 - GeoKernelGraph Refreshes Uncooked

A Geometry Kernel Graph that nothing cooks (not wired to a viewer or output, panel closed) keeps stale generated code and stale inner-node errors, because `generatedCode` and `codeErrorLine` refresh only when its hash is recomputed and hashes are lazy. `Tests/gui/geo_kernel_graph_workflow.py` passes only because a viewer pulls on the graph. M488 - Channel Operators And Channel VOP fixed the same problem in `CurveKernelGraph` with a `Node::observeHashMarks` observer that reads the graph's own hash; `GeoKernelGraph` (`Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}`) needs the same. From natron-executor-5's inbox entry of 2026-12-23.

## Scope

**In:**
- Register a `Node::observeHashMarks` observer in `GeoKernelGraph::initializeKnobs` (callback holds the node weakly and reads `getHashValue()`), as `CurveKernelGraph::initializeKnobs` does at `Engine/Nodes/Network/CurveNet/CurveKernelGraph.cpp` ~307 on `origin/milestone/m488-curve-operators`.
- A test that edits inside an uncooked graph and sees `generatedCode`, `codeErrorLine` and the inner-node messages follow.

**Out:**
- The observer API itself (M488).
- Other kernel graph nodes (`CurveKernelGraph` is done by M488).

**Edge cases:**
- `Node::observeHashMarks` does not exist on main (93424c738d): it is on `origin/milestone/m488-curve-operators` (`Engine/Node.cpp` ~2323, `Engine/Node.h` ~446-497, tests in `Tests/LazyHash_Test.cpp` ~788-903). The pattern is not on `origin/feature/f32-channel-networks` yet. This milestone cannot be implemented until M488 is merged.
- On main, `GeoKernelGraph::scheduleCodeRefresh` (~281) already posts `refreshCodeKnobs` on the main thread after edits (call sites ~277, ~404, ~604, ~614); the gap is that nothing triggers `onNodeHashChanged`-driven work when no one reads the hash. The observer only needs to read the hash; confirm which path `refreshCodeKnobs`/`getCodeSnapshot` (~299, ~320) hang off before relying on this.
- The callback must not mark every time (it is called again when it marks); it holds `_hashMarks` as a member and destroys it on the main thread.

**Assumptions:**
- Reading the node hash from the callback is enough to run the graph's hash-change hook, as for `CurveKernelGraph` (not re-verified on main code).

## Phase 1007.1: Observe hash marks

- [ ] M1007.P1.T1 — Failing test: an uncooked graph's generated code follows an edit
  - files: `Tests/GeoKernelRunner_Test.cpp` or a new `Tests/GeoKernelGraphRefresh_Test.cpp` (listed in `Tests/CMakeLists.txt`)
  - approach: create a GeoKernelGraph with inner nodes, nothing downstream, no viewer; change an inner node's knob and process the Qt event loop; assert the `generatedCode` knob changes and that a bad inner edit sets `codeErrorLine` and the inner node's message, then a fix clears both. Model it on the `CurveKernelGraph` test M488 added.
  - verify: fails on current main with M488 merged.
  - size: M
- [ ] M1007.P1.T2 — Register the hash-mark observer
  - files: `Engine/Nodes/Geometry/GeoKernelGraph.h` (member `std::unique_ptr<Node::HashMarkObserver> _hashMarks`), `Engine/Nodes/Geometry/GeoKernelGraph.cpp` (`initializeKnobs`, near the `scheduleCodeRefresh()` at ~277)
  - approach: copy the `CurveKernelGraph` observer block: capture `NodeWPtr`, call `getHashValue()` if the node is alive.
  - verify: T1's test passes; `Tests/gui/geo_kernel_graph_workflow.py` still passes.
  - size: M

**Verification gate:** remote gate `tools/ci/remote/build.sh fast --tests --gui Tests/gui/geo_kernel_graph_workflow.py` green after M488 merges, PR CI green. Not applicable: GUI bench, screenshots.
