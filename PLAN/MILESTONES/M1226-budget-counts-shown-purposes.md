# M1226 - Budget Counts Shown Purposes

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Tagged by the user's direction (2027-01-02).

Follow-up from M798 - Forest Scale Viewer Benchmark (report `tools/bench/forest/REPORT.md` on branch milestone/m798-forest-scale-viewer-benchmark; VM runs 2 and 3, 2027-01-02, RTX 3090).

- Goal: make the polygon budget count and mask what Storm actually draws for the viewer's purpose toggles. When a prim has a `proxyPrim` and both purposes are shown, either count the render geometry or draw only the proxy, following usual proxy semantics (a design point to settle). Then the budget's limit bounds the real draw.
   - Evidence: the budget counted 49,048,576 polygons on a 10^12-triangle stage, exactly proxies plus terrain. It reached its 10M limit at 186,488 resident trees (186,488 × 48 + 1024² = 10,000,000). Purposes shown were [true, true, true]. Storm drew 3 items per resident instance (559,465). `notDrawn()` in `Gui/SceneDrawBoxes.cpp` skips render and guide. The resulting ~1.9×10^11-triangle draw reads an impossible 4.85 ms of GPU time (run 2) and no timer at all with culling off (run 3).
   - Expected gain: forest Budgeted becomes a real ~10M-polygon draw, far below the failing range, and gives the first valid forest Geometry number. The same applies to any asset with render and proxy purposes.

Blocked on: nothing; elaborate at claim.

The user chose to hold M798 - Forest Scale Viewer Benchmark until this lands, then re-run the forest (2027-01-02).
