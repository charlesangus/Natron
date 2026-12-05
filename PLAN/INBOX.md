## Pending


### 2026-12-05T15:40:00Z — change-request
- refs: M508
- New E6 stub, "Roto Shape Insert Engine Cost". Found in M508 - Incremental Roto Dope Sheet Rows: with the Dope Sheet rows made incremental, adding the Nth Roto Bezier still costs O(N) or worse in the engine, and deleting 50 of 200 shapes took 7001 ms (~140 ms each) with no paint between. Candidates (read from code, not profiled): `generateUniqueName` (`Engine/RotoCurveContext.cpp` ~444-464) tries Bezier1, Bezier2, ... with a full `getItemByName` scan each (~2778-2789), O(N^2) per add; per-item internal nodes from `RotoContext::onItemCreated` (`Engine/RotoContext.cpp` ~154); `refreshRotoPaintTree` calling `refreshNodesConnections` on all N items (~3641-3643); each `evaluateChange` (`Engine/Bezier.cpp` ~3160, ~4037, ~4134) rebuilding `getContentHash` over every item (`RotoCurveContext.cpp` ~2846, `RotoLayer.cpp` ~149). The viewer's `RotoCurveInteract::drawOverlay` (~3321-3349) also draws every Bezier per redraw (overlap with M766 - Roto Overlay Draw Speed). Goal: per-shape insert and delete cost flat in N; profile first, then fix. Reuse `Tests/gui/m508_roto_dope_sheet_rows.py`'s 200-shape add/delete loop (Node Graph tab in front) as the measurement.



### 2026-12-05T14:50:00Z — change-request
- refs: M766
- New milestone, "Roto Selection Redraw Keeps Unchanged Runs" (E23, F25 candidate). Found in M766 - Roto Overlay Draw Speed's profile: on the no-warp path, the redraw where the roto selection changes rebuilds and re-uploads every draw-list run after the first changed shape. Selection is part of each shape's signature (`Engine/RotoCurveInteract.cpp` ~3305, ~3335–3377), each selected shape gets its own run (~3844), and run caches are matched by position (`Engine/OverlayDrawListPen.h` ~242–252), so selecting one shape shifts every later run's hash. Goal: key run caches by content (e.g. first/last shape identity plus signature) so a selection change rebuilds only the runs whose shapes changed. Verify with a `RotoCurvesOverlayCache_Test` case: with 500 shapes, selecting one rebuilds at most the runs touching it (upload counter), and the overlay stays pixel-identical.
