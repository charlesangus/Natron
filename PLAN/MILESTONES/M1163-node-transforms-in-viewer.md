# M1163 - Node Transforms In Viewer

Selecting a node that has its own transform (USDCamera, USDCard, USDLight, ...) shows the 3D viewer's Translate, Rotate, Scale and Transform handles on that node, and dragging them writes the node's own knobs. No USDEditTransform is created. Today those tools only act on prims picked in the view, so selecting a camera node shows nothing. Worse, dragging a picked USDCard, USDCube, USDSphere, USDCylinder or USDVolume inserts a USDEditTransform even under the default Owner setting. `getOwnerOpName()` (`Gui/SceneTransformTarget.cpp` ~385) assumes every owner but a `SceneReparentNode` authors `xformOp:translate`, while `ScenePrimitiveNode::authorLayer` and `USDVolume::authorLayer` author one `xformOp:transform`. `findOp()` therefore finds nothing and the prim counts as unowned. Phase 1163.1 fixes that bug. Phase 1163.2 makes the selected node the handles' target. M1164 - Double-Click Edit Targets then changes what picking does and removes the target preference. Line numbers are from main 65851c8230.

## Scope

**In:**
- Owner drags write the knobs of USDCard, USDCube, USDSphere, USDCylinder and USDVolume, as they already do for USDCamera, USDLight and USDXformPrim.
- With a transform tool active, the node selected in the node graph owns the handles: USDCamera, USDLight, USDCard, USDCube, USDCylinder, USDSphere, USDVolume, USDXformPrim and USDEditTransform on a stage; GeoTransform, GeoUVProject and GeoPrimitive (every node with `getGeoNodeHandles()`) on native geometry.
- Space, pivot, snapping, pivot-move, K (key all), auto-key and one-step undo work on a selected node as they do on a picked prim.
- Several selected transform nodes: handles on all their prims, and one drag writes each node, in one undo step.
- A selected node wins over picked prims, under every value of the Viewer 3D Transform Target preference.
- A USDCamera reading a file with Edit Transform off shows no handles, and the view says to turn on Edit Transform.

**Out:**
- What a single or double click on a prim does, and removing the preference: M1164 - Double-Click Edit Targets.
- Handles for more geometry nodes (GeoPolyExtrude, GeoPin, VDBResample, ...): M613 - Geometry Node Handles Rollout. They get this behaviour once they implement `getGeoNodeHandles()`.
- Look-at, focus-distance, lens and light-shape handles; no milestone.
- The Node Handle tool, which stays as it is for paint nodes, GeoUVProject and the others that register it; no milestone.
- Showing a geometry node's handles while the viewer shows it as a stage, downstream of GeoToUSD; no milestone.
- Rename bookkeeping in USDEditTransform's handle target: M864 - USDEditTransform Handles After Rename. Zero-net drags: M919 - Zero-Net Gizmo Drag Inserts Nothing.

**Edge cases:**
- The node isn't upstream of the viewed node, or is disabled: no handles and no message.
- The node's prim sits under re-parenting nodes: the handles sit where the viewed scene puts it, and the drag is converted into the node's own space.
- The node reaches the viewed scene by two branches, so it makes two prims: the first path found gets the handles, so a drag isn't applied to the knobs twice. Both prims move once the scene cooks.
- A Replace-mode USDEditTransform downstream discards the node's transform: no handles, and the message names that node.
- The node's transform knobs are hidden because its prim has no transform: no handles, no message.
- The selected node has no transform (USDMerge, USDRead): picked prims keep their handles, as today.
- Selecting another node during a drag: the drag finishes on the node it started on.
- Persistent on: the handles stay on the target they had when it was turned on.
- Two viewers: each resolves the selection against the scene it shows.
- Select tool: no handles, as today.

**Assumptions:**
- `Node::getInput()` resolves through groups, as `findOwner()` already relies on, so a node inside a group is found from a viewer outside it. P2.T2 confirms it with a test.

## Phase 1163.1: Owner drags on primitives and volumes

- [x] M1163.P1.T1 — Find the op each owner node really authors
  - files: `Gui/SceneTransformTarget.cpp` (`getOwnerOpName` ~385, its callers in `commit` ~880 and `resolvePlacers` ~1005), `Tests/SceneGizmo_Test.cpp` (`SceneTransformOwnerTest` ~1012)
  - approach: return the `xformOp:transform` name for `ScenePrimitiveNode` and `USDVolume` as well as `SceneReparentNode`, and `xformOp:translate` for USDCamera and USDLight. Prefer deriving it from the ops on the dragged prim over a type list: take whichever of the two unsuffixed names is present. The exception is a USDCamera with Read From File and Edit Transform on, which has the file's `xformOp:transform` followed by the knobs' translate, rotate and scale ops, so translate must win when both exist. Fix the wrong comment there. Add gtests that build a `SceneTransformDrag` with `SceneTransformWidget::describePrim` and commit it through `SceneTransformPolicyTarget` for a USDCard, a USDCube, a USDVolume-style single-matrix prim, a USDCamera and a USDLight.
  - verify: in each test the owner's `translate` knob changes by the drag's delta and the project's node count is unchanged. The card and cube cases fail without the fix (check once). `python3 tools/ci/local/syntax-check.py` passes on both files.
  - size: M

**Phase 1163.1 gate:** the new `SceneTransformOwnerTest` cases pass.

## Phase 1163.2: The selected node owns the handles

- [x] M1163.P2.T1 — Map a node's prim path into the viewed scene
  - files: `Engine/Nodes/Scene/SceneReparentNode.h`/`.cpp` (`mapToInputPath`), `Tests/Scene/` (the test file that covers SceneReparentNode or USDXformPrim)
  - approach: add `mapFromInputPath(inputPath)`, the inverse of `mapToInputPath()`. Graft mode puts the defined path in front. Wrap mode moves paths under the wrapped prim to their new place and returns others unchanged. Return an empty string for invalid paths. Like its inverse, it does not follow Auto Rename; say so in the doc comment.
  - verify: a gtest checks that `mapToInputPath(mapFromInputPath(p)) == p` in graft mode, in wrap mode, for a nested Prim Path and for a path outside the wrapped prim.
  - size: M

- [x] M1163.P2.T2 — Resolve selected nodes to the prims they place
  - files: `Gui/SceneTransformTarget.h`/`.cpp` (beside `findSceneTransformOwner` and `findOwner` ~601), `Tests/SceneGizmo_Test.cpp`
  - approach: add a function taking the viewed node, a node and the viewer's `SceneEvaluationContext`. It returns a status (draggable, not in the scene, no transform, locked, replaced by another node) with the prim path or the replacing node. Walk upstream from the viewed node as `findOwner()` does (visited set, disabled nodes passed through, input 0 alone when wrapping) until it reaches the node, then map its path back down with `mapFromInputPath()`. The node's own path is `getDefinedPrimPath()` for a `SceneReparentNode`, else its Prim Path knob. Take the first path found. Then call `findSceneTransformOwner()` on that path: a different owner means "replaced". Hidden transform knobs mean "no transform"; disabled translate, rotate and scale knobs mean "locked". A USDEditTransform is only checked for being upstream and enabled, as its targets come from `getHandleTarget()`.
  - verify: gtests cover a card viewed directly, under a USDXformPrim, through a USDMerge, inside a group, disabled, not connected, behind a Replace-mode USDEditTransform, behind an Append-mode one (still draggable), and a file USDCamera with Edit Transform off and on.
  - size: L

- [x] M1163.P2.T3 — Commit drags to named nodes whatever the preference
  - files: `Gui/SceneTransformTarget.h` (`SceneTransformPrim`), `Gui/SceneTransformTarget.cpp` (`commit` ~847, `resolvePlacers` ~954), `Tests/SceneGizmo_Test.cpp`
  - approach: give `SceneTransformPrim` a `NodeWPtr node`, null for a picked prim. A prim that names a node is written to that node through `makeOpEdits()`, before the preference is read. It never falls through to the open edit node or `createEditNode()`. `resolvePlacers()` returns that node too, so `commitPivot()`, `keyTransforms()` and `findPivotOwner()` follow it. Prims without a node keep today's paths unchanged.
  - verify: gtests commit a drag naming a USDCard under each of the three preference values: the card's knobs change, no node is added, and one undo restores them. A drag naming two nodes writes both in one undo step. `keyTransforms()` keys the named node.
  - size: M

- [x] M1163.P2.T4 — Tell the 3D view which nodes are selected
  - files: `Gui/ViewerTab.cpp` (`createSceneViewport` ~1655-1850), `Gui/SceneViewport.h`/`.cpp` (beside `setTransformNodeProvider` ~23042)
  - approach: add `setSelectedNodesProvider()`, which returns the activated nodes selected in the graph the user last selected in (`Gui::getLastSelectedGraph()`, else the graph of the viewer's own group), the last selected one last. Repaint on `NodeGraph::selectionChanged`, including for graphs opened later. Read the provider at paint and at press, as the other providers are. Publish the resolved targets as a `natronSceneTransformNodes` property for GUI tests, beside `natronSceneTransformHandles`.
  - verify: `python3 tools/ci/local/syntax-check.py` passes on the touched files. A gtest on `SceneViewport` with a stub provider sees the published property follow it.
  - size: M

- [x] M1163.P2.T5 — Draw and drag the handles of selected stage nodes
  - files: `Gui/SceneViewport.h`/`.cpp` (`transformablePrims` ~4751, `computeSelectionFrame` ~4807, `getSelectionTransformPrims`, `setTransformPersistent` ~10404, `refreshTransformHandles` ~24672, `endHandleDrag` ~27655, `refreshEditedPivot` ~16119, `keyTransforms` ~23420)
  - approach: give the renderer a list of node target paths. `transformablePrims()` uses the persistent paths first, then the node targets when there are any, then the picked prims. `refreshTransformHandles()` resolves the selected nodes with P2.T2's function and sets that list. It runs from paints, so cache the result on the viewed node's and the selected nodes' `getHashMarkCount()`, the frame, the shown payload and the tool, as `GeoHandleResolution` does. Fill each `SceneTransformPrim::node` at the press by path, so a selection change mid-drag has no effect. Turning Persistent on freezes the current targets. For a locked or replaced node call `showTransformMessage()` once per change and queued, as `refreshGeoHandles()` does: "Turn on Edit Transform to move %1" for a file camera, and "%1 replaces this node's transform" for a Replace edit. Do not change the picked selection or its highlight.
  - verify: `python3 tools/ci/local/syntax-check.py` passes, and a `SceneViewport` gtest with a stub provider naming a USDCard shows handle targets at the card's path under all four transform tools and none under Select.
  - size: L

- [x] M1163.P2.T6 — Show a selected USDEditTransform's own handles under every transform tool
  - files: `Gui/SceneViewport.cpp` (`computeOpFrame` ~4970, `getLayout` ~4838, the draw and hit-test code ~5128-5205, `getTransformNode` ~16288, `commitOpHandleDrag` ~27757), `Gui/SceneTransformWidget.cpp` (`filterHandles`)
  - approach: a USDEditTransform applies one transform to every prim it matches, each in its own frame, so it keeps the op-handle path, which already previews that correctly. When it is the last selected node, draw its op handles under Translate, Rotate, Scale and Transform as well, filtered by the tool. They replace the selection handles, so the two are never drawn or hit together. The Node Handle tool keeps using the node whose panel is open. Do not touch how the target op name is found; M864 - USDEditTransform Handles After Rename owns that.
  - verify: a gtest beside the existing `hasTransformHandles()` ones: with a USDEditTransform selected, each tool offers only its own handle kinds, and a drag writes that node's knobs.
  - size: M

- [x] M1163.P2.T7 — Let a selected geometry node own the handles
  - files: `Gui/SceneViewport.cpp` (`resolveGeoHandle` ~24468, `refreshGeoHandles` ~24570, `GeoHandleResolution` ~13600), `Tests/GeoTransformHandles_Test.cpp`
  - approach: under the four transform tools, before the preference is read, use the last selected node when `getGeoNodeHandles()` returns a handle and the node is enabled and upstream of the viewed node. Add the selected node and its hash mark count to the cache key. The picked components of a viewed GeoEdit still win, as now. Native geometry handles one node at a time, so several selected geometry nodes use the last one. Parts the node doesn't bind stay hidden, so GeoPrimitive shows only its scale boxes.
  - verify: gtests: a GeoPrimitive selected under Scale and Transform shows its boxes and a drag writes its size knob; a GeoTransform upstream of another moves itself and not the nearer one; a node that isn't upstream shows nothing.
  - size: M

- [x] M1163.P2.T8 — GUI script and docs for node handles
  - files: creates `Tests/gui/m1163_node_transforms.py` (follow `Tests/gui/scene_transform_policies.py` for the graph, `handles()` and drag helpers); `Engine/Nodes/Scene/docs/` pages of USDCamera, USDCard, USDCube, USDCylinder, USDSphere, USDLight, USDVolume, USDXformPrim and USDEditTransform
  - approach: for a USDCamera, USDCard, USDLight and USDVolume or USDCube under a turned USDXformPrim: select the node in the graph, choose each of the four tools, check that handles are drawn, drag one, and check that the node's knob changed, the node count didn't, and one undo restores it. Then cover a file USDCamera with Edit Transform off (no handles, message shown) and on (drag writes the knobs), two nodes selected together, a selected node with a different prim picked (the node wins), and a preference value of Always Edit Node with the card selected. Each doc page gets one or two sentences on moving the node in the 3D view.
  - verify: `tools/ci/remote/build.sh release --gui Tests/gui/m1163_node_transforms.py` prints no FAIL line.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` with `--gui` for `m1163_node_transforms.py`, `scene_transform_policies.py`, `scene_transform_widgets.py`, `m603_combined_handle.py`, `m604_geo_handles.py` and `m879_paint_node_handle.py` shows zero FAILED and zero FAIL lines. The two `m602_viewer_toolbars.py` failures M864 - USDEditTransform Handles After Rename records are known and not this milestone's.

## Decisions

- 2026-12-29 (user) — A selected node with its own transform is what the viewer's transform controls edit, and no edit node is created: selecting a camera and seeing nothing was the reported problem, and the reference app works this way.
- 2026-12-29 (user) — A file camera with Edit Transform off shows no handles and a message: nothing changes by accident.
- 2026-12-29 (user) — The selected node always wins over a picked prim: one rule for what a drag edits.
- 2026-12-29 — A selected USDEditTransform uses its op handles, not the selection handles: its one transform applies in each matched prim's own frame, which the selection preview would show wrongly (code finding).
- 2026-12-30 — P1.T1 (43bba426ed): `findOwnerOp` returns nothing when the owner's translate knob is disabled, so a file camera with Edit Transform off keeps today's USDEditTransform fallback until Phase 2 replaces it with "no handles, plus a message". The volume case hand-builds the single-matrix prim USDVolume writes, because USDVolume needs a grid file to write one.
- 2026-12-30 — P2.T1-T4: added `setEvaluationContextProvider()` on the viewport (it had no evaluation context of its own). P2.T4 reads the selected-node provider at paint only; filling `SceneTransformPrim::node` at press and caching resolution move to P2.T5. Replace/Append resolution tests reuse the fixture cube.
- 2026-12-30 — P2.T5-T8 (43b6a1bfb0): resolution is cached per tool/frame/viewed node/selection/payload and frozen while a handle drags. With several geometry nodes selected, the last qualifying one owns the handles. GeoTransformHandles tests check node choice and knob writes (no viewport fixture there). The transform tools sit in the left scene toolbar already, so docs describe them as the 3D view's Translate, Rotate, Scale and Transform tools. Known gap: K under the moving tools with only a USDEditTransform selected says "Nothing to key".
- 2026-12-30 — Release gate 1 (run 52770405472) failed 10 GUI checks; fixed in a95c77dda0. A selected USDEditTransform owns the handles only when it matches a prim in the shown scene, and a selected geometry node only when it has a part for the current tool; otherwise the picked prims and the preference decide. `scene_transform_policies.py` now clears the selection after creating `Shadow` (created nodes are selected, and the selected node wins). `m879_paint_node_handle.py` no longer drags back to its start, which M919's zero-net guard drops. `m1163_node_transforms.py` frames the cameras with a USDCube extent and turns guide recording on at startup.
- 2026-12-30 — Review round 1 on PR 908 (Claude): 9 findings (2 medium) fixed in a708defe55. Under Persistent, a locked or replaced node with no prim paths keeps an empty handle set (declined sub-point: those targets had no handles when Persistent went on).
- Merged PR #908 into F59 (6c4308f3c1) even though its debug PR CI (run 52924640294) was red. The only failures were `CacheStressTest`, `ThumbnailRendererFixture`, `OverlayPointMapTest` and `Rows/EdgePolicyMatrixTest`. Main's own debug CI (run 52896644452) and other PRs fail the same tests, and none of them touch viewer transforms. Release gate 6 passed in full: 1901/1901 ctest tests and 13/13 GUI scripts. F59's PR to main still needs a green PR CI run.
