# M1129 - Edit Mode UAT Round 1 Fixes

**Goal:** Address the user's first UAT pass on F65 - Edit Mode (2026-12-27) on the Feature branch, so the Feature can go back to UAT.

**Feature:** F65 - Edit Mode. Work lands on `feature/f65-edit-mode` via the `f65-ship` worktree (`.worktrees/f65ship`).

## Phase 1129.1: Knob targeting

- [x] M1129.P1.T1 — Breakable knobs follow their broken state
  - files: Gui/EditMode*.cpp, Gui/KnobGui*.cpp as needed
  - approach: a knob with a fold/break toggle (e.g. Transform scale) is one target ("Scale", uniform) while folded and separate per-dimension targets ("Scale X", "Scale Y") once broken; re-evaluate on toggle.
  - verify: gtest for folded vs broken scale targets; pie and stepping lists change with the state.
  - size: L
- [x] M1129.P1.T2 — Colour knob value uses a scale
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: the V (value) mode on a colour knob shows the ruler/scale, not a disc.
  - verify: gtest/GUI check on a ColorCorrect gain or Grade knob in value mode.
  - size: M
- [x] M1129.P1.T3 — Fix knob detection for scalar double knobs
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: e.g. Transform's shutter custom offset steps by integers and shows the 2D transform disc; it must be a 1D double scale with fractional steps. Audit the classifier for similar misdetections.
  - verify: gtest on Transform shutteroffset target type and step.
  - size: M
- [x] M1129.P1.T4 — Opening a node panel clears the knob selection
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: opening a new panel clears any label/knob selection so Edit Mode targets the newly opened node.
  - verify: GUI script: select knob on node A, open node B panel, Ctrl+E targets B.
  - size: M
- [x] M1129.P1.T5 — Clicking a selected knob label again deselects it
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: a click on the already-selected label clears the selection and its highlight; a click on another label moves the selection as now.
  - verify: GUI/gtest click twice clears highlight.
  - size: M

## Phase 1129.2: Interaction

- [x] M1129.P2.T1 — Ctrl+E brings the pie up on hold
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: tap Ctrl+E behaves as now; the existing EditModeHoldTracker (M1037 - Edit Mode Pie Menu, 250 ms) shortens to a just-noticeable delay (~50–100 ms) after which the pie shows; drag to an item and release selects it; release over the centre picks the default knob.
  - verify: gtest of the press/hold/release state machine with a fake clock; GUI script for tap vs hold.
  - size: L
- [x] M1129.P2.T2 — Nested pie groups need a centre click to go back
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: after entering a group (e.g. ColorCorrect Midtones), moving back over the centre must not return to the top level; only a click in the centre does.
  - verify: gtest on the pie model: hover centre stays in group; click centre goes up.
  - size: M
- [x] M1129.P2.T3 — Alt locks 2D drags to one axis, gesturally
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: on Alt press during a 2D drag, keep the axis with the larger accumulated motion so far; zero the other component immediately; only that axis moves while Alt is held.
  - verify: gtest on the drag mapping.
  - size: M
- [x] M1129.P2.T4 — Expert hint level still names the mode
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: in crosshair-only display, Expert still shows the mode letters (e.g. CSTV for colour) along with the knob name.
  - verify: gtest on hint text per level.
  - size: M
- [x] M1129.P2.T5 — Colour C-mode disc is smooth near the centre
  - files: Gui/EditMode*.{h,cpp}, Gui/EditModePieMenu.{h,cpp}, Tests/EditMode*_Test.cpp, Tests/gui/ as needed
  - approach: on an Offset node in C mode, near the disc centre (worse at low gears, Ctrl or Ctrl+Shift) one or two channels jump to huge negative values. Make the mapping continuous and bounded near zero radius.
  - verify: gtest sweeping small radii at each gear: no channel delta exceeds the gear's per-pixel step.
  - size: M

**Verification gate:** one combined remote gate on f65-ship: Edit Mode gtests (EditMode*, KnobLabel*, PieMenu*) plus GUI scripts m373_edit_mode, m1035*, m1036*, m1037*, m399_tab_after_edit_mode and any new scripts; then F65 PR CI.

## Decisions

- 2026-12-27 (user) — UAT round 1 feedback; all items fixed on the Feature branch before UAT round 2. The stills thumbnail job load is out of scope: follow-up M1130 - Stills Thumbnail Job Load And Lifetime.
- 2026-12-27 — Phase 1129.1 implemented in c34f9612d6 on m1129-targeting (uncompiled; gated with Phase 1129.2).
- 2026-12-27 — Phase 1129.2 in 8610e06429 + follow-up on m1129-interaction; combined on m1129-int (0696c8b217) for gate g1.
- 2026-12-27 — A centre release of the hold pie always engages Edit Mode on the default knob (never exits); a plain tap still toggles. Add's value knob is classed Offset (plugin override, not a general all-zero rule: Constant's colour stays Colour). Offset C mode moves linearly per pixel; Gain/Colour keep the projective map (raise at UAT round 2 if they jump near zero luma).
- 2026-12-28 — UAT round 2 (user): on a broken knob, A ("edit both") relinks it — unbreaks the control — then edits all axes together. No further UAT; verify mechanically and merge.
