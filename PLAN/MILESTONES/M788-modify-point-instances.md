# M788 - Modify Point Instances

Member of F50 - Set Dressing Tools. A port of Solaris Modify Point Instances: change the transforms and properties of chosen PointInstancer instances in place, without extracting them. Its edits come from viewer handles on picked instances, uniform knob values, an external geometry input, or a wrangle snippet. This reopens M576 - Point Instance Extract And Prune's "Modify Point Instances: not chosen" line (user, 2026-12-05). Every control is ported.

Code and references (2026-12-05):
- `.local/docs/houdini/nodes/lop/modifypointinstances.md`: Modify Using (Global) (Internal SOP / External SOP / Uniform Values), Import Frame; Transform tab (Enable Transform, per-tab Modify Using, Pivot Transform: Move Centroid to Origin, Move Pivot to Centroid, Match Pivot to Instance); Properties (Get Properties, Get Properties from SOPs, a list of Enable/Name/Type/Modify Using/Use Snippet/Value); Prune (Method: Do Nothing / Hide / Delete, Internal SOP Prune); Add Duplicates; Skip Validation.
- Instance selection: M576 - Point Instance Extract And Prune (`InstanceSelector`), picking from M784 - Viewer Instance Picking.
- Handles: M603 - Combined Transform Handle (`Gui/SceneGizmo.{h,cpp}`, handle bindings in `Gui/SceneViewport.cpp` ~:18380).
- Instancer point data to geometry: `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}` (PointInstancer authoring ~:2521-2538, `decomposeInstance` ~:452). The wrangle language comes from the native geometry wrangle node.

## Scope

**In:**
- USDModifyPointInstances Scene node (USD Edit submenu): Scene input (0) and optional External Geometry input (1, a native geometry edge). Instances knob (`instances`, `InstanceSelector`) and Instancer (`instancer`, for a whole instancer).
- Modify Using mapped to Natron:
  - Internal SOP → **Recorded Edits**: per-instance transform deltas recorded from viewer handle drags on picked instances (and from M786 - Drop To Surface and M787 - Align And Distribute). They are stored in the node as a compact table keyed by instance id (or index when `ids` is absent) and saved with the project.
  - External SOP → **External Geometry**: input 1's points (matched by an `id` or index attribute) replace positions, orient, scale and named attributes.
  - Uniform Values: translate, rotate, scale and pivot knobs applied to every selected instance.
  - Use Snippet: a per-instance wrangle snippet in the native wrangle language, with the instance's attributes bound (`@P`, `@orient`, `@scale`, `@protoIndex`, `@id` and primvars).
- The global and per-tab Modify Using split, Import Frame, the Transform tab with Enable Transform and the three Pivot Transform choices, the Properties list (Get Properties, Get Properties from SOPs, per-row Enable/Name/Type/Modify Using/Use Snippet/Value), Prune (Do Nothing / Hide → `invisibleIds` / Delete → removing the instance's elements from every per-instance array), Add Duplicates (from the external geometry or recorded edits, appended as new instances), and Skip Validation.
- Edit mode in the viewer: with the node current and Instances selection level on, the M603 combined handle appears on the picked instances. Dragging records edits, Z-drag duplicates (as in Solaris Paint Instances' Edit mode), and Delete prunes.
- Authoring: only this node's layer, writing the edited per-instance arrays (`positions`, `orientations`, `scales`, `protoIndices`, primvars) at `getSampleFrames()` when the input varies, otherwise as a default.
- Docs `Engine/Nodes/Scene/docs/USDModifyPointInstances.md`.

**Out:**
- Assigning prototypes: M790 - Assign Prototypes. Retiming: M791 - Retime Instances.
- VEXpression selection (`[{@attr>…}]`): left out of M576 - Point Instance Extract And Prune too.

**Edge cases:**
- `ids` authored: edits are keyed by id, so they survive upstream reordering. Without `ids`, they are keyed by index, and a change in upstream count invalidates out-of-range rows (warning, rows kept).
- Recorded edits on an animated instancer: the delta is applied on top of each frame's value.
- Delete plus Add Duplicates in the same node: deletions apply first, then duplicates.

## Phase 788.1: Node

- [x] M788.P1.T1 — Instance array edit core
  - files: `Engine/Scene/PointInstanceEdit.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/PointInstanceEdit_Test.cpp` (new)
  - approach: Load an instancer's per-instance arrays at a time. Apply an ordered list of edits (delta transform about a pivot, set-attribute, prune hide or delete, duplicate) keyed by id or index, and write the arrays back, keeping every per-instance primvar in step on delete and duplicate.
  - verify: gtests. Deleting instance 3 of 10 removes element 3 from positions, orientations, scales, protoIndices and a vertex primvar. A duplicate appends a copy with a new id. A rotate about Match Pivot to Instance keeps the position.
  - size: M
- [x] M788.P1.T2 — USDModifyPointInstances with Uniform Values, External Geometry and Properties
  - files: `Engine/Nodes/Scene/USDModifyPointInstances.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDModifyPointInstances.md` (new), `Engine/CMakeLists.txt`, `Tests/USDModifyPointInstances_Test.cpp` (new)
  - approach: Every knob above, with labels matching script names. Uniform Values and External Geometry modes, the Properties list, Prune, Add Duplicates, Skip Validation, Import Frame, and authoring and memo as for M576's nodes.
  - verify: gtests. Uniform translate (1,0,0) on `/inst[0-4]` moves exactly those five. External geometry with an `id` attribute sets positions. A property row sets a `Cd` primvar on the selection. Prune Hide authors `invisibleIds`.
  - size: L
- [x] M788.P1.T3 — Snippet mode
  - files: `Engine/Nodes/Scene/USDModifyPointInstances.cpp`, `Tests/USDModifyPointInstances_Test.cpp`
  - approach: Convert the selected instances to a points `GeoDetail` (P, orient, scale, protoIndex, id and primvars as attributes), run the native wrangle kernel per point, and read the attributes back.
  - verify: gtest. The snippet `@P.y += @id * 0.1;` raises each instance by its id.
  - size: M
- [x] M788.P1.T4 — Recorded edits and viewer Edit mode
  - files: `Engine/Nodes/Scene/USDModifyPointInstances.{h,cpp}` (edit table knob and API), `Gui/SceneViewport.cpp` (handle on picked instances, Z-drag duplicate, Delete), `Tests/gui/m788_modify_point_instances.py` (new)
  - approach: Store recorded edits in a serialized table knob. Bind the M603 handle to the picked instances' combined pivot when this node is current in Instances mode. A drag appends or updates the edit rows in one undo step, Z-drag records duplicates, and Delete records prunes. Expose a C++ API (`applyInstanceDeltas`) for M786 and M787.
  - verify: Xvfb script. Pick three instances, drag the handle 2 units in X: they move and the rest do not. Save, reload, and they are still moved. Z-drag creates a fourth. Delete hides one. Screenshot.
  - size: L
- [x] M788.P1.T5 — Parameter audit
  - files: report only (PR body), `.local/docs/houdini/nodes/lop/modifypointinstances.md`, `Engine/Nodes/Scene/USDModifyPointInstances.h`
  - approach: Tabulate every Solaris parameter against its knob and default, and flag gaps.
  - verify: The table covers every parameter heading in the doc, and every gap is justified in `## Decisions`.
  - size: S

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m788_modify_point_instances.py`. The audit table is in the PR body. A screenshot is collected for F50 - Set Dressing Tools' UAT.

## Decisions

- 2026-12-25 — Viewer screenshot m788-viewer-modified-instances.png approved (user). Final PR CI on #818.
- 2026-12-05 — Reopens M576 - Point Instance Extract And Prune's "Modify Point Instances: not chosen" (user, grill).
- 2026-12-05 — All four Modify Using modes: recorded handle edits (Internal SOP), external geometry, uniform values, wrangle snippet (user, grill).
- 2026-12-24 — T1-T3 landed in 65c568213d on milestone/m788-modify-point-instances (unbuilt; first gate after T4). The edit core lives at Engine/Nodes/Scene/PointInstanceEdit.{h,cpp}, not Engine/Scene/. Modify Using defaults to Recorded Edits (the reference's first option), which is a no-op until T4's table.
- 2026-12-24 — T4: copy-drag uses Shift held at press, not Z (Z already frames the front view in this viewer). Recorded rows store a full affine delta with the handle-centre pivot baked in rather than separate TRS + pivot. The handle shows when the transform modifies using Recorded Edits; Delete prunes per Prune Method (Hide by default) and switches Prune Method to Recorded Edits in the same undo step.
- 2026-12-24 — T5 audit (.local/tmp/m788-param-audit.md, 49 rows): the internal geometry network and geometry path are replaced by Recorded Edits and the External Geometry input (Scope). Three unjustified gaps were closed in f089a94ad0 instead of justified: per-row attribute Name menu (editable combo cell added to the table knob) with Type auto-set, the full per-instance type list (half/unsigned/matrix/quat/texcoord/asset), and a Snippet column per property row.

**Shipped:** 2026-12-25 — PR #818 squash-merged into feature/f50-set-dressing-tools as d23ee5ae5e; main then merged into F50 (48845b3ddd, clean).
