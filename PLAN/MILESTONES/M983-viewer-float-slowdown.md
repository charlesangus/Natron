# M983 - Viewer Float Slowdown

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Floating the viewer pane got about 50 ms slower between 2026-12-14 and 2026-12-22. `Tests/gui/m709_unthreaded_viewer_close.py` [float] checks that `floatPane` returns within 100 ms. On GitHub runners it measured 40–77 ms in the M845 gates of 2026-12-14 (`.local/tmp/m845-g28..g40` logs), and 81.6–135.5 ms in the F11 - Texture Painting gates of 2026-12-22 (`.local/tmp/f11-gui18.log`, `f11-gui-157961323912.log`, `f11-gui-157977585242.log`). The time after the float stayed at 50–75 ms, so the extra cost is inside `floatPane` itself.

The user chose to ship F11 with this check failing and fix it afterwards (2026-12-22). The merge of main into F11 (M635, M590, M720, M958) changed no float code. Candidates are F11's own commits and the main merges between those dates (M879, F25 - Overlay Flow, M734, M363, M868, M367). The F11 path presents on the main thread (`Gui/ScenePresentWindow.cpp`), so no present thread is joined.

Approach: bisect by running m709 alone (`--from-run <gate run> --gui`) against gate AppImages from that window, or profile `floatPane` (top-level window creation, the reparent of the native present container) locally from a gate AppImage. Fix the cause and keep the 100 ms limit.

Sightings against the 100 ms limit (inbox, 2026-12-22/23):
- F11 - Texture Painting release gate rerun 51363616289 (bbc58f4d8b): floatPane 123.7 ms.
- F11 - Texture Painting release gate 51318715457 (e1ff48da06): floatPane 126.4 ms.
- F11 - Texture Painting release gate 51224338280 (04d6f34e14): floatPane 137.5 ms.

Blocked on: F11 - Texture Painting landing (Deps M879), and the bisect or profile above naming the cause.
