# M940 - Read Stamps In Downstream Cache Keys

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Deferred review finding from M247 - Project User Knobs And Root (PR #628, Codex round 2, `Engine/ParallelRenderArgs.cpp`), filed 2026-12-16 by natron-executor-4.

File stamps of paths read under a ReverseFlowVariableSet override only key the reading node; nodes downstream of the Set do not carry them in their own cache keys. Interim (merged): a Set that declares a project path variable with path-variable files upstream adds a per-launch stamp to its hash, so nothing below it is reused from an earlier launch's disk cache. That is correct but loses cross-launch disk caching there; animated or binding-driven paths likewise key per launch. This milestone propagates the overridden files' stamps into downstream context keys so cross-launch disk caching works under Set overrides.

Acceptance sketch:
- Nodes downstream of a ReverseFlowVariableSet override carry the overridden files' stamps in their context keys.
- A second launch reuses the disk cache below a Set override when the files are unchanged, and misses it when a file changed.
- The interim per-launch stamp is removed.

## Scope

**In:**
- Propagating the overridden files' stamps into downstream context keys (`Engine/ParallelRenderArgs.cpp`).
- Removing the interim per-launch stamp on the Set's hash.

**Assumptions:**
- Animated and binding-driven paths may still need per-launch keys; decide when elaborating.
