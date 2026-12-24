# M1016 - Viewer Snapping Coverage And Instance Vertices

Follow-up to M785 - Viewer Surface Snapping, from its PR #775 review. Finding 7, deferred: the GUI scripts do not cover Edge snap, Contact Pivot, a multi-selection bounds-bottom placement with Align To Normal about the contact point, the no-hit fallback to Grid or plain drag, or one undo step per snapped drag. Finding 6, declined in that PR: Vertex and Edge snaps miss point instances, because a picked prototype mesh carries no per-instance transform. Surface snap already lands on instances.

A member of F50 - Set Dressing Tools. It branches off `feature/f50-set-dressing-tools` once M785 has merged there.

## Scope

**In:**
- GUI checks for each snap behaviour listed above, measured from what is drawn and from the moved prim's authored transform.
- Vertex and Edge snap targets on point-instanced geometry, with each instance's own transform applied.

**Out:**
- New snap target kinds or new snap settings.
- Surface snap on instances, which already works.
- Snapping in the 2D viewer.

## Phase 1016.1: Instance vertices and edges

- [ ] M1016.P1.T1 — Vertex and Edge snaps land on point instances
  - files: `Gui/SceneViewport.cpp` (the vertex/edge snap mesh cache, "the meshes a vertex or edge snap of the drag under way has read", ~2148, and the snap resolution ~5155-5210), `Engine/Nodes/Scene/InstanceSelector.h`, `Tests/SceneGizmo_Test.cpp` or a new `Tests/SceneViewportSnap_Test.cpp`
  - approach: when the hit prim is a prototype under a `UsdGeomPointInstancer`, place the prototype's points in the world through the hit instance's transform, from `ComputeInstanceTransformsAtTime` at the viewer's time and the picked instance index. Do not use the prototype's own transform. Cache by (prototype path, instance index) so a drag over many instances does not re-read the mesh each move. If no instance index comes back from the pick, fall back to the current behaviour and leave no target.
  - verify: a gtest with a two-instance instancer (different translate and rotate) asserts that the vertex snap target of a ray at instance 1's corner equals that corner in world space, and that the edge snap target lies on that instance's edge. The test fails with the instance transform removed.
  - size: M

## Phase 1016.2: GUI coverage

- [ ] M1016.P2.T1 — GUI script for the remaining snap behaviours
  - files: `Tests/gui/m785_surface_snapping.py` (extend) or a new `Tests/gui/m1016_snapping_coverage.py`, helpers shared with `Tests/gui/m606_viewer_snapping.py`
  - approach: one section per behaviour, each driving a real drag in the 3D viewer and reading back the moved prim's authored translate and rotate:
    - Edge snap onto a cube edge;
    - Contact Pivot;
    - a two-prim selection placed by its bounds bottom with Align To Normal about the contact point, on a tilted plane;
    - a drag that hits nothing falling back to Grid, then to a plain drag with Grid off;
    - Vertex and Edge snap onto a point instance (P1.T1);
    - one Ctrl+Z after each snapped drag restoring the pre-drag transform exactly.
    Use tolerances from the scene's scale, never pixel-exact screen positions.
  - verify: `build.sh --gui Tests/gui/<script>` passes with zero FAIL lines. The instance section fails on a build without P1.T1.
  - size: M

**Verification gate:** remote gate with the new gtest and `--gui` over the new or extended script plus `m785_surface_snapping.py` and `m606_viewer_snapping.py`, zero FAIL lines; PR checks into the F50 branch green, or the PM's gate standing in for them.

## Decisions
