## Pending
### 2026-12-29 — change-request
- refs: M1096
- from: cat-plan (reported by natron-executor-2, 2026-12-28)
- For natron-executor-4: add `USDTexturePaintPart2.AFailedDirectPaintCatchesUpTheStrokesReplayedWhileItRan` to M1096 - Gate Flakes Round 4's sightings and move the USDTexturePaint suites out of its Out list, since this one still flakes after M1015 - Gate Flakes Round 3. It failed and passed on retry in two gates: M1133 - Anchor UAT Round 2 Fixes gate 3 (run 52192100134) and M872 - User Knob Sliders And Folding gate 3 (run 52307272566). Neither branch touches USD texture paint. Failing check: "the render reads what the baker published", expected value 0, which suggests timing between the failed direct paint and the replayed strokes.

- **2026-12-28 · change-request · refs: M1111** For natron-executor-4: add these sightings to M1111 - m404 Seek GUI Stall. F35 - Pyro's final gate on cc3753c4f5 (main merged up to M1130): `Tests/gui/m404_geo_solver.py` failed one check per run, a different one each time: run 52362994619 "[cancel] the GUI thread never stalls for 100 ms or more" at 108.2 ms; GUI-only rerun 52397658763 "[seek] ..." at 100.0 ms. All other 152 checks passed both times.
### 2026-12-27T20:00:00Z — change-request
- refs: M1096
- For natron-executor-4: add `LiveTextureUdimTest` to M1096 - Gate Flakes Round 4's sightings and move it out of its Out list, since it still flakes after M1015 - Gate Flakes Round 3. It failed once and passed on retry in M787 - Align And Distribute's gate 7 (run 52050766479) and in the F32 sync gate on 2026-12-26; also in M294 - ZDefocus Engine Revisit gate37 (run 52109118359).

### 2026-12-27T20:00:00Z — change-request
- refs: M1111
- For natron-executor-4: add this sighting to M1111 - m404 Seek GUI Stall. F35 - Pyro's Feature gate (run 52127097020, 32247b13d7): `Tests/gui/m404_geo_solver.py` "[seek] the GUI thread never stalls for 100 ms or more" failed at 145.6 ms; it passed at 70.7 ms on run 52007104960 and passed on 52048115633.

## Applied

### 2026-12-27 — follow-up: Export node target paths retarget on paste
- type: change-request
- refs: M1094
- In M1094 - Export Prefix Follows Renames, copy+paste and Duplicate now retarget a curve node's Export Prefix to a node pasted alongside it (user decision, `KnobHolder::onNodesPasted` -> `Follower::retargetPasted`). The curve Export node's own Targets paths (e.g. `Transform1.translate`) are still not rewritten on paste, so a pasted Export keeps driving the original. Apply the same rewrite to Export Targets (and curveNet()/Fetch Knob source paths if they behave the same), only for nodes in the paste.
- applied 2026-12-27: added as M1094.P1.T4 in M1094 - Export Prefix Follows Renames.

### 2026-12-27 — follow-up: GUI script for export prefix after a node-graph paste
- type: change-request
- refs: M1094
- Deferred from the M1094 - Export Prefix Follows Renames review (PR #868, finding 1). The node graph's own copy/paste, duplicate and clone paths now refresh read dependencies through `KnobHelper::refreshReadDependencies`, but that code lives in Gui/ (NodeGraphPrivate10.cpp, NodeGraph40.cpp, NodeGraph45.cpp) and no gtest can drive it; the gtest covers only the script graph-op replay. Add a Tests/gui script: copy a curve network together with its export target, paste it, rename the pasted target, and check the pasted network's Export Prefix follows and drives the pasted node (also for Duplicate and Clone).
- applied 2026-12-27: added as M1094.P1.T3 in M1094 - Export Prefix Follows Renames.
