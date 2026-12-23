# M1002 - Payload Loads Keep Viewer Editor Layers

`SceneViewportRenderer::serviceStageLoads` syncs an evaluated payload load into the stage without passing it through the scene stage editor, so the editor's layers (GeoDisplay's guide layer, M720 - Level-Set Isosurface Display's level-set layer) drop out of the viewer until the next `syncScene`. This milestone routes the load commit through the editor, as `syncScene` does, and adds a viewport test that a guide survives a payload load. From natron-executor-5's inbox entry of 2026-12-22, found while building M720; pre-existing.

## Scope

**In:**
- The commit section built in `serviceStageLoads` (`Gui/SceneViewport.cpp` 7916-8010; the `prepare` lambda at ~7937-7981 calls `imp->sceneStage->sync(payload)` directly) staging the payload through the editor, then calling `editor->editStage()` after the sync.
- A viewport test for the guide surviving a payload load.

**Out:**
- Reworking the load preparer or the loads wake gate.
- Other editors than `GeoDisplay` (they share the `SceneStageEditor` interface and get the fix with it).

**Edge cases:**
- No editor set (`getStageEditor()` null): the load syncs the payload as today.
- The editor reports an error from `stagedPayload`: the load is not committed and the previous stage stays, as `syncScene` returns false with that error.
- Edits made by the editor change the render: the stage's `noteLayerEdit()` and the progressive render's `invalidate()` run as in `syncScene` (6700-6800), so the restart rule is the same.

**Assumptions:**
- Confirmed on main (93424c738d): `syncScene` (6669-6830) runs `editor->setTimeCode`, `stagedPayload`, `prepareEdits`, `prepareSharedEdits`, `sceneStage->sync(staged)` then `editor->editStage(*sceneStage, &renderChanged)` with `noteLayerEdit()`; the `serviceStageLoads` prepare lambda and commit do none of these.
- Unconfirmed: whether `stagedPayload` and `prepareEdits` are safe on the loading thread (`SceneStageEditor.h` says they run "on the thread syncing", with no stage lock held). The `prepare` closure runs without the stage lock, which fits; confirm with the header's threading comment before writing T2.

## Phase 1002.1: Test and fix

- [ ] M1002.P1.T1 — Write the failing viewport test
  - files: `Tests/SceneViewport_Test.cpp` (near the `LoggingGeoDisplay` editor test at ~2883-3098, and the load test at ~2687), `Tests/GeoDisplay*` fixtures if needed
  - approach: With a `GeoDisplay` set through `setStageEditor`, show a scene whose payload is behind a payload load (a prim with a `payload` arc; `setLoadSetEvaluator` evaluates it), sync, `requestLoad`, call `serviceStageLoads()`, and read the stage for the guide prim (`getDrawnGuides()`, or the editor's layer prims as `LoggingGeoDisplay` records them). The test must fail on main: the guide is missing after the load and present after a `syncScene`.
  - verify: `SceneViewport.PayloadLoadKeepsEditorLayers` fails on main (the output shows the missing guide), then passes after T2. Old gtest rules apply.
  - size: M

- [ ] M1002.P1.T2 — Stage and edit the load through the editor
  - files: `Gui/SceneViewport.cpp` (`serviceStageLoads` prepare lambda and commit, ~7937-7985, using what `syncScene` does at 6679-6790)
  - approach: In `prepare`, after evaluating the payload, take `imp->getStageEditor()`; if present, `setTimeCode` is unchanged, compute `editor->stagedPayload(payload, &error)` (return no commit on error) and call `editor->prepareEdits()`. In the returned commit, use the staged payload for `sceneStage->sync(...)`, then `editor->editStage(*imp->sceneStage, &renderChanged)`, `noteLayerEdit()` when edited, and fold `renderChanged` into `*restart`. Keep the lock order: nothing new is taken under the viewer lock.
  - verify: `SceneViewport.PayloadLoadKeepsEditorLayers` passes; the `SceneViewport.*` load and editor tests (including the `LoggingGeoDisplay` order test) still pass; `Tests/gui/scene_viewer_guides.py` and `scene_viewer_display.py` pass in the gate. `SceneViewport_Test.cpp` is in `GuiTests`, so run that binary.
  - size: M

**Verification gate:** remote `tools/ci/remote/build.sh fast --tests --gui Tests/gui/scene_viewer_guides.py`, PR CI green. Not applicable: GUI bench (`SceneViewport.cpp` is not in the bench's list).
