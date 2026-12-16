# M868 - Scene Sync Lock Narrowing

The scene sync builds the native geometry's new snapshot while it holds the viewer's stage lock exclusively, so on 1M points every cook blocks paints, handle draws and picks for the whole of `GeoSceneIndex::update()` (convert construction, partition adoption, the snapshot walk, value builds and the diff). This milestone splits `update()` into a `prepare()` that builds the next snapshot and its notices with no viewer lock held, and a `commit()` that, under the exclusive lock, only swaps the snapshot in and sends the notices; the sync prepares before it takes the lock. Filed from the F41 - Native Geometry Scene Index UAT round 1 follow-ups (`.plan/PLAN/DECISIONS/2026-12-08-f41-uat-round-1-fixes.md`: "the geo handle is hidden on any paint while the scene worker holds the stage lock").

Code (origin/main, 2026-12-09):
- `Engine/Nodes/Geometry/GeoSceneIndex.{h,cpp}`: `update()` ~1669-2026. Phases: `adoptUnchangedPartitions` on the next convert (~1680-1685, "geoAdopt"), the snapshot walk over `next->visitSpecs` building `Prim`s and `splitByViewportLod` (~1698-1828, "geoSnapshot"), the diff against `before` reading both converts' partition values and signatures (~1834-1967, "geoCompare"/"geoValues"), then "geoSend": `beforeAdding` (~1970), the `_snapshot` swap under `_mutex` (~1973-1976), counters, `_SendPrimsRemoved/Added/Dirtied` (~1982-2024). Readers: `GetPrim` / `GetChildPrimPaths` (~1631-1652) take `snapshot()` under `_mutex` and build a prim's data source once (`Prim::built`, `std::call_once`); `convert()`, `volumePaths()`, `indexPath()`.
- `Gui/GeoDisplay.cpp`: `GeoDisplay::editStage` ~3112 builds `std::make_shared<GeoUsdConvert>(detail, GeoUsdConvertOptions())` and calls `index->update(..., removeSurfacesUnder)` (~3160-3172); `hasPendingEdits` ~3068; `stagedPayload` (sets `stagedGeometry`/`stagedIndex`, ~2989-3015) runs before the lock.
- `Gui/SceneStageEditor.h` ~60-131: `stagedPayload()` before the stage lock, `hasPendingEdits()` with it shared, `editStage()` with it exclusive, all on the syncing thread.
- `Gui/SceneViewport.cpp`: `syncScene` ~6551-6700 (`syncMutex` ~6571, `stagedPayload` ~6573, shared check ~6588-6593, `lockExclusive()` ~6603, `editStage` ~6661); `refreshStageEdits` ~6695-6735 (same shape); `targetGeometry()` ~1066 calls `update(nullptr)` under the exclusive lock; `lockExclusive()` ~1123 records main-thread waits (`getMainThreadWaitMs/MaxMs` ~7889, published as `natronSceneMainWaitMs`/`natronSceneMainWaitMaxMs`); the timing callback forwards the geo phases as spans when draw timing is on (~1981-1986).

## Thread-safety argument

What `prepare()` reads, and why no viewer lock is needed for it:
- `next`, the new `GeoUsdConvert`: made by the syncing thread and not yet visible to anyone; `adoptUnchangedPartitions(*before)` mutates only `next`.
- `before`, the snapshot served now: a `shared_ptr<const Snapshot>` taken under `_mutex`, which keeps it alive. Its `Prim` fields (type, partition, world, children, prototypes, ...) are written only while the snapshot is built and never after it is published, so reading them while Hydra's sync threads call `GetPrim` is a read-read. The only fields written after publication are `Prim::built`/`Prim::dataSource`, through `std::call_once` in `GetPrim`; `prepare()` never reads them.
- `before->convert`: its const members are thread-safe (`GeoUsdConvert.h` ~512-515), and Hydra may build its partition values concurrently. `isPartitionBuilt()` can flip from false to true between the diff's check and its value read; either branch yields correct dirties (the not-built branch dirties the partition's whole locator set, which is conservative).
- The `GeoDetail` behind both converts: immutable once published (`GeoDetail.h` ~88-92, const members thread-safe).
- `_prefix` (const after construction) and `_timing` (set before the first update, read-only after).

What the exclusive stage lock still protects, so `commit()` keeps it:
- The snapshot swap together with the notices: Hydra reads `GetPrim` during a render's sync, so the served prims and the notices describing them must change between renders, never during one; the render paths take the stage lock (`renderIfIdle` ~9338 takes it uniquely).
- `beforeAdding`: GeoDisplay edits the overlay retained scene index there (`removeSurfacesUnder`), which Storm reads.
- Observer membership (`_IsObserved()`): engines are built and destroyed under the lock, so whether notices are sent and whether dirties matter is decided at commit.
- The editor's staging state (`stagedGeometry`, `authored*`): the syncing thread's, serialised by `syncMutex`, which `prepare()` also runs under.

Staleness: anything that changes `_snapshot` between `prepare()` and `commit()` (another `update()`, `targetGeometry()`'s `update(nullptr)` on a renderer switch, a commit of another preparation) makes the preparation stale. `commit()` compares the snapshot it was prepared against with `_snapshot` and, if they differ, runs the whole `update()` under the lock instead (correct, slow), counting it. If no observer existed at prepare time but one does at commit, the preparation's dirties were still computed (`prepare()` always diffs as if observed), so commit can send them.

## Scope

**In:**
- `GeoSceneIndex::prepare(next) -> Prepared` and `commit(Prepared, beforeAdding)`, with `update()` kept as `commit(prepare(next))` for every other caller; identical notices and counters either way.
- A `SceneStageEditor::prepareEdits()` hook, default empty, which `syncScene` and `refreshStageEdits` call after `stagedPayload()` and before the exclusive lock; GeoDisplay implements it by building the convert and calling `prepare()`; its `editStage` commits the preparation it holds when it is for the detail it would serve, else falls back to `update()`.
- Tests: notice parity between `update()` and prepare/commit, concurrent readers during `prepare()`, stale-preparation fallback, the work-split check, and a main-thread-wait measure.

**Out:**
- Moving anything else of `editStage` out of the lock (guide authoring, `refreshServedVolumes`, the layer refresh path for non-Storm delegates).
- Changing what notices `update()` sends, or the partition adoption rules.
- The drag preview: M860 - Geometry Drag Transform Preview (its preview transform lives beside `_snapshot` and is untouched by the split).
- A ThreadSanitizer build preset (none exists in `CMakeLists.txt` or `tools/ci`); see Assumptions.

**Edge cases:**
- `prepareEdits()` runs but the sync then takes the unchanged path (no exclusive section): the preparation is kept; the next `editStage` commits it if still fresh and still for the detail it serves, else drops it.
- Two preparations without a commit in between: the later replaces the earlier (both are built on the syncing thread under `syncMutex`).
- A preparation for a detail that is no longer the staged one by commit time (the editor restaged): dropped, and `editStage` updates under the lock as today.
- `next == before->convert`: `prepare()` returns an empty preparation and `commit()` does nothing, as `update()` returns early today.
- A convert authored over an input scene is a coding error in `update()`; `prepare()` reports it the same way and serves nothing.
- The renderer switches to a non-Storm delegate between prepare and commit: `targetGeometry()` empties the index, the preparation is stale and dropped.

**Assumptions:**
- No TSan build is available in the remote presets; the concurrency test is a stress test under the release and debug presets. If the user wants a TSan leg, that is a CI milestone of its own.
- The cost moved out of the lock is most of `update()` on a 1M-point move (geoSnapshot and geoCompare/geoValues dominate geoSend); the T4 measure confirms it and the PR reports the numbers.

## Phase 868.1: Prepare and commit in GeoSceneIndex

- [x] M868.P1.T1 — Split update() into prepare() and commit()
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.h` (`update()` doc ~250-283, private members ~355-372), `Engine/Nodes/Geometry/GeoSceneIndex.cpp` (`update()` ~1669-2026)
  - approach: add a public `struct Prepared` (opaque: the base snapshot pointer, the next snapshot, removed/added/dirtied entries, the dirty-kind tallies, an `empty` flag) and `std::shared_ptr<const Prepared> prepare(std::shared_ptr<GeoUsdConvert> next) const` holding everything in `update()` up to the end of the compare, with the diff always computed as if observed (drop the `if (!observed) continue;` short cut in `prepare()` only). `void commit(const Prepared&, beforeAdding)` takes `_mutex`, checks `_snapshot == prepared.base`; if not, it runs the full update for `prepared.next->convert` instead and bumps a new `staleCommitCount()`; otherwise it calls `beforeAdding`, swaps, bumps `_generation` and the notice counters, and sends notices only when `_IsObserved()`. `update(next, beforeAdding)` becomes `commit(*prepare(next), beforeAdding)`. Timing: `prepare()` reports geoAdopt, geoSnapshot, geoCompare, geoValues; `commit()` reports geoSend and a new geoCommit for the whole commit. Write the thread-safety argument above into the class comment (which members `prepare()` reads, that `commit()` needs the stage lock held exclusively, staleness), replacing the paragraph that says update() runs under the viewer lock.
  - verify: the whole existing `GeoSceneIndex*` suite (GeoSceneIndex, GeoSceneIndexStorm, GeoSceneIndexParity, GeoComponentRoundTrip) green unchanged on release and debug, zero FAILED lines.
  - size: L

- [x] M868.P1.T2 — Parity, staleness and concurrency tests
  - files: `Tests/Scene/GeoSceneIndex_Test.cpp` (the `Transition` helper and recorder, e.g. ~788-900), `Tests/Scene/GeoSceneIndexFixtures.h`
  - approach: (a) parity: for every `Transition` case the suite already has (move, pscale, topology, path change, instancer, volume), a second index driven by `prepare` then `commit` records the same removed/added/dirtied entries, counters and served prims as one driven by `update`; parametrise with `INSTANTIATE_TEST_CASE_P` (bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`). (b) staleness: prepare A->B, then `update(C)`, then commit the preparation: the index serves B's content, notices are those of C->B, `staleCommitCount()` is 1. (c) concurrency: serve a 1M-point (debug: 200k) mesh plus a point instancer, observed by a recorder; on one thread run `prepare(next)` for a moved copy 20 times; on four reader threads loop `GetPrim` and `GetChildPrimPaths` over every served path and read points from the data sources until the preparer is done; then commit. Readers only ever see the base snapshot's values (P of the base), never a mix; no crash, no exception; after commit every reader sees the new values. Use `std::atomic` start and stop flags, no sleeps.
  - verify: `--repeat-test GeoSceneIndex:20` on release and on debug, zero FAILED lines.
  - size: M

**Phase 868.1 gate:** the two repeat runs above, zero FAILED lines.

## Phase 868.2: Prepare before the stage lock

- [x] M868.P2.T1 — prepareEdits() hook and GeoDisplay's preparation
  - files: `Gui/SceneStageEditor.h` (~60-131), `Gui/GeoDisplay.h` (~143), `Gui/GeoDisplay.cpp` (`Implementation` members ~2680-2760, `stagedPayload` ~2989-3015, `hasPendingEdits` ~3068-3108, `editStage` ~3112-3180), `Gui/SceneViewport.cpp` (`syncScene` ~6571-6604, `refreshStageEdits` ~6695-6712)
  - approach: add `virtual void prepareEdits() {}` to `SceneStageEditor`, documented as running on the syncing thread after `stagedPayload()` with no stage lock held. Call it in `syncScene` right after `stagedPayload()` succeeds, and in `refreshStageEdits` before its shared check, both under `syncMutex`. GeoDisplay: when the index serves the staged geometry (`servesFromIndex`) and `index->convert()`'s detail is not `stagedGeometry->readDetail()`, build the convert and keep `index->prepare(convert)` with the detail it was made for, in a syncing-thread member. In `editStage`, where it now calls `update()` (~3166): if the kept preparation is for the same detail and index, `commit()` it with the same `removeSurfacesUnder` callback; otherwise `update()` as today; drop the preparation either way. `targetGeometry()` and the `update(nullptr)` at ~3118 stay plain updates.
  - verify: the GeoDisplay gtests (`Tests/GeoDisplayMarkers_Test.cpp`) and the `GeoSceneIndexStorm` suite green; `m626_geo_drag_coverage.py` and `m624_geo_delegate_switch.py` green (the delegate switch exercises the stale path).
  - size: M

- [x] M868.P2.T2 — Measure what left the lock
  - files: `Tests/Scene/GeoSceneIndexStorm_Test.cpp` (or a new case beside it that drives a `SceneViewportRenderer` sync, if that suite has the harness; else `Tests/SceneViewport_Test.cpp`), `Gui/SceneViewport.cpp` (span names only, if needed)
  - approach: a structural check, not a timing bound: with the draw-timing spans on, sync a 200k-point detail into a Storm-serving renderer, then a moved copy; assert the geoSnapshot and geoCompare spans were reported outside the "editStage" span (recorded before it starts) and only geoSend/geoCommit inside it, and that the renderer's main-thread wait counter is unchanged when the sync runs on a non-main thread while the test thread paints with `renderIfIdle` in a loop (each paint either draws or reports busy; count busy paints during prepare: zero expected, since prepare holds no stage lock). Print, without asserting, the exclusive-section time and the prepare time at 1M points on release for the PR body.
  - verify: the new case green on release and debug, zero FAILED lines; `--repeat-test GeoSceneIndexStorm:10` zero FAILED lines.
  - size: M

**Phase 868.2 gate:** `tools/ci/remote/build.sh release --tests --gui "Tests/gui/m626_geo_drag_coverage.py Tests/gui/m624_geo_delegate_switch.py Tests/gui/m559_geo_drag_keeps_frame.py"` green, zero FAILED/FAIL lines.

**Verification gate:** `tools/ci/remote/build.sh release --tests --repeat-test GeoSceneIndex:20 --gui "Tests/gui/m626_geo_drag_coverage.py Tests/gui/m624_geo_delegate_switch.py Tests/gui/m559_geo_drag_keeps_frame.py Tests/gui/m604_geo_handles.py"` and the same repeat on debug, with zero FAILED/FAIL lines counted (not PASSED); PR CI (debug, release) green; the PR body carries the T2 measure (exclusive-section and prepare times at 1M points, release) and `natronSceneMainWaitMaxMs` from one m626 pscale drag before and after.

## Decisions
- **Gate and measured split (2026-12-16, PM):**
  - Gate 2 (49731466024, 65a935983b) passed full release ctest 1407/1407, `GeoSceneIndexStorm` ×10 with 0 FAILED, and m626, m624, m559 and m604 with all checks passing.
  - Gate 3/4 at a7a6a5fc2c: the scene suites passed on release and on debug, and `^GeoSceneIndex$` ran ×20 on both with 0 FAILED (release 49744262401, debug 49743493297).
  - The 1M-point measure gave: `prepareEdits` 657 ms; `editStage` 861 ms, of which the scene-index commit is 0.001 ms and the rest of the edit is 861 ms.
  - The index work is out of the lock as planned. The premise that it dominated `editStage` does not hold, though: `collectLabels` runs on every new detail even when no label is shown, and it now takes up the exclusive section. Moving or skipping that work is Out of this milestone's scope, so it is filed as an inbox follow-up ("Geometry Labels Only When Shown").
  - `prepareEditsRan`/`commit` ratio checks in `APreparedMoveLeavesOnlyTheCommitToTheEdit` guard the split.
- **Review fixes gate (2026-12-16):** gate 5 49832676172 at 196c4eca7d passed ctest 1406/1407; the one failure is the known MoonRay deep failure on main. `SceneViewportStorm` passed ×5 with 0 FAILED, including the gated `AGeometrySyncPreparesOutsideTheStageLock`. The 1M-point measure gives commit 0.0016 ms and the rest of the edit 244 ms.
- **Shipped (2026-12-16):** PR #681 was squash-merged as 429ba0e5f6.
