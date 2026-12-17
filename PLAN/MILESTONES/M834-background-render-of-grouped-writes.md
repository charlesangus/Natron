# M834 - Background Render Of Grouped Writes

A Write node inside a Group cannot be rendered as a background process. `ProcessHandler` starts the render process with the writer's script name (`-w <name>`), and the process resolves that name from the project root, so a writer named `Write1` inside `Group1` is not found. This affects every background-render caller, not only photo export. Origin: inbox entry 2026-12-06T00:30:00Z (change-request), a pre-existing defect found while building M689 - Photo Batch Export Presets.

Scouting shows the fix is small: `ProcessHandler`'s constructor builds the arguments with `writer->getScriptName_mt_safe()` (`Engine/ProcessHandler.cpp` ~104), while the render process resolves the argument through `AppInstance::getWritersWorkForCL` (`Engine/AppInstance.cpp` ~733-745) with `getNodeByFullySpecifiedName`, which already walks dotted names through groups (`NodeCollection::getNodeByFullySpecifiedName`, `Engine/NodeGroup.cpp` ~1119, `findNodeInternal` ~1022), and `CLArgs` accepts dots in the `-w` name (`makeNameScriptFriendlyWithDots`, `Engine/CLArgs.cpp` ~1043). The parent only has to pass `Node::getFullyQualifiedName()` (`Engine/Node.h` ~2003). The work is that fix, plus tests that prove the whole path for a grouped writer, since nothing exercises it today.

## Scope

**In:**
- `ProcessHandler` passing the writer's fully qualified name to the render process.
- A check that the render process resolves, renders and reports progress for a grouped writer, including nested groups.
- A GUI script that renders a project whose only Write is inside a Group in the background and checks the frames on disk.

**Out:**
- Reworking how background renders are scheduled or queued: M601 - Every Render A Scheduler Task owns that area.
- Reader arguments (`-r`) and the Python `renderInBackground`-style entry points, which take names from the user.
- The foreground path, which holds the writer pointer and needs no name.

**Edge cases:**
- A writer at the project root still gets its plain script name: `getFullyQualifiedName()` equals the script name there, so the argument is unchanged and existing process-log expectations hold.
- A writer inside a Group inside a Group is passed as `Outer.Inner.Write1`; names with a dot in a user-chosen label are not possible (script names are Python-safe).
- A disabled or deactivated group: the render-process resolver already skips deactivated nodes (`isActivated`); a writer in a disabled group is not rendered in the foreground either, so this milestone adds no special case.

**Assumptions:**
- The saved project the process loads (`Project::saveForRenderProcess`, `Engine/Project.cpp` ~1549) keeps groups' children under the same names, so the qualified name in the parent matches the one in the child. The test below proves it.

## Phase 834.1: Fix and prove

- [x] M834.P1.T1 — Pass the fully qualified writer name to the render process
  - files: `Engine/ProcessHandler.cpp` (~104), `Engine/ProcessHandler.h` (the `_processArgs` doc), `Tests/RenderIsolation_Test.cpp` (the `BackgroundRestartReusesSubmittedProjectFile` pattern ~943-975, `buildGraph` ~103), `Tests/CLArgs_Test.cpp` (~91-117)
  - approach: replace `writer->getScriptName_mt_safe()` with the writer node's `getFullyQualifiedName()` in the `-w` argument; read `Node::getFullyQualifiedName` first and confirm it returns the dotted group path with no label or leading dot, and handle an `OutputEffectInstance` whose node has been released the way the surrounding code already does. Add tests: (1) in `CLArgs_Test.cpp`, `-w Group1.Write1` lands in `getWriterArgs()` with that name and an empty filename (and `-w Outer.Inner.Write1`); (2) in `RenderIsolation_Test.cpp`, with `ProcessHandler::setLaunchDisabledForTesting(true)`, build a graph with the Write inside a Group, restart a background render for it and assert `getProcessLog()` contains `-w Group1.Write1` (`getProcessLog` is `ProcessHandler.h` ~116); a root-level writer's log still contains its plain name.
  - verify: the new tests fail on main and pass after the fix; the rest of `RenderIsolation` and `CLArgs` pass (zero FAILED lines).
  - size: M

- [x] M834.P1.T2 — Resolve and render a grouped writer in the render process
  - files: `Tests/DeepReadWrite_Test.cpp` (`CLIWriterArgOverridesTheFileKnobAndRendersThroughGetWritersWorkForCL` ~865-895, the model), `Tests/RenderIsolation_Test.cpp` or a new `Tests/GroupedWriteRender_Test.cpp`, `Engine/AppInstance.cpp` only if the test finds a defect
  - approach: model on the CLI test: build Constant -> Group (containing an inner Write) with the Write nested one and two groups deep, drive `getWritersWorkForCL` with a `CLArgs` for `-w <qualified name> <file>` and render with `startWritersRendering(eRenderModeBlocking, ...)`, asserting the file is written (small synthetic frames, no fixtures). Include the filename override case, since `getWritersWorkForCL` sets the override on the resolved node. Include a name that resolves to a Group (not an output node) and one that does not exist, asserting the existing error messages. If the resolver mishandles a dotted name (`getNodeNameAndRemainder_LeftToRight`, `Engine/NodeGroup.cpp` ~1085-1099) fix it there.
  - verify: the new tests pass; the error cases print the existing "does not belong to the project file" and "is not an output node" messages.
  - size: M

- [x] M834.P1.T3 — GUI script: a grouped Write renders in the background
  - files: `Tests/gui/m834_group_write_background.py` (new), model: `Tests/gui/m177_background_frozen.py` (the Render dialog drive ~101-175)
  - approach: build a Constant, a Group holding a Write set to write 5 frames to a folder under the test output, with the Write as the only Write in the project; open the Write's panel from inside the group, press Render, drive the Render dialog with "Render in background" checked as m177 does (`drive_render_dialog`), wait for the Progress panel task to finish and check the five frames load as images with the Constant's colour, and that no error dialog or log line names the writer as missing (`natron.log`). Also place the Write at the project root in a second section as the control.
  - verify: `build.sh --gui Tests/gui/m834_group_write_background.py` passes with zero `FAIL` lines; on main (before T1) the grouped section fails with the process log naming the unresolved writer.
  - size: M

**Verification gate:** the three tasks' verifies in one remote gate (`build.sh --tests` with the `RenderIsolation`, `CLArgs` and new grouped-write suites, plus `--gui Tests/gui/m834_group_write_background.py`), zero FAILED/FAIL lines; M689 - Photo Batch Export Presets' export with a grouped Write renders in the background (the script's second section covers the same path); PR CI green.

## Decisions

- Implemented in 843b720629 on milestone/m834-background-render-of-grouped-writes. All new tests live in existing suites (`CLArgs_Test.cpp`, `RenderIsolation_Test.cpp`), so no CMake change.
- The `CLArgs` dotted-name tests pass on main too: the parser always accepted dots. The `RenderIsolation` process-log tests are the ones that fail without the fix.
- The resolver handled dotted names correctly; `Engine/AppInstance.cpp` is unchanged. Error cases assert the thrown exception text.
- `ProcessHandler` reads the writer's node without a released-node guard, as the old `getScriptName_mt_safe()` call did: its only caller, `AppInstancePrivate::makeRenderProcess`, holds a live writer.
- Review round 1 (PR #691): 6 findings fixed, 1 declined (merging the restart test into a shared helper would hide its saved-path and queued-state checks). The GUI script's natron.log check was dropped: release builds never write the process log there.

Shipped: PR #691 squash-merged as 992137e4b2 on 2026-12-17.
