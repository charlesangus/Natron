## Pending

### 2026-12-09T17:30:00Z — change-request
- refs: none
- Flake (likely for M835 - Gate Flakes And Weak Checks): `PhotoFilterPerf.Query100kUnder200ms` (`Tests/PhotoFilter_Test.cpp:603`) fails in parallel ctest runs on CI runners and passes on the serial rerun. It failed in M861 - Photo Default Raw Take's gates 48320354000 and 48343612350: the unfiltered 100k query took 554 ms against a 200 ms budget, while the filtered query took 184 ms. A wall-clock budget on shared runners is a timing gate. Measure it in a bench instead, or check the query plan or complexity rather than milliseconds.

### 2026-12-09T23:30:00Z — change-request
- refs: F45
- Intermittent hang: `Tests/gui/photo_library_culling.py` blocked for about 230 s in `app.resetProject()` (line 285, after New Take and Version Up) until its 240 s watchdog, in M863's gate 48411170647. It passed 53/53 against the same build on re-run (48426876788).
- The take's `.ntpz.lock` was never removed, so `Gui::abortProject` stalled before `Project::doResetEnd`. The main thread was in C++ (a nested event loop or a blocking wait), not in the script's prompt timer.
- Suspects: a modal other than a "Save changes" box, or a blocking wait in project teardown (`aboutToDestroyProjectNodes`, the loupe release, `quitAnyProcessing_blocking`).
- Next step: make the script run the reset from a `QTimer.singleShot` and report any active modal on timeout, so the next occurrence names the blocker.
