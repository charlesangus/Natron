# M872 - User Knob Sliders And Folding

A Float knob added through the user knob editor has no slider, and a 3-dimension one has no fold button (user, 2026-12-09). The cause: the editor creates Int and Float knobs with no display range, so the display range stays at the type's lowest/max, and `KnobGuiValue` hides the slider when the span is not finite (`shouldSliderBeVisible`, `Gui/KnobGui.h:385-389`). The fold button is created only when the slider is visible (`hasDimensionSwitch = (nDims > 1) && hasSlider && sliderVisible`, `Gui/KnobGuiValue.cpp:599`). New user Float knobs get a 0–1 display range and Int knobs 0–100, and the fold button shows on every multi-dimension value knob, with or without a slider (user, 2026-12-09).

## Scope

**In:**
- A default display range for user Int (0–100) and Float (0–1) knobs, set at creation and when a knob changes type to Int or Float without a range.
- The fold button on every multi-dimension `KnobGuiValue` knob, built-in knobs included.

**Out:**
- A default value range (min/max): only the display range changes; values stay unbounded.
- Colour knobs, which have their own GUI class.
- Knobs with more than 3 dimensions and rectangle parameters, which already disable the slider on purpose; they keep their current controls.

**Edge cases:**
- A knob whose display range was set explicitly (by a plugin, a script or the Display Min/Max fields) keeps it.
- Folding a knob with no slider shows one spin box that sets every dimension, the same as folding a sliderless knob would; unfolding shows all spin boxes.
- A saved project with user knobs that have no display range: no backward compatibility, but loading it must still work; it just shows no slider.

## Phase 872.1: Default display range

- [x] M872.P1.T1 — Give new user Int and Float knobs a default display range
  - files: `Engine/UserKnobEdit.cpp`/`.h` (`createUserKnob` ~1382, `serializationFromSpec` ~389, `changeUserKnobType` ~1543), `Gui/KnobEditMode.cpp` (`KnobEditMode::addKnob` ~1305-1360, the spec ~1317-1334), `Gui/KnobEditPalette.cpp` (`knobEditTypeEntries` ~70-90), `Engine/KnobSerializationConvert.cpp` (`applyUserKnobRange<double>` ~469-496), `Tests/UserKnobEdit_Test.cpp`
  - approach: add an Engine helper returning the default `Serialization::KnobValueRangeSerialization` display range for a user knob type (Int 0–100, Double 0–1, none for other types), with the value min/max left unbounded. `KnobEditMode::addKnob` puts it in `spec.extra` for Int and Float entries, per dimension. `changeUserKnobType` applies it when the new type is Int or Double and the old knob had no finite display range; an explicit range carries over as today.
  - verify: new cases in `Tests/UserKnobEdit_Test.cpp` create a Float with 3 dimensions and an Int through the same spec `addKnob` builds and check every dimension's display min/max (0/1, 0/100) and that the value min/max stay unbounded; change a String knob to Float and check the default applies; change a Float with display 2–5 to Int and check 2–5 stays; a save/load round trip keeps the range.
  - size: M

## Phase 872.2: Fold button without a slider

- [x] M872.P2.T1 — Show the fold button on every multi-dimension value knob
  - files: `Gui/KnobGuiValue.cpp` (`hasSlider` ~564, slider range ~566-598, `hasDimensionSwitch` ~599, the button ~754-784, fold state restore ~621, `getAllDimensionsVisible` ~1379, `expandAllDimensions` ~1535, `foldAllDimensions` ~1568), `Gui/KnobGuiValue.h`
  - approach: make `hasDimensionSwitch` depend on `nDims > 1` and not on the slider, keeping the existing exclusions (rectangle parameters, the knobs whose slider is disabled because they have 4 or more dimensions). Check `foldAllDimensions` and `expandAllDimensions` with no slider: they must hide or show the extra spin boxes without touching a slider that does not exist, and the folded spin box must set every dimension. Keep the fold state persistence (`hasDimensionsFoldState`).
  - verify: a GUI test in the style of the existing knob GUI tests (find one with `git grep -l KnobGuiValue Tests/`; else an Xvfb script under `Tests/gui/` using `knob_edit_common.py`) checks that a 3D user Float with a slider and a 2D double with no display range both show the fold button, that folding the sliderless one and typing 4 sets both dimensions to 4, and that unfolding shows both spin boxes; screenshots of a Transform node's panel and of a 3D user Float knob, folded and unfolded, are shared with the user (`SendUserFile`, one file each).
  - size: M

## Phase 872.3: Fold-down rows (user, 2026-12-27)

- [x] M872.P3.T1 — A colour-style fold-down control on multi-dimension value knobs
  - files: `Gui/KnobGuiValue.cpp`/`.h`, `Gui/KnobGuiColor.cpp`/`.h` (the existing fold-down/expand control to reuse), `Tests/gui/m872_user_knob_fold.py`
  - approach: give 2–3 dimension value knobs the same fold-down control colour knobs have, so they cycle three layouts: folded (one field + slider, sets every dimension), unfolded (one field per dimension on one row), and folded down (one row per dimension, each with its own field and slider). Reuse the colour knob's control and code path rather than a parallel implementation; persist the chosen layout the way the fold state is persisted. Knobs with no usable slider range keep the existing two layouts (folded down only makes sense with sliders) unless the colour path already handles that.
  - verify: the GUI script switches a 3D user Float through all three layouts and checks: folded = 1 field + 1 slider; unfolded = 3 fields; folded down = 3 rows each with a field and slider, and dragging/typing in row y changes only y; screenshots of all three layouts sent to the user.
  - size: L

**Verification gate:** `UserKnobEdit*` and the knob GUI tests green on release and debug; the screenshots approved by the user; PR CI green.

## Decisions

- 2026-12-27: the fold button shows on every 2–3 dimension value knob, including those whose slider is disabled on purpose (OFX XY positions such as Transform translate/center, shared-line knobs, no-slider user knobs), per the user's "every multi-dimension value knob". Matrix knobs, rectangles and sliderless grid layouts are excluded. Code 07334d94c7 on milestone/m872-user-knob-sliders-and-folding.
- 2026-12-27 (user): approved direction; add the colour-knob style fold-down so value knobs offer folded-with-slider, three values, or three values each with a slider (P3.T1).
- 2026-12-28: Codex review round 1 on PR #872 (3 major, 2 minor, 2 nit) all fixed in 9649c256f4: Int→Double keeps bounds unlimited; the rows layout survives three-way merges; sliderless 4+ dimension knobs get no fold button; hide/show respects the layout.
- 2026-12-28: merged into F51 as cb64b16212 (PR #872), PR CI 52321209648 green; layout screenshots approved by the user.
- 2026-12-29 (user, F51 UAT): every multi-dimension float knob gets the same fold-down to one slider per value; colour knobs use the same fold-down button beside the break button; the break button is flush right everywhere. Rangeless knobs get default display ranges: 2D pixel positions spatial (± project width); 3D positions/pivots ±10; scale 0–4; size px 0–project width, scene 0–10; rotation ±180; UV offset ±1, UV scale 0–4; 3D direction/force vectors ±10; min/max pairs = matching single knob range else 0–10; generic (USD schema, OFX) by value role, else 0–1. Fixed on the F51 branch.
- 2026-12-29 (user, F51 screenshots): colour knobs: break button must align with other knobs; the colour adjust-panel button restyled to match the rows chevron (double chevron, it opens more); colour swatch restyled to match. Transform translate: ±project size, not ±10000. Transform Center: Reset Center flush right, Center's chevron/break sit right against it.
- 2026-12-29 (user): knob-row screenshots approved; check a 4-channel colour knob matches the 3-channel one before merge.
