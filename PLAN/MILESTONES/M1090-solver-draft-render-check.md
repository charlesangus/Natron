# M1090 - Solver Draft Render Check

M873 - Solver Re-Solve On Node Delete promised that its fix does not depend on cook registration, which draft-mode renders and renders that are not user interaction skip. The fix holds by design, but no test reaches those renders: they run only in the GUI, during a drag. Add a GUI check that deletes a solver's body node while a draft-mode drag is rendering. Deferred from M873's review (PR #791).

## Scope

**In:**
- One new section in `Tests/gui/m404_geo_solver.py`.

**Out:**
- Engine changes, unless the check fails. A real failure is fixed here with a gtest.
- The `[seek]` latency: M1015 - Gate Flakes Round 3.

**Edge cases:**
- The drag ends before the delete lands: the script waits for a draft render to be running and fails with its own message if none starts.

## Phase 1090.1: The check

- [ ] M1090.P1.T1 — Delete a body node during a draft-mode drag
  - files: `Tests/gui/m404_geo_solver.py`; reference `Engine/Nodes/Loop/LoopEndCooks.cpp` (~201-237) and M873's file
  - approach: display the solver's result through a USDRender in a 2D viewer, so the render-engine path runs. Start dragging a parameter upstream of the solver with real mouse events, which puts the project in draft mode, and hold the button. Once a frame is rendering, delete a body node, then release. Check that the result matches the edited body by measuring the cube's height, as the script's existing `[edit]` section does, and that the GUI heartbeat stays under its bound. Then undo and check that the original height returns.
  - verify: the section passes three times in a row in remote gates, and fails when `abortCooksStaleAfterEditDownstream()` is taken out of the node removal path (check once and note the run).
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui Tests/gui/m404_geo_solver.py` green, new section included; PR CI green.
