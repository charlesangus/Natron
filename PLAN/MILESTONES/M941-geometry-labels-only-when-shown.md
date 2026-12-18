# M941 - Geometry Labels Only When Shown

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Request from natron-executor-6, 2026-12-16 (refs M868 - Scene Sync Lock Narrowing). No UAT is needed.

M868 moved the scene index's snapshot and diff out of the viewer's exclusive stage lock. On a 1M-point move, though, `GeoDisplay::editStage` still holds the lock for about 428 ms. Almost all of that is `collectLabels` (`Gui/GeoDisplay.cpp`, body ~1348-1409, called ~3461). `labelOwed[k] = detailsChanged || ...` (~3340) is true on every new detail, whether or not any label marker is shown, and every marker defaults to hidden (`Engine/ViewerMarkers.h:86`). So every cook walks all points, every quad's `primitiveCentre`, and every vertex, about 9M `pointPosition` reads, only to throw the anchors away.

Acceptance sketch:
- `collectLabels` runs only for markers that are shown.
- On a 1M-point move with every marker hidden, `GeoDisplay::editStage`'s lock time drops by almost all of the 428 ms.
- Shown labels are unchanged.

## Scope

**In:**
- Collecting labels only for markers that are shown.
- Considering building shown-marker labels before the lock (in `prepareEdits`).
- Dropping the previous snapshot, convert and detail after the lock is released rather than inside `editStage` (costs a few ms).
- Measuring with M868's `GeoDisplayMarkersTest.APreparedMoveLeavesOnlyTheCommitToTheEdit`, which now reports the commit and the rest of the edit separately.
