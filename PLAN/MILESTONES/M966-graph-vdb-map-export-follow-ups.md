# M966 - Graph VDB Map Export Follow-ups

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Deferred from the M897 - MoonRay In-Memory VDB Maps review (PR #730, natron-executor-8, 2026-12-19). Three separable pieces:
1. **Time-varying graph VDBs over a USD export frame range.** The natronvdb URI is authored once per layer edit, so USDWrite freezes a graph VDB at one frame. Write one sidecar per frame (time samples on the texture input).
2. **A bound-volume map whose `grid_name` is absent from the volume's field files** should warn on the node (a Scope edge case of M897). It belongs in `DelegateSupport::volumeWarningText`, once that can detect MoonRay bound-volume maps.
3. **USDWrite's sidecar .vdb write cannot be cancelled:** `writeScene` has no abort hook.

Acceptance sketch:
- A two-frame USDWrite test exports a time-varying graph VDB as one sidecar per frame, with time samples on the texture input.
- A missing `grid_name` on a bound-volume map shows a warning on the render node.
- Aborting a USDWrite during a sidecar write returns promptly and leaves no partial sidecar.
