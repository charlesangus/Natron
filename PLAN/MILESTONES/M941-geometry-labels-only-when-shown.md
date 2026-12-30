# M941 - Geometry Labels Only When Shown

Request from natron-executor-6, 2026-12-16 (refs M868 - Scene Sync Lock Narrowing). No UAT is needed. On a 1M-point move, `GeoDisplay::editStage` holds the viewer's exclusive stage lock for about 428 ms. Almost all of that is `collectLabels` (`Gui/GeoDisplay.cpp:1422`, called at `:4746`). The cause is `labelOwed[k] = detailsChanged || ...` (`:4590`): it is true for every new detail even when no label marker is shown, and every marker is hidden by default (`ViewerMarkerSettings::shown {}` in `Engine/ViewerMarkers.h`). This milestone collects labels only for the markers that are shown. It builds those labels before the lock where it can, and it releases the previous detail after the lock, so a move with every marker hidden leaves only the commit to the edit. Shown labels must not change.

## Scope

**In:**
- Collecting labels only for markers that are shown.
- Considering building shown-marker labels before the lock (in `prepareEdits`).
- Dropping the previous snapshot, convert and detail after the lock is released rather than inside `editStage` (costs a few ms).
- Measuring with M868's `GeoDisplayMarkersTest.APreparedMoveLeavesOnlyTheCommitToTheEdit`, which now reports the commit and the rest of the edit separately.

## Phase 941.1: Collect only shown labels

- [x] M941.P1.T1 — Pin the current shown-label output with a characterization test
  - files: Tests/GeoDisplayMarkers_Test.cpp
  - approach: Add `TEST_F(GeoDisplayMarkersTest, ShownLabelsAreUnchangedAcrossAMove)`. Serve a small quad grid that has a point `uv` (use `GeoSceneIndexFixtures::makeQuadGrid` or the file's `makeGrid`). Show Point Numbers, Point Positions, Point UVs, Primitive Numbers and Vertex Numbers in the Displayed category, then `setOptions` and `sync()`. Pre-fill a `GeoLabelPaint` so its `labels` vector is filled, call `paint(view, &labels)`, and assert exact counts per kind in `labels.kinds` (points, quads, 4×quads), plus a few entries' numbers and positions. Serve the moved grid, `sync()` again, and assert the same counts at the moved positions. Add a second case with Selected Only visibility and a component selection, where only selected components are labelled. Old bundled gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`; write `ptr != nullptr`.
  - verify: the new test passes on the unmodified code (it describes today's behaviour) in the GeoDisplayMarkersTest suite.
  - size: M
- [x] M941.P1.T2 — Skip `collectLabels` for hidden label kinds and count collections
  - files: Gui/GeoDisplay.cpp, Gui/GeoDisplay.h, Tests/GeoDisplayMarkers_Test.cpp
  - approach: In `editGeometry`'s label loop (`labelOwed`/`labelKeys`, ~4585), keep `labelOwed[k]` as it is, so a hidden kind is still reassigned and stale anchors from an older detail are cleared. Add `labelCollect[k] = labelOwed[k] && (displayed.shown[m] || selected.shown[m])` with `m = kLabelKinds[k].marker`. Pass `labelCollect` to `collectLabels` (~4746) and call it only when any is set. Kinds that are owed but not collected get an empty `LabelSet` at ~4750 and ~5222. Turning a marker on with no new detail already works: `labelKey` (~3138) encodes `shown`, so the key differs from `authoredLabelKeys` and the kind is collected from the cached detail. Add `U64 getLabelCollectCount() const` beside `getRefreshCount()` (GeoDisplay.h ~322). It counts the details `editStage` passes to `collectLabels`, read under `_imp->mutex`. Leave the template path (~4833, already gated on `shown`) and the UV-label job alone. Tests: (a) all markers hidden, move a 200k grid, collect count unchanged; (b) cook hidden, then turn Point Numbers on with no new detail and `sync()`: labels equal the point count (the cached-detail edge case); (c) shown, hide, move, show again: labels sit at the moved positions, none stale. Old gtest rules as in T1.
  - verify: T1's test still passes unchanged, and the three new tests pass in GeoDisplayMarkersTest.
  - size: M

## Phase 941.2: Off the exclusive lock

- [x] M941.P2.T3 — Release the previous convert, detail and snapshot after the lock
  - files: Gui/SceneStageEditor.h, Gui/SceneViewport.cpp, Gui/GeoDisplay.h, Gui/GeoDisplay.cpp, Tests/GeoDisplayMarkers_Test.cpp
  - approach: Add `virtual void finishEdits() {}` to `SceneStageEditor` and document it as running on the syncing thread after the exclusive lock is released. Call it after `editStage` in both sync paths in `SceneViewport.cpp` (~7643 and ~7711), outside the lock scope. In `editGeometry`, move what dies at the end of the edit into a `_imp->retired` holder instead of letting it be destroyed under the lock: `previous` (~4517), the old `authoredDetails`, and the prepared serve state `dropPreparedServe()` resets (~3718). `finishEdits()` clears that holder, and `prepareEdits()` clears it too, as a fallback for callers that never call `finishEdits`. Update the test fixture's `sync()` to call `finishEdits()`.
  - verify: a new test holds a `std::weak_ptr` to the first detail served, serves a second, and runs `stagedPayload`/`prepareEdits`/`editStage`: the weak pointer is still alive. After `finishEdits()` it has expired. GeoDisplayMarkersTest passes in full.
  - size: M
- [x] M941.P2.T4 — Build shown-marker labels in `prepareEdits`
  - files: Gui/GeoDisplay.cpp, Gui/GeoDisplay.h, Tests/GeoDisplayMarkers_Test.cpp
  - approach: Mirror the `preparedWire`/`preparedWireHash` pattern (~3476, ~4340). In `prepareEdits`, when the convert it settles on has a detail and some label kind is shown, build the `MarkerContext` the edit would build: options and component selection under `_imp->mutex`, `selectContext` for a single detail. Collect `LabelSets` for the shown kinds and keep them with their key: the detail pointers, `labelKeys` and `componentVersion`. In `editGeometry`, take them only when the key matches what it computes; otherwise collect as T2 does. Clear them in every early-out of `prepareEdits`. Add `getPreparedLabelCollectCount()`. If it turns out the edit's context can't be rebuilt safely without the lock, record that in `## Decisions` and leave this task undone, not half-done.
  - verify: with Point Numbers shown, `prepareEdits` then `editStage` on a move gives an unchanged edit collect count, a prepared count up by one, and labels equal to T1's. A selection change between prepare and edit falls back: the edit count goes up and the labels follow the new selection. T1 still passes.
  - size: L

## Phase 941.3: Measure

- [x] M941.P3.T5 — Assert and report the label cost in `APreparedMoveLeavesOnlyTheCommitToTheEdit`
  - files: Tests/GeoDisplayMarkers_Test.cpp
  - approach: In the test (~1669), read `getLabelCollectCount()` around each `editStage`, and assert it stays unchanged with all markers hidden for both the 200k and 1M grids. This is a structural check, with no ms threshold. Add a Point Numbers-shown pass at 200k that asserts the edit's collect count does not change once T4 has landed (drop that line if T4 was declined). Extend the existing `[ MEASURE ]` line, outside debug builds, with the hidden and shown edit ms. Copy the release numbers into `## Decisions`; they are informational, not a gate.
  - verify: the test passes in fast and release ctest, and the release log's `[ MEASURE ]` line shows editStage minus commit well below the 428 ms baseline.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/m607_marker_controls.py Tests/gui/m376_geometry_display.py Tests/gui/m363_template_display.py"` is green. Full ctest passes, including the GeoDisplayMarkersTest suite (`ShownLabelsAreUnchangedAcrossAMove`, the T2/T3/T4 tests and `APreparedMoveLeavesOnlyTheCommitToTheEdit`) and the ViewerMarkerCategories tests. The release `[ MEASURE ]` line is recorded in `## Decisions`. There are no absolute timing gates.

## Decisions

- 2026-12-30 — Elaborated at claim time (natron-executor-2). Line refs are from the F59 branch at 9a9243f989. The test fixture's `sync()` never calls `prepareEdits`, so `editStage` must keep collecting by itself (T2 and T4 both rely on this). The UV-label job already collects only shown kinds and is left alone, so `m735_uv_view.py` is not in the gate.
- 2026-12-30 — P1 (480398a684): the Selected Only case is its own test, on a new 4×4 uv grid helper (neither existing grid helper has `uv`). The hidden-move test runs through `GeoSceneIndex`, like the prepared-move test.
- 2026-12-30 — P2 (2dc47bacb3): T4 was done, not declined; labels depend only on the immutable detail, the options and the component selection, which `prepareEdits` copies under the mutex. Replaced label sets also go to the retired holder. Prepared labels are reused per kind on an exact key match, so a component-mode change discards them (safe direction). `refreshStageEdits` now calls `finishEdits()` even when the edit changed nothing.
- 2026-12-30 — Gate green (run 52763294691, 41689d44cc). Release-preset `[ MEASURE ]`, informational: 1M points prepareEdits 215.7 ms, editStage 0.107 ms (scene index commit 0.0025 ms, guides/labels/volumes 0.105 ms); 200k points editStage 1.63 ms with every marker hidden, 0.12 ms with point numbers shown.
- 2026-12-30 — Review round 1 on PR 900 (Claude; Codex timed out): 3 low findings fixed in 2f53539bad. Gate 2 green (1867 ctest, 3 GUI scripts). Release measure: 1M editStage 0.096 ms (prepareEdits 772 ms off-lock); 200k editStage 0.096 ms hidden, 0.12 ms with point numbers shown.
