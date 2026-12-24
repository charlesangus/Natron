# M1034 - Edit Mode Rename

Global mode (Ctrl+E, click-drag anywhere edits the targeted knob: M119 - Trackball Panel Layout, M173 - Global Mode For Value Knobs, M400 - Pointer Direction Badges) becomes **Edit Mode** in the UI and in the code. The properties panel's mode for adding and arranging user knobs (`KnobEditMode`, the header pencil, the "Edit parameters" menu item) becomes **Knob Edit Mode** in the UI, so the two never share a name. No behaviour changes. This runs first in F65 - Edit Mode so the other members are written against the new names.

Code facts (`origin/main` 15c739c11a, 2026-12-23): about 60 files match `GlobalMode|globalMode|global mode|GLOBAL_TRACKBALL`. There is no backward compatibility in this fork, so ids and setting names change outright.

## Scope

**In:**
- User-facing strings, the shortcut id and description, the feedback preference, undo labels, node docs and GUI test text.
- Code identifiers and file names of the feature, by the table in T2.
- "Knob Edit Mode" wherever the UI names the panel's mode.

**Out:**
- The `KnobEditMode` class and its files: the class name already matches the new UI name.
- `ColorTrackballHud`, `ColorTrackballReveal`, `ColorTrackballTarget` and the "Color Trackball Wheel Width" preference: these name the trackball widget, not the mode.
- Any behaviour, layout or key change (the other members of F65 - Edit Mode).

**Edge cases:**
- `EditMode*` must not collide with `KnobEditMode*`: `ValueKnobGlobalModeTarget` becomes `ValueKnobEditModeTarget`, and nothing may be named `KnobEditModeTarget`.
- Roto's "Ripple Edit Mode" is unrelated and stays.
- Dynamic properties and object names read by scripts and by the stylesheet (`colorGlobalModeHighlighted` in `Gui/Resources/Stylesheets/mainstyle.qss`, `ColorGlobalModeButton`) change in the same commit as their readers.

## Phase 1034.1: User-facing names

- [x] M1034.P1.T1 — Rename the mode to Edit Mode in every user-facing string (2dbd1e8375, m1034-edit-mode-rename)
  - files: `Gui/ActionShortcuts.h` (~225), `Gui/GuiApplicationManager10.cpp` (~933), `Engine/Settings.{h,cpp}` (~763-796), `Gui/KnobGuiColor.cpp` (button tooltip ~1173), `Gui/ColorTrackballGlobalMode.cpp` (`strokeLabel`, "Global %1"), `Engine/Nodes/Color/ColorWarp/{ColorWarp.h,ColorWarp.cpp,docs/ColorWarp.md}`, the Python tests that read these names
  - approach: shortcut id `colorTrackball` becomes `editMode`, with the description "Edit Mode on the Selected, Hovered or Last-Touched Knob". The preference becomes script name `editModeFeedback`, label "Edit Mode Feedback", with its tooltip reworded to "Edit Mode". Undo labels read "Edit Mode C" and so on. ColorWarp's help and docs say "Edit Mode". Grep all of `Gui`, `Engine`, `Documentation` and `Tests/gui` case-insensitively for "global mode" and "global trackball".
  - verify: `git grep -niE "global (trackball )?mode" -- Engine Gui Documentation Tests/gui` returns nothing user-facing; `syntax-check.py` is clean on the touched files.
  - size: M
- [x] M1034.P1.T2 — Call the panel's mode Knob Edit Mode in the UI (faafea3078, m1034-edit-mode-rename)
  - files: `Gui/DockablePanel.cpp` (pencil tooltip ~332, menu items ~1951, ~1962), `Gui/NodeSettingsPanel.cpp` (~193), `Gui/KnobEditMode.cpp` (~1753), `Gui/KnobWidgetDnD.cpp` (~294-296), `Tests/gui/m373_edit_mode.py` (`EDIT_ITEM`), `Tests/gui/m70_rfv.py` (`MANAGE_ITEM`), `Tests/gui/knob_edit_common.py`
  - approach: the checkable "Edit parameters" menu item becomes "Knob Edit Mode", the pencil's tooltip starts with "Knob Edit Mode: ", and the drag hints say "a panel in Knob Edit Mode". Update the scripts that look the item up by text. Leave the class and its API alone.
  - verify: `git grep -n "Edit parameters" -- Gui Tests/gui` returns nothing; `m373_edit_mode.py` and `m70_rfv.py` pass in the gate.
  - size: M

## Phase 1034.2: Code names

- [x] M1034.P2.T1 — Rename the feature's identifiers and files (8f0a0196bb, m1034-edit-mode-rename)
  - files: `Engine/GlobalModeKind.{h,cpp}`, `Engine/GlobalModeStroke.{h,cpp}`, `Engine/ColorWheelMath.{h,cpp}`, `Engine/KnobTypes.h` (comment), `Gui/ColorTrackballGlobalMode.{h,cpp}`, `Gui/GlobalModeTarget.h`, `Gui/ColorGlobalModeHook.h`, `Gui/ValueKnobGlobalModeTarget.{h,cpp}`, `Gui/TransformGroupGlobalModeTarget.{h,cpp}`, every user of them, `Global/Enums.h` (`NATRON_PIXMAP_COLOR_GLOBAL_TRACKBALL`), `mainstyle.qss`, `Tests/*GlobalMode*`, the source lists in `Engine/CMakeLists.txt`, `Gui/CMakeLists.txt` and `Tests/CMakeLists.txt`
  - approach: a scripted `git mv` plus replace, in this order: `ColorTrackballGlobalMode` → `EditModeController`; then `GlobalMode` → `EditMode`, `globalMode` → `editMode`, `GLOBALMODE` → `EDITMODE`, `GLOBAL_TRACKBALL` → `EDIT_MODE`. So `ColorGlobalModeTarget` → `ColorEditModeTarget`, `eGlobalModeKindSize` → `eEditModeKindSize`, `GlobalModeKind.h` → `EditModeKind.h`. Reword comments that say "global mode". Rename the GUI scripts `m173_value_global_mode.py` and `m399_tab_after_global_mode.py` and any gate lists naming them. Run the format hook afterwards, since include order changes. Never use a bare `s/Global/Edit/`.
  - verify: `git grep -nE "GlobalMode|globalMode|GLOBAL_TRACKBALL"` returns nothing; `syntax-check.py` is clean on every touched translation unit; the diff is renames and replaced names only.
  - size: M

**Verification gate:** remote fast gate with the full ctest and the scripts `m119_trackball_layout`, `m173_*` (renamed), `m399_*` (renamed), `m400_pointer_badges`, `m373_*` and `m70_rfv`; the renamed edit mode gtests are green.

## Decisions

- 2026-12-23 — **Global mode is renamed Edit Mode, and the panel's mode Knob Edit Mode (user):** the user preferred these to "Adjust Mode", "Drag Mode", "Scrub Mode" and "Dial Mode".
- 2026-12-23 — Code identifiers follow the UI name (planner): a feature called Edit Mode built from `GlobalMode*` classes would mislead later work, and the fork has no compatibility to keep.
- 2026-12-24 — The undo label "Edit parameters of <node>" (Engine/PythonUndoCommands.cpp, checked by Tests/UserKnobEdit_Test.cpp) stays (PM): it names the action of editing parameters, not the panel's mode, so P1.T2's verify grep is read as covering the menu item only.
