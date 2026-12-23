# M1011 - SDF Viewer Display Fixes

The scene viewer draws native SDF (level-set) VDB volumes wrongly: after VDB From Polygons, and badly after VDB Combine union, intersection and difference, while VDB Convert → polygons on the same grid looks right (user report, 2026-12-22, native primitive sources). A read-only diagnosis on `origin/main` 93424c738d found that the viewer meshes the grid the same way VDB Convert does: `VolumeToMesh` at isovalue 0 with the same winding (`Engine/Geo/GeoVDBDisplayMesh.cpp` ~57/76, `Engine/Geo/GeoVDBConvert.cpp` ~729/761), and the cache key covers every leaf value (`Engine/Geo/GeoVDB.cpp` ~101-227). The user clarified (2026-12-22) that the viewer draws junk, a dense pile of overlapping nonsense polygons, not another node's result. VDB Combine deep-copies its inputs and resamples mismatched transforms (`VDBCombine.cpp` ~119, ~284), so the grids look sound. The lead suspect is the hand-off to Storm: `SurfacePrimSource` (`Gui/GeoDisplay.cpp` ~2382) is edited in place. `set()` swaps the points and topology under a mutex while Storm reads primvars and topology in separate `Get` calls, and the dirty notice is queued separately (`authorSurface` ~2639). A sync that runs across a swap can pair one mesh's topology with another's points. If the notice is consumed by that same sync, the junk stays. This milestone first reproduces the junk and finds the stage that corrupts it, then fixes it, plus the smaller display bugs the diagnosis found. Line numbers are from 93424c738d; re-grep before editing.

## Scope

**In:**
- A repro of the junk under Xvfb that finds the stage where the drawn mesh diverges.
- Consistent hand-off of isosurface points and topology to Storm.
- A mesher-level comparison: viewer display mesh vs `geoSdfToPolygons` for a VDB From Polygons sphere and for union, intersection and difference of two overlapping spheres.
- The lost-request race in `GeoVDBDisplayMesher::request`.
- A different node's mesh shown at the same prim path while a new one is pending.
- Viewer adaptivity set to 0 to match VDB Convert, with the 10M-voxel auto-raise removed.
- Several level-set grids on one volume merged into one display mesh, if confirmed.
- A GUI regression script for the Combine chains.

**Out:**
- Changes to VDB From Polygons, VDB Combine or VDB Convert output: their grids are correct per the diagnosis. If P1 proves otherwise, stop and record a decision before touching them.
- The USD level-set display path (`LevelSetFields.cpp`, M720 - Level-Set Isosurface Display), apart from the transform check in 1011.3.T2.
- Render delegate output.

**Edge cases:**
- Edits to the same node while a new mesh is pending keep the previous mesh on screen (user, 2026-12-22). A different node's mesh is never shown; the viewer draws nothing for that volume until its own mesh lands.
- A request for the mesh currently being built, arriving after a request that aborted it, must re-queue it rather than drop it.
- Large grids at adaptivity 0 mesh more slowly. Meshing stays async and cancellable, so the UI never blocks (ui-responsive rule).

**Assumptions:**
- VDB From Polygons and VDB Combine both output prims under `/geo` with a grid named `surface` (`GeoVDBConvert.h` `distanceName`), so their display meshes share a prim path. The diagnosis did not check exact path equality; 1011.2.T2 confirms it.

## Phase 1011.1: Repro

- [x] M1011.P1.T1 — Compare viewer SDF meshes with VDB Convert's for CSG results
  - files: Tests/GeoVDBDisplayMesh_Test.cpp
  - approach: Build two overlapping sphere level sets with the same code VDB From Polygons uses (grep `GeoVDBConvert.h`). Combine them with the VDBCombine union, intersection and difference operations (grep `Engine/Nodes/Geometry/VDBCombine.cpp` for the shared helper; call it, don't re-implement the CSG). For the single sphere and each result, mesh with `geoMeshVDBForDisplay` at adaptivity 0 and with `geoSdfToPolygons`, and compare point count, polygon count and bounds within a voxel. These cases should pass, which shows the mesher itself is sound. Record the outcome as a milestone decision. If any case fails, the mesher or the CSG is at fault: record that and ask the PM to re-plan before P2. Bundled gtest is old: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - verify: the new tests build and their results are recorded in `## Decisions`.
  - size: M
  - notes: tests ViewerMatchesConvertFor{APolygonSphere,SdfUnion,SdfIntersection,SdfDifference} in b2bebcc9b8 (CSG through public VDBCombine::apply). Point-count equality may differ for a non-bug reason (geoSdfToPolygons appends its own points); check before reading a failure as a mesher bug.

- [x] M1011.P1.T2 — Reproduce the junk and find which stage corrupts it
  - files: Tests/gui/m1011_sdf_junk_repro.py (model on Tests/gui/f22_sdf_display.py), a test-only accessor in Gui/GeoDisplay.cpp if Python can't read the overlay prim
  - approach: Build sphere → VDBFromPolygons, then VDBCombine union, intersection and difference with a second, offset sphere. View each node, then edit it while meshing runs: move sphere B, change the voxel size, switch operations, and toggle between nodes. After each idle, read the isosurface prim the viewer serves (points, faceVertexCounts, faceVertexIndices) and check that every index is below the point count and that the counts sum to the index count. Check the arrays match the mesher's cached mesh, and that the point count and bounds match `geoSdfToPolygons` of the same grid. Take a screenshot at each step. Record which stage diverges in `## Decisions`: grid, mesher, `surfaceArrays`, the overlay hand-off, or only what Storm draws while the served arrays are consistent. This is a checkpoint: if the cause is none of the tasks below, the PM re-plans Phase 1011.2 before going on. Follow the PySide wrapper-lifetime rules and pre-seed checkForUpdates=false.
  - verify: the script reproduces the junk on main (screenshot shared with the user) and the finding is recorded.
  - notes: script + test-only probe (`GeoDisplay::probeSdfSurfaces`, SceneViewport `natronGeoSdfProbe*` properties, a set()/read version check on SurfacePrimSource) in b2bebcc9b8. Gate g1 running on the lane.

## Phase 1011.2: Show the right mesh

- [x] M1011.P2.T4 — Hand Storm each isosurface as one consistent snapshot
  - files: Gui/GeoDisplay.cpp (`SurfacePrimSource` ~2382, `authorSurface` ~2639), Tests/GeoDisplayMarkers_Test.cpp
  - approach: Do this if 1011.1.T2 places the divergence at the overlay hand-off or in Storm. Stop mutating a served data source's arrays in place. Hold the arrays in an immutable `shared_ptr<const SurfaceArrays>`, and on a mesh change build a new `SurfacePrimSource` and re-add the prim (`PrimsAdded` on an existing path replaces its source), so every `Get` reads one snapshot. The transform-only change can stay a dirty notice on the xform locator. Check the guide prims edited in place the same way (`GuidePrimSource`) and apply the same fix if they carry topology. If 1011.1.T2 places the fault elsewhere, record that and cancel this task.
  - verify: gtest: swap the meshes of a served isosurface many times while another thread reads its primvars and topology through the scene index; every read pair is consistent (indices below the point count, counts summing to the index count). 1011.1.T2's script shows no junk.
  - notes: ab01d14df6. Each isosurface and guide mesh change builds a fresh immutable source and re-adds the prim, so Storm resyncs from one snapshot. Tests NewIsosurfaceMeshIsAddedAgainAsAFreshSource and IsosurfaceReadsStayPairedWhileItsMeshIsSwapped. Verify at gate g4.

- [x] M1011.P2.T1 — Fix the lost-request race in the display mesher
  - files: Engine/Geo/GeoVDBDisplayMesh.cpp, Engine/Geo/GeoVDBDisplayMesh.h, Tests/GeoVDBDisplayMesh_Test.cpp
  - approach: In `GeoVDBDisplayMesher::request` (~339-346), a request that excludes the in-flight key K1 sets `_abort`. A later request that includes K1 again drops it from the queue as "current", but leaves `_abort` set, so the worker aborts K1 (~409-413) and never re-queues it. When a request names the in-flight key, clear the pending abort, or re-queue the key once the abort is taken; choose whichever keeps the existing ordering semantics. Add a gtest modelled on `LaterRequestsReplaceEarlierOnes` (~233): hold K1 in the start hook, request {K2} and then {K1}, release, and expect K1 to land and the landed count to advance.
  - verify: the new gtest passes and fails with the fix reverted; the existing GeoVDBDisplayMesh tests pass.
  - size: M
  - notes: 65835cdf27, test RequestNamingTheMeshInProgressKeepsIt. A narrower race remains, where the worker has already taken the abort before the re-request arrives: the first request legitimately aborted K1, so it was left. Verify pending the phase gate.

- [x] M1011.P2.T2 — Never show another node's mesh while a new one is pending
  - files: Gui/GeoDisplay.cpp, Tests/GeoDisplayMarkers_Test.cpp
  - approach: At ~4646-4654, a volume waiting for new meshes keeps drawing the meshes it already has, matched by prim path. First confirm that VDB From Polygons and VDB Combine outputs share a path. Then track which source node (or detail identity) the held mesh belongs to. Keep showing it only while the pending request is for the same source node; when the viewed node changes, drop it and draw nothing for that volume until its mesh lands. Keep the refresh gates (~3820, ~4140) firing when the mesh lands.
  - verify: gtest: display node A's SDF, switch to node B with the same prim path while B's mesh is held, and nothing is drawn for that path until B lands; a same-node edit keeps the old mesh until the new one lands.
  - notes: ab01d14df6. VDBFromPolygons and VDBCombine outputs are both `/geo/volume_0`. A held mesh records its source node (readDetail gains an optional NodeWPtr*). Tests AnotherNodesIsosurfaceIsNotShownWhileItsOwnIsMeshed and AnEditOfTheSameNodeKeepsItsIsosurfaceWhileTheNewOneIsMeshed. Verify at gate g4.

- [x] M1011.P2.T3 — Match VDB Convert's adaptivity in the viewer
  - files: Engine/Geo/GeoVDBDisplayMesh.h, Engine/Geo/GeoVDBDisplayMesh.cpp, Tests/GeoVDBDisplayMesh_Test.cpp
  - approach: Set the display adaptivity to 0 (~48-51) and remove the raise to at least 0.3 above 10M active voxels (~189-199), so the viewer shows exactly VDB Convert's output (user, 2026-12-22). Update or remove the adaptivity tests that assert the old values. Keep the cache key's adaptivity component, so cached meshes from before the change aren't reused.
  - verify: GeoVDBDisplayMesh tests pass; the 1011.1.T1 comparison holds at the viewer's default adaptivity.
  - notes: 65835cdf27. Viewer-vs-convert tests now mesh at the default adaptivity. `geoVDBDisplayAdaptivity` keeps an unused grid parameter, because its callers are in GeoDisplay.cpp, which a parallel task was editing. Verify pending the phase gate.

## Phase 1011.3: Remaining suspects

- [x] M1011.P3.T1 — Mesh each level-set grid of a volume the way VDB Convert does
  - files: Gui/GeoDisplay.cpp, Engine/Nodes/Geometry/VDBCombine.cpp, Tests/GeoDisplayMarkers_Test.cpp
  - approach: At ~2997-3005 and ~2132-2150 the viewer meshes every level-set grid on a volume into one display mesh. Check whether VDBCombine removes the consumed B prims or grids from its output. If B survives, its sphere is drawn over the CSG result. That is a VDBCombine output bug: fix it there so the output holds only the result, as VDB Convert's group selection assumes. If the output is already clean, record that in `## Decisions` and change nothing.
  - verify: gtest: VDBCombine difference of two spheres yields one level-set grid, and the viewer display mesh's bounds match `geoSdfToPolygons` of that grid.
  - size: M

- [x] M1011.P3.T2 — Check the volume transform for USD-placed SDFs
  - files: Gui/GeoDisplay.cpp (~3002/3010), Engine/Nodes/Geometry/GeoSceneIndex.cpp (~1575), Engine/Nodes/Geometry/GeoUsdConvert.cpp (~797-805, 2384-2390, 4128-4149, 5075-5077), Tests/GeoDisplayMarkers_Test.cpp
  - approach: The viewer meshes the detail-space grid and then applies the prim's world transform, while the USD path moves grids into prim space first and authors that transform only in that case. With `placeAtSource` on, or with `unsourcedToPrim` not identity, the transform may be applied twice. Write a gtest with a transformed USD source prim. If the displayed bounds differ from the transformed `geoSdfToPolygons` bounds, apply the transform once, consistent with the staged path.
  - verify: the gtest passes, displayed bounds within a voxel of the reference.
  - size: M

## Phase 1011.4: GUI regression

- [x] M1011.P4.T1 — GUI script for SDF combine display
  - files: Tests/gui/m1011_sdf_combine_display.py (extend 1011.1.T2's repro script into the regression, or fold it in)
  - approach: Keep 1011.1.T2's edit-while-meshing steps and its consistency checks. Sphere → VDBFromPolygons, then VDBCombine union, intersection and difference with a second, offset sphere. For each node, view it, wait for the mesher to go idle, and compare the drawn point count and bounds with VDBConvert → polygons of the same node. Then toggle the viewer quickly between the nodes several times, wait for idle, and repeat the comparison. Follow the PySide wrapper-lifetime rules (no parentItem()) and pre-seed checkForUpdates=false.
  - verify: the script passes in a remote `--gui` gate.
  - notes: 562b46e4e2 replaces the repro script, which was renamed into this one. Milestone gate g5 is running.
  - size: M

**Verification gate:** all GeoVDBDisplayMesh, GeoDisplayMarkers and GeoSceneIndex gtests pass in full ctest; a remote gate with `--gui Tests/gui/m1011_sdf_combine_display.py Tests/gui/f22_sdf_display.py` passes; Xvfb screenshots of union, intersection and difference next to their VDB Convert polygon output, taken after the edit-while-meshing steps, show no junk and are shared with the user and approved; PR CI green.

## Decisions

- 2026-12-23 — Review round 1 (Claude opus; Codex exhausted) found 1 major and 7 minor issues. 7 were fixed in fe6ac891ea:
  - re-queue of an in-flight key whose abort was already taken;
  - the probe is off until requested and leaves the LRU order untouched;
  - an unknown-source mesh is dropped while a new one is pending;
  - the `grid` parameter of `geoVDBDisplayAdaptivity` is removed, and a guard stops a voxel-count raise;
  - guide re-adds are counted separately from rebuilds.

  One was declined: adaptivity 0 now also covers the USD level-set path (`LevelSetDisplay.cpp`). That follows the user's decision that the viewer meshes SDFs at adaptivity 0 to match VDB Convert, so the Scope `Out` line for that path is narrowed to "except the shared adaptivity".

- 2026-12-23 — Gate g6 on 562b46e4e2 is green apart from a known MoonRay abort flake, which went to the inbox for M906 - Gate Flakes Round 2. The GUI regression passed 176 of 176 checks, every step shows "DIVERGENCE: none", and f22_sdf_display passed 29 of 29. Gates g2 and g5 died on the Tests link OOM (M916 - Tests Link Runner OOM). PR #772 is open as a draft.

- 2026-12-23 — P3 checks found no bugs; guard tests were added instead.
  - **P3.T1:** VDBCombine's output is already clean. It builds from input 0 (`VDBCombine.cpp:681`), swaps the result into A's prim (:405/:425), and deletes the combined B prims when B is unconnected (:432-436). Guarded by `SdfDifferenceIsOneLevelSetDrawnAsConvertMeshesIt`.
  - **P3.T2:** the transform is correct. The viewer converts with `placeAtSource` off (`GeoDisplay.cpp` ~3967/4099, `GeoViewerLayer.h:87`), so the grid is never moved into prim space and the transform is applied once. Guarded by `LevelSetReadFromATransformedUsdPrimIsDrawnWhereConvertPutsIt`.

- 2026-12-23 — P1 results (gate g3, run 51252181923, b2bebcc9b8+1256c925ae):
  - **P1.T1:** the viewer mesher matches `geoSdfToPolygons` for a sphere and for union, intersection and difference, so the mesher and the CSG are sound.
  - **P1.T2:** the junk reproduces after edits made while meshing (difference after a voxel-size change, intersection after an operation switch, difference after toggling with an edit). In every failing step:
    - grid, mesher, `surfaceArrays` and the served prim arrays are all consistent and byte-identical to the reference;
    - the last points and topology reads Storm made were of the same `set()` version;
    - yet 10-23% of the drawn pixels are wrong: a fan of long triangles.
  - So the corruption is downstream of the served data source. Storm is drawing a mix it cached from earlier syncs: the in-place `set()` and its separate dirty notice leave one of its primvars or its topology stale.
  - Next: P2.T4 (fresh data source per mesh, re-added prim) is the fix. P2.T1 and P2.T3 run alongside it, and P2.T2 is folded into P2.T4's agent because both edit `GeoDisplay.cpp`.

- 2026-12-22 — Claimed by natron-executor-2 at the user's request, an exception to that PM's no-new-work stop. No other doing row's unchecked tasks touch its files.

- 2026-12-22 — (user) The viewer meshes SDFs at adaptivity 0, matching VDB Convert; the 10M-voxel auto-raise goes.
- 2026-12-22 — (user) While a mesh is pending, the old mesh stays only for edits to the same node; a different node's mesh is never shown.
- 2026-12-22 — (user) The broken display is junk, a dense pile of overlapping nonsense polygons, not another node's result. 1011.1.T2 and 1011.2.T4 were added for it. The stale-mesh and lost-request fixes stay as bugs the diagnosis found, but they are not the cause of this report.
- 2026-12-22 — The user's sources were native primitives, so 1011.3.T2 (USD transform) is a lower-priority check, not a suspected cause of this report.
- **Screenshots approved (user, 2026-12-23):** the union, intersection and difference shots from gate g6 next to VDB Convert, and the fixed switch_operation shot.
- 2026-12-23 — Gate g7 hung in `LargeLevelSetMeshesAtTheAdaptivityAsked`. The cause was a real quadratic copy: the display mesher reserved its arrays exactly per polygon pool. It now reserves once for all pools (4f4642c805), and the test runs in 5 s. Gate g8 passed.
- 2026-12-23 — Merged as PR #772 (squash 7e1d2a176b). PR CI was green after a re-run of the release leg, which had hit the linker OOM. Main had moved only by disjoint files (F33, M222).
