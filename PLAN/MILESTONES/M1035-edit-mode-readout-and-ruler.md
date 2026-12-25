# M1035 - Edit Mode Readout And Ruler

Three visual changes to Edit Mode (global mode before M1034 - Edit Mode Rename). The hint block by the pointer shows the knob's live value. One-axis knobs (size, scale, plain numbers) get a sliding ruler in place of the round disc, which reads oddly for a linear value. The Ctrl/Shift gearing becomes visible in the graphic itself, on the ruler and on the discs. The looks are mocked up and approved by the user before they are built, as in M173 - Global Mode For Value Knobs.

Code facts (`origin/main` 15c739c11a, names before the rename):
- `ColorTrackballHudState` (`Gui/ColorTrackballHud.h`) carries the title, chips, rate line and gear, and no value. `ColorTrackballHudBlock::{lines,sizeHint,paintEvent}` lay it out twice, for value and colour targets. Targets fill it in `fillHudState` (`ColorTrackballGlobalMode.cpp` ~2045, `ValueKnobGlobalModeTarget.cpp` ~549, `TransformGroupGlobalModeTarget.cpp` ~278, `KnobGuiColorWarpPins.cpp` ~454).
- The block sits by the pointer when no graphic is up and under the graphic when one is, so a value in the block shows in all three feedback styles.
- `ValueModeDiscWidget` draws every numeric kind (`drawValueModeGlyph`) and a puck from `setTravel`. `ColorTrackballReveal::relayout` places a square disc of `diameter()` with pills round it. `ColorModeDiscWidget` and `ColorWheelWidget` are the colour graphics.
- `GlobalModeValueStroke::evaluate`: scale is multiplicative (0.5% per px), size and generic move by the increment per px, and x and y travel add up. Gears are ×0.1 (Ctrl), ×4 (Shift) and ×0.01 (both), applied per move.

## Scope

**In:**
- A value line in the hint block for every target: numeric, transform group, colour and ColorWarp pins. It updates live during a stroke, between strokes, and on undo.
- A sliding ruler for size, scale and generic kinds, in "Crosshair + reveal" and as the compact "Widget cursor" graphic.
- Gear feedback drawn into the ruler, the 2D pads, the rotate dial and the colour graphics.

**Out:**
- Rotate, translate, skew and centre keep their round graphics apart from the gear feedback (user).
- The "Crosshair only" feedback still never shows a graphic. It gets the value line.
- Stroke rates, gears and keys.
- Typing a value, reset and key shortcuts, and snapping: offered and not picked (user).

**Edge cases:**
- Folded knobs show one number. Unfolded ones show each dimension by its name, with the dimensions a lock leaves alone dimmed.
- The value line keeps its width while digits change during a stroke, so the block does not jitter: fixed decimals for the gear, and the width only grows until the stroke ends.
- Int knobs show whole numbers and ruler ticks at whole units only.
- On a multi-dimension knob the ruler follows the locked dimension, or the first writable one when all move.
- Scale's ruler is logarithmic, so the tape still moves one pixel per pixel of travel. A start value of 0 cannot scale: the tape stays put and the readout says 0. Negative values keep their sign.
- A gear change mid-stroke rescales the tape about the needle without the value jumping.
- A warp at the screen edge does not move the tape.

## Phase 1035.1: Mockup

- [x] M1035.P1.T1 — Build a Qt mockup of the readout, the ruler and the gear feedback (build/m1035-mockup, sent 2026-12-24)
  - files: `build/m1035-mockup/` (standalone Qt program and screenshot script; not shipped), with M173's drawing code in `Gui/ValueModeDiscWidget.cpp` as the starting point
  - approach: render under Xvfb in the theme colours. (1) The hint block with a value line, for a 2D folded, a 2D locked, a colour RGBA and an int knob. (2) The ruler: a horizontal tape of ticks and numbers under a fixed needle, value above, a mark at the start value, the block below; for size, scale and generic, idle and mid-stroke, at gears ×1, ×0.1 and ×4, plus the compact widget-cursor size. (3) Gear feedback on the discs in two variants: (a) a grid on the pads and ticks on the dial whose spacing zooms with the gear, (b) a segmented arc round the rim with the active gear lit, which also works for the colour wheel and the S/T/V discs. One PNG per state.
  - verify: the PNGs exist and are sent to the user with SendUserFile, one file each.
  - size: M
- [x] M1035.P1.T2 — Get the user's pick and record it (approved 2026-12-24)
  - files: this file (`## Decisions`)
  - approach: set `Needs: response` with an `# Open questions` item asking which gear variant to use and whether the ruler and value line are right. Iterate on T1 until approved.
  - verify: a dated approval in `## Decisions`.
  - size: S

## Phase 1035.2: Value line

- [x] M1035.P2.T1 — Show the live value in the hint block (f91a0bdfc4, m1035-edit-mode-readout-and-ruler)
  - files: `Gui/ColorTrackballHud.{h,cpp}`, the four `fillHudState` implementations, `Tests/ColorTrackballHud_Test.cpp`, `Tests/ValueKnobEditModeTarget_Test.cpp`, `Tests/TransformGroupEditModeTarget_Test.cpp`
  - approach: add `std::vector<ColorTrackballHudValue>` (name, text, dimmed) to `ColorTrackballHudState` and draw it under the title in both layouts, larger than the hint text. Format in one shared helper from the knob's decimals and the current gear. Numeric targets read the session's current values mid-stroke and the knob between strokes; colour targets use `getLiveValue()`. The controller already refreshes the block on `stateChanged` and `valueChanged`: check that each `moveStroke` reaches `updateHud`. Add the line to `lines()` and expose it as a `trackballHudValue` property for scripts.
  - verify: gtests check the text for a folded and a locked 2D knob, an int, a transform group's skew pair and a colour with alpha, the update after `moveStroke`, and that the block's width does not shrink during a stroke.
  - size: M

- [x] M1035.P2.T2 — Hint Display preference for the hint block (f91a0bdfc4, m1035-edit-mode-readout-and-ruler)
  - files: `Engine/Settings.{h,cpp}` (Edit Mode group), `Gui/ColorTrackballHud.{h,cpp}`, the `fillHudState` implementations, `Tests/ColorTrackballHud_Test.cpp`, `Tests/SettingsColorTrackball_Test.cpp`
  - approach: (user, 2026-12-24) a choice preference `editModeHintDisplay`, label "Edit Mode Hint Display", in the Edit Mode prefs: Basic (default, everything as now), Advanced (the knob name, the mode hint line and the mode chips such as Q/W/E/R/A for transform), Expert (only the knob name, and none of the small helper labels around the rulers and discs such as Scale down / Scale up). The readout box is unaffected. The hint block no longer highlights the active gear in its key line (the graphic shows the gear).
  - verify: gtests lay out the block at each level and check which lines are present; the preference round-trips through save and restore.
  - size: M
- [x] M1035.P2.T3 — Edit Mode no longer twirls the knob open (f91a0bdfc4, m1035-edit-mode-readout-and-ruler)
  - files: `Gui/EditModeController.cpp`, the targets that unfold or expand a knob on entry, the GUI scripts that assert it
  - approach: (user, 2026-12-24) entering Edit Mode must not unfold the knob's dimensions or expand its twirl in the panel; it was disruptive in practice. Remove that behaviour and the tests that expect it; dimension locks keep working on folded knobs.
  - verify: a GUI check that entering and leaving Edit Mode leaves the knob's folded state unchanged; the existing edit-mode GUI scripts pass after updating any assertion of the old unfold.
  - size: M

## Phase 1035.3: Ruler

- [x] M1035.P3.T1 — Ruler tick maths (1902d69b4b, m1035-edit-mode-readout-and-ruler)
  - files: new `Engine/EditModeRuler.{h,cpp}`, `Tests/EditModeRuler_Test.cpp`, the two source lists
  - approach: a pure function from kind, current value, start value, increment, gear, isInt and width in pixels to the visible ticks (position, major or minor, label) and the start mark's position, clamped to the edge with a direction flag when off the tape. Tape scale is the stroke's own rate at that gear, so tape pixels equal pointer pixels: linear for size and generic, logarithmic for scale. Major ticks fall on 1/2/5 × 10^n values at least a label's width apart.
  - verify: gtests cover each gear's tick spacing, int ticks, scale's log spacing and sign, a zero scale value, a huge and a tiny increment, and the clamped start mark.
  - size: M
- [x] M1035.P3.T2 — Ruler widget in the reveal and the widget cursor (1902d69b4b, m1035-edit-mode-readout-and-ruler)
  - files: new `Gui/EditModeRulerWidget.{h,cpp}`, `Gui/ColorTrackballReveal.{h,cpp}`, `Gui/ValueModeDiscWidget.{h,cpp}`, `Gui/ValueKnobEditModeTarget.cpp`, `Gui/TransformGroupEditModeTarget.cpp`, `Tests/ColorTrackballReveal_Test.cpp`
  - approach: draw the approved look from T1's ticks. `ColorTrackballReveal::setValueKind` shows the ruler for size, scale and generic, and the disc otherwise; `relayout` handles a wide, short graphic with only the left and right pills at its ends, and keeps the needle on the press point. The target passes current and start values. Drop the size, scale and generic glyphs that nothing draws any more; keep the ones M1037 - Edit Mode Pie Menu uses as wedge icons. Switching kind in a transform group swaps the graphic in place.
  - verify: gtests check which widget each kind shows, that the needle sits on the press point (also at a screen corner), and the swap from rotate to scale in a group.
  - size: L

- [x] M1035.P3.T3 — Rotate uses the ruler, with a direction preference (1902d69b4b, m1035-edit-mode-readout-and-ruler)
  - files: `Gui/ValueKnobEditModeTarget.cpp`, `Gui/TransformGroupEditModeTarget.cpp`, the ruler widget, `Engine/Settings.{h,cpp}`, the edit-mode stroke code, `Tests/EditModeRuler_Test.cpp`, `Tests/SettingsColorTrackball_Test.cpp`
  - approach: (user, 2026-12-24) rotate shows the sliding ruler instead of the dial. New preference `editModeRotateClockwise`, label "Edit Mode Rotate Clockwise", on by default: moving the pointer up or right turns clockwise, i.e. reduces the rotation value; off restores the current direction. The ruler's tape follows the same direction.
  - verify: gtests for the stroke direction under both settings; the preference round-trips; the GUI script shows the ruler on a rotate knob.
  - size: M

## Phase 1035.4: Gear feedback

- [x] M1035.P4.T1 — Draw the gear into the round graphics (1902d69b4b, m1035-edit-mode-readout-and-ruler)
  - files: `Gui/ValueModeDiscWidget.{h,cpp}`, `Gui/ColorModeDiscWidget.{h,cpp}`, `Gui/ColorTrackballReveal.{h,cpp}`, `Gui/EditModeController.cpp` (`setGear`), `Tests/ColorModeDiscWidget_Test.cpp`, `Tests/ColorTrackballReveal_Test.cpp`
  - approach: build the variant approved in P1.T2. The reveal gets `setGear(double)` from the controller's `setGear` and passes it to whichever graphic is up. Leave the hint block's gear text as it is. The C wheel is drawn by `ColorWheelWidget`, which the panel also uses, so draw its gear feedback in the reveal's overlay and never in the panel's wheel.
  - verify: gtests render each graphic at two gears and check the pixels differ, that the panel's wheel is unaffected, and that a modifier pressed mid-stroke updates the graphic without a pointer move.
  - size: M
- [x] M1035.P4.T2 — GUI script and screenshots (1902d69b4b, m1035-edit-mode-readout-and-ruler)
  - files: new `Tests/gui/m1035_edit_mode_readout.py`
  - approach: real events on a Blur `size`, a Transform (rotate, scale, translate), a Grade `gain` and an int knob. Read `trackballHudValue` before, during and after a stroke and after Ctrl+Z, in all three feedback styles; shoot the ruler and each graphic at ×1, ×0.1 and ×4.
  - verify: zero FAIL; the screenshots match the approved mockup by eye and are kept for the Feature's UAT.
  - size: M

**Verification gate:** remote fast gate with `--gui` for `m1035_edit_mode_readout` and M1034's list of edit mode scripts, both ctest legs green; the mockup approval is recorded.

## Decisions

- 2026-12-25 — Post-review-fix gate-3 screenshots approved (user).
- 2026-12-24 — P3/P4 judgment calls (implementer): the ruler is compact whenever feedback is Widget cursor; the gear arc shows only in the reveal, not on the panel colour wheel; the arc widget covers the disc bottom half only (GUI scripts find the disc as the largest square child); the bottom pill moves below the arc; the rotate default flip changed m173 (rotate now -15) and m400 (pill text).
- 2026-12-24 — P2 judgment calls (implementer): the value line stays at every hint level when no graphic is shown (Crosshair only), else that style would show no value; a folded knob locked to one dimension shows that dimension; collapsed parent groups still open so the knob is visible (only the knob twirl-open was removed).
- 2026-12-24 — **Mockup round 4 approved (user).** The build follows build/m1035-mockup/render.py round 4 (in the m1035 worktree; scratch, kept until the milestone ships) as the visual reference, including Expert hiding the gear captions (segments stay lit).
- 2026-12-24 — **Mockup round 3 feedback (user):** Advanced keeps the mode chips (QWERA for transform); Expert also drops the helper labels around the rulers and discs (Scale down/up etc.); the ruler visibly expands with extra ticks when geared slower and contracts when geared faster; rotate becomes a ruler instead of a dial, with an `editModeRotateClockwise` preference, on by default (up/right turns clockwise = reduces the value) (P3.T3).
- 2026-12-24 — **Mockup round 2 feedback (user):** the gear readout under the disc and ruler gains the ×0.01 (Ctrl+Shift) segment; drop the active-gear highlight from the hint block; add a Hint Display preference with Basic / Advanced (knob name + mode hint) / Expert (knob name only) levels (P2.T2); Edit Mode stops twirling the knob open (P2.T3).
- 2026-12-24 — **Mockup round 1 feedback (user):** gear feedback uses variant B (segmented arc with the active gear lit), adapted as needed for the scale ruler too. The numerical readout goes in its own box between the graphic and the hint block, for the discs and the ruler. Mockup revised before approval.

- 2026-12-23 — **One-axis knobs get a sliding ruler (user):** a tape under a fixed needle, value above, mark at the start value. Rotate keeps a dial; translate, skew and centre keep a 2D pad.
- 2026-12-23 — **Gearing should be more visual on the disc graphics too (user).** The form is chosen from the P1.T1 mockups.
- 2026-12-23 — The tape moves one pixel per pointer pixel (planner): the gear then shows as tick spacing with no extra element.
