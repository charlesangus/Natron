# M665 - Python Destroy Auto-Reconnect

Found during M649 - On-Graph Merge Resolution. `Node::destroyNode(bool blockingDestroy, bool autoReconnect)` (`Engine/NodeMain.cpp` ~860) ignores `autoReconnect` whenever the node can be torn down at once: the immediate branch calls `doDestroyNodeInternalEnd(false)` (~891). Only the deferred branch, through `NodeDestroyNodeInternalArgs` and `onProcessingQuitInDestroyNodeInternal` (~853), passes the flag on. So Python `Effect.destroy()` (`Engine/PyNode.h` ~271, `autoReconnect = true` by default) never bridges the node's input to its outputs unless an undo recording is active. Without a recording, `destroyNodeFromPython` (`Engine/PythonUndoCommands.cpp` ~1295) calls `destroyNode(false, autoReconnect)` directly. The graph's Delete and the recorded Python delete (`NodeRemovedCommand`) reconnect correctly, through `deactivate(..., reconnect=true)`. The fix changes behaviour for every script that calls `destroy()` without a recording, so in-tree scripts are audited and made explicit first.

## Scope

**In:**
- `destroyNode` honouring `autoReconnect` on both branches.
- An audit of every in-tree Python caller of `destroy()` outside a recording, and each one that relies on the old no-reconnect behaviour made explicit with `destroy(False)`.

**Out:**
- Changing the default of `Effect.destroy(autoReconnect=True)`.
- C++ callers: they all pass `autoReconnect = false` today (`git grep 'destroyNode(' -- Engine Gui Tests`), so their behaviour does not change.
- Migrating user scripts or old projects (no backward compatibility).

**Edge cases:**
- **Node with no input, or with its input disconnected:** nothing to bridge, so its outputs end up disconnected, as with the graph's Delete.
- **Node with several connected inputs:** reconnects as `deactivate(..., reconnect=true)` already chooses for the graph's Delete (its preferred input), with no new rule.
- **Output that cannot take the input** (a cycle, or an incompatible input): `deactivate`'s existing checks apply, and the output stays disconnected.
- **Group node:** its outputs are bridged to the group's input as for any node; its inner nodes are cleared as today.
- **Destroy during a render:** the deferred branch already reconnects. The immediate branch now matches it.

**Assumptions:**
- `deactivate()`'s reconnect path is safe when called from `doDestroyNodeInternalEnd` on the immediate branch. The deferred branch already does so.

## Phase 665.1: Audit and fix

- [x] M665.P1.T1 — Audit in-tree Python callers of destroy() outside a recording
  - files: read-only: `Tests/gui/*.py` (about 48 files), `Tests/python/`, `tools/bench/**/*.py` (6 files), `Gui/Resources/PyPlugs/*.py`, `Tests/*_Test.cpp` that run Python (`Tests/PythonUndo_Test.cpp` and the like), and the Python reference docs (grep `Documentation/` for `destroy(`). Write the list to `build/m665/destroy-audit.md`.
  - approach: `git grep -n '\.destroy(' -- '*.py' Tests Documentation`. For each call, note:
    - whether it runs under an undo recording;
    - whether the destroyed node has a connected input and connected outputs at that point;
    - whether anything after the call depends on the outputs staying disconnected: a later explicit `connectInput`, an assertion on inputs, or a render or graph count.
    Verdict per call: "unaffected", "wants reconnect (benefits)" or "needs destroy(False)".
  - verify: Every match of the grep appears in the list with file:line and a verdict.
  - size: M
- [x] M665.P1.T2 — Make the scripts that rely on no reconnect call destroy(False)
  - files: each file the T1 list marks "needs destroy(False)"
  - approach: Change exactly those calls to `destroy(False)`. With current code this changes no behaviour, so the scripts stay green before and after P1.T3.
  - verify: Run each changed GUI script under Xvfb (`Tests/gui/run-gui-test.sh <script>`), and each changed bench script's self-check or dry run where it has one: all pass. The diff touches only the calls on the T1 list.
  - size: M
- [x] M665.P1.T3 — Honour autoReconnect on destroyNode's immediate branch
  - files: `Engine/NodeMain.cpp` (`Node::destroyNode` ~860-905), `Tests/PythonUndo_Test.cpp`, the `Effect.destroy` Python reference page if it describes the flag
  - approach: Pass `autoReconnect` to `doDestroyNodeInternalEnd` on the immediate branch (~891), as the deferred branch does. Add tests next to `WithoutARecorderDestroyDestroys` (~264):
    - A → B → C, `B.destroy()` without a recorder leaves C's input on A;
    - `B.destroy(False)` leaves C disconnected;
    - a node with no input leaves its outputs disconnected;
    - the recorded case still reconnects, and undo restores A → B → C.
    Use EXPECT on `getInput(...)` results, not ASSERT_TRUE on pointers (the bundled gtest is old). Update the docs if they claim otherwise.
  - verify: ctest PythonUndo passes, including the new tests. ctest GraphEditRecorder, GraphOpApply and LinkedNode pass.
  - size: M

**Verification gate:** ctest PythonUndo, GraphEditRecorder, GraphEditReplay, GraphOpApply, LinkedNode and PyPlugInstantiate pass; every GUI script on the P1.T1 audit list (changed or "wants reconnect") passes under Xvfb.
- 2026-12-02 (PM, from the implementer) — Audit of all 105 `destroy(` calls (kept in the worktree at build/m665/destroy-audit.md): a call needs `destroy(False)` only when the reconnect would reach a Viewer or something the script checks later; bridges between nodes the same teardown removes next, with no Viewer downstream, are left alone. Three scripts changed (m116_gpu_overlay, m165_raw_aids, m219_curves_follow_vectors); scene_expand_hierarchy already expects the reconnect. The recorded reconnect is already covered by `DestroyKeepsTheNodeAndUndoReconnectsIt`, so no new recorded test.
- 2026-12-03 (PM, review round 1) — Correction to the audit entry above: a fresh node's preview thread is still live, so a non-blocking Python `destroy()` normally takes the deferred path, which already passed `autoReconnect`; only the immediate branch (all processing threads already quit) dropped it. So no GUI script needed `destroy(False)`; those edits were reverted. The tests call `quitAnyProcessing_blocking(false)` first to reach the immediate branch and check right after the destroy returns, plus one deferred-path case. Every C++ caller passes `autoReconnect = false`, so only Python destroys change. m165 sets the Zoomed-Out Demosaic preference to Full only for its RawDemosaic sections and restores it in a finally.
- 2026-12-03 (PM) — Merged as PR #495 (7dd0e024b0) after two green PR CI attempts on run 47036605656.
