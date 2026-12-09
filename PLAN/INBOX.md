## Pending

### 2026-12-09T14:45:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `USDRenderViewerRefineTest` stops a refine pass short. In M446 - MaterialX Builder Nodes' PR CI (run 48292561898, debug), `AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass` failed at `Tests/Scene/USDRender_Test.cpp:4277` (`refinementProgress().samples` 61 vs `kRefineSamples` 64). Earlier, M446's gate 48238947548 failed `AViewerRequestTakesPartialPassesUntilTheFinalSamples`. Both passed when ctest reran them, and M446 doesn't touch progressive rendering. The final pass seems to be read before its last samples land.

### 2026-12-09T16:30:00Z — change-request
- refs: none
- `Tests/gui/m76_write.py` is broken on main. It fails at its first step, "[create-time save dialog] the Tab menu opens", against F26's gate AppImage (run 48168001386, main as of 2026-12-08; GUI run 48340572932) and against M861 - Photo Default Raw Take's build (48320354000; GUI runs 48339623254 and earlier). The script stops there, so none of its Write checks run. That includes the Render-button-under-Read-Back check, which M861 inverted to "enabled". Likely a Tab-menu or focus change in the harness or graph; fix the script so the Write checks run again.
