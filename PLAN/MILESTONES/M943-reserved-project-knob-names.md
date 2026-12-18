# M943 - Reserved Project Knob Names

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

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

## Decisions

- 2026-12-18 — (user) Reserved names live in a Serialization list, plus an Engine test that checks the list against a live project's knobs. The Engine-filled registry was rejected because Serialization-only consumers would see an empty registry.
