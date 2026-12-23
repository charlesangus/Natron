# M1001 - GUI Script Preset Naming

Seven GUI scripts name another application in a constant for the 3D viewer's navigation preset, and so do the preset's enumerators, labels and comments. This milestone renames them after what preset 0 is in Natron's own terms (the default preset: Ctrl+Left drag tumbles, Alt+Left or Middle drag pans), then removes the remaining mentions of Nuke, Houdini and Higx from first-party identifiers, comments, docs and tooltips, keeping the ones that are real identifiers of other software. From natron-executor-5's review of M576 - Point Instance Extract And Prune (PR #752); the entry asks to grep the rest of the tree for the same.

## Scope

**In:**
- The constant in `Tests/gui/`: `scene_prune_isolate.py:38`, `scene_transform_policies.py:45`, `scene_transform_widgets.py:41`, `scene_viewer_display.py:35`, `scene_viewer_guides.py:37`, `scene_volume_viewer.py:53`, `scene_viewer_select.py:36` (`NUKE_PRESET = 0`), `scene_viewer_views.py:47` (`NUKE = 0`), and the docstrings and comments of those scripts and of `scene_viewer_navigation.py` (lines 4, 8, 29, 66, 69), `scene_viewer_views.py:14`, `scene_viewer_select.py:4, 15`, `scene_transform_widgets.py:5`, `m132_lens_distortion.py:40, 333`.
- The viewer navigation presets: `Settings::eViewer3DNavigationNuke` and `eViewer3DNavigationHoudini` (`Engine/Settings.h:89-92`), the choice ids and labels (`Engine/Settings.cpp:1421-1424`), the local enum and cases in `Gui/ActionShortcuts.cpp` (736-803), the comments there (650, 668), `Gui/GuiApplicationManager10.cpp` (858, 888, 1025), `Tests/ActionShortcuts_Test.cpp` (111-325). Names follow the gesture, as the preset's tooltip describes it.
- Comments and docs in first-party files that name these applications: `Engine/GeoDetail.h:78`, `Engine/Nodes/Geometry/GeoScatter.{h,cpp}`, `Engine/Nodes/Color/{ColorMathNode,Grade}.cpp`, `Engine/Nodes/Deep/DeepReformat.h`, `Engine/Nodes/Filter/BokehKnobs.h`, `Engine/Nodes/README.md:39`, the node docs under `Engine/Nodes/Time/docs/`, `Filter/docs/{Defocus,ZDefocus,VectorBlur}.md`, `Gui/ViewerGL.cpp`, `Gui/InfoViewerWidget.cpp`, `Gui/ScaleSliderQWidget.cpp`, `Gui/GuiDefines.h`, `Tests/gui/m132_lens_distortion.py`, `Tests/LayerRegistry_Test.cpp:413`, `Tests/Gpu/MergeOpsGolden.h:9`.
- A source check, `tools/ci/check-private-names.py`, that fails on the three words in tracked first-party files outside an allowlist file, run by the plan's gate.

**Out:**
- Interchange identifiers that must keep the other application's name to work: the OpenFX host identification (`Engine/OfxHost.cpp`, `Engine/Settings.cpp:275-276` known host list, `HostSupport/CMakeLists.txt` and `pch.h` include of the `nuke/` OFX extension headers, the `Engine/Ofx*.cpp` comments that name the extension). They go on the allowlist with a one-line reason.
- Vendored code and its notices: `Gui/Resources/TabTabTab/` (`tabtabtab_nuke_core.py`, `UPSTREAM`, patches, tests) and `docs/decisions/*.md`.
- The lens model named after an external file or algorithm (`LensModels::NukeParams`, `makeNuke`, `kLensDistortionModelNuke "nuke"`, the model tests and bench cases). Renaming a model id is a project-format and API choice, not a naming cleanup: list it for the user as a separate question in the PR.
- `README.md:7` and `Gui/Resources/Metainfo/fr.natron.Natron.appdata.xml:12` (product description, comparison with other compositors): left unless the user says otherwise.
- The tests that deliberately name the words to forbid them: `Tests/Native/KnobLabels_Test.cpp`, `Tests/Scene/USDRenderSettings_Test.cpp:551`, `Tests/gui/node_style_prefs.py:29` and the manifest checkers `tools/shaders/{generate_moonray_manifest,check_manifest}.py`.
- The `See also:` links in node tooltips (`Engine/Nodes/{Color,Generator,Transform}/*.h`) that point at third-party pages whose address contains `nuke` (about eight `opticalenquiry.com` links) and `Engine/Nodes/Filter/Blur.h:112-113`: the address is a citation, but the tooltip text is user-facing. Planner default: keep and flag them to the user; remove only if the user says so.

**Edge cases:**
- Settings saved with the old choice ids: no migration (no backward compatibility); a stored id that no longer exists falls back to the default.
- The preset's visible labels: renamed together with the enumerators (default `Ctrl Drag`, `Alt Drag`, `Middle Drag`, `Space Drag` for presets 0-3). Planner default, not confirmed by the user: say so in the PR so the user can pick other labels.
- Maya and Blender stay named in code only where the label is renamed too; they are not on the private list, but one scheme per list reads better.

**Assumptions:**
- The seven scripts and the line numbers above were read on main (93424c738d); `scene_volume_viewer.py`, `scene_viewer_select.py` and `scene_viewer_views.py` use the constant at lines 138, 55 and 68.
- The grep behind the lists above covered the tree outside `libs/`, `.local` and `.plan`; an audit pass in T1 repeats it before any edit.

## Phase 1001.1: Audit

- [ ] M1001.P1.T1 — List every mention and classify it
  - files: new `tools/ci/check-private-names.py`, new `tools/ci/private-names-allowlist.txt`
  - approach: A script that runs `git grep -n -i -E '\b(nuke|houdini|higx)\b'` over tracked files, skips the vendored and `libs/` paths, and fails on any hit not covered by an allowlist entry (`path` plus an optional substring, each with a reason). First write the allowlist from the Out lists above and run it: the failures it prints are the work list of the later phases. Do not touch other files in this task.
  - verify: the script exits non-zero on main with the Scope's In list as its output; with a test file `Tests/ci/test_check_private_names.py` it flags a planted hit and passes an allowlisted one (run with `python3 -I`).
  - size: M

## Phase 1001.2: Rename

- [ ] M1001.P2.T1 — Rename the constant and wording in the GUI scripts
  - files: the Tests/gui scripts named in Scope In
  - approach: One name for all of them, `DEFAULT_NAVIGATION_PRESET = 0` (preset 0 is the default of the Viewer 3D Navigation preference, `Engine/Settings.cpp:2225`). Update each use (`navigation.setValue(...)`, the comparison at `scene_viewer_navigation.py:279`) and rewrite docstrings and comments to describe the gesture (for example "Ctrl+left drag tumbles") instead of the application. `scene_viewer_navigation.py`'s preset table uses the labels from P2.T2.
  - verify: `python3 -I -m py_compile` on each script; `rg -n -i 'nuke|houdini'` over `Tests/gui` finds only the allowlisted lines.
  - size: M

- [ ] M1001.P2.T2 — Rename the preset enumerators, labels, ids and shortcuts code
  - files: `Engine/Settings.{h,cpp}` (89-92, 1421-1424, 2225), `Gui/ActionShortcuts.cpp` (650, 668, 736-803), `Gui/GuiApplicationManager10.cpp` (858, 888, 1025), `Tests/ActionShortcuts_Test.cpp` (111-325), `Tests/gui/scene_viewer_navigation.py`
  - approach: Rename `eViewer3DNavigationNuke`/`Maya`/`Blender`/`Houdini` and the local `eNuke…eHoudini` enum after the gesture (`...CtrlDrag`, `...AltDrag`, `...MiddleDrag`, `...SpaceDrag`), change the choice ids and labels to match, keeping each tooltip text. Rewrite the comments to say what the keys do. The choice order and values stay, so preset indices are unchanged.
  - verify: `ActionShortcuts*` tests pass with the new names; `Tests/gui/scene_viewer_navigation.py` passes in the gate; a test (`Settings.ViewerNavigationLabelsNameNoOtherApplication`) reads the choices and checks none contains a word from the private list.
  - size: M

- [ ] M1001.P2.T3 — Reword the comments and docs of the first-party files
  - files: the files in the third and fourth In bullets of Scope
  - approach: Replace "as in Nuke" and similar with the behaviour (for example "negatives pass through ungammaed" alone). In the node docs, "Departures from Nuke's Defocus" becomes "Departures from the usual defocus" or is rewritten as a plain description of the controls. Do not change code. Leave the `See also` links per Scope Out.
  - verify: `python3 -I tools/ci/check-private-names.py` exits zero; the build is unaffected (comments only; a doc resource in `Engine/CMakeLists.txt` changes only contents).
  - size: M

**Verification gate:** remote `tools/ci/remote/build.sh fast --tests --gui Tests/gui/scene_viewer_navigation.py --gui Tests/gui/scene_viewer_select.py`, PR CI green, and `python3 -I tools/ci/check-private-names.py` clean. The diff touches `Engine/Settings*` only, not the node-graph classes, so the GUI bench is not required. Preferences labels change: Xvfb screenshot of the Viewer 3D Navigation preference for the user.
