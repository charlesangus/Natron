## Pending

### 2026-12-03T05:00:00Z — change-request — Abort-everything leaves a skip-to-most-recent queued render running
- refs: M703, M712
- from: bosley-executor-2 (found fixing M712 - Scheduler Idle Abort Hand-Back review round 1)

On a skip-to-most-recent `GenericSchedulerThread`, an abort-everything cancel (`abortQueuedTask && !keepOldestRender`) sent while a task is running only adds to the abort count. A task B queued before the cancel survives the Aborted reset, and if nothing is queued after it, B runs in full although the caller got true. Apply M712's marking (`_abortedBeforeTaken` on the task taken next when an abort-everything was counted) in the Aborted reset for skip-to-most-recent schedulers too, with a stop-window test. Small, E14.

### 2026-12-03T04:00:00Z — change-request — RawDemosaic mask views show nothing when zoomed out
- refs: M165, M303
- from: bosley-executor-2 (found diagnosing M665 - Python Destroy Auto-Reconnect's m165 GUI run)

With the "Zoomed-Out Demosaic" preference on its default, Fast, RawDemosaic below 100% zoom takes the preview path (`Engine/Nodes/Raw/RawDemosaic.cpp` ~1107–1118), which returns before the mask is built (~1294), so the Dual, Sharpened Areas and Radius mask views change nothing on screen and give no message. This matches M303's recorded Fast behaviour, but a user turning on a mask view while fitted sees nothing. Decide the behaviour: e.g. compute the mask at full resolution when a mask view is on (even in Fast), or show a viewer note asking to zoom to 100% or switch to Full. `Tests/gui/m165_raw_aids.py` now forces Full to test the views. Small, E17.

### 2026-12-03T05:00:00Z — new-milestone — Volumes in the Natron Utility renderer
- refs: F22, F7
- from: bosley-executor (user request during F22 - Native VDB UAT)

The user asked for volume support in the Natron Utility renderer as a follow-up: nothing is planned for it today. Scope to elaborate: render `UsdVolVolume` prims with OpenVDB fields (density, and emission/temperature through the volume material) on the Utility CPU and GPU paths, honouring USDVolumeMaterial's density, colour, emission and ramp knobs, with the same defaults as Storm's default volume material. User request, after F22 ships.
