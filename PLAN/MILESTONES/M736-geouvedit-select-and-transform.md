# M736 - GeoUVEdit Select And Transform

Second member of F46 - UV Editor. A GeoUVEdit node holds interactive UV edits on native geometry, made
in the viewer's UV mode: select UV components and move, rotate and scale them with the combined handle.

Code (2026-12-03):
- `Engine/Nodes/Geometry/GeoEdit.{h,cpp}` stores component edits to `P` (M605 - GeoEdit Component
  Transforms on F40 - 3D Viewer Tools); its storage and undo are the pattern to mirror.
- Combined handle: `Gui/SceneGizmo.cpp` (M603/M604); geometry component pick modes
  (`geoPickModeForKey`) on F40.
- UV islands: `Engine/Geo/GeoUVIslands.*` (F11 - Texture Painting).
- UV mode and its buffers: M735 - UV View Display (`Engine/Geo/GeoUVView.*`).

## Scope

**In:**
- GeoUVEdit node (geometry in, geometry out) with a UV Attribute knob, storing per-vertex UV deltas,
  applied at cook. Its viewer interact runs in UV mode.
- Selection in UV space: points, vertices, edges, faces and islands; click, box, add/toggle/remove
  modifiers matching the 3D component selection; select-all and invert.
- Move, rotate and scale through the combined handle in 2D (pivot at selection centre, movable).
- Undo per drag; edits keyed by vertex so they survive upstream changes that keep topology.

**Out:**
- Pins and flattening: M737 - UV Pins And Interactive Flatten.
- Align, straighten and snapping: M738 - UV Align Straighten And Snap.
- Editing USD `primvars:st`.
- Soft (falloff) selection.

**Edge cases:**
- Point `uv` input: edits a point UV and moves it in every face sharing the point; a vertex UV moves only
  that corner. The node says which class it edited.
- Upstream topology change: edits whose vertex no longer exists are dropped with a node warning, as
  GeoEdit does.
- A seam vertex selected as an edge end: only the vertices on the picked side of the seam move.

## Decisions

- 2026-12-24 — Claimed stacked on M735 - UV View Display's branch while that milestone is in review/gate (work-ahead rule, user 2026-10-27); its PR is retargeted to the Feature branch once the parent merges there.
- 2026-12-24 — Topology change follows GeoEdit: a fingerprint mismatch skips all edits with a warning and keeps them saved, since vertex numbers no longer name the same corners. GeoUVEdit sits in the geometry Modify group with GeoUVProject/Flatten/Layout (there is no UV submenu). The interact writes through `getEditsKnob()` for labelled per-drag undo, as GeoEdit's viewport does.
- 2026-12-24 — The UV interact picks and highlights on GeoUVEdit's cooked output (same numbering as its input, matches what is drawn); a separate per-component highlight buffer is used because M735's highlights whole parts. Remove/select-all/invert are Ctrl+Shift, Ctrl+A, Ctrl+I.
- 2026-12-24: review round 1 on PR #811 (Claude opus; Codex out of quota): 3 major, 6 minor, 4 nit, all fixed in 5d5d4e6882. Points pick mode on vertex uvs selects every corner of the 3D point (across seams); a UV-only Vertices pick mode (F12, toolbar button) selects one corner so seams can be torn. UV keys are in the shortcut registry (Invert Selection Ctrl+Shift+I; Ctrl+I stays New Viewer). Known: a Vertices click also takes a different point's corner at the identical uv.
- 2026-12-24: screenshots (select, translate, rotate; gate 3) approved by the user.
- F46 UAT round 1 (user, 2026-12-26): tear-off is a sticky Tear Off toggle with a hotkey in the UV toolbar, applying to all pick modes; holding a modifier while dragging flips it for that drag.
- F46 UAT round 1 (user, 2026-12-26): UV scale was not discoverable; make the UV gizmo follow the transform tool (T/R/E), give uniform scale a visible handle, show the factor while dragging.

## Phase 736.1: Node

- [x] M736.P1.T1 — GeoUVEdit node core (795ede94c0, milestone/m736-geouvedit-select-and-transform)
  - files: `Engine/Nodes/Geometry/GeoUVEdit.{h,cpp,reg.inc}` (new),
    `Engine/Nodes/Geometry/docs/GeoUVEdit.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoUVEdit_Test.cpp`
    (new)
  - approach: mirror GeoEdit's edit storage and serialization, holding UV deltas per vertex (or point)
    offset with a topology fingerprint; cook copies the input and applies deltas to the chosen attribute.
    Knobs: UV Attribute, Reset. Register under the geometry UV submenu.
  - verify: gtests: a stored delta moves the right vertex; a point-class input moves all corners of the
    point; a topology change drops stale edits with a warning; serialization round-trips.
  - size: L

## Phase 736.2: Interaction

- [x] M736.P2.T1 — UV-space picking (84af09d184, milestone/m736-geouvedit-select-and-transform)
  - files: `Engine/Geo/GeoUVView.{h,cpp}`, `Tests/GeoUVView_Test.cpp`
  - approach: CPU picking on M735's UV buffers: nearest point/vertex within a pixel radius, nearest edge,
    face containing the point, island of that face (via `GeoUVIslands`), and box selection for each
    component type.
  - verify: gtests on a two-island mesh for each component type and the box select.
  - size: M

- [x] M736.P2.T2 — Selection and transform interact (fc5c58056e, milestone/m736-geouvedit-select-and-transform)
  - files: `Gui/SceneViewport.{h,cpp}`, `Gui/SceneGizmo.{h,cpp}`, `Engine/Nodes/Geometry/GeoUVEdit.cpp`
  - approach: when GeoUVEdit's panel is open and the viewer is in UV mode, route clicks to P2.T1's
    picking with the F40 pick-mode keys; draw the selection; show the combined handle constrained to the
    UV plane; each drag writes one undoable delta set into the node.
  - verify: build passes; GUI script below.
  - size: L

- [x] M736.P2.T3 — GeoUVEdit GUI script (b4e0d95210, milestone/m736-geouvedit-select-and-transform; runs in the milestone gate)
  - files: `Tests/gui/m736_uv_edit.py`
  - approach: grid + GeoUVProject + GeoUVEdit; in UV mode box-select faces, drag the handle, check the
    output `uv` changed for those vertices only; select an island and rotate 90°; undo restores.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest, GUI script under Xvfb; UAT collected at
F46 - UV Editor.
- F46 UAT round 1 screenshots (user, 2026-12-26): approved; node-specific tools (Tear Off, Cut/Sew) move from the side toolbar to the top toolbar (DECISIONS/2026-12-26-viewer-toolbar-placement.md).
- 2026-12-26 — (user) Round 2 top-toolbar screenshots approved (Tear Off; Cut/Sew).
- 2026-12-27 — (user, F46 UAT round 2) Shortcuts must be left-hand friendly (no Shift+F12-style keys that need the right hand off the pen/mouse). UV checker: tone down colours and contrast, add an opacity control on the checker button (right-click, as other viewer buttons do).
- 2026-12-27 — (user) F46 shortcuts: Tear Off Shift+T; Invert Selection Ctrl+Shift+A; Align U min/centre/max Alt+Z/X/C, V Alt+Shift+Z/X/C; Straighten Alt+R, Straighten Evenly Alt+Shift+R. Pick modes (points, edges, faces, vertices, islands, …) on one left-hand number row with a modifier that doesn't clash (Shift+1-0 is global, so likely Alt+1…). Remove Pin stays Delete/Backspace.
- 2026-12-27 — (user) F46 UAT round 3: (1) selection must be shared between the 3D camera view and the UV view — one selection, both views show and edit it; (2) add a shortcut to enter the UV view. Fix, verify mechanically, then merge; no further UAT (user).
- 2026-12-27 — (user) F46 UAT round 3: one shared component selection between the 3D and UV views; Alt+V toggles the UV view (plain U is Refresh, Shift+V is Snap Hold). Accepted with no further UAT. F46 merged to main as c9d968afdc (PR #825).
