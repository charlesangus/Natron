# M675 - Connector Goldens Follow-up

Follow-up to M351 - Shader Graph Presentation, from its Codex review (round 1 on PR #421, deferred). M351 added a `kind_geometry` case (GeoPrimitive → GeoSubdivide) to `Tests/gui/graph_connector_goldens.py` but recorded no golden for it, and the connector's rendering-colour state has no golden at all because nothing can hold it still long enough to compare. Both files live on M351's branch until it merges into F2 - Native Shader Networks.

Code:
- Rendering colour: `Edge::turnOnRenderingColor()` / `turnOffRenderingColor()` (`Gui/Edge.cpp` ~294/~304, read in paint ~970), driven by `NodeGui::refreshRenderingIndicator()` (`Gui/NodeGui.cpp` ~3190-3211).

## Scope

**In:**
- The recorded `kind_geometry` golden.
- A test hook that pins a connector in its rendering colour, and a golden for it.

**Out:**
- Any change to connector drawing itself.

**Assumptions:**
- `graph_connector_goldens.py` and the goldens harness exist on the F2 branch once M351 merges.

## Phase 675.1: Goldens

- [ ] M675.P1.T1 — Record the kind_geometry connector golden
  - files: Tests/gui/graph_connector_goldens.py, the golden it writes under Tests/fixtures/
  - approach: Record in the published CI image, not natron-dev: `docker run --rm` the ghcr natron-dev image with the CI tree mounted at /__w, run the script with `--record-goldens`, and stage only the new `kind_geometry` golden (never `git add -A Tests`; check out Tests/fixtures first if the run also rewrote others). Keep it a small crop (LFS quota).
  - verify: the script passes in a remote gate with `--gui` and the golden is present.
  - size: M
- [ ] M675.P1.T2 — Pin the rendering colour for tests and record its golden
  - files: Gui/Edge.h, Gui/Edge.cpp, Gui/NodeGui.h, Gui/NodeGui.cpp, the GUI test Python binding that exposes it, Tests/gui/graph_connector_goldens.py
  - approach: Add a test-only override on NodeGui (e.g. `setRenderingIndicatorForced(bool)`) that `refreshRenderingIndicator()` honours before reading the real render state, so the inputs' edges stay in `turnOnRenderingColor()` until cleared. Expose it to the GUI test scripts the same way other test hooks are exposed. Add a `rendering_colour` case that forces it on one node, grabs the connector, then clears it; record its golden as in T1.
  - verify: the new case passes in a remote gate with `--gui`; clearing the override restores the normal colour (asserted in the script).
  - size: M

**Verification gate:** `graph_connector_goldens.py` passes in a remote gate with `--gui`, including `kind_geometry` and `rendering_colour`; PR CI green against the F2 - Native Shader Networks branch.

## Decisions

- 2026-11-30 — Filed from the inbox (M351 review r1, PR #421): small follow-up under F2 - Native Shader Networks.
