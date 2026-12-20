# M968 - hdMoonray Releases Dropped Volume Maps

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised in the M897 - MoonRay In-Memory VDB Maps review, round 2 (natron-executor-8, 2026-12-19). hdMoonray never deletes MoonRay objects, so when a volume is rebound to another material, the dropped bound-volume material copy keeps its OpenVdbMap and loaded grid until the render engine is torn down. Memory grows with rebinding edits, not with frames. The fix belongs in the hdMoonray fork: on material or sprim removal, clear the bound maps (or reuse the freed rdl objects) so their grids are released.

Acceptance sketch:
- Rebinding a volume's material many times in one session does not grow resident memory by a grid per edit.
- In a long-lived session with no cache clearing between renders, editing a volume reloads its bound map in place through the texture key.
- The hdMoonray pin moves to the fork commit that carries the fix.
