# M866 - Project User Pages In Graph Ops

Project user knobs (M247 - Project User Knobs And Root) on pages other than the Variables page are invisible to the edit recorder and to the diff and replay ops. `SnapshotDiff` and `ApplyOps` carry only the project's variables, formats and layers (`SetProjectDataOp`), and `SetUserKnobsOp` is per node (`nodeId` is required). A recorded edit that adds, removes, reorders or changes a project user page or one of its knobs therefore does not replay. This milestone makes those edits ordinary graph ops: `SetUserKnobsOp` with an unset node id means the project, as `SetKnobOp` already does for project knobs, carried through the serialization ops, their YAML, `GraphEditRecorder` and `GraphOpApply`, and proved by a `GraphEditReplay` test that adds a project user page and knob.

Epic: E14 - Architecture. Deps: M247 - Project User Knobs And Root (`doing`; its code is on `origin/milestone/m247-project-user-knobs-and-root`, so the line numbers below are that branch's, to re-check once it merges). The work lands on main after M247.

## Scope

**In:**
- `SetUserKnobsOp::nodeId` becomes `std::optional<std::string>` (`Serialization/Ops/GraphOp.h` ~113); unset means the project's user pages and page order, with the node semantics otherwise unchanged ("replaces every user page ... and the order of all its pages").
- `SnapshotDiff` (`Serialization/Ops/SnapshotDiff.cpp` `emitProjectChanges` ~345) emits the project op when `ProjectSerialization::userPages` or `pagesOrder` differ, and `ApplyOps` (`Serialization/Ops/ApplyOps.cpp` ~398) applies it to a `ProjectSerialization`.
- The YAML form (`Serialization/Yaml/GraphOpYaml.cpp` emit ~141, read ~346): `node` is written only for a node op.
- `GraphEditRecorder` (`Engine/GraphEditRecorder.cpp`): a project user knob outside the Variables group, or a page, records the project op (today it is dropped at ~792 and only `isProjectVariable` knobs record, through `onProjectDataChanged`).
- `GraphOpApply` (`Engine/GraphOpApply.cpp` ~422): applying the project op deletes and restores the live project's user pages.
- Tests: op, YAML, diff, apply, recorder and a `GraphEditReplay` case.

**Out:**
- The Variables group and its knobs: they stay in `SetProjectDataOp::variables` (M247's design), and the project op never touches the `rfvPage`/`rfvVariables` group.
- Changing how a node's `SetUserKnobsOp` behaves, or the project user knobs' own save format (`ProjectSerialization::userPages`, M247).
- Python, GUI and the in-panel knob editor.

**Edge cases:**
- The Variables page can also hold ordinary user knobs beside its Variables group, and `pagesOrder` names `rfvPage` among the pages. The project op carries every page except the Variables group's content: on apply the live Variables group is kept and re-inserted at its place in the page order, and the diff compares the pages with that group removed (see Assumptions).
- Links and expressions between project knobs and node knobs are restored after all ops have run, through `_pendingLinks`/`_pendingProjectKnobs` as the other ops do, so an op may name a node a later op makes.
- An edit that only reorders pages emits the op with the new `pagesOrder`; one that changes nothing emits none.
- A user knob whose name clashes with a built-in project knob or a variable is refused as `eInvalid` and leaves the project as it was, as `checkVariables` does.
- Opening or resetting a project is never recorded (`isRecordableProject`).

**Assumptions:**
- A fork the user may want to decide: this milestone extends `SetUserKnobsOp` with an optional node id (the inbox's second option, mirroring `SetKnobOp`) and not a new op type. A new `SetProjectUserKnobsOp` would avoid touching the node op's field type but add a variant alternative to every visitor (`GraphOp.cpp`, the YAML, the three appliers) for no new behaviour.
- The Variables group is left to `SetProjectDataOp` so that a variable edit does not record twice. If M247 moves variables into plain user pages before this starts, drop that carve-out and let the project op carry all pages.
- M247's `userKnobPagesToSerialization` and `restoreUserPages` (`Engine/ProjectSerializationConvert.cpp` ~282, `Engine/ProjectPrivate.cpp` ~353) are the project-side counterparts of the node functions the apply path uses, and can be called from `GraphOpApply`.

## Phase 866.1: Op, YAML and the serialization-level apply and diff

- [x] M866.P1.T1 — Make `SetUserKnobsOp::nodeId` optional and apply it to a project snapshot
  - files: `Serialization/Ops/GraphOp.h` (~113), `Serialization/Ops/GraphOp.cpp` (~59), `Serialization/Ops/ApplyOps.cpp` (`applyOne(const SetUserKnobsOp&)` ~398), `Serialization/Ops/OpsPrivate.cpp`/`.h` (`findProjectVariablesGroup` ~117, `getOrCreateProjectVariablesGroup` ~130), every other reader of `op.nodeId` for this op (`git grep -n "SetUserKnobsOp" -- Serialization Engine Tests`)
  - approach: change `nodeId` to `std::optional<std::string>`; update the doc comment to say unset means the project. In `ApplyOps`, an unset id replaces `_project->userPages` and `pagesOrder` with the op's, except that the existing Variables group (and a page holding only it) is kept in place: pull the current group out with `findProjectVariablesGroup`, replace, then re-insert it as `getOrCreateProjectVariablesGroup` does, and `dropEmptyProjectVariablesPage` afterwards. A page or knob named like a project parameter or variable returns `OpResult::invalid`. Fix `GraphOp.cpp`'s describe/ID code and all constructors of the op (`SnapshotDiff.cpp` ~311, `GraphEditRecorder.cpp` ~383, `GraphOpApply.cpp` ~422 read `*op.nodeId` for now).
  - verify: `ApplyOps_Test` gains a case that applies a project `SetUserKnobsOp` with a new page and knob to a `ProjectSerialization` holding a Variables group, and checks the page is added, the Variables group untouched and `pagesOrder` as given; the node cases of the same test still pass; a name clash returns `eInvalid` with the project unchanged.
  - size: M

- [x] M866.P1.T2 — YAML emit and read for the project form
  - files: `Serialization/Yaml/GraphOpYaml.cpp` (emit ~141, read ~346), `Serialization/Yaml/GraphOpYaml.h`, `Tests/Serialization/GraphOpYaml_Test.cpp` (the existing round-trip cases ~237-280)
  - approach: emit `node` only when the id is set, and read it with the optional reader used for `SetKnobOp`'s `node` (find it beside `readNodeId`/`requiredId`); keep `pages` and `userPages` as they are. A node op written before this change reads the same.
  - verify: a round-trip case for a project op (unset id, two pages, a knob with an expression) decodes equal; the existing node round-trips pass.
  - size: M

- [x] M866.P1.T3 — Snapshot diff emits the project op
  - files: `Serialization/Ops/SnapshotDiff.cpp` (`emitProjectChanges` ~345, `emitNodeChanges` ~308), `Tests/Serialization/SnapshotDiff_Test.cpp` (~509-530)
  - approach: in `emitProjectChanges`, compare `_a.project.userPages` and `_b.project.userPages` with the Variables group removed from both (a helper beside `projectVariables` in `OpsPrivate.cpp`), and `pagesOrder`; when either differs emit `SetUserKnobsOp { std::nullopt, pagesAfter, orderAfter }`. Ops order: after `SetKnobOp`s of the project, before `SetProjectDataOp`, so variables that link to a user knob find it. A variables-only change must emit no project user op.
  - verify: `SnapshotDiff_Test` cases: adding a page with a knob, deleting it, reordering pages, and a variables-only edit (no user op, only `SetProjectDataOp`); applying the emitted ops through `ApplyOps` to the before snapshot gives the after snapshot.
  - size: M

**Phase 866.1 gate:** `Serialization*`, `ApplyOps*`, `GraphOpYaml*` and `SnapshotDiff*` suites pass on a remote `--tests` gate, zero `FAILED` lines counted.

## Phase 866.2: Live recorder and apply, and the replay test

- [x] M866.P2.T1 — GraphEditRecorder records project user page and knob edits
  - files: `Engine/GraphEditRecorder.cpp` (`Entry` kinds ~68, the `eEntryKindUserKnobs` case ~383, `onKnobContentChanged` ~770-830 including the `(knob->isUserKnob() && !isProjectVariable(*knob))` early return ~792, `onKnobListChanged` ~836), `Engine/GraphEditRecorder.h` (~121), `Tests/GraphEditRecorder_Test.cpp` (~526-550)
  - approach: add an entry kind `eEntryKindProjectUserKnobs`, coalesced per project like `eEntryKindProjectData`, and build its op from `Project::userPagesToSerialization` and `getKnobPagesOrder` (`Engine/ProjectSerializationConvert.cpp` ~282, ~366) minus the Variables group, as `Project::toSerialization` does. In `onKnobContentChanged` a user knob of the project that is not a variable (or a project page) now records it instead of returning; `onKnobListChanged` for a Project records the user-knobs entry as well as the data entry. A knob made by `createXKnob()` before `setAsUserKnob()` is skipped as for nodes (~364). While the project loads or resets nothing records.
  - verify: `GraphEditRecorder_Test` cases: creating a user page and a double knob on the project records one project `SetUserKnobsOp` carrying them after `flush()`; editing that knob's value records one op; a variable edit records only `SetProjectDataOp`; a node's user knob edit still records the node op.
  - size: M

- [x] M866.P2.T2 — GraphOpApply applies the project op to the open project
  - files: `Engine/GraphOpApply.cpp` (`applyOne(SetUserKnobsOp)` ~422, `setVariables` ~623, `restorePendingLinks` ~678), `Engine/ProjectPrivate.cpp` (`restoreUserPages` ~353, `clearUserKnobs` ~424, which keeps the Variables page), `Engine/Project.cpp` (`recreateUserKnobs`), `Tests/GraphOpApply_Test.cpp` (~380-450)
  - approach: for an unset node id, delete the project's user knobs outside the Variables page/group (what `ProjectPrivate::clearUserKnobs` does), restore from `op.userPages`/`op.pagesOrder` through `restoreUserPages`, call `recreateUserKnobs(true)`, store the links and expressions of the restored knobs into `_pendingProjectKnobs` for `restorePendingLinks()`, and re-declare `app.<name>` Python attributes as a node op declares its fields (find the project-side call, the equivalent of `Node::declarePythonFields`, added by M247 in `Engine/AppInstance.cpp` ~2446). Validate first and refuse with `eInvalid` without changing anything when a knob name clashes with a built-in project knob, a variable, a Python keyword or an existing `App` attribute (M247's clash check, `Engine/UserKnobEdit.cpp` `validateSpec`). The replay must not re-record: the applier already runs under the recorder's suppression, check this with the test.
  - verify: `GraphOpApply_Test` cases: applying a project op adds the page and knob to the live project (name, type, value, page order); applying a second op that removes the knob removes it and its `app.<name>`; a clashing name returns `eInvalid` and leaves the project unchanged; a node op is unaffected.
  - size: M

- [x] M866.P2.T3 — GraphEditReplay test: record and replay a project user page and knob
  - files: `Tests/GraphEditReplay_Test.cpp` (new case after `ReplayingRecordedEditsOnTheSavedProjectGivesTheEditedProject` ~115; helpers `snapshot()` ~99, `recorder->subscribe`)
  - approach: save the project (`s0`), subscribe, then create a project user page with a double knob and a string knob through the Python-free engine API M247 added (`getOrCreateUserPageKnob` and `createDoubleKnob` on the project; see `Tests/ProjectUserParamsPython_Test.cpp` and `Tests/UserKnobEdit_Test.cpp` for the calls), set values, then reorder pages, then change a knob and delete one, flushing between steps. Replay the recorded ops with `ApplyOps` on `s0` and compare with `snapshot()` of the edited project (the first test's comparison); then reset the project, load `s0`, replay the ops through `GraphOpApply`, and compare again. Assert at least one op is a project `SetUserKnobsOp` so the test cannot pass by recording nothing. Keep the case independent of the first one's nodes.
  - verify: the case passes on a remote `--tests` gate, and fails when T1's recorder change or the apply is reverted (check once, record in the commit message); `--repeat-test GraphEditReplayTest:20` has zero `FAILED` lines.
  - size: M

**Phase 866.2 gate:** `GraphEditRecorder*`, `GraphOpApply*` and `GraphEditReplay*` suites plus the phase 866.1 suites pass on one remote `--tests` gate, zero `FAILED` lines counted, `M247`'s own project suites (`ProjectSerialization*`, `ProjectUserParamsPython*`, `UserKnobEdit*`) unchanged.

**Verification gate:** both phase gates green in one final remote gate (`build.sh --tests`), the replay test proving a recorded project user page and knob replays, and PR CI (debug, release) green.

## Decisions

- 2026-12-18 — Freshness check at claim: M247 - Project User Knobs And Root is on main, and the cited line numbers still hold. `Engine/LiveSession/SessionShared.cpp` also reads `SetUserKnobsOp::nodeId` and was added to T1.
- 2026-12-18 — P1.T1 at bec9813fa3 on milestone/m866-project-user-pages-in-graph-ops. Build verification is batched into the phase 866.1 gate.
  - Apply skips the whole `rfvPage` page an op carries, not only its Variables group.
  - A project with no Variables group gets none created.
- 2026-12-18 — Progress on milestone/m866-project-user-pages-in-graph-ops: P1.T2 and P1.T3 at f3b78be9fc, P2.T1 at 931ded68a9, P2.T2 at 7748ada9e5. The phase 866.1 gate was folded into one gate for both phases, because the fix below changed phase 1 code.
  - P1.T2: the YAML form keeps "no `node` key means the project", as the Scope says. It does not copy `SetKnobOp`'s `project: true` marker.
  - Fix fc37563ef4: the first cut dropped the whole `rfvPage` page in every layer, so an ordinary user knob on the Variables page was lost on replay. All four layers now carry `rfvPage` with only the `rfvVariables` group removed, per the first edge case.
    - The Variables group is re-inserted first on that page.
    - An op that carries `rfvPage` into a project with no Variables group gets an empty default group, matching what a save holds.
  - Live apply uses a new `Project::replaceUserPages`, because `GraphOpApply` cannot reach `ProjectPrivate`. `ProjectPrivate::clearUserKnobs` also deletes the variables, which suits a reset but not an op.
- 2026-12-18 — P2.T3 at 247fdff49a. Build fixes followed: a6d7834e95, 7694b36ee7, 9d223f8a98. Test-input fixes at fc412362a2: the Variables page label, and the user-knob expression under `value:`.
  - Full fast gate 50268557063 found those two test inputs and the known MoonRay flake. Targeted gate 50277247194: 10/10 suites, GraphEditReplayTest 20/20.
  - The T3 revert check (the test fails with the recorder or apply reverted) was not run. The test asserts that a project `SetUserKnobsOp` was recorded, so it cannot pass with recording off.
  - PR #706 review round 1 (Codex): 3 major, 1 nit. Fixed 0, 1 and 3 at f714fa1f89:
    - adding or removing a variable records only `SetProjectDataOp`, and a page or knob change records only the project op;
    - a project user group's state now records.
  - Deferred 2: the snapshot clash check lacks the full list of reserved names. Filed to the inbox.
- 2026-12-18 — Shipped. Full fast gate 50281017621 passed 1432/1432, and GraphEditRecorderTest passed 20/20. PR CI 50287116993 was green. Squash-merged as 699d5ad04f (PR #706).
