# M1037 - Edit Mode Pie Menu

Holding Ctrl+E opens a pie menu of the current page's knobs at the pointer: flick toward a knob and release to edit it. A tap still toggles Edit Mode. It works with the mode on or off, as an alternative to hovering and to stepping with Ctrl+Up/Down. Edit Mode also remembers the axis lock or colour mode last used on each knob, so returning to a knob through the pie picks up where it was left.

Code facts (`origin/main` 15c739c11a, names before M1034 - Edit Mode Rename):
- Ctrl+E is a `QAction` with a window shortcut (`Gui/Gui.cpp` ~710) that fires on key press and drives `Gui::onColorTrackballActionTriggered` (`Gui/Gui50.cpp` ~1000). The user can rebind it; the mode's filter lets the bound sequences through (`setPassThroughShortcuts`).
- `orderedGlobalModeKnobs(panel, samePageAs)` lists eligible knobs in panel order; `makeGlobalModeTarget` builds the target, including transform groups and, for `GlobalModePartsProvider` knobs (ColorWarp pins), parts.
- `setTarget` gives a colour target the controller's current `_colorMode`; a fresh engage resets it to C. A value target always starts unlocked.
- `drawValueModeGlyph(..., compact)` draws a small glyph per numeric kind.

## Scope

**In:**
- Tap and hold on the Edit Mode shortcut.
- A pie of up to 8 wedges in panel order. A knob group is one wedge that opens its own ring, and entries past the limit go behind a "More" wedge.
- Remembered axis lock, colour mode and transform-group axis lock per knob, for the session.

**Out:**
- Knobs on other pages (user: the current page, groups nest).
- Ordering by recent use.
- Right-click to open the pie: right-click still leaves the mode.
- Knobs Edit Mode cannot drive.
- Saving remembered locks in the project.

**Edge cases:**
- Which page: with the mode on, the target knob's page. Otherwise the current page of the settings panel under the pointer, else of the topmost node panel. With no eligible knob there, holding does nothing.
- Wedge positions depend only on the page's knobs, so a flick is repeatable. Hidden and disabled knobs are left out.
- A group with one eligible knob shows that knob directly. A closed group's knobs still count; picking one opens the group, as stepping does now.
- `skewX` and `skewY` that edit together are one "Skew" wedge.
- Releasing in the centre, or pressing Esc, closes the pie and leaves the mode as it was. In a nested ring, moving back to the centre returns to the parent ring.
- Losing focus, a modal dialog or the panel closing closes the pie without picking.
- Key auto-repeat never counts as a tap or a release, and holding never toggles the mode repeatedly.
- A shortcut rebound to a two-step sequence has no hold; it toggles as now.
- Holding during a stroke ends the stroke first, as stepping does.
- The pie stays on screen near an edge; the flick is measured from the pie's centre.
- A remembered lock beyond the knob's dimension count is ignored.

## Phase 1037.1: Tap and hold

- [x] M1037.P1.T1 — Tell a tap from a hold on the Edit Mode shortcut
  - files: new `Gui/EditModeHoldTracker.{h,cpp}`, `Gui/Gui.cpp` (~710), `Gui/Gui50.cpp` (~1000), `Gui/EditModeController.{h,cpp}` (`handleShortcutOverride`, `handleKeyRelease`), `Gui/CMakeLists.txt`, new `Tests/EditModeHoldTracker_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: turn off the action's auto-repeat. On `triggered`, the tracker watches the application's events. Releasing the key or any of its modifiers before 250 ms emits `tapped`, which runs today's toggle. Reaching 250 ms, or moving the pointer further than twice the drag distance while held, emits `held(origin)`; the later release emits `released`. Ignore events with `isAutoRepeat()`. Focus loss or a modal dialog emits `cancelled`. While the mode is on, its own filter must hand these key events to the tracker first.
  - verify: gtests with synthetic key events and a settable delay: tap, hold by time, hold by movement, release of either key, auto-repeat release pairs, focus loss, and a two-step sequence that taps at once.
  - size: M

## Phase 1037.2: The pie

- [x] M1037.P2.T1 — Entries and layout
  - files: new `Gui/EditModePieModel.{h,cpp}`, `Gui/CMakeLists.txt`, new `Tests/EditModePieModel_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: `buildEditModePie(panel, page)` returns a tree of entries (label, kind, weak knob, children) from `orderedEditModeKnobs` and each knob's parent groups, with the single-knob group, skew pair and "More" rules from Scope. Pure layout functions map an entry count to wedge angles (the first at 12 o'clock, then clockwise), a position to a wedge or the centre, and place the pie on screen. Labels are the knobs' labels.
  - verify: gtests on a Transform, a Grade, a ColorCorrect (groups nest) and a node with 20 user knobs ("More"), plus wedge hits at boundaries and inside the centre.
  - size: M
- [x] M1037.P2.T2 — Pie window and picking
  - files: new `Gui/EditModePieMenu.{h,cpp}`, `Gui/EditModeController.{h,cpp}`, `Gui/Gui50.cpp`, `Gui/CMakeLists.txt`, new `Tests/EditModePieMenu_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: a frameless window made with `colorTrackballFollowCursorWindowFlags()`, drawn in the hint block's colours, with a compact kind glyph and the label per wedge, a swatch for colour knobs, an arrow on wedges with children, and the current target's wedge marked. `held` opens it; the pointer's direction from the centre lights a wedge. Crossing the outer edge of a wedge with children replaces the ring with the child ring, centred on the pointer. `released` over a knob engages it, or moves an engaged mode to it, through `makeEditModeTarget`; a mouse click on a wedge picks it too. Hide the mode's pointer block and crosshair while the pie is open. Expose the entries and the lit one as properties for scripts.
  - verify: gtests: hold, move and release engages the right knob from off and from on; centre release and Esc change nothing; entering a group ring and picking inside it; closing the panel closes the pie.
  - size: L

## Phase 1037.3: Remembered locks

- [x] M1037.P3.T1 — Restore the last axis lock or colour mode per knob
  - files: `Gui/EditModeController.{h,cpp}` (`setTarget`, `engage`, `setMode`), `Gui/ValueKnobEditModeTarget.{h,cpp}`, `Gui/TransformGroupEditModeTarget.{h,cpp}`, `Gui/EditModeTarget.h`, `Tests/EditModeController_Test.cpp`
  - approach: targets get `getEditState`/`setEditState`, a small value holding the lock or the colour mode. The controller keeps a map from the knob's weak pointer to that state, written whenever a key changes it and read in `setTarget`; expired entries are dropped on write. In a transform group, the axis lock is kept per member. A knob not visited yet behaves as today: a colour starts in C on a fresh engage and keeps the current mode when moved onto, and a value knob starts with all axes.
  - verify: gtests: lock Blur `size` to y, move away and back, and leave and engage again: still y; Grade `gain` in S and `gamma` in V each come back in their own mode; an unvisited knob behaves as before; a closed and reopened panel still remembers.
  - size: M

## Phase 1037.4: GUI check

- [x] M1037.P4.T1 — GUI script and Edit Mode steps for the UAT
  - files: new `Tests/gui/m1037_edit_mode_pie.py`
  - approach: real key events with the pointer moved by `QCursor.setPos`. Tap toggles; hold and flick on a Transform, a Grade and a ColorCorrect (through a group ring), with the mode off and on; cancel in the centre; a pie near each screen corner at 1920x1080; a remembered lock after picking the knob again. Screenshot the pie on each node and one nested ring.
  - verify: zero FAIL; the screenshots are kept for the Feature's UAT.
  - size: M

**Verification gate:** remote fast gate with `--gui` for `m1037_edit_mode_pie` and the edit mode scripts from M1034 - Edit Mode Rename, both ctest legs green.

## Decisions

- 2026-12-23 — **Hold the Edit Mode shortcut for the pie, tap to toggle (user).** The toggle therefore acts on release.
- 2026-12-23 — **The pie offers the current page, with groups nested (user),** over whole-node and recent-first orderings, so positions stay put.
- 2026-12-23 — **Remember the axis lock or colour mode per knob (user).** Typing a value, reset and key shortcuts, and snapping were offered and not picked.
- 2026-12-23 — A child ring recentres on the pointer instead of fanning out round the first one (planner): each level is then the same flick, and deep groups do not grow the pie.

- 2026-12-25 — P1/P2 implementation calls (431e3ebce4): a top ring holding only one group shows that group's entries directly; releasing the shortcut on a group wedge opens its ring and keeps the pie up until a click; right-click cancels the pie (and with the mode off eats that click's menu). Panel close is covered by code (closeChanged) but only panel deletion is tested.
- 2026-12-25 — P3/P4 calls (a1eaf9388e): remembered state is keyed by the engine knob, so it survives a panel close; Skew X/Y share one remembered lock; ColorWarp pin parts share one colour mode per knob; added a `ringCentre` property on the pie for scripts.
- 2026-12-25 — **Pie look (user):** the filled wedges are too intense. Redesign to a subtle look centred on the knob label: no solid wedge fills, the label is the strongest element, the highlight on the wedge under the pointer stays quiet. Screenshots go back for OK.
- 2026-12-26 — **Pie look, round 2 (user):** the restyled ring is still too busy. Use a hotbox-style menu instead: no ring, no glyphs, just each entry's label in a flat target box in a stacked grid: a centre title box at the pointer, brick-offset rows of equal boxes above and below, one box on each side; the box under the pointer is picked and highlighted (user reference screenshot, 2026-12-26). Build it generically: a reusable hotbox menu widget (entries with label, optional swatch, children, opaque payload) that the Edit Mode pie is one client of, since other features will reuse it.
- 2026-12-26 — Hotbox grid screenshots approved (user), at 0d4872d04e.
