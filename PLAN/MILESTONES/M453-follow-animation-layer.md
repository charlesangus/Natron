# M453 - Follow Animation Layer

A follow writes its motion into a follow layer instead of the shape's keys. The layer is a set of keyed curves in a visible Curve Network that drives the shape through an export in a new Add mode. The shape shows its own keys plus the layer. Hand edits and keys land on the shape's own keys, offset by the layer, so they sit on top of the followed motion. The layer can be reduced, cleared, baked into the keys or switched off. It saves with the project, and every operation can be undone. It covers the per-point, Translate and Affine/Perspective models in Roto, RotoPaint and SplineWarp. Member of F32 - Curve Networks.

Requested by the user on 2026-11-16 during the F8 - Motion Vectors UAT. Today follow (`VectorFollowControls::Imp::follow`, `Engine/VectorFollowKnobs.cpp`; baking in `Engine/VectorFollowBake.cpp`) writes straight into the shape's keys: control-point keys (`Bezier::setFollowedPoints`), translate keys, or the 9-value `extraMatrix`.

Findings that shaped the design:
- M489's cycle check refuses to read a shape its own network drives (`Engine/Nodes/Network/CurveNet/CurveNetShape.cpp:393-404`), and driven points can't be dragged (`Engine/RotoCurveInteract.cpp:3221` `refusesDrivenMove`). So the layer is added on top of the shape's own keys rather than read from them.
- `BezierCP::getPositionAtTime` already composes the base position with `getOverrideOffsetAtTime` (`Engine/BezierCP.cpp:375-450`).
- No existing curve node stores keyed curves, so the layer needs a new Keyed Curves node. `CurveNetLayerMix` already has Add mode, weight, mute and solo.

## Scope

**In:**
- Add export mode for knob and shape-point targets.
- The Keyed Curves node.
- Creating the per-host follow layer network.
- All three follow models writing into the layer.
- Keying and dragging on top of the layer.
- Reduce, clear, bake and toggle, with undo.
- Python calls.
- Docs.

**Out:**
- Animation layers for anything other than follow results.
- Matrix-multiply composition (user, 2026-12-28).
- Live (render-time) vector links (M219 decision).

**Edge cases:**
- Follow over an existing layer replaces the layer's keys inside the followed range only.
- Anchors are read from the composed value (own keys plus the layer).
- A feather point with no layer curve of its own moves with its control point's offset (M489 decision, 2026-12-28).
- Adding or removing points on a layered shape calls the shape target's re-install, and drops the removed points' layer curves.
- A layer whose export is turned off leaves the shape evaluating from its own keys exactly.
- Renaming a host node or shape keeps the export path working (M1094).
- A transform-linked SplineWarp curve gets only its own layer (M220 decision).

**Assumptions:**
- Dynamic animated knobs on a curve node save, load and undo like user knobs.
- Export cooks per frame are cheap enough for an interactive follow refresh, one dirty per frame (M220 decision).

## Phase 453.1: Additive overrides

- [x] M453.P1.T1 — Add an additive mode to value overrides
  - files: Engine/KnobValueOverride.h, Engine/KnobImpl.h, Engine/Knob.cpp, Engine/BezierCP.cpp, Engine/BezierCPPrivate.h, Tests/KnobValueOverride_Test.cpp, Tests/BezierPointOverride_Test.cpp
  - approach: Add `virtual bool isAdditive() const` (default false). When it is true, a knob dimension evaluates as own value plus `valueAt()`. A BezierCP's offset is `valueAt()` rather than override minus base, and feather leaders carry the same offset. Fold the mode into the content hash. The Replace path stays bit-identical.
  - verify: New gtests cover additive and replace on knobs, points and feather leaders, plus hash changes. Use `INSTANTIATE_TEST_CASE_P` only.
  - size: M
- [x] M453.P1.T2 — Add an Export Mode knob (Replace, Add) to curve exports
  - files: Engine/Nodes/Network/CurveNet/CurveNetExportFlag.cpp, CurveNetExports.cpp, CurveNetExportTarget.cpp, CurveNetShapeTarget.cpp, docs/CurveNetExport.md, Tests/Network/CurveNet*_Test.cpp
  - approach: Add the knob `exportMode`, labelled "Export Mode", on the Curve page beside Export. The installed override reports `isAdditive()`. Changing the mode re-installs the override.
  - verify: A gtest exports Add onto a keyed knob and onto `points`, and the values equal own plus curve. The save/load round trip keeps the mode.
  - size: M
- [x] M453.P1.T3 — Edit additive-driven points and knobs through their own keys
  - files: Engine/RotoCurveInteract.cpp (`refusesDrivenMove` and the drag/key paths), Engine/Bezier.cpp, Engine/RotoDrawableItem.cpp, Gui/KnobGui.cpp, Gui/CurveGui.cpp, Gui/DopeSheetEditorUndoRedo.cpp
  - approach: Drags and keys on an additive-driven target write the target value minus the offset at that time into the stored curves. Replace-driven targets are still refused. The viewer draws the composed position. Points stay in the driven colour, but they are not locked.
  - verify: A gtest drags an Add-driven point to (x, y) and gets stored = (x, y) minus the layer value; the composed value equals the drag. A Replace-driven point is still refused.
  - size: L

## Phase 453.2: Layer storage

- [x] M453.P2.T1 — Add the Keyed Curves curve node (`curve_Keyed`)
  - files: Engine/Nodes/Network/CurveNet/CurveNetKeyed.{h,cpp}, Engine/Nodes/Network/CurveNet/docs/CurveNetKeyed.md, Engine/AppManager.cpp, CMake source lists, Tests/Network/CurveNetKeyed_Test.cpp
  - approach: The node holds named curves, each a dynamic animated double knob. It outputs them as a sample set at the keys' frames (Unbounded, extend constant). It has an API to set, remove and clear keys per curve inside one undo group. The curves show in the Curve Editor.
  - verify: Gtests cover cook values, project save/load, and undo/redo of a set.
  - size: L
- [x] M453.P2.T2 — Add the follow layer model
  - files: Engine/VectorFollowLayer.{h,cpp}, Tests/VectorFollowLayer_Test.cpp
  - approach: Find or create the host's visible layer network, one per Roto, RotoPaint or SplineWarp node, with one Keyed node per shape. Curve names follow CurveNetShape (`<shape>_p<i>_x`, `_f<i>_`, `translate_x`, `extraMatrix_<n>`). Each Keyed node feeds Layer Mix in Add mode, then an Export in Add mode for points and translate, or Replace mode for `extraMatrix`. Creation is undoable. Provide `layerOf(item)` and `offsetsAt(item, time)`.
  - verify: A gtest builds a layer for a Bezier and a stroke. The shape evaluates as own keys plus the layer, and creation undoes cleanly.
  - size: L

## Phase 453.3: Follow writes the layer

- [x] M453.P3.T1 — Write per-point follows into the layer
  - files: Engine/VectorFollowBake.cpp, Engine/VectorFollow.cpp, Tests/VectorFollowBake_Test.cpp
  - approach: Replace `setFollowedPoints` keys with layer offsets (followed minus own keys at each frame). Anchors read the composed value. Re-follow replaces layer keys inside the range only. Dirty once per frame.
  - verify: Bake tests on Fine pass with the shape's own keys unchanged and the composed path equal to the old baked path within the existing tolerance.
  - size: L
- [x] M453.P3.T2 — Write Translate and Affine/Perspective follows into the layer
  - files: Engine/VectorFollowBake.cpp, Tests/VectorFollowModels_Test.cpp, Tests/SplineWarpFollowVectors_Test.cpp
  - approach: Translate writes `translateShowingAt` minus own translate. The matrix models write the full `extraMatrix`, with existing extra keys folded in at follow time. The parent-layer correction stays as it is.
  - verify: Model gtests show composed transforms matching the old baked results, own translate and `extraMatrix` keys untouched, and SplineWarp linked curves unaffected.
  - size: M
- [x] M453.P3.T3 — Make follow undo cover layer creation and writes
  - files: Engine/RotoUndoCommand.{h,cpp}, Engine/VectorFollowBake.cpp, Tests/VectorFollow_Test.cpp
  - approach: `FollowVectorsUndoCommand` snapshots and restores the layer's Keyed curves, and the network if this follow created it. A lost source reverts the same way; an abort keeps the frames already written as an undoable partial layer (as follows already did, M219). Check `Tests/CurveNetworkUndo_Test.cpp` for how network creation undoes.
  - verify: A gtest follows, undoes (no layer, keys identical) and redoes. An abort before any frame leaves no layer.
  - size: M

## Phase 453.4: Layer operations, UI, Python

- [x] M453.P4.T1 — Engine clear, bake and enable for the layer
  - files: Engine/VectorFollowLayer.cpp, Engine/RotoUndoCommand.{h,cpp}, Tests/VectorFollowLayer_Test.cpp
  - approach: Clear removes the shape's layer curves. Bake keys own keys with the composed value at every layer key and own key frame, then clears. Enable toggles the export flag. Each is one undo command.
  - verify: Gtests show bake keeps the composed path exactly at the keyed frames, clear restores own-key evaluation, and each undo round-trips.
  - size: M
- [x] M453.P4.T2 — Reduce keyframes on the follow layer
  - files: Engine/RotoKeyframeReduce.{h,cpp}, Engine/VectorFollowKnobs.cpp, Tests/VectorFollowReduce_Test.cpp
  - approach: Add a `reduceTarget` knob ("Reduce Target": Shape Keys, Follow Layer). In layer mode only layer keys are removed. Tolerance is still measured on the composed shape where it shows.
  - verify: A gtest reduces the layer within tolerance, leaves own keys untouched, and a single undo restores it.
  - size: L
- [x] M453.P4.T3 — Layer controls in the panel and toolbar
  - files: Engine/VectorFollowKnobs.cpp, Gui/ viewer toolbar for follow
  - approach: Add `followLayerEnabled` ("Follow Layer Enabled"), `clearFollowLayer` ("Clear Follow Layer") and `bakeFollowLayer` ("Bake Follow Layer"), acting on the selected shapes. The buttons are icon-only like the follow buttons, in the viewer's top bar. Clear and bake are disabled when there is no layer.
  - verify: A knob registration gtest checks script names and labels. Screenshots go to the user.
  - size: M
- [x] M453.P4.T4 — Python access to the follow layer
  - files: Engine/PyRoto.{h,cpp}, Engine/typesystem / Shiboken bindings, Tests/PyVectorFollow_Test.cpp
  - approach: Add `getFollowLayer(item)` (the Keyed node or None), `clearFollowLayer(items)`, `bakeFollowLayer(items)`, `setFollowLayerEnabled(items, bool)`, and `reduceKeyframes(..., target="layer")`. Raise ValueError on bad items, and do not swallow errors (Shiboken ownership).
  - verify: A Python gtest drives follow, reduce, bake and undo.
  - size: M

## Phase 453.5: End-to-end and docs

- [x] M453.P5.T1 — GUI script for the follow layer
  - files: Tests/gui/follow_animation_layer.py (reuse Tests/gui/m219_follow_common.py)
  - approach: Follow a Bezier per-point, then drag a point at a mid frame. Check the composed position and the unchanged layer. Reduce the layer, toggle it off and on, bake, then undo each step. Repeat with Translate. Save, reload and compare.
  - verify: Passes under Xvfb via gui-local.sh.
  - size: M
- [x] M453.P5.T2 — Document the follow layer and Add export
  - files: Engine/Nodes/Transform/docs/SplineWarp.md, the Roto/RotoPaint node docs, Engine/Nodes/Network/CurveNet/docs/CurveNetExport.md, CurveNetKeyed.md, CurveNetLayerMix.md
  - approach: Explain composition, keying on top, reduce target, clear, bake and toggle. Name no other applications.
  - verify: A reviewer reads it.
  - size: M

**Verification gate:** KnobValueOverride_Test, BezierPointOverride_Test, CurveNetKeyed_Test, the CurveNetExport tests, VectorFollowLayer_Test, VectorFollowBake_Test, VectorFollowModels_Test, VectorFollowReduce_Test, SplineWarpFollowVectors_Test, VectorFollow_Test and PyVectorFollow_Test all pass in ctest. GUI scripts `follow_animation_layer.py`, `m219_curves_follow_vectors.py`, `m220_splinewarp_follow.py`, `curve_shape_export.py` and `curve_shape_driven_points.py` pass. The GUI bench runs because the diff touches `Engine/Knob*`.

## Decisions
- 2026-12-29 — Screenshots approved (user), including the left-to-right layer network layout (f8f4bfc6e8).

- 2026-11-17 — **Layers on curve networks (user):** chosen over a separate per-curve layer stack. It means one compose mechanism, at the cost of waiting for F32 - Curve Networks.
- 2026-12-28 — **Add export mode (user):** the shape is its own keys plus the layer; edits key the own keys with the layer offset removed. Chosen over reading the shape back through a Shape source, which would need a cycle-check exemption and its own drag inverse.
- 2026-12-28 — **Visible layer network (user):** one Curve Network per Roto, RotoPaint or SplineWarp node, created by the first follow and shown in the graph.
- 2026-12-28 — **Layer owns extraMatrix (user):** Affine/Perspective layers replace `extraMatrix`, with existing keys folded in at follow time. No matrix-multiply compose mode.
- 2026-12-28 — Export Mode also goes on the curve Export node, not only on the Curve-page Export flag, because the follow layer drives shape points through that node. Phase 1 code at d6c696fc17 on milestone/m453-follow-animation-layer.
- 2026-12-28 — The Keyed node feeds the exports directly, not through Layer Mix: Layer Mix adds only curves its base input already has. The extraMatrix export matches In Order, since extraMatrix dimensions above 3 have no names. Phase 2 code at 340056ff89.
- 2026-12-29 — **Past the followed range the layer holds its last offset (user):** own keys outside the range show moved by that offset, so the shape doesn't jump back where the follow ends.
- 2026-12-29 — An aborted follow keeps the frames already written, as an undoable partial layer, matching the existing follow behaviour (M219). Phase 3 code at 9f95b906eb; additive double-add fix at 38a055a2e4.
- 2026-12-29 — Reduce Target defaults to Follow Layer; shapes with no layer fall back to their own keys. Phase 4 code at a64b0f349f.
- 2026-12-29 — Roto and RotoPaint have no node docs, so the follow layer is documented in SplineWarp.md, CurveNetExport.md and CurveNetKeyed.md. Phase 5 at d62b9c3330.
- 2026-12-29 — Deleting a shape removes its follow layer nodes in the same undo step, and exports re-resolve when their bound item is gone. Otherwise a new shape with the deleted one's name would inherit a stale layer.

**Shipped:** 2026-12-29 — PR #878 squash-merged into feature/f32-channel-networks as 1eaa730d26.
