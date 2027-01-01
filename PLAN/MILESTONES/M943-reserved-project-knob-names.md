# M943 - Reserved Project Knob Names


Decided (user, 2026-12-18): the reserved-name set is a list in Serialization, with an Engine test that checks it against a live project's knobs as the drift guard.

Deferred review finding 2 on PR #706 (M866 - Project User Pages In Graph Ops), natron-executor-3, 2026-12-18.

The snapshot-level clash check in `Serialization/Ops/ApplyOps.cpp` (`applyProjectUserKnobs`) knows only the built-in project knobs listed in `ProjectSerialization::projectKnobs`. That list holds only non-default persistent knobs and no built-in pages or groups. So a project op adding a user page named "Settings", or a knob named like a default-valued built-in, applies to a snapshot instead of returning `eInvalid`. Live `GraphOpApply` refuses it correctly. Serialization has no full list of reserved project names, because `Project::initializeKnobs` creates them in Engine. `checkVariables` for `SetProjectDataOp` likely has the same gap.

Acceptance sketch:
- A project op that adds a user page or knob clashing with any built-in project knob, page or group returns `eInvalid` at snapshot level, as live `GraphOpApply` does.
- `checkVariables` for `SetProjectDataOp` has no equivalent gap.

## Scope

**In:**
- A complete reserved-name source for project knobs, pages and groups, used by `applyProjectUserKnobs` and `checkVariables`.
- A test that the source matches a live project's knobs.

## Phase 943.1: Reserved names and checks

- [x] M943.P1.T1 — Reserved project name list and snapshot checks
  - files: Serialization/Ops/ApplyOps.cpp (`applyProjectUserKnobs`, `checkVariables` for `SetProjectDataOp`), a new reserved-name list in Serialization (next to `ProjectSerialization`), Serialization tests for the ops
  - approach: add a Serialization-side list of every built-in project knob, page and group script name (from `Project::initializeKnobs`). `applyProjectUserKnobs` refuses (`eInvalid`) a user page or knob whose name is in it, in addition to the existing `projectKnobs` check; `checkVariables` for `SetProjectDataOp` uses the same list. Tests: adding a user page "Settings" (or any built-in page/group name) or a knob named like a default-valued built-in returns `eInvalid` at snapshot level.
  - verify: the new op tests pass in the gate; existing graph-op and project-serialization tests stay green.
  - size: M
- [x] M943.P1.T2 — Drift guard against a live project
  - files: a new or existing Engine test (Tests/, alongside the graph-op or project tests)
  - approach: create a live project and assert the Serialization list equals the set of its built-in knob, page and group script names (user knobs excluded), with a message naming any missing or extra entry.
  - verify: the test passes in the gate and fails if a name is removed from either side.
  - size: M

**Verification gate:** remote `tools/ci/remote/build.sh release --tests` green; then PR CI green.

## Decisions

- 2026-12-18 — (user) Reserved names live in a Serialization list, plus an Engine test that checks the list against a live project's knobs. The Engine-filled registry was rejected because Serialization-only consumers would see an empty registry.
- 2027-01-01 — P1 landed as 9ad49575b4 on milestone/m943-reserved-project-knob-names. List: 38 built-in knob names plus 6 pages (pages have no setName, so their script name is the untranslated label; no built-in groups) in Serialization/ProjectReservedNames.{h,cpp}. `checkVariables` exists only in live Engine; the snapshot equivalent is the variables branch of `applyOne(SetProjectDataOp)`, which now refuses reserved names. Remaining snapshot/live gaps (out of scope): Python keywords and `app` attributes, and a plain user group named `projectVariables`.
