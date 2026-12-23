# M1011 - SDF Viewer Display Fixes

The scene viewer draws native SDF (level-set) VDB volumes wrongly: after VDB From Polygons, and badly after VDB Combine union, intersection and difference, while VDB Convert → polygons on the same grid looks right (user report, 2026-12-22, native primitive sources). A read-only diagnosis on `origin/main` 93424c738d found that the viewer meshes the grid the same way VDB Convert does: `VolumeToMesh` at isovalue 0 with the same winding (`Engine/Geo/GeoVDBDisplayMesh.cpp` ~57/76, `Engine/Geo/GeoVDBConvert.cpp` ~729/761), and the cache key covers every leaf value (`Engine/Geo/GeoVDB.cpp` ~101-227). The likely cause is that the viewer shows the wrong mesh. This milestone pins the bug with a viewer-vs-VDB-Convert comparison and then fixes each confirmed cause. Line numbers are from 93424c738d; re-grep before editing.

## Scope

**In:**
- A failing-first repro: viewer display mesh vs `geoSdfToPolygons` for a VDB From Polygons sphere and for union, intersection and difference of two overlapping spheres.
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

- [ ] M1011.P1.T1 — Compare viewer SDF meshes with VDB Convert's for CSG results
  - files: Tests/GeoVDBDisplayMesh_Test.cpp
  - approach: Build two overlapping sphere level sets with the same code VDB From Polygons uses (grep `GeoVDBConvert.h`). Combine them with the VDBCombine union, intersection and difference operations (grep `Engine/Nodes/Geometry/VDBCombine.cpp` for the shared helper; call it, don't re-implement the CSG). For the single sphere and each result, mesh with `geoMeshVDBForDisplay` at adaptivity 0 and with `geoSdfToPolygons`, and compare point count, polygon count and bounds within a voxel. These cases should pass, which shows the mesher itself is sound. Record the outcome as a milestone decision. If any case fails, the mesher or the CSG is at fault: record that and ask the PM to re-plan before P2. Bundled gtest is old: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - verify: the new tests build and their results are recorded in `## Decisions`.
  - size: M

## Phase 1011.2: Show the right mesh

- [ ] M1011.P2.T1 — Fix the lost-request race in the display mesher
  - files: Engine/Geo/GeoVDBDisplayMesh.cpp, Engine/Geo/GeoVDBDisplayMesh.h, Tests/GeoVDBDisplayMesh_Test.cpp
  - approach: In `GeoVDBDisplayMesher::request` (~339-346), a request that excludes the in-flight key K1 sets `_abort`. A later request that includes K1 again drops it from the queue as "current", but leaves `_abort` set, so the worker aborts K1 (~409-413) and never re-queues it. When a request names the in-flight key, clear the pending abort, or re-queue the key once the abort is taken; choose whichever keeps the existing ordering semantics. Add a gtest modelled on `LaterRequestsReplaceEarlierOnes` (~233): hold K1 in the start hook, request {K2} and then {K1}, release, and expect K1 to land and the landed count to advance.
  - verify: the new gtest passes and fails with the fix reverted; the existing GeoVDBDisplayMesh tests pass.
  - size: M

- [ ] M1011.P2.T2 — Never show another node's mesh while a new one is pending
  - files: Gui/GeoDisplay.cpp, Tests/GeoDisplayMarkers_Test.cpp
  - approach: At ~4646-4654, a volume waiting for new meshes keeps drawing the meshes it already has, matched by prim path. First confirm that VDB From Polygons and VDB Combine outputs share a path. Then track which source node (or detail identity) the held mesh belongs to. Keep showing it only while the pending request is for the same source node; when the viewed node changes, drop it and draw nothing for that volume until its mesh lands. Keep the refresh gates (~3820, ~4140) firing when the mesh lands.
  - verify: gtest: display node A's SDF, switch to node B with the same prim path while B's mesh is held, and nothing is drawn for that path until B lands; a same-node edit keeps the old mesh until the new one lands.
  - size: L

- [ ] M1011.P2.T3 — Match VDB Convert's adaptivity in the viewer
  - files: Engine/Geo/GeoVDBDisplayMesh.h, Engine/Geo/GeoVDBDisplayMesh.cpp, Tests/GeoVDBDisplayMesh_Test.cpp
  - approach: Set the display adaptivity to 0 (~48-51) and remove the raise to at least 0.3 above 10M active voxels (~189-199), so the viewer shows exactly VDB Convert's output (user, 2026-12-22). Update or remove the adaptivity tests that assert the old values. Keep the cache key's adaptivity component, so cached meshes from before the change aren't reused.
  - verify: GeoVDBDisplayMesh tests pass; the 1011.1.T1 comparison holds at the viewer's default adaptivity.
  - size: M

## Phase 1011.3: Remaining suspects

- [ ] M1011.P3.T1 — Mesh each level-set grid of a volume the way VDB Convert does
  - files: Gui/GeoDisplay.cpp, Engine/Nodes/Geometry/VDBCombine.cpp, Tests/GeoDisplayMarkers_Test.cpp
  - approach: At ~2997-3005 and ~2132-2150 the viewer meshes every level-set grid on a volume into one display mesh. Check whether VDBCombine removes the consumed B prims or grids from its output. If B survives, its sphere is drawn over the CSG result. That is a VDBCombine output bug: fix it there so the output holds only the result, as VDB Convert's group selection assumes. If the output is already clean, record that in `## Decisions` and change nothing.
  - verify: gtest: VDBCombine difference of two spheres yields one level-set grid, and the viewer display mesh's bounds match `geoSdfToPolygons` of that grid.
  - size: M

- [ ] M1011.P3.T2 — Check the volume transform for USD-placed SDFs
  - files: Gui/GeoDisplay.cpp (~3002/3010), Engine/Nodes/Geometry/GeoSceneIndex.cpp (~1575), Engine/Nodes/Geometry/GeoUsdConvert.cpp (~797-805, 2384-2390, 4128-4149, 5075-5077), Tests/GeoDisplayMarkers_Test.cpp
  - approach: The viewer meshes the detail-space grid and then applies the prim's world transform, while the USD path moves grids into prim space first and authors that transform only in that case. With `placeAtSource` on, or with `unsourcedToPrim` not identity, the transform may be applied twice. Write a gtest with a transformed USD source prim. If the displayed bounds differ from the transformed `geoSdfToPolygons` bounds, apply the transform once, consistent with the staged path.
  - verify: the gtest passes, displayed bounds within a voxel of the reference.
  - size: M

## Phase 1011.4: GUI regression

- [ ] M1011.P4.T1 — GUI script for SDF combine display
  - files: Tests/gui/m1011_sdf_combine_display.py (model on Tests/gui/f22_sdf_display.py)
  - approach: Sphere → VDBFromPolygons, then VDBCombine union, intersection and difference with a second, offset sphere. For each node, view it, wait for the mesher to go idle, and compare the drawn point count and bounds with VDBConvert → polygons of the same node. Then toggle the viewer quickly between the nodes several times, wait for idle, and repeat the comparison. Follow the PySide wrapper-lifetime rules (no parentItem()) and pre-seed checkForUpdates=false.
  - verify: the script passes in a remote `--gui` gate.
  - size: M

**Verification gate:** all GeoVDBDisplayMesh, GeoDisplayMarkers and GeoSceneIndex gtests pass in full ctest; a remote gate with `--gui Tests/gui/m1011_sdf_combine_display.py Tests/gui/f22_sdf_display.py` passes; Xvfb screenshots of union, intersection and difference next to their VDB Convert polygon output are shared with the user and approved; PR CI green.

## Decisions

- 2026-12-22 — (user) The viewer meshes SDFs at adaptivity 0, matching VDB Convert; the 10M-voxel auto-raise goes.
- 2026-12-22 — (user) While a mesh is pending, the old mesh stays only for edits to the same node; a different node's mesh is never shown.
- 2026-12-22 — The user's sources were native primitives, so 1011.3.T2 (USD transform) is a lower-priority check, not a suspected cause of this report.
