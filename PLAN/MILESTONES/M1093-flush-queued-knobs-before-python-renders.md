# M1093 - Flush Queued Knobs Before Python Renders

A knob set while a render holds its node is queued, and applied only when the render-end signal reaches the event loop (`Node::dequeueActions`). A script that sets a value while the viewer renders and then calls `app.renderBlocking(...)` never returns to the event loop in between, so it renders the old value. Apply the queued values of the rendered tree before a Python render starts. Found by M788 - Modify Point Instances.

## Scope

**In:**
- `renderBlocking` and `render`, both overloads, use every value set before the call.

**Out:**
- Reading a queued value back from Python, or changing when knobs queue.
- Renders started from the interface.
- The Python API's signatures.
- The wait `Tests/gui/m788_modify_point_instances.py` uses instead, on F50 - Set Dressing Tools' branch. It stays; it does no harm.

**Edge cases:**
- A viewer render holds the node: abort viewer renders for the edit and wait for the node to be free. A render that ignores the abort must not hang the script, so the wait is bounded by the same rules as other blocking waits and reports a clear error.
- A background Write render holds the node: it must not be aborted. Wait for its current frame to release the node.
- Applying a value starts a new viewer render through a callback: hold render starts while flushing (`Node::releaseRenderStartsForEdit` ends such a hold), or the queue can refill the hold forever.
- Queued connection changes flush with the values, since `dequeueActions` handles both.
- Called from a knob callback that is itself inside a flush (`nodeIsDequeuing`): skip that node and do not deadlock.
- Background mode: nothing is queued there today, so the call is unchanged.
- Nodes reached only through expressions or groups are part of the rendered tree and flush too.

**Assumptions:**
- Python calls arrive on the main thread, which `dequeueActions` requires. A call from another thread keeps today's behaviour.

## Phase 1093.1: Fix

- [x] M1093.P1.T1 — Apply queued values before a Python render
  - files: `Engine/PyAppInstance.cpp` (`App::renderInternal` ~420 and ~468), `Engine/Node.{h,cpp}` (`dequeueActions` ~10865, the render-start hold ~10830-10856), `Engine/AppInstance.{h,cpp}` if the helper lives there, new `Tests/PythonRenderFlush_Test.cpp` (model on `Tests/BlockingRenderIdle_Test.cpp`)
  - approach: one helper, called by both `renderInternal` overloads on the main thread after the GIL is released: collect the writers' upstream nodes; for each with queued actions, hold its render starts, abort viewer renders, wait until it is not rendering, call `dequeueActions()`, and release. Recheck once at the end, since applying one node's values can queue another's.
  - verify: gtests: with a slow viewer render holding a node upstream of a Write, set a knob and call `renderBlocking`: the written pixel has the new value, twenty times in a row; the same for a queued input change; a second Write rendering in the background finishes all its frames; a call with nothing queued aborts nothing. The first two fail without the helper.
  - size: L

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui Tests/gui/m404_geo_solver.py` green, since that script calls `renderBlocking` with the viewer live; PR CI green, debug asserts included.

## Decisions

- 2027-01-01 — Helper `QueuedEditsFlush` (Engine/AppInstance) runs in both `App::renderInternal` overloads after the GIL is released (c9a021a7bb). The wait restarts only when a render holding the node ends; window = the abort timeout (5 s default) when every holder was aborted, 60× that when a downstream Write frame or an output-only edit is being waited on. If it runs out, the Python render fails with an error naming the node rather than rendering stale values. `AppManager::clearRenderFailedForTesting()` keeps the failure flag from leaking between tests.
- 2027-01-02 — A queued value the flush applies between a background Write's frames is not refused (`dequeueValuesSet` skips the IsolatedJob check), so the Write's later frames see it. Kept: the event-loop end-of-frame path already does the same, and the plan waits for the Write's current frame only. Two tests fixed to queue their edit under a viewer-style hold before the Write starts (edits made after it are refused outright).
- 2027-01-02 — Review r1 fixes (62f05dd246): the short wait (abort timeout) applies only when every render holding the node is an aborted render; holders without an AbortableRenderInfo (previews, RotoPaint, Write frames) get the long window (60× abort timeout), so a stuck preview can delay a Python render's failure by up to ~5 min. A flush lets renders started from its own knob callbacks through the dequeue wait (re-entrancy). Round 2 review planned: the fix is large.
