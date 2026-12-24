# M873 - Solver Re-Solve On Node Delete

Removing a node from a Geometry Solver's body while a solve is running (for example with Cut) leaves the solver broken, and no re-solve starts (user, 2026-12-09). The solver's own doc (`Engine/Nodes/Loop/docs/GeoSolver.md` ~63-85) promises that any edit cancels and re-solves. A code read (2026-12-09, not yet reproduced) found the gap: knob and edge edits go through `abortViewerRendersForEdit` / `abortCooksStaleAfterEditDownstream`, which abort and restart cooks, while node deletion goes through `Node::deactivate`, which only calls `abortAllRendersReadingThis()` (a non-blocking `abortRenderingNoRestart`, `Node.cpp` ~6124-6127) and cuts edges through `disconnectInputInternal`/`replaceInputInternal` (~6332-6334), not the public `disconnectInput` that aborts first. `RemoveMultipleNodesCommand::redo` (`Gui/NodeGraphUndoRedo.cpp` ~451-562) then re-renders the viewers it found up front (~469, ~553-555), which can be empty when the viewer shows the body rather than the End, or can land while the old solve is still unwinding. A body cut mid-solve can also leave the persistent `fail()` error ("connect the solver body to Source", `GeoSolverEnd.cpp` ~919, ~931) with nothing to clear it.

## Scope

**In:**
- Deleting or cutting a node inside a solver body during a solve aborts the solve and starts a new one, from the viewer showing the End or showing a body node.
- Undoing that deletion re-solves too.
- A persistent error left by a cut-mid-solve clears on the next successful solve.

**Out:**
- Other loop blocks (For-Each) unless the fix is in shared code and their tests pass unchanged.
- Solver performance and caching policy.

**Edge cases:**
- Deleting the node that the viewer itself shows: the viewer goes to its next input as today, and the solver behind it still re-solves when shown.
- Deleting a `GeoSolverBegin` (Prev Frame) mid-solve: the solve stops and the End posts its existing "no begin node" error; restoring it by undo re-solves and clears the error.
- A render that did not register as a cook (`LoopEndCooks::Scope` registers only `userInteraction` renders that `canAbort()`, `LoopEndCooks.cpp` ~201-215; draft mode skips `abortIfEditedSince`, ~234-237): the fix must not rely on cook registration alone.

**Assumptions:**
- The hash change from the cut (`markHashDirty`, `NodeInputs.cpp` ~1565) does reach `GeoSolverEnd::onNodeHashChanged` (~727-735); T1 confirms or refutes this.

## Phase 873.1: Reproduce and diagnose

- [x] M873.P1.T1 — Reproduce a cut during a solve and find which step fails (d95817a128; repro gate 51482684504)
  - files: `Tests/Native/GeoSolver_Test.cpp`, `Tests/gui/m404_geo_solver.py`, `Engine/Nodes/Loop/GeoSolverEnd.cpp` (`renderGeometry` ~908-1094, frame loop ~1054, `cookFrame` ~744-783, `walkMutex` ~785-800, wait loop ~998-1011, `onNodeHashChanged` ~727-735, `abortCooksStaleAfterEdit` ~737-741), `Engine/Nodes/Loop/LoopEndCooks.cpp`, `Engine/Node.cpp` (`deactivate` ~6093-6448, `abortCooksStaleAfterEditDownstream` ~5815-5875), `Gui/NodeGraphUndoRedo.cpp` (`RemoveMultipleNodesCommand::redo` ~451-562), `Engine/ViewerInstance.cpp` (`appendViewersShowingBodyOf` ~452)
  - approach: add a failing gtest: a solver whose body is Source → two geometry nodes → End, a solve to frame 40 started on a render thread with a slow body (enough substeps to take over a second), then, once a few frames are cached, deactivate the middle body node and reconnect around it the way `RemoveMultipleNodesCommand::redo` does (use the command itself if the test target links Gui), and assert that the running solve stops within 500 ms, that a new render of frame 40 completes from the edited body and that the End carries no persistent error. Add a second case with the viewer showing a body node. Extend `m404_geo_solver.py` with a cut (Edit > Cut on a body node) during a solve that checks the End re-solves (its solved frame count rises again and its message is cleared). Log which abort and restart calls happen. Record in Decisions which step is missing (no abort, abort without restart, empty viewer list, stale error).
  - verify: the new gtest cases fail on main for the recorded reason; the Decisions entry names it with the log.
  - size: L

## Phase 873.2: Fix

- [x] M873.P2.T1 — Abort and restart a solve when a body node is removed (af9842db08, 74b2161789; gate2 run 51529123361: ctest 1705/1705, GeoSolverTest 20/20 release, m404 152/153 with only the known [seek] timing flake; debug coverage from PR CI)
  - files: as T1's finding: likely `Engine/Node.cpp` (`deactivate` ~6124), `Gui/NodeGraphUndoRedo.cpp` (`RemoveMultipleNodesCommand::redo` and `undo`), `Engine/Nodes/Loop/GeoSolverEnd.cpp` (`fail()` and `postSolveNote`), `Tests/Native/GeoSolver_Test.cpp`, `Tests/gui/m404_geo_solver.py`
  - approach: give node removal the same abort-and-restart path as an edge edit: before `deactivate` disconnects outputs, call `abortCooksStaleAfterEditDownstream()` (and `abortViewerRendersForEdit()` where that is what an edge edit calls), so a running solve stops and the viewers restart; make the redo and undo re-render also reach viewers showing a body node, through `appendViewersShowingBodyOf`. Clear the End's persistent error at the start of each solve so a stale cut-mid-solve error never outlives a good solve. Keep the fix in the engine where possible, so a Python `deleteNode` gets it too.
  - verify: T1's gtest cases pass; repeated 20 times on release and debug with zero `FAILED` lines; the For-Each and particle solver tests (`Tests/Native/*Loop*`, `Tests/Native/ParticleSolver*_Test.cpp`) are unchanged; `m404_geo_solver.py` green.
  - size: L

**Verification gate:** `GeoSolver*` repeated 20 times on both presets with zero FAILED lines; `m404_geo_solver.py` green in a remote GUI gate; the full ctest suite green; PR CI green.

## Decisions
- 2026-12-23 (P1.T1 diagnosis, repro gate run 51482684504 at d95817a128): on the unfixed engine, DeletingABodyNodeDuringASolveStopsItAndSolvesTheEditedBody (viewer on the End) passes; DeletingABodyNodeDuringASolveReachesAViewerOfTheBody fails (the viewer on a body node shows a stale frame: rise 76.0 vs 78.0); UndoingTheDeletion... fails (the restored viewer is not re-rendered and the End keeps the "no begin node" error). Cause: Node::deactivate aborts without restart (abortAllRendersReadingThis) and rewires edges through the internal connect calls; only the GUI redo re-renders, and nothing clears the End's posted error at solve start. Fix: abort-with-restart in deactivate (also on the Python destroy path outside teardown), clear the End's own posted error at solve start.
- 2026-12-24 (gate1 run 51497206770 diagnosis, opus fixer): the first fix (af9842db08) was ineffective. (1) The viewer-of-body expectation was wrong: a body viewer at frame f shows the first substep of f from kept frame f-1 (GeoSolver.md), so the assertion now expects rise(39)+2/200. (2) A non-blocking destroyNode always deferred deactivate to the render watcher (previewThreadQuit defaults false), so nothing aborted; on the main thread in a running graph it now deactivates at once. (3) Undo's activate queued connectOutput into gui-only output lists, so downstream walks and Begin/End pairing missed the restored node; outputs now apply immediately when the node isn't rendering. (4) m404 [edit] was a main regression from F11 - Texture Painting: SceneViewport::setScene's early return skipped syncing when GeoToUSD refreshed its served layer in place; GeoLayers now counts in-place edits and the viewport resyncs when the count changes. Fix 74b2161789.
