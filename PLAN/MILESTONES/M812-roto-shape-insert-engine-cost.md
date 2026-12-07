# M812 - Roto Shape Insert Engine Cost

Make adding or deleting one Roto shape cost the same however many shapes the node already holds. M508 - Incremental Roto Dope Sheet Rows made the Dope Sheet rows incremental, but its 200-shape loop (`Tests/gui/m508_roto_dope_sheet_rows.py`, Node Graph tab in front) still showed the engine cost of adding the Nth Roto Bezier growing at O(N) or worse, and deleting 50 of 200 shapes took 7001 ms (about 140 ms each) with no paint between. M766 - Roto Overlay Draw Speed measured the same thing from the API side (inbox entry 2026-12-07T01:30:00Z, "Roto Shape Creation Scaling"): building 500 shapes takes about 20 s in a release build and about 100 s in a debug build, as setup of `Tests/RotoHoverHitTest_Test.cpp` and `Tests/RotoOverlayDrawSpeed_Test.cpp`. The work is to profile those loops first, since the first candidates were read from code and never measured, then remove what scales with N so that creating, selecting and deleting N shapes is linear in N.

Code-diagnosed per-insert costs, read from `origin/main` on 2026-12-07 (to be confirmed by the profile in phase 1; line numbers are from that read):
- Each shape makes two internal nodes, an OFX Roto effect and a native Merge (`RotoDrawableItem::createNodes`, `Engine/RotoDrawableItem.cpp` 180-364, `createNode` at 243 and 288). This is a fixed per-shape cost; whatever the profile says about node creation, the milestone does not remove it.
- `RotoLayer::addItem` and `insertItem` (`Engine/RotoLayer.cpp` 222-280) call `getContext()->onStructureChanged()`, which is `RotoContext::refreshRotoPaintTree()` (`Engine/RotoContext.cpp` 3596). That function builds `getCurvesByRenderOrder()` for all N items, reconnects only the Merge inputs that differ (already so on main) but still calls `refreshNodesConnections()` on all N items (the loop at ~3657), and ends in `retargetRotoPaintTree()` (~3677), which walks every tree node and sets its layer knob. Each `refreshNodesConnections` (`Engine/RotoDrawableItem.cpp` 879) calls `findPreviousInHierarchy()`, and `findPreviousOfItemInLayer` (430) copies the whole layer's item list (`getItems_mt_safe()`) and scans it linearly, so one refresh is O(N^2) list-node copies and 500 inserts are about 4e7.
- `RotoCurveContext::generateUniqueName` (`Engine/RotoCurveContext.cpp` 444) tries Bezier1, Bezier2, ... and each try is a `getItemByName` (2778) scan of every item under the context mutex: O(N^2) per add, about 2e7 locked compares over 500 inserts.
- `RotoCurveContext::selectInternal` (1292) calls `refreshProxyKnobStates()` and `refreshTransformKnobTies()` over the whole selection for each item selected, and `select()` (1204-1220) calls it once per item: quadratic for select-all.
- The delete path: `RotoCurveContext::removeItem` (616) and `removeItemRecursively` (577) do a linear search of `selectedItems`, `RotoLayer::removeItem` triggers a tree refresh, and `Gui/RotoPanel.cpp` ~2774 calls `removeItem` once per selected item, so a delete of K shapes does K full refreshes and K selection refreshes.
- Not this milestone's cost, but on the same path: `Bezier::evaluateChange` (`Engine/Bezier.cpp` 3160, 4037, 4134) rebuilding `getContentHash` over every item (`Engine/RotoCurveContext.cpp` ~2846, `Engine/RotoLayer.cpp` ~149) is listed so the profile tells it apart from the others, and it is fixed only if the profile puts it in the top costs.

## Scope

**In:**
- A scaling test with work counters, and a profile of 500-shape creation (headless, release and debug), of the GUI add/delete loop with the Roto settings panel open, and of select-all and delete.
- The engine costs the profile names, fixed in the order of the tasks below: O(1) neighbour lookup, name allocation, incremental or batched tree refresh, one refresh per selection change, and the delete path.
- A GUI script that asserts flat per-shape add and delete cost with the panel open, and the shrinking of the M766 Roto timing tests' setup.

**Out:**
- Dope Sheet row cost (M508 - Incremental Roto Dope Sheet Rows), except as the 500th-shape acceptance check below.
- Overlay draw cost per redraw and hover handling (M766 - Roto Overlay Draw Speed).
- Render speed of a Roto with many shapes, and the fixed per-shape cost of the two internal nodes.
- Changing project file format, shape naming or render output.

**Edge cases:**
- Naming: today the name is the lowest free number (delete Bezier1 and the next shape is Bezier1 again). The fix keeps that result: a per-base hint that moves down when a lower number is freed, with an O(1) name lookup behind it, not a monotonic counter. A user-renamed item that takes a generated name still forces the next number, as now.
- Layers: neighbour lookup must work across nested layers and for the first item of a layer (the previous item is found in the parent layer, as `findPreviousOfItemInLayer` does).
- A batch that throws or returns early must still refresh once (a scope guard) and a refresh requested while loading (`isCurrentlyLoading`) stays suppressed as it is.
- Undo and redo of a delete of many shapes goes through the same batched path and restores the same tree.
- Strokes (RotoStrokeItem) and paint items share the tree code with Beziers; the fixes apply to all drawable items, and the scaling test builds both kinds in a small mixed case.

**Assumptions:**
- Epic E6 - Render Performance; depends on M508 - Incremental Roto Dope Sheet Rows. The inbox entry files it under E23; the board row says E6 and stands unless the user moves it.
- Unconfirmed: which causes dominate; the profile decides, and a cause under 5% of the per-insert cost at N = 500 is skipped with the skip recorded in Decisions.
- Profiling runs on the cloud GPU VM or in the container per the project's bench rules, not on the dev host.

## Phase 812.1: Measure

- [ ] M812.P1.T1 — Scaling test with work counters
  - files: new `Tests/RotoShapeCreationScaling_Test.cpp`, `Tests/CMakeLists.txt`, small counters in `Engine/RotoContextPrivate.h`/`Engine/RotoContext.cpp` (tree refreshes, `refreshNodesConnections` calls), `Engine/RotoLayer.cpp` (list nodes copied by `getItems_mt_safe`), `Engine/RotoCurveContext.cpp` (`getItemByName` calls, selection refreshes), exposed through a test accessor in the style of `RotoCurveInteract::curvesOverlayRebuildCount()`
  - approach: a gtest in the style of `Tests/RotoOverlayDrawSpeed_Test.cpp` (same BaseTest fixture and `RotoContext::makeSquare`). Build shapes up to 200 (so a debug run stays short) in steps and record, per block of 20 inserts, the counters' deltas and the wall time (printed, not asserted). Cases: `CreateIsLinear` (adds N Beziers; reports each counter's growth), `SelectAllIsLinear` (select-all of the N), `DeleteIsLinear` (deletes the N/4 first shapes through the same call the panel uses), and a small mixed Bezier plus stroke case. The first version asserts nothing but "completed" and prints the table; the asserts (counters per insert flat within 2x between the first and last blocks, in work units not milliseconds) are added by the fix tasks as each cost goes. Printed output goes into Decisions in T2.
  - verify: the three cases build and run on the debug and release presets and print the counter tables; the counters show the growth the diagnosis above predicts at least for `findPreviousOfItemInLayer` copies and `getItemByName` calls, or Decisions records which prediction was wrong.
  - size: M

- [ ] M812.P1.T2 — Profile 500-shape creation, the GUI add/delete loop and select-all
  - files: no code; results in `## Decisions`; uses `tools/bench/gui/profile_ops.sh`, `tools/bench/sample_stacks.sh` and the m508 script
  - approach: on the cloud VM (cloud-gpu skill, one VM, before and after in one sitting later) or in the natron-dev container per the project's profiling notes, with a release AppImage of main (a `--debug-symbols` build for symbol names): (a) build 500 shapes through the Python API with the panel closed, sampling stacks every 100 ms; (b) run `Tests/gui/m508_roto_dope_sheet_rows.py` (200 shapes, Node Graph in front, delete of 50) and then a 500-shape pass with the Roto's settings panel open, which is the check the earlier inbox entry of 2026-12-05T23:00:00Z asked for (adding the 500th shape to a 499-shape Roto with its panel open should cost about the same as the first; M766 saw `DopeSheet::onCurveContextItemsChanged` rebuild rows per shape before M508 landed); (c) select-all of the 500, and delete 50 of 200. Record the per-block times, the top inclusive frames and their shares, and the printed counters of T1. The 500-shape debug-build figure (about 100 s) is recorded on the debug preset in the container.
  - verify: Decisions holds a table (candidate, share of per-insert cost at N = 500, measured or not) that confirms or replaces the list above, with a numeric target for each fix task that follows. Planner targets, to revise from the table: 500 shapes built in 3 s or less (release) and 15 s or less (debug); per-insert time of the last 50 within 2x of the first 50; delete of 50 of 200 in 700 ms or less (10% of 7001 ms) and flat per shape; select-all of 500 in 100 ms or less.
  - size: M

## Phase 812.2: Remove what scales with N

Each task below follows the profile: it is done if T2's table puts its cause over 5% of per-insert cost, and skipped with a Decisions note otherwise. Each adds its counter assertion to `Tests/RotoShapeCreationScaling_Test.cpp` (work units, not milliseconds) and keeps `Tests/RotoHoverHitTest_Test.cpp`, `Tests/RotoCurvesOverlayCache_Test.cpp` and the other Roto suites green.

- [ ] M812.P2.T1 — O(1) previous-neighbour lookup
  - files: `Engine/RotoDrawableItem.cpp` (`findPreviousOfItemInLayer` 430, `findPreviousInHierarchy` 497), `Engine/RotoLayer.h`, `Engine/RotoLayer.cpp` (the item list at `_imp->items`, `addItem`, `insertItem`, `removeItem`, the items accessors ~100-103 of the header)
  - approach: give `RotoLayer` an index from item to its list position (an `unordered_map<const RotoItem*, RotoItems::iterator>` kept in step by every mutator under `itemMutex`), and a method `RotoItem* RotoLayer::nextSiblingOf(const RotoItem*)` that returns the next item in O(1). Rewrite `findPreviousOfItemInLayer` to walk from that position without copying the list: the next drawable below the item in the same layer, descending into a sibling layer for its first drawable, then up through the parent layers as it does now. Same results for every nesting: the existing roto tests compare the tree before and after.
  - verify: the scaling test's list-node-copy counter per insert is flat (zero per `findPrevious`), and a new case builds nested layers (a layer in a layer, drawables first and last in each) and checks each item's `findPreviousInHierarchy()` against the result of the old copying implementation, kept in the test as the reference. `Roto*` tests pass.
  - size: M

- [ ] M812.P2.T2 — Unique names without scanning every item
  - files: `Engine/RotoCurveContext.cpp` (`generateUniqueName` 444, `getItemByName` 2778, item add and remove at 640 and 577, the rename path in `RotoItem`/`RotoLayer`/`RotoDrawableItem` that changes a scriptName), `Engine/RotoContextPrivate.h`
  - approach: keep an `unordered_map<std::string, RotoItem*>` of every item's script name in the context, updated in `addItem`, `removeItemRecursively`, rename and project load, and a per-base-name hint (`unordered_map<std::string, int>`) that `generateUniqueName` starts from; it moves down when a lower number is freed, so the result is still the lowest free number. `getItemByName` becomes a map lookup under the mutex. Keep the map consistent on the paths that build items without `addItem` (load, paste, duplicate, undo of a delete): grep for every writer of an item's name and give each the update.
  - verify: the scaling test's `getItemByName`-scan counter per insert is flat; new `RotoShapeNaming` cases pin the behaviour of the old code, written and run against it first: create Bezier1 to Bezier3, delete Bezier2, create again and get Bezier2; delete Bezier1 and get Bezier1; rename an item to the next free generated name and see the following create skip it. They pass unchanged on the new code, with the same results after a project save and load. The rename and load cases pass.
  - size: M

- [ ] M812.P2.T3 — One tree refresh per structure change, and only for what changed
  - files: `Engine/RotoContext.cpp` (`refreshRotoPaintTree` 3596-3674, `retargetRotoPaintTree` 3677, `onStructureChanged` 158), `Engine/RotoContext.h`, `Engine/RotoLayer.cpp` (`addItem` 222, `insertItem` 238, `removeItem` 284), `Engine/RotoDrawableItem.cpp` (`refreshNodesConnections` 879)
  - approach: two parts. First, a `RotoTreeRefreshScope` RAII guard on `RotoContext`: while one is open `onStructureChanged` only marks the tree dirty, and the outermost scope's destructor runs one `refreshRotoPaintTree()` (nothing if clean; still suppressed while `isCurrentlyLoading`). Open it in the bulk paths: paste, duplicate, undo/redo of multi-item commands in `Engine/RotoUndoCommand.cpp`, the delete loop of `Gui/RotoPanel.cpp` (~2774) via a context-level `removeItems(list)`, and the Python bulk helpers if any. Second, make the single-insert refresh local: when the only change is an item added at the end of its layer, call `refreshNodesConnections()` on that item and on the one whose connection changed, skip the O(N) loop over all items, and let `retargetRotoPaintTree` skip when the layer knob value did not change (compare against the last applied layer id). The full refresh stays for anything the incremental rule does not cover (a reorder, a layer move, a blending-operator change that alters `canConcatenate`), chosen by a conservative check, never a guess: when in doubt run the full one.
  - verify: the scaling test's `refreshNodesConnections` calls per insert are 2 or fewer and flat, and per delete of K items the tree refresh count is 1; a new case builds a mixed tree by single inserts and the same tree by one batch and compares every item's Merge input connections and the global Merge chain, node by node, against a full refresh of the same tree. The existing Roto render and tree tests pass.
  - size: L

- [ ] M812.P2.T4 — One proxy and transform refresh per selection change
  - files: `Engine/RotoCurveContext.cpp` (`selectInternal` 1292, `select` overloads 1204-1220, `selectFromLayer` 1195, `deselect*` 1229-1290, `deselectInternal` 2370), `Engine/RotoCurveContext.h`, `Engine/RotoContextPrivate.h`
  - approach: split `selectInternal` into the mutation (add to `selectedItems`, `mirrorItem`) and the refresh (`refreshProxyKnobStates()`, `refreshTransformKnobTies()`); the public `select`/`deselect`/`clearSelection` entry points do all the mutations and one refresh, and the layer recursion (`selectInternal(*it, false)`) never refreshes. Make the `selectedItems` membership test O(1) with an `unordered_set` beside the list (the list keeps the order). Emit `selectionChanged` once per call as now.
  - verify: the scaling test's selection-refresh counter is 1 per `select()` call whatever the item count, and select-all of 500 is flat per item; the selection results (`selectedItems` order, `selectedThroughLayer`, proxy knob states) match the old implementation on a layered selection case written against the old code first. `Tests/gui/m337_selection_*` and Roto selection tests pass on the gate.
  - size: M

- [ ] M812.P2.T5 — The delete path
  - files: `Engine/RotoCurveContext.cpp` (`removeItem` 616, `removeItemRecursively` 577, `onItemRemoved` and what it destroys), `Engine/RotoCurveContext.h` (a `removeItems(const std::list<RotoItemPtr>&, reason)`), `Gui/RotoPanel.cpp` (~2774, ~3060, ~3172), `Engine/RotoCurveInteract.cpp` (3222), `Engine/RotoUndoCommand.cpp`
  - approach: add `removeItems` that removes K items inside one `RotoTreeRefreshScope` (P2.T3) and one selection refresh (P2.T4), with the selected lookup now O(1), `refreshTrackLinkListeners()` once, one `GraphEditRecorder::onRotoChanged` and one `selectionChanged`; `itemRemoved` is still emitted per item since the Dope Sheet's incremental rows rely on it (M508). Switch the panel's delete loop and the delete of the selection in the viewer to it. If T2's profile shows the internal-node teardown dominates (deactivating two nodes per shape), batch that too, behind the same scope. The undo command for a multi-delete re-inserts through `addItem` inside one scope.
  - verify: deleting 50 of 200 shapes through the panel path takes the planner target of T2 or better in a timed engine test of the batched panel path (50 of 200), with the tree and selection equal to the one-by-one result (a test compares them), and undo restores all 50 with the same names, order and connections.
  - size: L

## Phase 812.3: Confirm

- [ ] M812.P3.T1 — GUI check: flat add and delete with the panel open
  - files: `Tests/gui/m508_roto_dope_sheet_rows.py` (or a new sibling `Tests/gui/m812_roto_shape_insert_cost.py` if the existing script's structure makes extending it harder), `Tests/CMakeLists.txt` only if the script is listed there
  - approach: add a pass that builds 500 shapes with the Roto's settings panel open (the Dope Sheet tab visible in one case and hidden in the other, as the script's front and hidden passes do), prints the first-50 and last-50 averages and fails when the last 50 average over 2x the first (`MAX_SCALING`, as the script already has) and when the 500th add exceeds 2x the first; then deletes 50 of the 500 through the panel and checks the delete time against the planner target of M812.P1.T2 and, with `NATRON_STALL_LOG` set, that the stall log shows no main-thread stall over the 50 ms threshold during the delete. It prints the numbers as NOTE lines for Decisions.
  - verify: the script passes on the AppImage of the gate (remote `--gui`), the numbers are in Decisions, and the Dope Sheet rows still equal `expected_labels` after the adds and deletes (the script's `check_rows`).
  - size: M

- [ ] M812.P3.T2 — Shrink the M766 Roto timing tests' setup
  - files: `Tests/RotoHoverHitTest_Test.cpp` (`RotoHoverSpeed`, `RotoHoverSpeed24Points`, `RotoHoverSpeed24PointsEmptySpace` ~815-910, and the fixture comment at ~165 that says each shape costs two nodes and a tree refresh), `Tests/RotoOverlayDrawSpeed_Test.cpp` (`SetUp`, ~122-171, `kShapes = 500`), `Tests/SuiteProperties.cmake` if a timeout was raised for them
  - approach: these tests build 500 shapes in `SetUp` (about 100 s in debug PR CI today per M766), where the equality suites keep a 50-shape grid only to stay fast. Once M812.P2 is in, measure their setup, remove any timeout raised only for it, rewrite the comment, and let `RotoHoverHitTest`'s equality suites use a larger grid if that tightens them at no cost. Keep the 500 shapes and the timing bounds themselves: they are the budgets M766 - Roto Overlay Draw Speed set, and this task only makes building them cheap. The code is in `origin/feature/f25-overlay-flow` today, so this task runs after F25 - Overlay Flow's merge to main.
  - verify: each of the three speed tests' setup takes the planner target of M812.P1.T2 (500 shapes in 15 s or less on the debug preset), the whole test binary's debug time drops by the saved setup, and the tests pass unchanged on the debug and release presets.
  - size: M

**Verification gate:** `Tests/RotoShapeCreationScaling_Test.cpp` counter assertions, the Roto suites and the full ctest suite green on a remote release and debug build; the `--gui` run with `Tests/gui/m508_roto_dope_sheet_rows.py` (or its sibling) green, showing flat per-shape add and delete cost at 500 shapes with the panel open, and the delete of 50 of 200 at a small fraction of the 7001 ms measured; the 500-shape release and debug build times and the before and after counters recorded in Decisions. Project load and save, render output and shape naming are unchanged: the tree-equality and naming tests above pin it.
