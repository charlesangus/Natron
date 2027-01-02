# M1228 - Fast Draw Mode Switch On Heavy Stages

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Tagged by the user's direction (2027-01-02).

Follow-up from M798 - Forest Scale Viewer Benchmark (report `tools/bench/forest/REPORT.md` on branch milestone/m798-forest-scale-viewer-benchmark; VM runs 2 and 3, 2027-01-02, RTX 3090).

- Goal: switching BBox, Budgeted and Full on a loaded heavy stage should apply incrementally, without re-pulling every PointInstancer's topology or rebuilding every Storm batch. The budget should solve and apply without multi-second queueing. Target: an Island switch in 2 s or less.
   - Evidence: Island switches take 32.8 s (queue 22.4 s plus render 8.7 s), 32.3 s (budget request-to-solve 9.3 s, solve-to-apply 14.8 s, first frame 7.9 s) and 15.7 s. Stacks name `UsdImagingDataSourcePointInstancerTopology::Get`, `SyncAll` and `_CompileBatch`.
   - Expected gain: mode switches about 10-15× faster on Island.

Blocked on: nothing; elaborate at claim.
