# M247 - Project User Knobs And Root

Nuke keeps project settings as ordinary knobs on a root node. Users add their own knobs there
(show, shot, plate offset and so on) and drive expressions from them with `root.<knob>`. Natron
already has the substance of a root: `Project` is a `KnobHolder` and a `NodeCollection`
(`Engine/Project.h`), and its settings are knobs. Two things are missing. Users can't add their
own knobs to it, and there's no `root` name for expressions or scripts. This milestone adds both
and leaves `Project` as it is: it does not become a Node.

Code facts, read at `origin/main` on 2026-10-27. Re-check line numbers before starting.
- **Format.** The `ProjectSerialization` struct (`Serialization/ProjectSerialization.h`) has
  `projectKnobs` but no `userPages` or `pagesOrder`. Its YAML is in
  `Serialization/Yaml/ProjectYaml.cpp`, where `projectKnobs` is emitted at ~225 and read at ~285.
  Nodes already carry `userPages` in YAML (`Serialization/Yaml/NodeYaml.cpp` ~118/212, with
  `emitUserPages`/`readUserPages`).
- **Engine fill and restore.** The project save path is `Engine/ProjectSerializationConvert.cpp`
  (~389). It keeps knobs that are persistent and modified from their default. The node save path
  in the same file (~213–240) collects user pages through `userKnobLayoutToSerialization`.
  Project restore is in `Engine/ProjectPrivate.cpp` (~177–210). It only clones values onto
  project knobs that already exist and never creates one. Node restore is
  `Node::restoreUserKnobs` (`Engine/NodeMain.cpp` ~277), which recurses through
  `restoreUserKnobsRecursive`. It is Node-specific but builds on generic `KnobHolder` primitives:
  `getOrCreateUserPageKnob` (`Engine/Knob.cpp` ~7747), the `create*Knob` family, and
  `getUserPages`.
- **Python.** `class App` (`Engine/PyAppInstance.h` ~257) is a `Group`, not a `UserParamHolder`.
  `UserParamHolder` (`Engine/PyNode.h:102`) wraps any `KnobHolder*`, and its `create*Param`
  methods add knobs to the user page. `checkHolderIsEditable` (`Engine/PyParameter.cpp`) accepts
  non-effect holders. `app.<knob>` attributes are declared once per load by
  `AppInstance::declareCurrentAppVariable_Python` (`Engine/AppInstance.cpp` ~2446). The GUI
  override is in `Gui/GuiAppInstance.cpp`, which caches the declaration string. Nothing
  re-declares them when knobs change. The pattern to copy is `Node::declarePythonFields`
  (`Engine/Node.cpp`).
- **Expressions.** The prelude is `KnobHelperPrivate::declarePythonVariables`
  (`Engine/Knob.cpp` ~2930–2990). It always sets `app = <appID>` and `thisGroup`, and sets
  `thisNode`/`thisParam` only for EffectInstance holders. Dependencies come from a textual
  rewrite of `.get()`/`.getValue()`… calls into `.addAsDependencyOf(fromDim, thisParam, dim)`
  (~2990+). This rewrite never checks the holder type. A project knob's own expression has no
  `thisParam`, so its dependencies can't be tracked today. Renames rewrite expressions at
  ~3485–3508 and ~5625, and only generate the `thisGroup.`/`app.<node>.` forms.
- **GUI (superseded by M373 - In-Panel Knob Editor, which removes the dialogs).** `DockablePanel::onManageUserParametersActionTriggered` (`Gui/DockablePanel.cpp`
  ~1635) returns early unless the holder is an EffectInstance. Most of `ManageUserParamsDialog`
  goes through `panel->getHolder()`. Its title and listener lookup are effect-specific, and
  `AddKnobDialog` has one EffectInstance cast. The project panel is a `DockablePanel` built in
  `Gui/ProjectGui.cpp`, and nothing on it opens the dialog.

## Scope

**In:**
- User pages and knobs on the Project: create, edit, reorder and delete them from the project
  settings panel's in-panel knob editor (M373 - In-Panel Knob Editor) and from Python, and save and load them in
  `.ntpz`.
- `root` as a Python name for the project. It's an alias of `app`, so `root.<knob>`,
  `root.getProjectParam()` and `root.create*Param()` all work. It's defined in the knob
  expression prelude and in the global script namespace (Script Editor, init scripts).
- Expression dependency tracking both ways: a node knob that expresses on a project knob
  updates when that knob changes, and a project knob may carry an expression on other knobs.
- When a project user knob is renamed, expressions that reference it are rewritten.

**Out:**
- Turning `Project` into a real Node or NodeGroup.
- Houdini-style network contexts.
- Inheriting project knobs down through groups. No milestone owns this.
- Backward compatibility. Files from before this milestone simply have no project user pages.

**Edge cases:**
- A user knob name that collides with a built-in project knob, a Python keyword, or an existing
  `App`/`Group` attribute (`getNodes`, `createNode`, …) is rejected at creation, in both the
  dialog and Python. The `app.<name>` attribute would otherwise shadow it or fail to declare.
- File > New, close and project reset remove project user knobs and their `app.<name>`
  attributes.
- A project user knob whose value is still its default still saves its definition.
  `userPages` carries the layout and value regardless of the modified-only filter on
  `projectKnobs`.
- An expression on a project knob that reads another project knob is the "root → root" case. It
  must not make a cycle the dependency code misses.

**Assumptions:**
- The listener mechanism (`KnobHelper::addListener`, `expressionChanged`) re-evaluates a node
  knob when a project knob it depends on changes, and the node's render hash moves. This hasn't
  been run. M247.P2.T2's test proves it, and a failure there becomes a fix inside that task.

## Phase 247.1: Format and engine

- [ ] M247.P1.T1 — Add `userPages` and `pagesOrder` to the project's serialization and YAML
  - files: Serialization/ProjectSerialization.h, Serialization/Yaml/ProjectYaml.cpp, Serialization/Yaml/ProjectYaml.h, Tests/ProjectSerialization_Test.cpp
  - approach: Give `ProjectSerialization` the same `std::list<GroupKnobSerialization> userPages` and `std::list<std::string> pagesOrder` fields `NodeSerialization` has. Emit and read them in ProjectYaml.cpp with `YamlDetail::emitUserPages`/`readUserPages` (`Serialization/Yaml/YamlPrivate.h:206`), and key `pages` for the order as `NodeYaml.cpp:264-272/377-380` does. Omit the keys when they're empty. Update the format comment in ProjectYaml.h.
  - verify: A new pure-serialization test in Tests/ProjectSerialization_Test.cpp builds a `ProjectSerialization` with one user page that holds an int knob and a nested group with a string knob. It writes the YAML, reads it back and compares the structures. The existing ProjectSerialization tests still pass.
  - size: M

- [ ] M247.P1.T2 — Make the user-knob save and restore helpers generic over `KnobHolder`
  - files: Engine/ProjectSerializationConvert.cpp, Engine/NodeMain.cpp, Engine/NodePrivate.h, Engine/Knob.h, Engine/Knob.cpp
  - approach: Move `userKnobLayoutToSerialization` (ProjectSerializationConvert.cpp:65, used at 221-250) and `Node::Implementation::restoreUserKnobsRecursive` (NodeMain.cpp:535-596) plus the page loop in `Node::restoreUserKnobs` (NodeMain.cpp:316-334) into free functions or `KnobHolder` methods that take a `KnobHolder&`. Make the `Node` paths call them. Change no behaviour.
  - verify: Build; Tests/ProjectSerialization_Test.cpp, Tests/UserKnobEdit_Test.cpp and Tests/Serialization/ pass unchanged.
  - size: M

- [ ] M247.P1.T3 — Save and restore project user pages
  - files: Engine/ProjectSerializationConvert.cpp, Engine/ProjectPrivate.cpp, Engine/Project.cpp, Tests/ProjectSerialization_Test.cpp
  - approach: The project already has user knobs: the path-variables page (`kProjectParamRFVPage`) and its group (`Project.cpp:2284-2305`), saved through `projectKnobs`/the RFV list (`ProjectSerializationConvert.cpp:406-414`) and rebuilt by `ProjectPrivate::restoreRFVVariables` (`ProjectPrivate.cpp:312`). On save, fill `userPages`/`pagesOrder` from the project's user pages except the variables page, with the T2 helpers (the knob loop already skips `isUserKnob()` knobs, :395). On restore, in `ProjectPrivate::restoreFromSerializedData` (:125), build the user pages before the clone loop (~180-211), next to `restoreRFVVariables`, then restore values, links and expressions as NodeMain.cpp does. In the reset path (`Project.cpp` ~3712), delete the non-variable user pages beside `clearRFVVariables()`.
  - verify: A new gtest creates a user page on the project holding int, double, string, choice and bool knobs. One knob keeps its default value, and one has an expression on another. It saves a `.ntpz`, resets, loads, and checks that names, labels, values, the expression and the page order survive. After a reset, the project has no user knobs besides the variables page. The variables page and path variables still round-trip unchanged, with no `userPages` entry for them.
  - size: L

## Phase 247.2: Python and expressions

- [ ] M247.P2.T1 — Declare project user knobs as `app.<knob>` and reject clashing names
  - files: Engine/RFV.cpp, Engine/RFV.h, Engine/PyNode.cpp, Engine/UserKnobEdit.cpp, new Tests/ProjectUserParamsPython_Test.cpp, Tests/CMakeLists.txt
  - approach: M70 - RFV Declaration And Storage already made `App` a `UserParamHolder` (`PyAppInstance.h:318-320`) and declares `app.<name>` incrementally through `AppInstance::declareProjectParamsToPython`/`refreshProjectParamsInPython` (`AppInstance.cpp:2772/2826`; the GUI override concatenates it at `GuiAppInstance.cpp:1445`). The gap is `RFV::isDeclaredOnApp` (`RFV.cpp:151`), which declares only built-ins and variables. Widen it so knobs on project user pages count. Call `getApp()->refreshProjectParamsInPython()` after a project-holder create, remove or rename in `UserParamHolder` (PyNode.cpp) and in UserKnobEdit's add/apply/remove. Reject names that hit `RFV::isAppAttributeName` (`RFV.h:91`), a Python keyword or a built-in project knob, with a Python exception in `UserParamHolder::create*` and an error in `validateSpec` (UserKnobEdit.cpp:1312).
  - verify: A new gtest (Tests/ProjectUserParamsPython_Test.cpp, registered in Tests/CMakeLists.txt) runs Python through the app's interpreter: `app.createIntParam('shotNumber','Shot Number')`, then `app.shotNumber.set(12)`, and checks the knob value from C++. It also checks that `removeParam` drops the attribute and that `createIntParam('getNodes', …)` raises.
  - size: M

- [ ] M247.P2.T2 — Define `root` in scripts and expressions, and track project-knob dependencies
  - files: Engine/Knob.cpp, Engine/AppInstance.cpp, Gui/GuiAppInstance.cpp, Tests/ProjectUserParamsPython_Test.cpp
  - approach: Declare `root = app<N>` wherever `app<N>`/`app` is declared globally (`declareCurrentAppVariable_Python`, AppInstance.cpp:2747, and the GUI override at GuiAppInstance.cpp:1427-1445), and add `root = <appID>` in the prelude `KnobHelperPrivate::declarePythonVariables` (Knob.cpp:3191-3320; `app = ` is at 3221). `thisNode`/`thisParam` are set only for effects (3281-3290): when the holder is the Project, set `thisParam = <appID>.<knobName>` so a project knob's own expression registers dependencies through the `addAsDependencyOf` rewrite (~2818, ~3507). Listener propagation and hash movement are proven for path variables by M70 (`Tests/RFVExpression_Test.cpp:354`); if user knobs behave differently, fix it here.
  - verify: Extend the P2.T1 test file. A Blur's size expression `root.frameRange.get()[0]` and another `root.shotNumber.get() * 2` evaluate correctly. Changing either project knob re-evaluates them, and the Blur's render hash changes. A project user knob with expression `root.shotNumber.get() + 1` tracks shotNumber. A project expression cycle (a↔b) is reported as one, like a node cycle.
  - size: M

- [ ] M247.P2.T3 — Rewrite `root.`/`app.` references when a project user knob is renamed
  - files: Engine/UserKnobEdit.cpp, Tests/ProjectUserParamsPython_Test.cpp
  - approach: Rename rewriting lives in `renameUserKnobInExpression` (UserKnobEdit.cpp:1986), called from `applySpecInPlace` (~711, 964, 984). For a non-node holder it does a blind substring replace of the old name (1993-2000), which corrupts unrelated text. When the holder is the Project, use `renameKnobInExpressionCode(expression, old, new, {"root", "app", <appID>})` instead. Dependents still come from the knob's listeners (~711).
  - verify: A test gives a node knob the expression `root.shotNumber.get()`, renames shotNumber to shot, and checks that the expression now reads `root.shot.get()` and still evaluates; an unrelated identifier containing `shotNumber` in the same expression is left untouched.
  - size: M

## Phase 247.3: GUI

- [ ] M247.P3.T1 — Make the user-knob undo scope and edits holder-generic
  - files: Engine/PythonUndoCommands.cpp, Engine/PythonUndoCommands.h, Engine/UserKnobEdit.cpp, Tests/UserKnobEdit_Test.cpp
  - approach: `UserKnobsUndoScope` returns early unless `nodeOfHolder` finds a node (PythonUndoCommands.cpp:1444) and `PythonUserKnobs` takes a `Node&` (:832). Make both work on any `KnobHolder` (the Project included) using the P1.T2 helpers, with the variables page excluded from snapshots. Make `validateSpec`'s messages holder-neutral.
  - verify: A gtest adds a project user knob through `addUserKnob`, and one undo removes it; a node's user-knob undo tests in Tests/UserKnobEdit_Test.cpp still pass.
  - size: M

- [ ] M247.P3.T3 — Enable the in-panel knob editor on the project settings panel
  - files: Gui/DockablePanel.cpp, Gui/KnobEditMode.cpp, Gui/ProjectGui.cpp, new Tests/gui/m247_project_user_params.py
  - approach: `canEditUserKnobs` requires an EffectInstance (DockablePanel.cpp:485-490). Allow edit mode for the Project (pencil and right-click entry; no PyPlug confirm). Keep the path-variables page read-only in edit mode: it keeps its own Edit button (ProjectGui.cpp:152, the Manage dialog).
  - verify: Build. Then pass a new Xvfb GUI test (Tests/gui/m247_project_user_params.py, run through Tests/gui/run-gui-test.sh). It opens Project Settings, enters edit mode, adds an Int "Shot Number" from the palette, checks it shows on a user page, sets it, gives a Blur the expression `root.shotNumber.get()`, checks the Blur follows, and undoes the add with one Ctrl+Z. The variables page offers no edit-mode controls.
  - size: M

- [ ] M247.P3.T2 — Make a path-variable rename one undo step, with a GUI check
  - files: Gui/AddKnobDialog.cpp, Engine/ProjectPathVariableCommands.cpp, Tests/gui/m247_project_user_params.py
  - approach: `RenamePathVariableCommand` (`Engine/ProjectPathVariableCommands.h:116`) is pushed only by the old `AddKnobDialog` (AddKnobDialog.cpp:1970-1977), as a separate undo entry from the knob edit; the in-panel editor never renames a variable (P3.T3 keeps it read-only there). In `AddKnobDialog::onOkClicked`, push the knob edit and the variable rename as one undo entry (a parent command or a merged one), so one Ctrl+Z reverts both.
  - verify: the m247 GUI script also renames a path variable through the variables page's Edit dialog, checks a Read whose path uses it follows, presses Ctrl+Z once and checks both the name and the Read's path are back.
  - size: M

## Phase 247.4: Variables tab holds only RFVs

- [x] M247.P4.T1 — Remove the Project Variables group, divider and page routing
  - files: Engine/Project.h, Engine/Project.cpp, Engine/ProjectPrivate.h, Engine/ProjectPrivate.cpp, Engine/ProjectSerializationConvert.cpp, Engine/KnobTypes.cpp, Engine/Knob.cpp, Engine/UserKnobEdit.cpp, Gui/KnobEditMode.cpp, Gui/ManageUserParamsDialog.cpp, Tests/UserKnobEdit_Test.cpp, Tests/ProjectSerialization_Test.cpp, Tests/Native/NativeReadPathVariable_Test.cpp
  - approach: Delete the Project Variables group and divider (Project.h defines and `getProjectVariablesGroup`, ProjectPrivate members, Project.cpp construction, `variablesPageDestination`, `keepVariablesPageLayout` and its call), every `{rfvGroup, projectVariablesGroup}` loop (RFV group only), the Project Variables branches in KnobTypes.cpp/Knob.cpp, the second group in ProjectPrivate restore, `UserKnobEdit::variablesDestination` and the KnobEditMode routing. The Variables page keeps one "Variables" twirldown (the RFV group), as on Set nodes. The Variables page and the RFV group refuse non-variable types (edit-mode add, drop, paste) with a validateSpec error. `isPathVariable` is `parent == rfvGroup`. The save filter drops a Variables page whose only child is an empty RFV group. Keep the row-placement fix, pinning, the add-on-Variables-tab default, rename rewriting and the mid-path match.
  - verify: UserKnobEdit_Test: an Int on another project user page does not expand as `[name]`, `root.<name>` works, `rfv.<name>` is unset, a Button added to the Variables page is refused; the rename/undo tests pass as TEST_F (the `BothGroups` instantiation goes). ProjectSerialization_Test: an empty Variables page is omitted, a non-empty one saves only the RFV group. NativeReadPathVariable_Test covers the RFV group only.
  - size: M

- [x] M247.P4.T2 — Update the m247 GUI script
  - files: Tests/gui/m247_project_user_params.py
  - approach: Drop the divider and Project Variables checks; check the Variables tab holds only the RFV group, a plain knob added on another project user page works through `root.`, and `[name]` expands mid-path in a Write for Int and Choice RFVs.
  - verify: `build.sh --gui Tests/gui/m247_project_user_params.py`; screenshots sent to the user.
  - size: M

## Phase 247.5: `[name]` through the render context

- [x] M247.P5.T1 — Context-aware path expansion for readers
  - files: Engine/RFV.h, Engine/RFV.cpp, Engine/Nodes/RFV/RFVSwitch.cpp, Engine/Project.h, Engine/Project.cpp, Engine/KnobFile.cpp, Engine/OfxParamInstance.cpp, Engine/Nodes/IO/NativeRead.cpp, Engine/Nodes/Deep/DeepRead.cpp, Engine/Nodes/Scene/USDRead.cpp, Engine/Nodes/Geometry/GeoFile.cpp, Engine/Optics/LensKnobs.cpp, new Tests/Native/NativeReadPathVariableContext_Test.cpp, Tests/CMakeLists.txt
  - approach: Factor `RFV::readVariableText(reader, name, time, view, &text, &err)` out of `RFVSwitch::readVariable` (Choice → option label). Add `Project::expandPathFor(const KnobI* reader, std::string&, double time, ViewIdx)`: builtins as now; each declared expandable RFV spelled in the string reads from the reader's effect's current render context (`EffectInstance::getCurrentRenderContext()`) when it holds the name, else the base value. A reader-aware `canonicalizePath` overload is used by `KnobFile::getFileName`, NativeRead's `frameListing` and the OFX file param and the other readers listed; panels, previews and dialogs keep base values. `getResolvedPath` and the content hash stay on base values. NativeRead's single-slot listing cache becomes a small pattern-keyed map. Writers are render roots and keep base values.
  - verify: NativeReadPathVariableContext_Test: dirs A and B with different solid colours, project RFV shot="A", Read "<dir>/[shot]/img.exr", a ReverseFlowVariableSet downstream sets shot="B": through the Set the render is B, the Read alone is A; a Choice RFV expands to its label under the Set; a Float RFV stays literal; an OFX reader follows the override too.
  - size: L

- [x] M247.P5.T2 — File-path `[name]` counts as a context read, and override renders key on the overridden file
  - files: Engine/KnobFile.h, Engine/KnobFile.cpp, Engine/Knob.cpp, Engine/EffectInstance.cpp (context key), Tests/Native/NativeReadPathVariableContext_Test.cpp
  - approach: Add `PathVariableReadSource` beside `RFVExpressionReadSource`: `plain(name)` and `choiceLabels(name)` for every `[token]` that is a valid variable name, plus `appendProjectVariableReads`; rescanned in a KnobFile/KnobOutputFile/KnobPath `onInternalValueChanged` override over the value and its string keyframes. Mix the file stamp of the context-expanded path into the context key when it differs from the base path, so a file edited at the overridden path is never reused stale from the persistent cache.
  - verify: the Read's context reads contain plain("shot"); its context key differs with and without the Set; changing the Set's value re-renders; touching the file at the overridden path changes the key; replacing `[shot]` with a literal path empties the read-set.
  - size: L

**Verification gate:** run a full build and ctest, green, including the new ProjectSerialization
and ProjectUserParamsPython tests. Pass the m247 Xvfb GUI test, and send its screenshots to the
user for an OK before sign-off. Build a release AppImage for the user to test: add a project user
knob, drive a node from `root.<knob>`, then save, reopen and confirm both survive.

## Decisions

- 2026-10-27 — `root` aliases `app`; `Project` stays a non-Node: the project already serves as
  the root (KnobHolder + NodeCollection), and the format redesign removed the only serialization
  reason to convert it. `App` gains `UserParamHolder` bound to the Project, so `root.create*Param`,
  `root.<knob>` and `root.getNodes()` all work on one object, as `nuke.root()` does.
- 2026-10-27 — `root` resolves in both knob expressions and the global Python namespace (user).
- 2026-11-08 — The project panel uses M373 - In-Panel Knob Editor instead of the old Manage dialog, and this milestone depends on it (user, F16 grill).
- 2026-12-07 — Freshness check at claim (natron-executor-4, opus consultant, main 54b5a157bf): P1.T3, P2.T1, P2.T3, P3.T1 and P3.T2 re-planned in place. M70 - RFV Declaration And Storage already made `App` a `UserParamHolder` with incremental `app.<name>` declaration, and made the path-variables page a project user page that every step must keep apart. Old P3.T1 split into P3.T1 (engine undo scope) and P3.T3 (GUI). The path-variables page stays read-only in the in-panel editor (it keeps its Edit dialog), so P3.T2 fixes the one-undo rename in `AddKnobDialog` (PM default; the in-panel editor never renames variables). Intro line numbers are from 2026-10-27; the task briefs carry current ones.
- 2026-12-08 — P3.T2 is test-only (PM, implementer finding): `AddKnobDialog::onOkClicked` edits the knob directly with no undo entry, and its only history push is `RenamePathVariableCommand`, whose undo already renames the variable back and restores the values that spell it. One Ctrl+Z already reverts the rename; the m247 GUI script now proves it (with a Write, as m245 does, to avoid missing-file dialogs from a Read).
- 2026-12-08 — Project expression cycles terminate rather than raise (PM): node expression cycles aren't reported as errors either (only metadata cycles are), so "reported like a node cycle" means the same termination. P2.T2's tests assert termination and mutual listeners.
- 2026-12-08 — Renames rewrite `root.<k>`, `app.<k>` and `app<N>.<k>` only; the `getProjectParam('<k>')` string form is not rewritten (`renameKnobInExpressionCode` only knows `getParam`). Python edits to the Project now also land on the app's undo history (P3.T1).
- 2026-12-08 — UAT round 1 (user): the Variables tab becomes an ordinary editable project user page in the pencil editor, overriding the 2026-12-07 PM default. The Edit Variables and Add Path Variable buttons leave the tab (the Add Path Variable dialog stays for the file-knob action). There is no separate "path variable" concept: any string RFV expands as `[name]` in file paths, as today. The tab shows the RFV group "Variables" as its own framed section, with ordinary project knobs below it. In pencil mode with nothing selected on the tab, an add goes into the Variables group. Rename of a string RFV still rewrites `[old]` file paths, and add/delete/rename are undoable.
- 2026-12-09 — UAT round 2 (user): drop the highlighted frame. The Variables tab shows two built-in twirldown groups with a divider line between them: "Reverse-Flow Variables" (the RFV group) and "Project Variables" (ordinary project knobs). `[name]` in file paths expands knobs of every reasonable type, at least File, Path, Int and String, not only strings (user: not Float or Bool; PM: also Choice, as the option label; knobs in both groups expand).
- 2026-12-13 — UAT round 3 (user, build ced0cfcdfa): `[shot]` (Int) and `[choiceName]` (Choice) in a Write node's file path did not expand. Root cause: `Project::expandVariable` and `startsWithPathVariable` only matched `[name]` at the start of a path; both now match anywhere (so `[Project]`/`[OCIO]` also expand mid-path). Fixed in aeb8a8f3be, with main merged in c54b285be3, on milestone/m247-project-user-knobs-and-root.
- 2026-12-15 — Project Variables removed (user, during UAT round 4): the RFV / Project Variables split is too subtle. The Variables tab holds only RFVs: the "Project Variables" group, the divider and the twirldown groups go, along with any other visual sugar no longer needed; simplify wherever possible. Users may still add other project user pages of plain knobs, reachable only through `root.<name>` (no `[name]` expansion, no `rfv`, no Set-node override). `[name]` in a file path resolves through the render context exactly as `rfv.name` does, so a downstream ReverseFlowVariableSet override applies to paths too and the node's cache key accounts for it. Done in this milestone.
- 2026-12-15 — Rework plan (PM, opus consultant): the Variables tab keeps one "Variables" twirldown (the RFV group, as on Set nodes) rather than a new headerless-group GUI case — simplest. File stamps of an override's expanded path go into the context key (P5.T2) so a relaunch never reuses a stale persistent-cache entry. Writers are render roots, so their `[name]` always uses the project's values. Phases 247.4 and 247.5 added.
- 2026-12-15 — UAT round 5 approved (user, build fea0e8c7b2).
