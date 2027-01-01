## Pending

### 2026-12-31T23:00:00Z — info
- refs: M1191
- Pre-existing GUI-script failure for M1191 - Gate Flakes Round 6 (not a flake: deterministic). `Tests/gui/scene_armed_pick.py` fails "the Scene Graph panel lists the scene" on the M927 gate (run 53068786340) and identically on the M679 AppImage (5ed18b618a), which has no M927/F59 code. The Scene Graph panel starts hidden and is not in the default layout (`Gui/GuiPrivate.cpp:498`); a hidden panel defers reading its rows (`Gui/SceneGraphPanel.cpp:2692`), so the tree has 0 rows and the script never docks it. Likely fix: dock it first with a pane split + `app.moveTab("sceneGraph", …)` as `Tests/gui/m600_nodes_selection.py:388-401` does. Found by natron-executor-2 while gating M927 - Asynchronous Viewer Hover Picks, which dropped the script from its gate.

