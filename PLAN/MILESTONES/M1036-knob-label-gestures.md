# M1036 - Knob Label Gestures

A knob's label becomes its handle. Click selects the knob as the Edit Mode target, double-click starts Edit Mode on it, a plain drag onto another knob copies the value, Shift+drag copies the animation, and right-click opens the knob's menu, in and out of Edit Mode.

Code facts (`origin/main` 15c739c11a, names before M1034 - Edit Mode Rename):
- Panel labels are `KnobClickableLabel` (`Gui/ClickableLabel.{h,cpp}`), made in `Gui/KnobGuiContainerHelper.cpp` ~701 and, for viewer knobs, `Gui/NodeViewerContext.cpp` ~395. The constructor already calls `enableRightClickMenu(this, -1)`, so right-click works outside the mode. While the mode is on, its filter eats every press and a right-click exits (`handleMousePress`).
- `ClickableLabel::mousePressEvent` emits `clicked` on **press**. `KnobGuiBool` toggles its checkbox from it (`onLabelClicked`), so a drag starting on a bool's label would toggle it.
- `KnobWidgetDnD` (`Gui/KnobWidgetDnD.cpp`) does Ctrl+drag (hard link), Ctrl+Shift+drag (expression), and a plain label drag only while a panel is in Knob Edit Mode. `drop` picks the action from the modifiers held at the drop.
- `KnobHelper::pasteFrom` with `eKnobClipBoardTypeCopyValue` calls `setValue` with `eValueChangedReasonNatronInternalEdited`, which sets no key, so pasting a value on an animated knob is likely to show no change. `eKnobClipBoardTypeCopyAnim` clones the curve even when the source's is empty.
- `resolveGlobalModeKnob` (`Gui/ColorTrackballTarget.cpp`) picks hovered, then last-touched (`ColorKnobTouchTracker`), then the colour fallback, then the first eligible knob.

## Scope

**In:**
- One selected knob per project window, highlighted on its label, that Ctrl+E targets ahead of the hovered and last-touched knobs.
- Double-click to engage, and with the mode on, a click on a label to move the mode there.
- Plain drag (value) and Shift+drag (animation) from a label to another knob's label or field.
- The label's right-click menu while the mode is on.

**Out:**
- Selecting several knobs, or editing several at once.
- Selecting knobs that Edit Mode cannot drive (bool, choice, string, file). Their labels keep what a click does today and can still be dragged and right-clicked.
- Selecting viewer toolbar knobs, which Edit Mode does not target.
- Ctrl+drag, Ctrl+Shift+drag and dragging from number fields: unchanged.
- A new right-click menu. It is the existing one.

**Edge cases:**
- The selection is dropped when its panel closes, the knob goes away or becomes hidden or disabled, or the user edits another eligible knob's field. Otherwise hovering a knob and pressing Ctrl+E would keep jumping back to an old selection.
- While the mode is on and there is a selection, stepping (Ctrl+Up/Down) moves the selection with the target.
- With a label's panel in Knob Edit Mode, a click still selects the user knob for editing and does not touch the Edit Mode selection. Dropping a plain drag on the panel still adds the knob; dropping it on a label copies the value.
- A click acts on release without a drag, so dragging a bool's label no longer toggles it.
- Same type rules as linking (`areTypesCompatibleForSlave`); a refused drop says "copy", not "link". Dropping on itself does nothing.
- Copying a value onto an animated knob sets a key at the current frame. Dimensions driven by an expression are skipped.
- Shift+drag from a knob with no animation copies the value and removes the target's keys, so the target ends up like the source. Shift+drag onto a knob that cannot animate copies the value.
- Knobs of different dimension counts copy per component (`getPasteSourceDimension`).
- With the mode on, only a press on a knob label is let through; a press on a field or empty panel area is still a stroke. Over a label the cursor is the pointing hand.

## Phase 1036.1: Selection

- [x] M1036.P1.T1 — Click labels on release, not on press
  - files: `Gui/ClickableLabel.{h,cpp}`, `Gui/KnobGuiBool.cpp` (~220, ~290), new `Tests/KnobLabelGestures_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: `KnobClickableLabel` emits `clicked` on a left release inside the label with no drag begun, and a new `doubleClicked` signal. The plain `ClickableLabel` keeps emitting on press (the viewer's fps label uses it). Check that `_toggled` still flips once per click for `KnobGuiBool`, including across a double-click.
  - verify: gtests: press and release toggles a bool once; press, move past the drag distance and release does not; a double-click toggles twice.
  - size: M
- [x] M1036.P1.T2 — Hold the selected knob and use it as the Ctrl+E target
  - files: `Gui/ColorTrackballTarget.{h,cpp}` (`ColorKnobTouchTracker`, `resolveEditModeKnob`), `Gui/KnobGuiContainerHelper.cpp` (~745), `Gui/KnobGui.{h,cpp}`, `Gui/ClickableLabel.{h,cpp}`, `Gui/Resources/Stylesheets/mainstyle.qss`, `Tests/EditModeTargeting_Test.cpp`
  - approach: `ColorKnobTouchTracker` holds one weak selected knob beside the last-touched maps, with `selectKnob`, `selectedKnob` and a `selectionChanged` signal. Clicking an eligible knob's label selects it. `resolveEditModeKnob` returns it first when it is still eligible and its panel is open. Drop it per the edge cases. The label shows it through a stylesheet property (accent background, readable in both label states), and re-applies it when its row is rebuilt.
  - verify: gtests: the selected knob wins over a hovered and a last-touched one; editing another knob's field, closing the panel and hiding the knob each drop it; a bool's label selects nothing; a click in a panel in Knob Edit Mode leaves the selection alone.
  - size: M

## Phase 1036.2: Labels and the mode

- [x] M1036.P2.T1 — Engage by double-click, and let label presses through while engaged
  - files: `Gui/EditModeController.{h,cpp}` (`handleMousePress`, `handleMouseMove`, `handleMouseRelease`, `eventFilter`), `Gui/Gui50.cpp` (`onColorTrackballActionTriggered`), `Tests/EditModeController_Test.cpp`
  - approach: a double-click on an eligible label engages on it through the same path as Ctrl+E. While engaged and with no stroke running, a press whose widget is a `KnobClickableLabel` in a settings panel is passed on, together with its moves and release, so the label's own click, drag and menu code runs; a click then moves the mode to that knob. A right press on a label opens its menu instead of exiting, and the filter lets events through while that popup is open (`QApplication::activePopupWidget()`), then resumes. A menu entry that opens a dialog leaves the mode, as any modal dialog does now. A label drag must not trip the `UngrabMouse` and `ApplicationDeactivate` exits. Pop the crosshair for the pointing hand over a label.
  - verify: gtests: engaged on A, a click on B's label moves the target with no undo step; a click on an ineligible label leaves the target; a press on a field still starts a stroke; right-click on a label keeps the mode on, right-click elsewhere exits.
  - size: L

## Phase 1036.3: Drag to copy

- [x] M1036.P3.T1 — Copy command for a dragged value or animation
  - files: `Gui/KnobUndoCommand.{h,cpp}`, `Tests/KnobLabelGestures_Test.cpp`
  - approach: first write the test that pastes a value onto an animated knob with `PasteUndoCommand` and see what it does. Then add a `CopyKnobCommand` (source, source dimension, target, target dimension, value or animation), one undo step. A value copy evaluates the source at the current frame and writes the target as a user edit, so an animated target gets a key there (see how `KnobUndoCommand` keys). An animation copy uses `pasteFrom` with `eKnobClipBoardTypeCopyAnim`, with the no-animation cases as in Scope. Undo restores value, keys and links exactly. If the existing Paste Value has the animated-knob bug, make Paste use the same value path.
  - verify: gtests over double, int, bool, choice, string and colour: value onto plain and animated targets, animation onto both, a source with no animation, 1D onto 3D, an expression-driven target dimension skipped, and undo and redo of each.
  - size: L
- [x] M1036.P3.T2 — Plain and Shift drags from a label
  - files: `Gui/KnobWidgetDnD.{h,cpp}` (`mousePress` ~123, `startDrag` ~228, `canDrop`, `drop` ~397), `Tests/gui/m373_drag_in.py`
  - approach: a left press on a label (dimension -1) with no modifier or Shift arms a drag anywhere, not only while a panel is in Knob Edit Mode; number fields are untouched. `drop` with no modifier pushes a value copy and with Shift an animation copy, by the modifiers held at the drop, as links do. The drag image names the action ("Copying the value of:", "Copying the animation of:") and the drop hint; `canDrop` shows a copy cursor for copies and words its error for copying.
  - verify: `m373_drag_in.py` still passes: a plain drag to a panel in Knob Edit Mode adds the knob, and Ctrl+drag still links; the new cases are in P3.T3.
  - size: M
- [x] M1036.P3.T3 — GUI script for every label gesture
  - files: new `Tests/gui/m1036_knob_label_gestures.py`
  - approach: real events on two Blurs, a Transform and a Grade. Click selects and Ctrl+E engages it with the pointer elsewhere; double-click engages; with the mode on, clicking another label moves it and right-click opens the menu without leaving; plain drag copies a value and one Ctrl+Z restores it; Shift+drag copies keys; a drag on a bool's label does not toggle it. Drive drags as `m373_drag_in.py` does. Screenshots of a selected label, a drag in flight and the menu open in the mode.
  - verify: zero FAIL; the screenshots are kept for the Feature's UAT.
  - size: M

**Verification gate:** remote fast gate with `--gui` for `m1036_knob_label_gestures`, `m373_*` and the edit mode scripts from M1034 - Edit Mode Rename, both ctest legs green.

## Decisions

- 2026-12-23 — **Click selects, double-click engages (user).** With the mode on, a click moves the mode to that knob.
- 2026-12-23 — **Plain drag copies the value, Shift+drag the animation (user).** Ctrl and Ctrl+Shift keep linking and expressions.
- 2026-12-23 — Editing another knob's field drops the selection (planner): a selection that outranks hover forever would make Ctrl+E look broken.
- 2026-12-27 — Implementation (fce02d3856, uncompiled): a label counts as "not a viewer UI knob" rather than being checked against a DockablePanel, for testability; pasteFrom skips expression-driven dimensions for value and animation pastes alike; drags start from any label and the modifiers at the drop decide (none value, Shift animation, Ctrl link, Ctrl+Shift expression).
