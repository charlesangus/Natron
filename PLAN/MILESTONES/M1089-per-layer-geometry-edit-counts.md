# M1089 - Per-Layer Geometry Edit Counts

`GeoLayers::getEditCount()` counts in-place edits of served geometry layers for the whole process. `SceneViewport::setScene` compares it to decide whether there is nothing to sync, so an edit of any geometry layer makes every open 3D view sync again, including views that show none of it. Count per layer and compare only the layers a view shows. Deferred from the review of M873 - Solver Re-Solve On Node Delete (PR #791).

## Scope

**In:**
- An edit count per served layer, and a view that compares only the layers its scene reaches.

**Out:**
- Making the sync itself cheaper.
- The early return's other conditions.

**Edge cases:**
- A served layer reached through a reference or a nested stack counts, not only the payload's own sublayers.
- A layer is removed and served again under the same identifier: its count never goes back, so a view cannot mistake the new layer for the old.
- The layers a payload reaches cannot be told cheaply: use the process-wide count. A needless sync is safe; a missed one shows a stale scene.
- Edits are counted when they finish, failed or not, as today.

## Phase 1089.1: Counts

- [ ] M1089.P1.T1 — Count edits per layer identifier
  - files: `Engine/Nodes/Geometry/GeoSdfFileFormat.{h,cpp}` (`layerEdits` ~461, `getEditCount` ~468, `CountEditOnExit` ~675), `Tests/Scene/GeoSdfFileFormat_Test.cpp`
  - approach: keep the process-wide count and add `getEditCount(identifier)`, backed by a mutex-guarded map. Draw each new value from the process-wide counter, so counts are unique and only rise. `CountEditOnExit` records both, on the way out as now.
  - verify: gtests: refreshing layer A moves A's count and the total but not B's; removing and re-serving A never lowers its count; a refresh that changes nothing moves none.
  - size: M

- [ ] M1089.P1.T2 — Compare only the layers the view shows
  - files: `Gui/SceneViewport.cpp` (`requestSync` ~16918, `setScene`'s early return ~19402, `requestedGeoLayerEdits` ~14931), `Engine/ScenePayload.{h,cpp}` or `Engine/Nodes/Scene/SceneOps` (the served layers a payload reaches), a payload test in `Tests/Scene`
  - approach: collect the served geometry identifiers a payload's stack reaches, following sublayers, references and payload arcs, once per stack hash and never per redraw. Have `requestSync` store them with their counts and `setScene` compare those. A layer that is not open, or cannot be walked without loading it, falls back to the process-wide count: never load a payload for this.
  - verify: a test finds a geometry layer that is a sublayer and one behind a reference; with two 3D views on two GeoToUSD chains, editing one chain syncs only its own view (count syncs through an existing test property or a new one); `Tests/gui/m404_geo_solver.py` `[edit]`, the stale-view case M873 fixed, still passes.
  - size: L

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui Tests/gui/m404_geo_solver.py` green, with the two-view check in ctest or in a new GUI script named in the gate; PR CI green.
