# M938 - Paint Preview Follows Upstream Rewiring

Found by natron-executor-3 (change-request, 2026-12-15, refs M878 - Scene Index Material Bindings, commit 18e6e38c78).

With a GeoTexturePaint panel open, the viewer re-checks whether the requested preview applies (`ViewerInstance::refreshGeometryPaintPreview`, Engine/ViewerInstance.cpp:5106) only from `refreshActiveInputDataKind` (:8976) and from the paint node's own `inputChanged`/`connectionsCommitted` (:5072-5073). Rewiring further upstream, so that the viewed node starts or stops reaching the paint node's geometry input, leaves the preview stale until the panel is re-raised. Goal: re-check when the graph topology has moved, and only then, at the moment the viewer is asked to re-render.

## Scope

**In:**
- A re-check triggered by any graph change that can alter whether the viewed node feeds the paint node.
- A test or GUI script that rewires upstream and checks the preview.

**Out:**
- Walking the whole graph on every edit.

## Decisions

- 2026-12-30 — Re-check in the viewer's current-frame render request, gated by `LoopEnd::getGraphGeneration()`. Whether the viewed node reaches the paint node's geometry input can change only through a change of inputs at a node upstream of the viewed node, or at the paint node itself, which is already hooked. Every such change already re-renders this viewer, because the edited node's downstream viewers include it (`Node::endInputEdition`, Engine/NodeInputs.cpp:2197-2205; `InsertNodeCommand::redo`, Gui/NodeGraphUndoRedo.cpp:1215-1219; `Effect::endChanges`, Engine/PyNode.cpp:1184). The process-wide generation (Engine/Nodes/Loop/LoopEnd.cpp:462-471) moves on input, output, group, activation and script-name changes (`Node::onInputChanged`, NodeInputs.cpp:2216), never on knob edits. So a knob edit costs one early return or one atomic compare, and the upstream walk in `findGeometryPreviewFor` runs at most once per topology change. Rejected: connecting to `inputChanged` of every node upstream of the viewed node (the set has to be rebuilt on every rewire and misses group redirection); a new app-wide connection notification (it would fire for edits outside the viewer's upstream, and every viewer would walk).
- 2026-12-30 — The GUI script opens the panel while the merge points at the off-screen grid, then rewires to the painted grid, away, and back. The planned bound → away → back order passes without the fix, because the stale applied preview survives the rewire away.

## Phase 938.1: Engine trigger

- [x] M938.P1.T1 — Re-check the geometry paint preview on a render request once the graph generation has moved
  - files: Engine/ViewerInstance.{h,cpp}, Engine/ViewerInstancePrivate.h, Engine/OutputEffectInstance.{h,cpp}
  - approach: Add `U64 geometryPaintPreviewCheckedGeneration` (0 means never) to ViewerInstancePrivate (beside :815). Have `refreshGeometryPaintPreview()` store `LoopEnd::getGraphGeneration()` before its early return at :5123. Add public `bool refreshGeometryPaintPreviewIfGraphMoved()`, main thread only: return false at once if `getGeometryPaintPreview()` is null or the generation equals the stored one; otherwise call `refreshGeometryPaintPreview()` and return true. Give OutputEffectInstance a protected virtual no-op `onCurrentFrameRenderRequested()`, called first in both `renderCurrentFrame` and `renderCurrentFrameWithRenderStats` (OutputEffectInstance.cpp:101-110). ViewerInstance overrides it to call the new method. No extra render is needed: the request being made is the render, and `addOffGraphViewer` moves the hash. Keep the existing paint-node hooks. Check that node deletion and deactivation re-render downstream viewers (Engine/Node.cpp:6795/7082 bump the generation).
  - verify: `tools/ci/local/syntax-check.py --root <wt>` on the touched files; ctest via M938.P1.T2
  - size: M
- [x] M938.P1.T2 — ctest: upstream rewiring both ways moves the applied preview, knob edits do not walk
  - files: Tests/Scene/ViewerScene_Test.cpp
  - approach: New TEST_F after `GeometryPaintPreviewAppliesOncePluggedIntoTheViewedGeometry`, modelled on it. Graph: gridA and gridB feed a GeoMerge into the viewer; the paint node's geometry input is a GeoTransform X fed by gridA, and the viewer views X's downstream through the merge's input 0. Request the preview and expect it applied. Rewire the merge's input 0 to gridB, leaving the viewer and paint node inputs untouched, and expect `getAppliedGeometryPaintPreview() == nullptr` with the preview still requested. Rewire it back and expect it applied again, with the viewer hash moved. Then change a knob on gridA: `LoopEnd::getGraphGeneration()` is unchanged and `refreshGeometryPaintPreviewIfGraphMoved()` returns false. Use EXPECT_TRUE(ptr == nullptr) style, never ASSERT_TRUE on a pointer, no GTEST_SKIP (old bundled gtest).
  - verify: ctest -R ViewerScene passes; the new test fails with T1 reverted
  - size: M

## Phase 938.2: GUI script

- [x] M938.P2.T1 — Tests/gui/m938_paint_preview_rewire.py: preview follows upstream rewiring without re-raising the panel
  - files: Tests/gui/m938_paint_preview_rewire.py
  - approach: Use guitest helpers and the colour sampling of Tests/gui/m878_scene_index_binding.py (`transformed_parent_section`, :500-560). Graph: a GeoPrimitive grid with Cd yellow, and a second grid offset off-screen, into a GeoMerge into Viewer1 in 3D. GeoTexturePaint gets the geometry from the first grid and a blue Constant as Base. Open the paint panel once and keep it foreground. Wait until the grid samples are blue. Rewire upstream (`merge.connectInput(0, second grid)`), wait until the blue samples are gone, then rewire back and wait until they are blue again. Never call open_panel again, and never touch the viewer or paint inputs. Take one shot per state; results go to $NATRON_GUI_TEST_OUT. Check the GeoTransform and GeoPrimitive knob names against the current plugins.
  - verify: passes locally with `.local/tmp/tools/gui-local.sh <wt> Tests/gui/m938_paint_preview_rewire.py <AppImage>`
  - size: M

**Verification gate:** ctest (including the new ViewerScene test) passes; remote gate `--gui` runs Tests/gui/m938_paint_preview_rewire.py, Tests/gui/m878_scene_index_binding.py and Tests/gui/m427_geo_texture_paint.py, all passing.
