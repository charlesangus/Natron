# M789 - Paint Instances Brush Set

Member of F50 - Set Dressing Tools. This completes the Solaris Paint Instances port started in M584 - Layout Instance Painting. It adds the remaining eight brushes, Edit Last Stroke and Edit mode, and so covers Clarisse's property paint: Replace changes the prototype, Orient and Comb the rotation, Scale the size. Every brush parameter is ported.

References (2026-12-05): `.local/docs/houdini/nodes/sop/layoutbrushcomb.md`, `layoutbrushfill.md`, `layoutbrushline.md`, `layoutbrushmove.md` (Nudge), `layoutbrushorient.md`, `layoutbrushreplace.md`, `layoutbrushscale.md`, `layoutbrushstack.md`; `.local/docs/houdini/nodes/lop/paintinstances.md` (Edit Last Stroke, Edit mode).

## Scope

**In:**
- Brushes on M584's `InstanceBrush` framework, each with every parameter its doc lists:
  - Comb: orientations follow the stroke direction.
  - Fill: draw a shape (lasso or grid rectangle, multi-drag strokes) and fill it.
  - Line: place along a straight or free-form line with spacing.
  - Nudge: pick up and move instances under the brush, along the surface.
  - Orient: turn instances toward a direction.
  - Replace: reassign the prototype under the brush, using the table's weights and selection.
  - Scale: scale up or down under the brush with falloff.
  - Stack: stack along the surface normal.
- Edit Last Stroke (operation toolbar): while on, brush parameter changes re-run the last stroke from its recorded input samples. The node keeps the last stroke's samples alongside the baked table.
- Edit mode (Shift+B): picked instances of this node get M788 - Modify Point Instances' handle behaviour (drag, Z-drag duplicate, Delete), writing into this node's own point table rather than a separate node. Pivot Mode in the operation toolbar.
- Every brush respects Avoid Overlaps, Min Spacing and Brush Intersection from M584.

**Out:**
- Custom brushes and Debug Brush: no milestone (user, 2026-12-05).

**Edge cases:**
- Edit Last Stroke after the user has undone the last stroke: there is no last stroke, so the toggle is inert.
- Replace onto a disabled prototype row: that row is skipped.
- Nudge pushing an instance off the surface edge: it stays at the last surface hit.
- Fill with a lasso larger than the visible surface: only hits are filled.

## Phase 789.1: Brushes

- [ ] M789.P1.T1 — Attribute brushes: Comb, Orient, Scale, Replace
  - files: `Gui/InstanceBrushes/{Comb,Orient,Scale,Replace}Brush.{h,cpp}` (new), the Gui sources list, `Tests/gui/m789_attribute_brushes.py` (new)
  - approach: Each edits the orient, scale or protoIndex of points under the brush with falloff. Parameters come from the brush docs, with labels matching script names.
  - verify: Xvfb script. Comb along +X: instances under the stroke end with forward axis within 10° of +X. Scale ×1.5 at the centre leaves the outside unchanged. Replace with only row B selected turns all instances under the brush into B.
  - size: L
- [ ] M789.P1.T2 — Placement brushes: Fill, Line, Stack, Nudge
  - files: `Gui/InstanceBrushes/{Fill,Line,Stack,Nudge}Brush.{h,cpp}` (new), `Tests/gui/m789_placement_brushes.py` (new)
  - approach: Fill (lasso and grid, multi-drag strokes), Line (straight and free-form, spacing), Stack (along the normal by prototype bounds height) and Nudge (move along the surface through ray casts). Parameters come from the docs.
  - verify: Xvfb script. A Fill rectangle 10×10 at spacing 1 gives about 100 instances inside it. A Line of length 10 with spacing 2 gives 6. Stack 3 gives three instances, each resting on the previous one's bounds top. Nudge moves only instances under the brush.
  - size: L
- [ ] M789.P1.T3 — Edit Last Stroke and Edit mode
  - files: `Engine/Nodes/Scene/USDPaintInstances.{h,cpp}` (last-stroke samples, re-run), `Gui/InstanceBrush.{h,cpp}`, `Gui/SceneViewport.cpp` (Shift+B, handle on own instances), `Tests/gui/m789_edit_last_stroke.py` (new)
  - approach: Record the last stroke's ray samples and seed. When Edit Last Stroke is on, a parameter change replaces the last stroke's points with a re-run, as one undo step. Edit mode reuses M788's handle and duplicate code paths against the node's own point table.
  - verify: Xvfb script. Paint, then raise the Paint brush density with Edit Last Stroke on: the last stroke's instance count grows and earlier strokes are unchanged. Turn it off and change density again: nothing changes. In Edit mode, a Z-drag duplicates an instance.
  - size: M
- [ ] M789.P1.T4 — Parameter audit
  - files: report only (PR body), the eight brush docs, `Gui/InstanceBrushes/`
  - approach: Tabulate every parameter per brush against its knob and default, and flag gaps.
  - verify: Every parameter heading in the eight docs is covered.
  - size: S

**Verification gate:** CI green. Release gate green with `--gui` running the three `Tests/gui/m789_*.py` scripts. The audit table is in the PR body. A screenshot per brush group is collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — Split from M584 - Layout Instance Painting so each PR stays reviewable. Built-in brushes only (user, grill).
