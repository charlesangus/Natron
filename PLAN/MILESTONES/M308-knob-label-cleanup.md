# M308 - Knob Label Cleanup

A sweep, which the user planned to do later (2026-11-02): make every knob's label the readable form of its script name (matrixSize → "Matrix Size") across all native nodes and the preferences, renaming either side as appropriate. Known case: RotoPaint's `resetCloneTransform` is labelled "Reset Transform". No backward compatibility. The work is an audit test that lists every mismatch, fixes batched by node directory, and a ratchet that keeps the tree clean from the first task on, so no later feature can reintroduce a mismatch.

## Scope

**In:**
- An audit: a gtest that creates every native node (as `NativePluginListTest.CreatedNodesAreNative` does, `Tests/Native/NativePluginList_Test.cpp`), walks its knobs and the preferences (`appPTR->getCurrentSettings()`), and lists every knob whose label differs from the readable form of its script name; with `NATRON_KNOB_LABEL_AUDIT=<file>` set it writes the full list instead of failing.
- Fixes in every native node under `Engine/Nodes/*` (Channel, Color, Deep, Filter, Generator, Geometry, IO, Image, Keyer, Loop, Merge, Metadata, OCIO, RFV, Raw, Scene, Time, Transform, Test), the node-wide knobs in `Engine/Node.cpp`, RotoPaint / Roto (`Engine/RotoContext.cpp`, `Engine/RotoPaint*`), and the preferences (`Engine/Settings.cpp`).
- The ratchet: after the audit lands the test is green against a baseline exemption list; each fix batch deletes its entries; the last task deletes the baseline, so any new mismatch fails the test.
- Tooltips and docs touched by a fix stay free of other applications' names.

**Out:**
- OFX plugins bundled for compatibility and their labels: they are not native nodes (label and name come from the plugin).
- Choice option labels, tooltips' wording and page/group titles that have no script name: only knobs with a script name are checked.
- User-created knobs: their label and name are the user's.
- Old projects and scripts that use a renamed script name: no compatibility (project rule); fixtures in `Tests/` are updated instead.

**Edge cases:**
- Readable form: split the script name before an upper-case letter that follows a lower-case letter or digit, and before the last upper-case letter of an upper-case run that is followed by a lower-case letter; capitalise the first letter of each word; keep an upper-case run as it is (`blurRGB` → "Blur RGB", `uvScale` → "Uv Scale", `matrixSize` → "Matrix Size"); a digit run stays attached to the preceding word (`size2` → "Size2"). Single-word names are just capitalised.
- Where the readable form is not what the artist should read (an acronym that should be upper case), rename the script name (`uvScale` → `UVScale`) rather than exempt, unless the name is a stable public identifier a pipeline hard-codes; exempt only with a written reason.
- Knobs with an empty label (deliberately label-less rows, icon-only buttons) and separators are skipped.
- Knobs shared by every node (Label, Mix, Mask, premultiply and the like, created in `Engine/Node.cpp`) appear once per node in the audit; fix them once at the source.
- Renaming a script name changes Python (`node.knobName`), expressions, links and fixtures: every reference in `Tests/`, `Gui/Resources`, `Engine/Nodes/docs` and presets is updated in the same task.
- Which side to change: relabel by default; rename the script name when the label is the better user-facing word and the name is a stale abbreviation or typo, and the name is not used by a pipeline-facing constant documented as stable.

**Assumptions:**
- Creating every native node in a headless gtest works (it already does in `CreatedNodesAreNative`).
- The size of the audit is unknown until P1.T1 runs; the batches below are by directory and the planner of each task may split a batch that turns out to be over about 60 entries.

## Decisions

- 2026-12-04 — Ratchet instead of a one-shot sweep: the audit test is committed green with a baseline exemption list that only shrinks (a stale baseline entry fails the test), so the batches can land and merge independently and nothing regresses between them.
- 2026-12-04 — The check runs in the existing native gtest binary, so it costs no extra CI leg.

## Phase 308.1: Audit and ratchet

- [x] M308.P1.T1 — Add the knob-label audit test with a baseline exemption list
  - files: `Tests/Native/KnobLabels_Test.cpp` (new; `Tests/CMakeLists.txt` globs `Tests/Native/*_Test.cpp`, ~355), `Tests/Native/KnobLabelExemptions.txt` (new)
  - approach: a test fixture derived like `NativePluginListTest` (`BaseTest`); a helper `readableScriptName(const std::string&)` implementing the rule in Scope; for each native plugin in `appPTR->getPluginsList()` (native = the ones `CreatedNodesAreNative` checks) `createNode`, then walk `node->getKnobs()` comparing `KnobI::getName()` to `getLabel()` (skip empty name or empty label); do the same over `appPTR->getCurrentSettings()->getKnobs()`. Exemptions file: one `<pluginId|preferences> <knobName> <baseline|reason: text>` per line. The test fails on (a) a mismatch with no exemption, (b) an exemption that no longer mismatches (stale), (c) a non-baseline exemption without a reason. When `NATRON_KNOB_LABEL_AUDIT` names a file, write every mismatch there as `pluginId knobName label expected` and do not fail. Generate the first baseline from the audit file. Write a second small test over `readableScriptName` with the examples from Scope (`matrixSize`, `blurRGB`, `size2`, `x`, `uvScale`). Bundled gtest is old: `TEST_F` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`. Comments say what the test checks, no application names.
  - verify: `ctest -R KnobLabels` passes at the baseline; adding a mismatching knob label locally makes it fail; the audit file lists `resetCloneTransform` / "Reset Transform" for RotoPaint (if RotoPaint is reached through the node walk; else it is caught in P3.T1).
  - size: M

**Verification gate:** build; `ctest -R "KnobLabels|NativePluginList"` green; the audit file attached to the milestone's Decisions with the count per directory.

## Phase 308.2: Fix batches by node directory

Each task in this phase: run the audit with `NATRON_KNOB_LABEL_AUDIT`, take the entries whose plugin lives in the listed directories (find the source with `git grep -n "<pluginId>" Engine/Nodes`), apply the fix rule from Scope, delete those entries from `Tests/Native/KnobLabelExemptions.txt`, and update every reference to a renamed script name. Tooltips and docs edited along the way must not name other applications. The task is done when `ctest -R KnobLabels` is green with its entries removed and the affected node tests still pass.

- [x] M308.P2.T1 — Fix Color, Keyer and OCIO node knobs
  - files: `Engine/Nodes/Color/*`, `Engine/Nodes/Keyer/*`, `Engine/Nodes/OCIO/*`, `Tests/gui/*` and `Tests/**` references to renamed names, `Tests/Native/KnobLabelExemptions.txt`
  - approach: as above; `git grep -n "<oldName>" -- Tests Engine Gui` for each renamed script name before finishing.
  - verify: `ctest -R "KnobLabels|Color|Keyer|OCIO"`; `git grep` finds no remaining use of a renamed name.
  - size: M

- [x] M308.P2.T2 — Fix Filter, Generator and Image node knobs
  - files: `Engine/Nodes/Filter/*`, `Engine/Nodes/Generator/*`, `Engine/Nodes/Image/*`, referenced tests, `Tests/Native/KnobLabelExemptions.txt`
  - approach: as above.
  - verify: `ctest -R "KnobLabels|Filter|Blur|Glow|Bloom|Generator"`; renamed names have no stale references.
  - size: M

- [x] M308.P2.T3 — Fix Transform, Time, Merge and Channel node knobs
  - files: `Engine/Nodes/Transform/*`, `Engine/Nodes/Time/*`, `Engine/Nodes/Merge/*`, `Engine/Nodes/Channel/*`, referenced tests, `Tests/Native/KnobLabelExemptions.txt`
  - approach: as above; Merge's operation and mask knobs are referenced by presets and by `Tests/gui/m101_merge_*.py`, so check those scripts.
  - verify: `ctest -R "KnobLabels|Transform|Time|Merge|Channel"`; `Tests/gui/m101_merge_panel.py` and `m101_merge_presets.py` still name valid knobs (`git grep` only; they run in the final gate).
  - size: M

- [x] M308.P2.T4 — Fix Raw, IO, Metadata, Loop, RFV and Test node knobs
  - files: `Engine/Nodes/Raw/*`, `Engine/Nodes/IO/*`, `Engine/Nodes/Metadata/*`, `Engine/Nodes/Loop/*`, `Engine/Nodes/RFV/*`, `Engine/Nodes/Test/*`, referenced tests, `Tests/Native/KnobLabelExemptions.txt`
  - approach: as above; read/write knobs (`Tests/gui/m223_read_write_knobs.py`) and loop scripts (`m180_loop_blocks.py`, `m181_loop_drivers.py`) reference names, so grep them.
  - verify: `ctest -R "KnobLabels|Raw|Metadata|Loop|RFV|Read|Write"`.
  - size: M

- [x] M308.P2.T5 — Fix Deep node knobs
  - files: `Engine/Nodes/Deep/*`, referenced tests, `Tests/Native/KnobLabelExemptions.txt`
  - approach: as above.
  - verify: `ctest -R "KnobLabels|Deep"`.
  - size: M

- [x] M308.P2.T6 — Fix Geometry and Scene node knobs
  - files: `Engine/Nodes/Geometry/*`, `Engine/Nodes/Scene/*`, referenced tests, `Tests/Native/KnobLabelExemptions.txt`
  - approach: as above; USD/Hydra settings knobs generated from a schema (renderer settings, `CyclesSettings` / `MoonRaySettings` keys) take their names from the delegate: relabel there rather than rename. Split the task in two if the list is over about 60 entries.
  - verify: `ctest -R "KnobLabels|Scene|USD|Geometry|Geo"`.
  - size: L

## Phase 308.3: Shared knobs, Roto, preferences, strict mode

- [x] M308.P3.T1 — Fix node-wide knobs, Roto / RotoPaint and the preferences
  - files: `Engine/Node.cpp`, `Engine/RotoContext.cpp` (`resetCloneTransform` knob, ~369-405), `Engine/RotoPaint*`, `Engine/Settings.cpp`, `Gui/Resources` and `Tests/gui/*` references to renamed names, `Tests/Native/KnobLabelExemptions.txt`
  - approach: relabel the RotoPaint `resetCloneTransform` knob "Reset Clone Transform" (the label that matches the name and distinguishes it from other reset buttons); fix the remaining entries (node-wide, Roto, preferences) with the Scope rule. A preference rename also changes its serialised key in the user's settings file: that is accepted (no backward compatibility). `Tests/gui/pipe_grab.py` hard-codes preference labels (`LABELS`, ~50): update it if any of those change.
  - verify: `ctest -R "KnobLabels|Roto|Settings"`; the audit file is empty apart from reasoned exemptions.
  - size: M

- [x] M308.P3.T2 — Remove the baseline and make the check strict
  - files: `Tests/Native/KnobLabelExemptions.txt`, `Tests/Native/KnobLabels_Test.cpp`
  - approach: the exemption file must contain no `baseline` entry; make the test fail if one is present, so only reasoned exemptions can remain. State the rule in the test's header comment for anyone adding a knob.
  - verify: `grep -c baseline Tests/Native/KnobLabelExemptions.txt` prints 0; `ctest -R KnobLabels` green; temporarily mislabelling any knob fails it.
  - size: M

**Verification gate:** release build; `ctest -R "KnobLabels|NativePluginList"` plus the per-directory node tests named above; the GUI scripts whose knob or preference names changed (`git grep` for the renamed names in `Tests/gui`, expected: `pipe_grab.py`, `m101_merge_panel.py`, `m101_merge_presets.py` run unchanged or updated) pass under Xvfb; PR CI green; the audit file attached to Decisions showing zero unexplained entries.
- 2026-12-18 (user): a knob inside a group (or page) may drop a leading prefix equal to that group's name: `ShadowsGamma` in group "Shadows" is labelled "Gamma". The audit encodes this. The first audit (run 50212574584) found 4,713 mismatches: 3,307 come from 14 node-wide knobs on 283 nodes, 449 are group-prefix cases now allowed, and about 960 are other per-node mismatches. It also found a rule gap: plural acronyms (`AOVs`) must stay one word.
- 2026-12-18: baseline of 4,477 entries committed (dfc2282b3b; audit run 50304411423). P3.T1 (e726fa888b) fixed the node-wide knobs, RotoPaint's resetCloneTransform and the preferences, removing 3,043 baseline lines. It renamed preference names with odd acronyms, typos or stale abbreviations (e.g. `nParallelRenders` → `parallelRenders`, `curveditorGrid` → `curveEditorGrid`, `ai*` → `AI*`), and `refreshButton` → `refreshInfo`. Exempted with a reason, as stable public identifiers or generated names:
  - `userTextArea` ("Label"): the long-standing Python and project identifier.
  - `enableMask_Mask`: generated from the mask input's label.
  - `hostUnPremultBy`: one name whose label changes per node.
- 2026-12-18: readableName keeps "3D" as one word with its digit (`viewer3DSnap` → "Viewer 3D Snap"), like plural acronyms. The audit is extended to cover Roto and RotoPaint.
- 2026-12-18: P2.T1–T6 (220a12d4ac), the shared helpers (8b8978c1e5) and P3.T2 (73ac31a2ea) fixed every baseline entry. The file now holds only `reason:` lines, about 500 of them. The largest groups:
  - LensDistortion third-party model parameter names (59).
  - `userTextArea`, `enableMask_Mask` and `hostUnPremultBy`, which appear per node.
  - `NatronParamFormat*`, which `findPluginFormatKnobs` matches by name.
  - `filename` and `startRender`, which scripts address by name.
  - SplineWarp `*MenuAction`.
  - Grade `black` and `white` (labelled Lift and Gain).
  - USDRenderSettings renderer-id prefixes.
  The radial lens model, formerly named after an application, is labelled "Radial".
- 2026-12-18: gate 5 (run 50366898993, 3e8828033e) failed on three things the branch did not cause. `m80_raw.py` reloaded `m80-develop.ntp` while `saveProjectAs` had written `m80-develop.ntp.ntpz`, so a modal "no such file" error hung it. `m76_write.py` (and `m75_read.py` in gate 4) pressed Tab without graph focus, which the Tab shortcut needs since M399. The MoonRay deep opacity tolerance checks are the known flake; the knobs they read keep their script names. The scripts are fixed on the branch (612ae28d1a), and gate 6 re-runs those three GUI scripts against gate 5's AppImage.
- 2026-12-18: gate 6 passed `m80_raw.py`. Past the Tab fix, `m76_write.py` expected "Write Metadata" (main's M320 - Write All Input Metadata replaced that knob with `metadata`) and `m75_read.py` expected no PSD filter (main's M79 - Layered Document Readers added PSD). Both checks updated (8e2e364ab4); gate 7 re-runs the two scripts.
- 2026-12-18: review round 1 (Codex, 8 findings on PR #713) fixed in 2aa661b776. Every compatibility exemption is gone (541 → 237 entries; what remains has a non-compatibility reason). Internal native nodes are now audited, and labels naming other applications fail. Visible renames include Project Settings "Project Variables" (`projectVariables`), Set nodes' "Local Variables" (`localVariables`), and SplineWarp menu entries. Gate 8 runs the tests plus the 27 GUI scripts the fix touched.
- 2026-12-18: gate 8 failed only on two stale GUI checks (m247 Variables header now "Project Variables"; m114 key sent without window focus) plus the MoonRay flake; fixed in d8b50f11cc. Review round 2 (Claude opus, Codex out of quota): 0 major, 3 minor, 3 nit, all fixed in 3416a71189 (saved .ntpz projects use the `label` key, Grade constants renamed to lift/gain, Project Variables wording, accurate hostMix exemption reason). Gate 10 (full tests + 7 GUI scripts) dispatched.
- 2026-12-19: gate 13 green (1458/1458, m253 64/0) on 49b9723bc8 with main (M664) merged; PR CI green; merged as PR #713 (e67cf4223c). Kept exemptions the user may want revisited: `enableMask_*`, `hostUnPremultBy`, `hostMix`, LensDistortion `pf*`/`pt_*`.
