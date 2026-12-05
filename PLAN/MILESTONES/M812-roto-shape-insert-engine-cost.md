# M812 - Roto Shape Insert Engine Cost

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Make adding or deleting one Roto shape cost the same however many shapes the node already holds. M508 - Incremental Roto Dope Sheet Rows made the Dope Sheet rows incremental, but its 200-shape loop (`Tests/gui/m508_roto_dope_sheet_rows.py`, Node Graph tab in front) still showed the engine cost of adding the Nth Roto Bezier growing at O(N) or worse, and deleting 50 of 200 shapes took 7001 ms (about 140 ms each) with no paint between. The work is to profile that loop, find what scales with N, and make per-shape insert and delete flat in N.

Blocked on: a profile of the 200-shape add/delete loop. The candidates below were read from code, not profiled, so the first step of elaboration is the profile; the fix tasks follow what it finds.

Candidates (read from code, unmeasured):
- `generateUniqueName` (`Engine/RotoCurveContext.cpp` ~444-464) tries Bezier1, Bezier2, ... with a full `getItemByName` scan each (~2778-2789): O(N^2) per add.
- Per-item internal nodes created by `RotoContext::onItemCreated` (`Engine/RotoContext.cpp` ~154).
- `refreshRotoPaintTree` calling `refreshNodesConnections` on all N items (~3641-3643).
- Each `evaluateChange` (`Engine/Bezier.cpp` ~3160, ~4037, ~4134) rebuilding `getContentHash` over every item (`Engine/RotoCurveContext.cpp` ~2846, `Engine/RotoLayer.cpp` ~149).
- The viewer's `RotoCurveInteract::drawOverlay` (~3321-3349) draws every Bezier per redraw; this overlaps M766 - Roto Overlay Draw Speed, which owns the draw side.

Acceptance sketch:
- Per-shape add and per-shape delete time in the 200-shape loop is flat in N (last 50 within a small factor of the first 50).
- Deleting 50 of 200 shapes takes a small fraction of the 7001 ms measured.
- Project load/save, render output and shape naming behaviour are unchanged.

## Scope

**In:**
- Profile the add/delete loop and remove the engine costs that scale with N (candidates above).
- Extend `Tests/gui/m508_roto_dope_sheet_rows.py`'s measurement, or a sibling script, to assert flat per-shape cost.

**Out:**
- Dope Sheet row cost (M508 - Incremental Roto Dope Sheet Rows).
- Overlay draw cost per redraw (M766 - Roto Overlay Draw Speed).

**Assumptions:**
- Epic E6 - Render Performance; depends on M508 - Incremental Roto Dope Sheet Rows.
- Unconfirmed: which candidates dominate; the profile decides. Profiling runs on the cloud GPU VM or in the container per the project's bench rules, not on the dev host.
