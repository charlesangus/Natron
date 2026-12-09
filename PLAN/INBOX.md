## Pending

### 2026-12-09T03:00:00Z — change-request
- refs: M247
- New milestone "Project User Pages In Graph Ops" (E14, Deps: M247). Project user knobs (M247 - Project User Knobs And Root) on pages other than the Variables page are invisible to the edit recorder and diff/replay ops: SnapshotDiff/ApplyOps only carry project variables, formats and layers, and `SetUserKnobsOp` is per node. A recorded edit that adds, removes, reorders or changes a project user page or its knobs does not replay. Add the op (or `SetUserKnobsOp` with an empty node id) across Serialization/Ops, its YAML, Engine/GraphEditRecorder and GraphOpApply, with a GraphEditReplay test that adds a project user page and knob.
