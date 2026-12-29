# M489 - Curve Sources From Shapes, Tracks And Cameras

Curve sources and targets beyond knobs:
- **Roto and SplineWarp shapes:** control points, feather points, translate and `extraMatrix` curves, as curves in and as export targets out. M453 - Follow Animation Layer needs these to drive shapes.
- **Tracks:** tracker tracks as curves, and the reverse.
- **Geometry:** native geometry point positions or attributes per frame, sampled by point number or group, and curves back onto points.
- **Cameras:** a USD or native camera's transform and lens curves, plus a Project node that turns 3D points (curves or geometry) into 2D screen-space curves through a camera, for pinning 2D work to 3D.

Blocked on: M486 - Curve Network Core and M487 - Curve Export And curveNet(), for the export target interface.

Acceptance sketch:
- Exporting curves onto a Bezier's control points animates the shape. Turning the export off restores its keys.
- Projecting a 3D point through a tracked camera gives screen positions that match the viewer's projection within a pixel.
- A track round-trips through curves unchanged.

## Scope

**In:**
- Item paths (`Roto1.Layer1.Bezier1.translate`, `Tracker1.track1.center`) for Fetch Knob and Export.
- `curve_Shape`, `curve_Track`, `curve_Camera`, `curve_Geometry` sources; `curve_Project`.
- Live export onto Bezier control and feather points.
- `GeoCurvePoints` (curves back onto points).

**Out:**
- Image and audio sources: M490 - Curve Sources From Images.
- Layers that compose over a shape's keys: M453 - Follow Animation Layer.
- Driving a camera that comes from a USD file (USDCamera knobs are already Export targets).
- Baking exports into keys.

**Edge cases:**
- A track-linked point reads as the track; a driven point wins over the link.
- A source reading a node the same network drives: cycle, refused.
- A point missing at a frame: that frame holds the last value, with one warning.
- A deleted or renamed item: error, or the path is rewritten.
- A Bezier with a different point count: By Name leaves unpaired points alone and warns.

**Assumptions:**
- Reading a Bezier's internal side under `itemMutex` is safe off the main thread (`Engine/docs/roto-point-list-render-isolation.md`).
- `setValueOverride` on roto-item and track knobs reaches renders (P1.T3 proves it).

## Decisions
- 2026-12-28 — Shape export and camera projection screenshots approved (user).
- 2026-12-28 — Undriven feather points follow their control point's driven offset (per axis); exporting onto `featherPoints` still overrides them directly (user).
- 2026-12-28 — Knobs driven by a time-varying override refresh their GUI on frame change (`KnobHelper::refreshesOnTimeChange`); found via the Tracker table showing a stale centre.
- 2026-12-28 — `curve_camera_project.py` measured the tracker overlay cross, not the render (unlit sphere is black in Ray mode). It now renders an emissive sphere with Shutter 0 and measures only its pixels.
- 2026-12-28 — P6.T2 exports onto a Bezier in a second Roto node: Shape refuses a network that drives the Roto it reads (cycle check is per source node). P6.T3 compares Project's output with the Tracker track overlay drawn over a rendered sphere at the 3D point.
- 2026-12-28 — Phase 5 green at 805c279cd0 (gate 10: ctest 1824/0). GeoCurvePoints declares itself frame-varying when it reads curves. Phase 6 also makes GeoCurvePoints' `curves` path follow renames, like the source readers.
- 2026-12-27 — Phase 4 green at 103cc82ab0 (gate 8: ctest 1822/0).
- 2026-12-27 — curve_Camera takes its world transform from the inverse of `pinholeCamera`'s `worldToCamera`, not `cameraMatrices` (its frustum drops scale, so parent scale was lost). `GeoCameraProjection`'s `withCamera` now accepts the Expand fit (it was silently clamped to Fill); other callers only offer Fill to Vertical (103cc82ab0).
- 2026-12-27 — Phase 3 green at b14546a83d (gate 6: ctest 1819/0; curve_export_driven 72/0, curve_shape_driven_points 24/0, m152_track_links_copy 81/0, m177_tracking_modal 37/0).
- 2026-12-27 — Phase 2 at 8008cef173, green at 8b3843ab74 (gate 4) (milestone/m489-curve-sources-shapes-tracks-cameras). Feather points are addressed as `featherPoints` (`Roto1.Bezier1.featherPoints.p<i>_x`), since every shape already has a `feather` knob; a bare `.feather` is that knob. Shape-point targets are slots (by index): adding, inserting or removing points re-binds the export (new `Bezier::controlPointsChanged`), clears stale overrides, and leaves unpaired points undriven with the existing warning.

- 2026-12-27 — P1 at 06c5c792ba. Item knobs had no holder, so it added `KnobItemOwner` (RotoItem, TrackMarker), item-aware read targets in `Knob.{h,cpp}` and a `Node::itemsChanged` signal. Roto items already read through value overrides. The Tracker's transform solver ignores exported centres: moved to the new P3.T3.
- 2026-12-27 — Geometry (P5) stays in this milestone, one gate and one PR (user).
- 2026-12-27 — Shapes and tracks are read from knobs and curves, never rendered (planner). Cooks read the internal side with `useGuiCurves=false`; the hash folds the source node through `appendExtraHashSources`, as Image Sample does.
- 2026-12-27 — Cameras and geometry evaluate the source node (`evaluateScene`/`evaluateGeometry`) on a thread of their own, as `CurveNetImageRender` does (planner). Only that covers parent transforms and cameras from files (camera source confirmed by the user).
- 2026-12-27 — Curve names (planner): `<shape>_p<i>_x|y`, `_lt<i>_`/`_rt<i>_` for tangents, `_f<i>_` for feather points; `<track>_x|y|error`; `translate_x…`, `rotate_x…`, `focalLength`, `horizontalAperture…` for cameras; `<attrib>_<comp>_<pt>` (`P_x_12`) for geometry; `<prefix>_x|y|depth` from Project. Export's By Name pairs them unchanged.
- 2026-12-27 — 2D outputs are canonical project-format coordinates, the same space as Bezier points and Image Sample's `pixel` (planner).
- 2026-12-27 — Shape-point export goes through a generalised export target with a Bezier point override, not proxy knobs or baked keys (user).


## Phase 489.1: Item Paths

- [x] M489.P1.T1 — Resolve roto-item and track knobs in knob paths
  - files: `Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.{h,cpp}`, `Tests/Network/CurveNetKnobPaths_Test.cpp`
  - approach: If the segments after the node don't name a node knob, look up an item: a `RotoCurveContext` item path (Roto, RotoPaint, SplineWarp; layers count as segments) or a `TrackerContext` track (`Node::getRotoContext/getTrackerContext`, `Node.h:784-790`), then `getKnobByName`. Node knobs win a clash. Wildcards apply to the parameter part only.
  - verify: `.ResolvesBezierTranslate`, `.ResolvesNestedLayer`, `.ResolvesTrackCenter`, `.ResolvesSplineWarpCurve`, `.NodeKnobWinsClash`
  - size: M
- [x] M489.P1.T2 — Item renames and deletions reach readers
  - files: `CurveNetKnobPaths.cpp`, `CurveNetFetch.cpp`, `CurveNetExport.cpp`, `Engine/RotoItem.cpp`, `Engine/TrackMarker.cpp`
  - approach: `followRenames` rewrites item segments. An item rename or removal raises the same read-dependency change as a knob (`onReadDependenciesChanged`). Undoing the deletion is announced, as for nodes.
  - verify: `CurveNetFetch.ItemRenameRewritesPath`, `.ItemDeleteErrorsUndoRestores`, `CurveNetExport.TrackRenameFollowed`
  - size: L
- [x] M489.P1.T3 — Exports to item knobs drive renders and hashes
  - files: `Engine/RotoDrawableItem.cpp`, `Engine/TrackMarker.cpp`, `Tests/Network/CurveNetExports_Test.cpp`
  - approach: Check, and fix where needed, that `appendLiveContentHash` and the Tracker's transform read through the override; turning the export off restores the keys.
  - verify: `CurveNetExports.DrivesBezierTranslateRender`, `.DrivesTrackCenterTransform`, `.ExportOffRestoresItemKeys`
  - size: M

## Phase 489.2: Shapes

- [x] M489.P2.T1 — `curve_Shape` source
  - files: new `CurveNetShape.{h,cpp}`, `Engine/AppManager.cpp` (curve block), new `Tests/Network/CurveNetShape_Test.cpp`
  - approach: Use a `NetworkNodeLayout` like `fetchLayout()`. Knobs: `source` (Fetch scoping, `followNodeRename`), `shapes` (name pattern), `points`/`tangents`/`feather`/`center` toggles, `space` (Local, Transformed via `getTransformAtTime`). Read `BezierCP::getPositionAtTime(false,…)` per sample. Refuse cycles with `CurveNetDependencySearch::searchNode`.
  - verify: `.PointsMatchKeys`, `.TransformedSpace`, `.TrackLinkedPoint`, `.SplineWarpSource`, `.RenameFollowed`, `.DrivenSourceRefused`
  - size: L
- [x] M489.P2.T2 — Generalise export targets beyond knob dimensions
  - files: `CurveNetExports.{h,cpp}`, `CurveNetKnobDrivers.{h,cpp}`, `CurveNetDependencySearch.cpp`
  - approach: A pure refactor. `Target` holds an `ExportTarget` interface (install, clear, owner node, identity); the knob dimension is its only implementation. Drivers key on an opaque identity. Behaviour is unchanged.
  - verify: all `CurveNet*` tests pass unchanged
  - size: L
- [x] M489.P2.T3 — Bezier point override
  - files: `Engine/Bezier.{h,cpp}`, `Engine/BezierCP.{h,cpp}`, `Tests/Bezier*_Test.cpp`
  - approach: A per-point x/y (and feather) override holding a read pin, evaluated before the track link on both sides. `appendGeometryContentHash` folds the pin serial. Installed on the main thread only; clearing it restores the keys. Follow the render-isolation doc.
  - verify: `BezierPointOverride.OverridesBothSides`, `.HashMoves`, `.ClearRestoresKeys`, `.RenderDuringSwapConsistent`
  - size: L
- [x] M489.P2.T4 — Export onto shape points
  - files: `CurveNetExport.cpp`, new `CurveNetShapeTarget.{h,cpp}`, `CurveNetDependencySearch.cpp`
  - approach: Pseudo-parameters `points` and `feather` on a Bezier path (`Roto1.Bezier1.points`) give `p<i>_x`-style dimensions as `ExportTarget`s through P2.T3. The search treats driven points as hash-folding on the Roto node.
  - verify: `CurveNetExport.AnimatesBezier`, `.OffRestoresKeys`, `.ShapeOfSelfRefused`, `.UndoDeleteReinstalls`
  - size: L
- [x] M489.P2.T5 — Driven points are locked in the viewer
  - files: `Engine/RotoCurveInteract.cpp`, `Engine/Nodes/Transform/SplineWarp/SplineWarpInteract.cpp`, new `Tests/gui/curve_shape_driven_points.py`
  - approach: Draw driven points in the driven-knob style. Refuse dragging them, with a status message naming the exporter.
  - verify: the GUI script at 1920x1080 tries the drag and checks the point is unchanged; one screenshot
  - size: M

## Phase 489.3: Tracks

- [x] M489.P3.T1 — `curve_Track` source
  - files: new `CurveNetTrack.{h,cpp}`, `AppManager.cpp`, new `Tests/Network/CurveNetTrack_Test.cpp`
  - approach: Knobs: `source`, `tracks` (pattern), `outputs` (position = center + offset, error, pattern corners).
  - verify: `.PositionIsCenterPlusOffset`, `.RoundTripExact` (Track → Export onto another track's center, equal to 1e-9 at every frame), `.DisabledTrackSkipped`
  - size: M
- [x] M489.P3.T2 — The Tracker refuses to track a driven track
  - files: `Engine/TrackerContext.cpp`, `Engine/TrackerNodeInteract.cpp`, `Tests/Tracker*_Test.cpp`
  - approach: Tracking a driven track errors with the exporter's name; the track table marks driven tracks.
  - verify: `Tracker.DrivenTrackRefused`
  - size: M
- [x] M489.P3.T3 — The Tracker's transform follows an exported track centre
  - files: `Engine/TrackerContext.cpp`, `Engine/TrackerContextPrivate.{h,cpp}`, `Tests/Network/CurveNetExports_Test.cpp`
  - approach: Found in P1.T3: an exported centre has no keyframes, and the transform solver samples only centre keyframe times and re-solves only on the tracker's own settings changes. Make the solver sample the driven range of an exported centre (the export's set), and re-solve when a driven centre's value changes, without solving on the main thread.
  - verify: `CurveNetExports.DrivesTrackCenterTransform` (the Tracker's output transform at several frames matches the exported centre's motion; export off restores the keyed solve)
  - size: L

## Phase 489.4: Cameras

- [x] M489.P4.T1 — Cancellable scene and geometry evaluation for cooks
  - files: new `CurveNetSceneRead.{h,cpp}`, new `Tests/Network/CurveNetSceneRead_Test.cpp`
  - approach: Mirror `CurveNetImageRender`: `geoRunOnOwnThread`, abort polling, give the pool slot back; `evaluateScene(EvaluateSceneArgs(t, view))` as `CardProject25D.cpp:1001` does.
  - verify: `.EvaluatesCameraScene`, `.EvaluatesGeometry`, `.CancelWithin100ms`
  - size: L
- [x] M489.P4.T2 — `curve_Camera` source
  - files: new `CurveNetCamera.{h,cpp}`
  - approach: Knobs: `source`, `camera` (menu from `GeoCameraProjection::cameraPaths`), `rotateOrder` (default XYZ, unwrapped across frames). World transform from `cameraMatrices`; lens values from `pinholeCamera` plus clipping. Refuse cycles; cook driving networks first.
  - verify: `.MatchesUSDCameraKnobs`, `.ParentXformIncluded`, `.RotationUnwraps`, `.FileCamera`
  - size: L
- [x] M489.P4.T3 — `curve_Project` operator
  - files: new `CurveNetProject.{h,cpp}`
  - approach: Pairs input `*_x/_y/_z` triples; projects each sample with `worldToFrame` at the format aspect; `fitMode` defaults to what the viewer overlay uses (`SceneOverlayMaps.cpp`); outputs canonical `_x/_y/_depth`; points behind the camera warn.
  - verify: `.MatchesOverlayProjectionWithinPixel`, `.BehindCameraWarns`, `.AnimatedCamera`
  - size: L

## Phase 489.5: Geometry

- [x] M489.P5.T1 — `curve_Geometry` source
  - files: new `CurveNetGeometry.{h,cpp}`
  - approach: Knobs: `source`, `group`, `attributes` (default `P`). Read through P4.T1; points are matched by number.
  - verify: `.PointPositionsPerFrame`, `.GroupSubset`, `.MissingPointHoldsAndWarns`
  - size: L
- [x] M489.P5.T2 — `GeoCurvePoints` geometry node
  - files: new `Engine/Nodes/Geometry/GeoCurvePoints.{h,cpp,reg.inc}`, `Tests/Geo/GeoCurvePoints_Test.cpp`
  - approach: `curves` (a `curveNet()`-style path) and `attribute`. Read through `CurveNetReadPins`, folding the pin into the hash; refuse a network that reads this node.
  - verify: `.WritesP`, `.HashFollowsPublish`, `.CycleRefused`
  - size: L

## Phase 489.6: Docs And End To End

- [ ] M489.P6.T1 — Docs, icons and menus for the six nodes
  - files: `Engine/Nodes/Network/CurveNet/docs/*.md`, `Engine/CMakeLists.txt`, `tools/icons/src/*.svg`, `Gui/GuiResources.qrc`, `Gui/Resources/Icons/SOURCES.txt`, `Tests/Network/CurveNetDocs_Test.cpp`, `Tests/gui/curve_network_toolbar.py`
  - approach: Mirror M490.P4.T1; never name other applications.
  - verify: `CurveNetDocs*`, `node_icons_present.py`, `curve_network_toolbar.py`
  - size: M
- [ ] M489.P6.T2 — GUI script: export animates a Bezier
  - files: new `Tests/gui/curve_shape_export.py`
  - approach: Shape → `curve_Shift` → Export onto a second Bezier; turn the export off; check the points and that the keys are restored.
  - verify: passes with explicit `--gui`; two screenshots
  - size: M
- [ ] M489.P6.T3 — GUI script: projection and track round-trip
  - files: new `Tests/gui/curve_camera_project.py`
  - approach: A USDCamera with an animated transform: Project through it, compare with the viewer overlay within 1 px at five frames; round-trip a track.
  - verify: passes with explicit `--gui`; two screenshots
  - size: M

**Verification gate:** one build per phase with the full ctest; `CurveNet*:Bezier*:Tracker*:GeoCurvePoints*:HashInvariants*:LazyHash*:HashPluginSweep*` pass in Tests and `CurveNetCurveGui*:CurveNetworkUndo*` in GuiTests; the three GUI scripts pass with explicit `--gui`; the GUI bench if the diff touches `Engine/Knob*`; final PR CI green with debug asserts.

**Shipped:** 2026-12-28 — PR #871 squash-merged into F32 - Curve Networks (404a24e862).
