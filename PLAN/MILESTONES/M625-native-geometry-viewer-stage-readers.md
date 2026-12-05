# M625 - Native Geometry Viewer Stage Readers

Member of F41 - Native Geometry Scene Index. Several viewer features find native geometry by reading the UsdStage. Once M624 - Native Geometry Viewer Cutover takes native geometry off the Storm stage, they would see nothing. Give each one a native source, read from the shown GeoDetail and its GeoUsdConvert, and move the GeoDisplay guides off their Sdf layer. Background: `PLAN/DESIGN/2026-11-26-m617-research/bypass-feasibility.md` §1 (the rows marked **S**).

## Scope

**In:**
- Framing (F, frame selection) and stand-in boxes from native bounds.
- No USD prim handles on native geometry (GeoTransform handles move it).
- The GeoDisplay guides (markers, normals, packed bounds, group highlight) served from an `HdRetainedSceneIndex` and rebuilt only when their inputs change.

**Out:**
- Outliner, prim inspector, prim picker and match search for native prims: none (user decision recorded in M624 - Native Geometry Viewer Cutover).
- Camera and light guides: native geometry has none.

**Edge cases:**
- A view showing both a USD scene and native geometry frames the union of both.
- Guides on an empty detail draw nothing and send no notices.

## Phase 625.1: Native readers

- [x] M625.P1.T1 — Framing from native bounds
  - files: `Gui/SceneViewport.cpp` (`computeFrameBounds`), `Engine/Nodes/Geometry/GeoViewerLayer.{h,cpp}` (`primBounds`), `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}` (`partitionPoints`), `Tests/Scene/GeoViewerLayer_Test.cpp`, `Tests/gui/m625_geo_framing.py`
  - approach: frame-all and frame-selection read native bounds from the scene index's convert (`GeoViewerLayer::primBounds`) and union them with the stage bounds for USD.
  - verify: `GeoViewerLayer.PrimBoundsCoverThePartitionsAtAndBelowAPrim`; `Tests/gui/m625_geo_framing.py` under Xvfb (A on a cube and a scatter, F on a selected cube).
  - size: M
- [x] M625.P1.T2 — Native partitions count toward the polygon budget and box when over it
  - files: `Gui/SceneDrawBoxes.cpp` (`countUnits` ~1876, `loadedBoxes` ~1300-1321, `syncStage` ~1648, `buildBudgetBoxes`), `Gui/SceneViewport.cpp` (budget ~16135-16165: hand the drawer GeoSceneIndex's convert and prefix), a GUI script
  - approach: before M624 the natrongeo partitions were Storm gprims and M481's budget counted and boxed them; restore that. Add one unit per GeoUsdConvert partition prim under `GeoSceneIndex::prefix()`, bounds from `GeoViewerLayer::primBounds`, face count from the partition's primitives. Rules reach those prims because `SceneDrawFilter` merges GeoSceneIndex ahead of the filter.
  - verify: a GUI script under Xvfb on Storm forces a tiny budget over a heavy native mesh (GeoScatter or subdivided Box) and checks the partition is drawn as a stand-in box (published property), and draws in full with the budget off.
  - size: M
- [x] M625.P1.T3 — No USD prim handles on native geometry
  - files: `Gui/SceneViewport.cpp` (`computeSelectionFrame` ~3744-3771, `setGeometryContext` ~15310), a GUI script
  - approach: in the geometry context `computeSelectionFrame` returns false, so an object-mode pick on a native prim under a non-Storm delegate (where natrongeo is still staged) never gets a USD prim handle whose commit would insert a USDEditTransform behind a geometry node. Pass the geometry-context flag from `setGeometryContext` to the renderer. GeoTransform handles (M604 - GeoTransform Viewer Handles) stay the way to move native objects.
  - verify: a GUI script under a non-Storm delegate: geometry context, Transform tool, object-mode pick on a native prim; `hasSelectionHandles` is false and no node is created.
  - size: S
- [x] M625.P1.T4 — GeoDisplay guides from a retained scene index
  - files: `Gui/GeoDisplay.{h,cpp}` (keys and names ~1469-1600, refresh ~1855-2310, staging ~1789-1811, `ResyncCounter` ~1626-1653 and ~1930-1937), `Gui/SceneSelectionTasks.cpp` (merge pattern ~336-346), `Gui/SceneViewport.cpp` (`natronGeoRefreshResyncs` in paintGL), `Tests/GeoDisplayMarkers_Test.cpp`, `Tests/gui/` m559 script
  - approach: under Storm, build markers, normals, packed bounds and group highlights as `HdRetainedSceneIndex` prims with guide purpose, merged like `SceneSelectionTasks::append`, keeping the Displayed/Selected split prims (`guideName`) and width-only edits that don't bump `GeoGuideSummary::version`. Replace the blanket `detailsChanged` dirtying with a per-guide input check comparing the guide's source attribute slots between details (slots are copy-on-write, `GeoDetail.h` ~223, 249), so only guides whose inputs changed rebuild. Drop the anonymous guide Sdf layer and its TfNotice resync counter under Storm; non-Storm delegates, which still stage natrongeo, keep the guide layer. Replace `natronGeoRefreshResyncs` with a property the m559 script can read.
  - verify: the existing GeoDisplay GUI checks pass; a GeoDisplayMarkers_Test case using `getGuideSummary().version` shows that a pscale-only change rebuilds no guide whose input was not pscale.
  - size: L

**Verification gate:** ctest and the framing, budget, handle-guard and GeoDisplay GUI scripts pass under Xvfb on Storm. PR CI is green against the F41 - Native Geometry Scene Index branch.

## Decisions

- 2026-12-02 — Built speculatively on M608 - Geometry Group Picker (user): M608 is done but F40 - 3D Viewer Tools has not landed, so the milestone branch is F41 with M608 merged in. Its PR into F41 waits until F40 lands on main and main is merged into F41, which drops the M608 diff.
- 2026-12-02 — Rescoped after F40 (consultant): the scene-context display highlight never fed native geometry (the geometry context returns early in `setSceneComponentHighlight`, before and after M624), and the geometry context already highlights picked points/edges/faces natively, so that task is dropped. Prim handles on native prims could never commit (USDEditTransform can't follow a geometry node) and F40's GeoTransform handles move native objects, so the scene-index xform override is dropped for a guard. The polygon budget did box native partitions before M624, so restoring that replaces the stand-in-box half of the old T1.
- 2026-12-02 — T2–T4 implemented (e968905cf6, fixes 9924b392dd, 8e77ff38b7, 7fb31a4aa2). Gate: release build and ctest green; GUI m625_geo_framing, m625_geo_budget, m625_geo_handle_guard, m376_geometry_display, m376_geo_playback, m559_geo_point_select, m624_geo_delegate_switch pass. m600_viewer_playback misses its 46 ms frame budget (47 ms here) and fails worse on M624's own build (55–64 ms), so it is a pre-existing F41 timing failure, not this milestone's; it belongs to M626 - Native Geometry Viewer Bench And Checks. T4's guide counter is now `natronGeoRefreshRebuilds` (m376/m600 scripts updated).
- 2026-12-05 (natron-executor-4, replay onto F41): the branch had diverged from feature/f41-native-geometry-scene-index, because it carried F40's pre-squash history. It was reset to ec25b4289d and its six own commits are being replayed; the old head is kept at `backup/m625-pre-f41-replay`. Framing now has one implementation: M625's detail and `primBounds` path, plus F41's case where the scene index's prefix or one of its ancestors is selected. Its duplicate `servedGeometryRange` was removed. F22's VDB isosurfaces were written into the guide layer that M625 drops while the scene index serves. They go into the retained overlay through a new retained Mesh data source with normals: option (b), the one that keeps F41's no-staging goal. Option (a), keeping a surfaces-only layer, would bring staging back; option (c), showing surfaces only in layer mode, would hide them. F40's edge markers, selected edges and F22's pending-surface boxes move to `GuideWriter`.
- 2026-12-05 (gate g2, natron-executor-4): run 47553411591 on ac6857d50f: ctest green, and 17 of 18 GUI scripts pass. `f22_sdf_display` failed on the fog volume and on level-set selection. The same script on F41 alone (from-run 47560821808 on ec25b4289d) fails 3 checks (fog volume, level-set selection, level-set surface not drawn), so this is an F41 cutover gap, not an M625 regression. d20db17fa9 gives the overlay isosurface an `HdPrimOriginSchema` with the volume's path, so picking it selects the volume. The fog volume is drawn nowhere while the scene index serves, because no volume is served or staged. **Volumes are served natively (user, 2026-12-05):** GeoSceneIndex will serve Hydra Volume and OpenVDBAsset field prims, with volume guides and picking rebuilt on the scene index. That work is a new F41 member milestone filed to the inbox. M625 merges with the fog check as its only known failure.
- 2026-12-05 (shipped, natron-executor-4): round 2 review (Claude opus) found 0 high, 2 medium, 3 low, 2 nit, all fixed in 2c9baaca5f: VDB grid bounds for framing, the overlay surface's world transform, a shared prim origin, the native budget without a stage, and new GeoViewerLayer/GeoDisplayMarkers/SceneDrawBoxes tests. Gate g4 (run 47570094393): ctest green, and 17 of 18 GUI scripts pass. The one failure is the known `f22_sdf_display` fog-volume check, which F41 also fails on its own and which the native-volumes milestone covers. PR #486 squash-merged into feature/f41-native-geometry-scene-index as f5b0b3ce2d; main (M768) merged into F41 as f1366b9c2f.
