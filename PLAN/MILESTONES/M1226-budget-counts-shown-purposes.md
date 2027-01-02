# M1226 - Budget Counts Shown Purposes

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Follow-up from M798 - Forest Scale Viewer Benchmark (REPORT.md, VM runs 2-3, 2027-01-02).

Goal: the polygon budget counts, and its mask covers, exactly what Storm draws for the purposes shown. Today `notDrawn()` (`Gui/SceneDrawBoxes.cpp:217-239`) always prunes render and guide, whatever the toggles say. On the forest it counted 49,048,576 polygons (proxies plus terrain) while Storm drew Branches, Leaves and Proxy for each of 186,488 resident trees, about 1.9×10^11 triangles. A render gprim outside an instancer never becomes a unit either (`unitStep()`, :364), so the budget can never demote it. Purposes follow UsdImaging's render tags: geometry always, and proxy, render and guide each when shown. `proxyPrim` has no effect on drawing or counting.

## Scope
**In:**
- `SceneDrawBoxes` takes the shown purposes and applies them to counting, units and budget-box bounds.
- `SceneViewport` passes Storm and the budget one shared set of purposes.
- gtests, plus a GUI regression that compares the budget with what Storm draws.
**Out:**
- The forest VM re-run (M798 - Forest Scale Viewer Benchmark).
- Storm drawing only the budget's residents (M1209 - Storm Draws Only The Budget).
- Demoting render to proxy before a box, as an LOD step (a new stub if the user wants it).
- Framing's default+proxy bbox caches (`Gui/SceneViewport.cpp:6263`, `:10691`).
- Native (GeoDetail) units, which have no purposes.
- Changing the viewer's default purposes (see Decisions).
**Edge cases:**
- A prim with no proxy counts its own purpose. Default geometry always counts.
- Guide counts when it is shown or when the stage editor forces it (`SceneViewport.cpp:3716`).
- An inherited purpose under a parent of another purpose resolves the way Hydra resolves it, checked by P2.T2.
- Changing purposes recounts and re-solves. A time or camera change alone does not.
**Assumptions:**
- Storm's `itemsDrawn` rises with resident instances times the prototype items shown. M798 saw 3 per tree; P2.T2 confirms this on the small stage before asserting it.

## Phase 1226.1: Purpose-aware budget
- [x] M1226.P1.T1 — Count and unit the prims of the shown purposes
  - files: Gui/SceneDrawBoxes.h, Gui/SceneDrawBoxes.cpp
  - approach: Add `Purposes {proxy, render, guide}` (all true by default) and `setPurposes()`, which bumps `_generation`, `_drawnGeneration`, `_contentGeneration` and `_editGeneration` as `setRules()` does (:735-749). Carry it in `Request` and pass it to `notDrawn()` from `subtreeFaces()` (:298), `prototypeFaces()` and `unitStep()` (:364). Prune a purpose only when it is hidden. Resolve the effective purpose as UsdImaging feeds Hydra. Read `usdImaging/usdImaging/dataSourcePrim.cpp` in a full OpenUSD checkout, because `.local/tmp/openusd-v25.08` has only imaging and usdImagingGL. `HdFlattenedPurposeDataSourceProvider` has the prim's own purpose win over its parent's. Cite the source in a comment.
  - verify: P1.T3's cases; syntax-check.py on both files
  - size: M
- [x] M1226.P1.T2 — Bound budget and level boxes by the shown purposes
  - files: Gui/SceneDrawBoxes.cpp
  - approach: Build the `UsdGeomBBoxCache` purpose lists at :2439 and :2837 from `Purposes` (default plus each shown purpose) instead of `{default, proxy}`, so a box bounds the geometry it stands in for. Reset `_bboxCache` when the purposes change.
  - verify: a SceneDrawBoxes_Test case: a render mesh bigger than its proxy widens the row box only while render is shown
  - size: M
- [x] M1226.P1.T3 — gtests for purpose counting
  - files: Tests/SceneDrawBoxes_Test.cpp
  - approach: Follow `MeshesCountFacesCurvesSegmentsAndPointsPoints` (:581) and `AnInstancerIsOneUnitWithItsPrototypesAndInstanceArrays` (:613). Cases: one mesh per purpose under each combination of toggles; forest-shaped prototypes (Render/{Branches, Leaves} render with proxyPrim to Proxy) counting Proxy + Branches + Leaves per instance when both are shown; a standalone render gprim becoming a unit only when render is shown; `setPurposes()` moving the content generation; a nested-purpose prim. Old gtest: no GTEST_SKIP, only INSTANTIATE_TEST_CASE_P.
  - verify: `build.sh fast --quick --tests SceneDrawBoxes` passes
  - size: M
- [x] M1226.P1.T4 — One purpose set for Storm and the budget
  - files: Gui/SceneViewport.cpp, Gui/SceneViewport.h
  - approach: Add one helper that returns the effective purposes (showProxy, showRender, and showGuidePurpose OR the editor's `showsGuidePurpose()`). Fill `UsdImagingGLRenderParams` from it (:3713-3716), and call `boxes->setPurposes()` and `standInBoxes->setPurposes()` beside `setRules` and `setTime` (:4452, :6581, :6598). A purpose toggle (`setShowPurposes`, :22843) then re-requests the budget.
  - verify: scene_viewer_budget.py and m625_geo_budget.py still pass under gui-local.sh
  - size: M

## Phase 1226.2: Storm parity regression
- [x] M1226.P2.T1 — Publish Storm's draw counts to scripts
  - files: Gui/SceneViewport.cpp, Gui/SceneDrawTiming.cpp
  - approach: While `natronSceneRecordBudget` is set, enable HdPerfLog and publish `natronSceneStormCounts` {itemsDrawn, totalItemCount} after each Storm frame. Reuse the counter names in `noteHydraFrame()` (SceneDrawTiming.cpp:250-256), and don't require NATRON_BUDGET_PROFILE.
  - verify: a script reads non-zero counts on scene-reference.usda
  - size: M
- [x] M1226.P2.T2 — Budget vs Storm on a small forest
  - files: Tests/gui/scene_budget_purposes.py
  - approach: Generate with pxr: a PointInstancer of 40 instances of 2 forest-shaped prototypes (render ~2k tris with proxyPrim, proxy 48 quads), a terrain mesh, one guide mesh and one render mesh with no proxy. Draw in Geometry with a limit that leaves part resident. For each purpose combination, once settled: (a) the budget's drawn faces equal the faces the script computes with pxr from the shown purposes and the budget's published mask; (b) `drawn <= limit`; (c) Storm's itemsDrawn equals the item count expected from resident instances and shown purposes. The script also asserts that a purpose-blind count (proxies plus terrain only) is wrong for [true, true, true], which is what fails on main.
  - verify: passes under gui-local.sh on this branch and fails on a main AppImage (record both in Decisions)
  - size: L

**Verification gate:** `build.sh fast --tests --gui` on the Feature integration branch. It must show:
- SceneDrawBoxes_Test passing.
- scene_budget_purposes.py, scene_viewer_budget.py and m625_geo_budget.py passing.
- scene_budget_purposes.py's failure on main recorded.

There are no GPU-host timing lines. The forest re-run stays with M798.

## Decisions
- 2027-01-02 — Elaboration: count exactly the shown purposes, as UsdImaging's render tags do (geometry always; proxy/render/guide when shown); `proxyPrim` does not change drawing or counting (usdImagingGL/engine.cpp:2356-2373). Not in scope, possible later stubs: changing the viewer's default purposes; demoting render to its proxy before a box as an LOD step.
- 2027-01-02 — Gate: remote run 53283566610 on 2a59c55db9 (milestone/m1226-budget-counts-shown-purposes): SceneDrawBoxes_Test passes; scene_budget_purposes.py 65/65, scene_viewer_budget.py 270/270, m625_geo_budget.py 18/18. On an AppImage without this branch (M1225's, from the F60 base) scene_budget_purposes.py fails: the budget counts 2176 faces (proxies and terrain only) where 74776 are shown, the same 2176 for every purpose combination, and no Storm counts are published (27 checks pass, then a timeout). Storm's itemsDrawn counter carries a 32-bit wrap from UsdImaging's HdSt_PipelineDrawBatch::DrawItemInstanceChanged (uint32 difference); read modulo 2^32. scene_viewer_budget.py updated for M679 - Viewer Budget Orbit Performance's 10M default and camera-idle rule.
