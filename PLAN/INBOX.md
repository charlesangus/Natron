## Pending

### 2026-12-09T14:45:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `USDRenderViewerRefineTest` stops a refine pass short. In M446 - MaterialX Builder Nodes' PR CI (run 48292561898, debug), `AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass` failed at `Tests/Scene/USDRender_Test.cpp:4277` (`refinementProgress().samples` 61 vs `kRefineSamples` 64). Earlier, M446's gate 48238947548 failed `AViewerRequestTakesPartialPassesUntilTheFinalSamples`. Both passed when ctest reran them, and M446 doesn't touch progressive rendering. The final pass seems to be read before its last samples land.
