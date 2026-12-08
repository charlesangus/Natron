## Pending

### 2026-12-07T23:10:00Z — change-request
- refs: M627
- Flaky test on main, seen in M627 - Native Geometry Viewer Cook Fixes' PR CI (run 47927876975, debug Test job, head af5f0eb28d): `USDRenderRefineTest` failed once and passed on the automatic repeat. M627 doesn't touch USDRender; M748 - USDRender Progressive Viewer recently changed the area. A small E14 follow-up: find the race (log in that run's Test job) and make the test deterministic.
