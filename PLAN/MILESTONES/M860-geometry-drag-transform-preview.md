# M860 - Geometry Drag Transform Preview

While a GeoTransform handle is dragged in the Storm viewer, the served native prims move by a scene-index xform override at draw rate, and the knobs are written once, on release; the override stays until the sync that serves the cook of the written values, and goes in that same step, so the handle follows the pointer on 1M points and the release shows no jump. This mirrors the USD transform drag preview (`SceneViewportRenderer::previewTransformDrag` ~9128 and `clearTransformPreviewAfter` ~9314 in `Gui/SceneViewport.cpp`, cleared by `syncScene` ~6637 through `clearPreviewLocked` ~4494). Motivation: F41 - Native Geometry Scene Index UAT round 1 found that every drag step re-cooks and re-uploads every point, so a 1M-point handle drag can't keep up (`.plan/PLAN/DECISIONS/2026-12-08-f41-uat-round-1-fixes.md`). The preview is exact only when the viewed node is the dragged GeoTransform with an empty group; any other drag keeps today's cook-as-you-go path (`SceneViewport::dragHandle` ~19942, `writeLiveDrag` ~20177, `writeGeoDrag` ~20238).

Code (origin/main, 2026-12-09): the geo drag today stores the change in `geoDragChange`/`geoDragSecond` (`previewTransformDrag` ~9141) and only moves the handle and outline (`computeGeoFrame` ~4334, `computeGeoOutline` ~4346); `endHandleDrag` ~19971 clears the preview at once for geo drags (`written && !components && !geo` ~20044). `GeoSceneIndex` (`Engine/Nodes/Geometry/GeoSceneIndex.{h,cpp}`) serves each prim's flattened world matrix as its xform with resetXformStack (`Prim::world`, `Snapshot::build` ~1346, `GetPrim` ~1631); prims inside a prototype carry `instancer` and start afresh at the prototype root. GeoTransform's matrix is `GeoTransform::matrix(const GeoTransformParams&)` (`Engine/Nodes/Geometry/GeoTransform.h`, `GeoMatrix4` row-major applied to column vectors; `GfMatrix4d` is applied to row vectors, so the two are transposes).

## Scope

**In:**
- A preview transform on `GeoSceneIndex`: one world-space delta applied on top of the xform of every served prim outside a prototype, set and cleared with xform-only dirties, kept across `update()`.
- An engine hook on `NativeEffectBase` that answers, for a set of dragged knob values, the world delta that turns the node's cooked output at its current values into its output at the dragged ones, or no answer; GeoTransform implements it.
- The viewer's eligibility rule, as a pure function with a gtest: Storm renderer serving from the scene index, the viewed node is the handle's node, that node is an enabled GeoTransform with an empty group, the drag edits an existing node (not Always Edit's create-on-release), no component handles, the view synced to its latest request at drag start, and the engine hook answers.
- Eligible drags: no live knob writes, a preview per move at draw rate, one undoable write on release, the preview cleared in the sync that serves the written cook; Escape clears it with nothing written.
- A published `natronGeoDragPreview` property (the delta as 16 doubles, empty with none) for scripts.
- A GUI script driving an eligible and a non-eligible drag.

**Out:**
- GeoPrimitive's size boxes and GeoUVProject's projection frame (not transform-only on the served points): they keep the cook path. Other nodes opt in later by implementing the hook.
- Non-Storm delegates (they compose geometry as a layer, not through the scene index): cook path.
- Moving GeoDisplay's guide overlay (markers, labels, point guides) with the preview; see Edge cases.
- Any change to the cook path or to F41's drag write pacing (`SceneDragWritePacer`).
- Narrowing the scene sync's stage lock: M868 - Scene Sync Lock Narrowing.

**Edge cases:**
- Pivot-move drags (`isTransformPivotMode`) keep the geometry in place: the hook answers the identity, so the preview shows nothing moving, which is exact.
- A singular cooked matrix (a zero scale, or an inverted singular transform) has no inverse: the hook answers nothing and the drag uses the cook path.
- The view not synced to its last request at drag start (a cook still on its way, e.g. a second drag right after a release): that drag uses the cook path; the eligibility is decided once, at `beginGeoDrag`.
- A sync that serves a new convert during the drag (an upstream edit, a frame change): the override stays and applies to the new prims; the release clears it as usual. Not exact, accepted as part of the preview.
- Guides drawn from the overlay (markers, labels, edge colours) stay where the last cook put them until the release's sync; the handle and its outline already follow the drag.
- Animated knobs: the release writes a key at the current frame, as `writeGeoDrag` already does; the preview uses the values at the current frame.
- Undo during a drag is refused as today; Escape restores nothing because nothing was written, and clears the override at once.

**Assumptions:**
- The scene index's world space is the detail's space: GeoDisplay converts with default `GeoUsdConvertOptions()` (`Gui/GeoDisplay.cpp` ~3166), so a GeoTransform's matrix in detail space is the world delta. The gtest in Phase 860.1 checks this on a placed (non-identity world) prim too.
- Hydra transforms the drawn normals by the prim xform, so a rotated or non-uniformly scaled preview shades as the cook would (GeoTransform's normal rule is the inverse transpose, which is what Storm applies).
- Skipping live writes on eligible drags is acceptable: the properties panel and other viewers update on release, as USD op-handle drags already do. The inbox text ("until the cook for the written knob value syncs") assumes one write.

## Phase 860.1: Engine

- [ ] M860.P1.T1 — Preview transform on GeoSceneIndex
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.h` (public API near `update()` ~250, members ~370), `Engine/Nodes/Geometry/GeoSceneIndex.cpp` (`GetPrim` ~1631, `update()` ~1669 send block ~1969), `Tests/Scene/GeoSceneIndex_Test.cpp` (the `Transition` and recorder helpers, the xform checks ~158 and ~1101)
  - approach: add `setPreviewTransform(const GfMatrix4d& delta)` and `clearPreviewTransform()` plus `bool hasPreviewTransform() const`. The delta is stored under `_mutex` beside `_snapshot`, never in the snapshot or in a `Prim` (their data sources are built once and shared). `GetPrim` returns, for a prim with an empty `instancer` whose data source has an xform, an `HdOverlayContainerDataSource` whose xform is `prim.world * delta` with resetXformStack true, over the built source; prims inside a prototype, typeless prims and field prims are returned as now. Setting, changing or clearing the delta sends one `_SendPrimsDirtied` at `HdXformSchema::GetDefaultLocator()` for every such prim (when observed), and counts them in the xform dirty count. `update()` keeps the delta, so a new convert is served moved; its notices are unchanged. Document that both calls need the stage lock held exclusively, as `update()` does. Gtests: (a) a placed mesh, an instancer and a prototype prim: with a delta, the mesh and instancer xforms are `world * delta`, the prototype prim's is unchanged; (b) set, change and clear each send xform-only dirties for exactly the top-level prims and nothing else; (c) an `update()` with the delta set serves the new prims moved and sends the same notices as without it.
  - verify: `--repeat-test GeoSceneIndex:3` on release, zero FAILED lines; the existing GeoSceneIndex, GeoSceneIndexStorm and GeoSceneIndexParity suites unchanged.
  - size: M

- [ ] M860.P1.T2 — Drag preview hook on NativeEffectBase, implemented by GeoTransform
  - files: `Engine/Nodes/NativeEffectBase.h` (beside `getGeoNodeHandles` ~295), `Engine/Nodes/Geometry/GeoTransform.{h,cpp}` (`readParams`, `matrix()`, `getGeoNodeHandles` ~772), `Engine/Nodes/Geometry/GeoNodeHandles.h` (`GeoHandleKnobValue` ~104), `Tests/GeoTransformHandles_Test.cpp`
  - approach: add `virtual bool getGeoDragPreview(double time, const std::vector<GeoHandleKnobValue>& values, std::array<double, 16>* delta) const` returning false by default. GeoTransform answers when its group (after trimming) is empty, the node is enabled, every value names one of its own knobs, and both matrices exist: `params0 = readParams(time)`, `params1 = params0` with each value written into the field its knob and dimension map to (translate, rotate, scale, uniformScale, pivot), `M0 = matrix(params0)`, `M1 = matrix(params1)`, answer false when `M0` is not invertible (determinant near 0 relative to its scale), else `delta = M1 * inverse(M0)` in GeoMatrix4's column-vector form, written out transposed so it reads as a `GfMatrix4d` (row vectors). The rotate order, invert and pivot come from the cooked params, not the values. Gtests: (a) eligibility: empty group yes; a group set, the node disabled, a zero scale, a value on another node's knob all no; (b) exactness: cook the GeoTransform on a cube at values A (translate, rotate in a non-XYZ order, non-uniform scale, a pivot, and once with Invert Transform) and at values B by setting the knobs; every point of cook A moved by the answered delta matches cook B within 1e-5 relative; (c) a pivot-move value set answers the identity within 1e-9.
  - verify: `GeoTransformHandlesTest.*` green on release and debug, zero FAILED lines.
  - size: M

**Phase 860.1 gate:** `tools/ci/remote/build.sh release --tests` with `GeoSceneIndex*` and `GeoTransformHandles*` green, zero FAILED lines.

## Phase 860.2: Viewer

- [ ] M860.P2.T1 — Eligibility rule as a tested pure function
  - files: creates `Gui/GeoDragPreview.h` and `Gui/GeoDragPreview.cpp` (no pxr includes, so no `-UPy_LIMITED_API` entry), creates `Tests/GeoDragPreview_Test.cpp` and adds it to the Gui test list in `Tests/CMakeLists.txt` (~484, beside `GeoDisplayMarkers_Test.cpp`)
  - approach: a struct of plain inputs (Storm serving from the index; the viewed node and the handle node, compared by pointer; creates-on-release; component handles shown; the view synced to its last request; the engine hook's answer) and `GeoDragPreviewEnum geoDragPreviewEligibility(const GeoDragPreviewInputs&)` returning `eGeoDragPreviewYes` or the first reason it is not (`eNotStorm`, `eNotViewed`, `eCreates`, `eComponents`, `eNotSynced`, `eNodeRefuses`), with a short string per reason for logs. Gtests cover each reason alone, and the all-yes case.
  - verify: `GeoDragPreview.*` green on release and debug, zero FAILED lines.
  - size: M

- [ ] M860.P2.T2 — Preview the served geometry during an eligible drag
  - files: `Gui/SceneViewport.h` (`SceneViewportRenderer` ~1095-1123), `Gui/SceneViewport.cpp` (`Implementation` drag members ~1915-1921 and `clearPreviewLocked` ~4494, `beginTransformDrag` ~9001, `previewTransformDrag` ~9128-9194, `endTransformDrag` ~9285, `SceneViewport::beginHandleDrag` ~19886, `dragHandle` ~19916-19958, `endHandleDrag` ~19960-20050, `writeLiveDrag` ~20177, `beginGeoDrag` ~20201, `writeGeoDrag` ~20238, publish block ~19394-19410), `Gui/GeoDragPreview.h`
  - approach: in `beginGeoDrag`, fill the T1 inputs (Storm from `RenderDelegates::isStorm` and the editor serving from `geoSceneIndex`; viewed from `viewedNodeProvider`; synced as `syncedSerial >= requestedSerial`) and call the hook once with an empty value list to learn the node answers at all; store `geoDragPreviews`. In `dragHandle`, when `geoDragPreviews`: compute the values with `computeGeoHandleValues` (plus `geoDragRecentre`, as `writeGeoDrag` merges them), ask the hook for the delta, and call a new `SceneViewportRenderer::previewGeoDrag(const std::array<double, 16>&, bool* busy)` that, under `tryLockExclusive`, sets `geoSceneIndex->setPreviewTransform`, marks guides stale and invalidates the progressive render, as the USD branch of `previewTransformDrag` does; a busy lock keeps the move owed (`handleMoveOwed`). Do not set `dragWriteOwed` nor start `componentWriteTimer` for such drags. `clearPreviewLocked` also clears the scene index's preview. In `endHandleDrag`, an eligible drag with a change writes once through `writeGeoDrag(change, true)` and then takes the existing `clearTransformPreviewAfter(serial)` / `previewAwaitsSync` path instead of `clearPreview()`; Escape or no change clears at once. Publish `natronGeoDragPreview` (16 doubles, empty when none) and `natronGeoDragPreviewReason` (T1's reason string for the last drag) in the publish block. Non-eligible drags run exactly as today.
  - verify: T3's GUI script; `m604_geo_handles.py`, `m626_geo_drag_coverage.py` and `m559_geo_drag_keeps_frame.py` stay green.
  - size: L

- [ ] M860.P2.T3 — GUI script: preview applied, cleared with no jump; non-eligible drag unchanged
  - files: creates `Tests/gui/m860_geo_drag_preview.py`; reuses `Tests/gui/guitest.py` and the drag helpers of `Tests/gui/m604_geo_handles.py` (`drag_handle` ~143, `handles()` ~112) and the present recording of `Tests/gui/m626_geo_drag_coverage.py` (`NATRON_SCENE_RECORD_PRESENTS`)
  - approach: graph GeoPrimitive (cube) -> GeoScatter (enough points to be heavy on a runner, e.g. 200k) -> GeoTransform, viewer on the GeoTransform, Storm. Drag the translate X arrow in steps with the mouse held: during the drag `natronGeoDragPreview` is non-empty and its translation matches the handle's moved origin (`natronSceneTransformFrame`), the GeoTransform's translate knob is still its start value (no live write), and `natronGeoIndexDirtied`'s xform count rises while its points counts do not. Release: the knob holds the final value, and once `natronSceneSynced` the preview is empty; `natronGeoBounds` (with `natronGeoPublishBounds`) equals the pre-drag bounds moved by the last preview delta within 1e-4; among the presents recorded from release to settle, no frame is a clear/blank paint and the geometry coverage of the last preview frame and the first frame without a preview differ by at most the noise used in m626 (`SAME_FRAME_TOL`). Then a rotate-ring drag and a uniform-scale drag, the same checks. Non-eligible cases: set the GeoTransform's group to a primitive group and drag: `natronGeoDragPreview` stays empty, `natronGeoDragPreviewReason` names the node's refusal, and the translate knob changes during the drag (live writes); view the GeoScatter instead and drag the GeoTransform's handle with the node handle tool: reason is not-viewed. Undo after the eligible drag restores the start value in one step.
  - verify: `tools/ci/remote/build.sh release --gui Tests/gui/m860_geo_drag_preview.py` reports zero `FAIL` lines in `results.txt`.
  - size: M

**Phase 860.2 gate:** one remote GUI gate over `m860_geo_drag_preview.py`, `m604_geo_handles.py`, `m626_geo_drag_coverage.py`, `m559_geo_drag_keeps_frame.py`, zero FAIL lines; `GeoDragPreview.*` green.

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui "Tests/gui/m860_geo_drag_preview.py Tests/gui/m604_geo_handles.py Tests/gui/m626_geo_drag_coverage.py Tests/gui/m559_geo_drag_keeps_frame.py"` green with zero FAILED/FAIL lines counted; PR CI (debug, release) green. User check on an AppImage (`--appimage`) on the N100: a 1M-point GeoTransform translate, rotate and scale handle drag follows the pointer at draw rate; on release the view shows the cooked result with no jump; with the group set, the drag behaves as before this milestone.

## Decisions

- 2026-12-08 — While an eligible geometry handle is dragged the viewer shows a preview rather than the node's exact output, until the cook of the written value syncs (user, decision 2026-12-08-f41-uat-round-1-fixes): the structural fix for heavy transform drags; it bends "viewer shows data exactly" only during the drag.
