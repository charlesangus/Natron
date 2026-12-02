# M704 - Stale Python Node Handles

`Effect::getScriptName()` (`Engine/PyNode.cpp`) dereferences `getInternalNode()` without a null check. The Python handle holds only a weak pointer (`NodeWPtr _node`), so calling it on a node deleted by `app.resetProject()` or a project load segfaults Natron (null read at 0x28) instead of raising a Python error. Other `Effect`, `Param` and related wrapper methods likely share the pattern. Inbox 2026-12-01T03:30 (found in M516 - Port Groups And Folding's GUI tests).

## Scope

**In:**
- Every Python binding method that resolves the internal node (or a param's knob/holder) raises a clear Python exception (e.g. "the node no longer exists") when it's gone, instead of crashing.
- The error must actually reach Python: a null return from a binding with ownership rules swallows the exception, so return through typesystem inject-code where needed (see Decisions of earlier Shiboken work, and `Engine/typesystem_engine.xml`).
- A test that resets the project and calls methods on a stale `Effect` and a stale `Param` handle, expecting a Python exception and no crash.

**Out:**
- Changing handle lifetime semantics (handles stay weak).

## Phase 704.1: Fix

- [x] M704.P1.T1 — Raise a Python error from stale Effect/Param handles
  - files: `Engine/PyNode.{h,cpp}`, `Engine/PyParameter.{h,cpp}`, `Engine/PyNodeGroup.cpp`, `Engine/PyItemsTable.cpp`, `Engine/typesystem_engine.xml`, the generated-binding inject-code, an existing Python test (grep `Tests` for `resetProject` or `PythonAPI`/`Py*_Test.cpp`)
  - approach: Find every method that does `getInternalNode()->` / `_node.lock()->` / knob `lock()->` without a check. Route them through one helper that sets a Python `RuntimeError` and returns a neutral value when the node or knob is gone. Make sure the exception survives the binding layer.
  - verify: new test: reset the project, call several methods (getScriptName, getParam, getLabel, a Param getValue/setValue) on stale handles → each raises, no crash. Fails (crashes) without the fix.
  - size: M

## Decisions
- 2026-12-02 (PM, from the implementer) — One helper, `lockOrRaise` (`Engine/PyParameter.h`), sets `RuntimeError("The node/parameter no longer exists.")`; Effect/Param/Group methods resolve through it. Bindings with ownership rules early-return via typesystem templates (`rejectDeletedNode/Param/Group`); custom-return bindings check `returnOnPythonError` after the call. Node user-param methods hold a weak node reference instead of a raw holder pointer. `Param.checkIsEditable` now raises on a missing knob. Left out: group methods on a non-group stale Effect (return None/[] as before), App/AppSettings/roto/tracker wrapper classes.
- 2026-12-02 (PM) — Merged as PR #485 (7a33aa273e) after two green PR CI runs: 46924430472 (on 28b7a42e2c, same tree) and 46924349616 attempt 2 (head, empty retrigger commit).
