# M738 - UV Align Straighten And Snap

Last member of F46 - UV Editor. Adds align, straighten and snapping tools to GeoUVEdit in the viewer's UV
mode.

Code (2026-12-03):
- GeoUVEdit, its selection and handle: M736 - GeoUVEdit Select And Transform.
- 3D snapping: M606 - Viewer Snapping (F40 - 3D Viewer Tools); reuse its snap settings UI and engine
  where they fit 2D.

## Scope

**In:**
- Align the selection: to min/max/centre in U or V.
- Straighten: selected edge loop to a straight line (fit line, keep spacing or distribute evenly).
- Snap while dragging: to grid (spacing knob), to texture pixels (resolution from the UV background
  image, or a knob), to UDIM tile edges, to other UV points.
- Toolbar buttons in UV mode while GeoUVEdit is active; each operation is one undoable edit stored in the
  node like a drag.

**Out:**
- Packing and layout (GeoUVLayout exists).
- Rectangularise island (follow-up if asked).

**Edge cases:**
- Straighten on a non-loop selection (branching edges): refused with a status message.
- Pixel snap with no background image and no resolution set: falls back to grid snap.

## Decisions

- 2026-12-25 (user): approved the gate 4 screenshots (align, straighten, snap) after the review fixes.

- 2026-12-25 — Review round 1 on PR #822 (Claude opus; codex exhausted): 12 findings, 11 fixed in 91809e65aa and 1 (the plan file's snap preference names) fixed in the plan.
- 2026-12-25 — UV snap settings are preferences next to the 3D snap settings (`viewerUVSnap*`). A move snaps the pivot; rotate and scale snap the selected UV farthest from the pivot. A nearby UV point beats the grid. Pixel snap lands on pixel corners. UV pin drags snap to grid, pixel and tile edge.
- 2026-12-25 — Straighten moves only corners on the faces the chain runs through, plus coincident corners on the same island; a seam point's corner on another island stays put, and a chain along a seam is refused (review round 1, 91809e65aa). Keep Spacing lays points by the chain's edge lengths. Superseded: Straighten in Vertices pick mode also moves the coincident corners on the same island, so seams inside an island stay welded. A Vertices-mode drag moves only the picked corner. Align acts on exactly what a drag would move. Face and island selections are refused for Straighten.
- 2026-12-25 — Claimed and stacked on M737 - UV Pins And Interactive Flatten's branch while that milestone is in PR CI (work-ahead rule, user 2026-10-27). Both edit `Gui/SceneViewport.*`, so stacking avoids a conflicting rebase. The PR is retargeted to the Feature branch once M737 merges.

## Phase 738.1: Operations

- [x] M738.P1.T1 — Align and straighten operations (8e8a1549a4, milestone/m738-uv-align-straighten-and-snap)
  - files: `Engine/Geo/GeoUVEditOps.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/GeoUVEditOps_Test.cpp`
    (new)
  - approach: pure functions over a UV array and a vertex selection returning new UVs: align
    (min/max/centre, U/V); straighten an ordered edge chain (least-squares line, keep spacing or even).
    Ordering the chain from an edge selection lives here too.
  - verify: gtests for each op, including a refused branching selection.
  - size: M

- [x] M738.P1.T2 — Align and straighten buttons (39f7b50ddd, milestone/m738-uv-align-straighten-and-snap)
  - files: `Gui/SceneToolBar.cpp`, `Gui/SceneViewport.cpp`, `Engine/Nodes/Geometry/GeoUVEdit.cpp`
  - approach: UV-mode toolbar buttons call P1.T1 on the current selection and store the result as one
    GeoUVEdit delta set (one undo step).
  - verify: GUI script below.
  - size: M

## Phase 738.2: Snapping

- [x] M738.P2.T1 — UV snapping during drags (78c9a3d40c, milestone/m738-uv-align-straighten-and-snap)
  - files: `Gui/SceneViewport.cpp`, `Gui/SceneGizmo.cpp`, `Gui/SceneToolBar.cpp`
  - approach: in UV mode, the handle's drag result passes through a 2D snapper (grid, pixel, tile edge,
    UV point), toggled from the M606 snap controls with UV-specific options shown in UV mode.
  - verify: GUI script below.
  - size: M

- [x] M738.P2.T2 — Align, straighten and snap GUI script (525c4fe402, milestone/m738-uv-align-straighten-and-snap; runs in the milestone gate)
  - files: `Tests/gui/m738_uv_align_snap.py`
  - approach: align a selection to U min and check equal u values; straighten a loop and check
    collinearity; drag with grid snap on and check the moved UV is on the grid.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest, GUI script under Xvfb; UAT collected at
F46 - UV Editor.
- 2026-12-27 — (user, F46 UAT r2) Align with a face selection flattened the faces to a line, which is useless. Decision: with faces (or islands) selected, Align moves each connected group of selected faces rigidly so its bounds' min/centre/max lines up; shape is kept. Points/vertices/edges keep the per-point behaviour.
