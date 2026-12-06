# M508 - Incremental Roto Dope Sheet Rows

Adding, removing or renaming one Roto item rebuilds the Dope Sheet rows of every item on that node. `DopeSheet::onCurveContextItemsChanged` (`Gui/DopeSheet.cpp:1338`, connected to `itemInserted`, `itemRemoved` and `itemLabelChanged` at :1275-1280) calls `DSNode::rebuildItemRows` (:2309). That function deletes every item row and creates them all again from `getCurvesByRenderOrder`, so building N shapes costs O(N²) rows and 200 shapes take minutes. Each shape key change also scans every row of every node: `findShapeDSKnob` (:676) and `findDSKnob` (:660), called per key from `onShapeKeyframesChanged` (:1361) and `onItemKnobKeyframesChanged` (:1420). Make the row changes incremental and the lookups indexed.

## Scope

**In:**
- Row insert, remove, reorder and relabel for the item that changed, in `DSNode` (`Gui/DopeSheet.cpp`, `Gui/DopeSheet.h`).
- Indexed lookups for shape rows and item-knob rows.
- Keeping `HierarchyView::onItemRowsRebuilt` (`Gui/DopeSheetHierarchyView.cpp:1047`) from re-walking every row of the node per change.
- A GUI script under Xvfb that checks the rows match and that the cost per shape stays flat.

**Out:**
- Curve editor row building, and the Roto engine's own per-insert cost (`Engine/RotoCurveContext.cpp`). If P1.T1 shows the time is spent there, file an E6 stub.
- Any change to how the rows look.

**Edge cases:**
- `itemInserted(int index, int reason)` carries no item. Sync by comparing `getCurvesByRenderOrder` with the per-item row map. Comparing 200 entries per insert is cheap; rebuilding rows is not.
- Painted Frame rows: a removed stroke unregisters only its own row (`unregisterPaintedFrameRows`). A row is never reused for a new item at a freed address; check this the way `onPaintedFrameChanged` already does.
- Reordering (raise, lower, render order) moves existing rows with `takeChild`/`insertChild`. It never recreates them.
- A label change sets the row text only.

**Assumptions:**
- Rebuilding rows is the dominant cost. P1.T1's baseline confirms it.

## Phase 508.1: Reproduce

- [x] M508.P1.T1 — GUI script that builds 200 keyed shapes and times each add
  - files: `Tests/gui/m508_roto_dope_sheet_rows.py` (new; model on `Tests/gui/m261_roto_keys_editors.py` and `Tests/gui/guitest.py`)
  - approach: open the dope sheet with a Roto node. Add 200 Beziers from Python, each keyed at frames 1 and 10, and record the wall time of each add with the event loop processed. Check the dope sheet has one item row per shape, with a Shape child, in render order and with the right labels. Then delete 50 shapes, rename one and raise one, checking the rows after each step. Print the mean add time of the first and last 20 shapes. Assert that the last-20 mean is at most 2x the first-20 mean, which tests scaling rather than host speed. Save one screenshot of the dope sheet. The assertion is expected to fail before the fix.
  - verify: PM runs it under Xvfb (`Tests/gui/run-gui-test.sh`) on the phase build. The row checks pass, the scaling assertion fails, and the baseline numbers are recorded as a milestone decision.
  - size: M

## Phase 508.2: Incremental rows

- [x] M508.P2.T1 — Index shape rows and item-knob rows
  - files: `Gui/DopeSheet.cpp`, `Gui/DopeSheet.h`
  - approach: add maps to `DopeSheetPrivate`, `const Bezier*` → `DSKnobWPtr` and (`const KnobI*`, dimension) → `DSKnobWPtr`. Register and unregister entries where `DSNode` inserts and erases `itemKnobMap` entries, mirroring `registerPaintedFrameRow`/`unregisterPaintedFrameRows`. `findShapeDSKnob` and `findDSKnob` look up the map first. On a hit, check the row still points at the same object, to guard against address reuse. Keep the scan only as the path for knobs of non-Roto nodes if they are not indexed.
  - verify: phase build. `Tests/gui/m261_roto_keys_editors.py`, `m124_dope_sheet_time.py` and `m421_stroke_markers.py` pass under Xvfb.
  - size: M
- [x] M508.P2.T2 — Sync item rows instead of rebuilding them
  - files: `Gui/DopeSheet.cpp`, `Gui/DopeSheet.h`
  - approach: move the per-item body of `rebuildItemRows` (:2335-2389) into `createItemRows(item)`. Keep a map from `RotoDrawableItem*` to the item's `QTreeWidgetItem*`. Replace the rebuild with `syncItemRows()`, which removes the rows of items that are gone (their `itemKnobMap` entries, index entries and painted-frame rows), creates rows for new items, and moves rows whose order changed. The constructor's first build is a sync from empty. Give `itemLabelChanged` its own slot that only sets the text. Call `pruneExpiredKeys` only when rows were removed. Signal connections stay `Qt::UniqueConnection`.
  - verify: phase build. `Tests/gui/m508_roto_dope_sheet_rows.py` row checks pass, and so do the P2.T1 scripts.
  - size: L
- [x] M508.P2.T3 — Re-check visibility only for rows that changed
  - files: `Gui/DopeSheet.h` (`itemRowsRebuilt` signal), `Gui/DopeSheetHierarchyView.cpp`, `Gui/DopeSheetHierarchyView.h`
  - approach: `itemRowsRebuilt` carries the item rows added or moved. `HierarchyView::onItemRowsRebuilt` runs the visibility check for those rows and their parent node only, instead of `checkKnobsVisibleState(dsNode)` over every row.
  - verify: phase build. `m508_roto_dope_sheet_rows.py` passes in full, including the scaling assertion, and the P2.T1 scripts pass.
  - size: M

- [x] M508.P2.T4 — Create item knob rows lazily
  - files: `Gui/DopeSheet.cpp`, `Gui/DopeSheet.h`, `Gui/DopeSheetHierarchyView.cpp`
  - approach: `createItemRows` keeps only the item row and its Shape or Painted Frame row up front. A knob row (with its dimension rows) is created through `addKnobRows` and registered when the knob gains its first key (`keyFrameSet`, already connected), and removed and unregistered when it loses its last (`animationRemoved`). Rows that are shown today stay shown; only never-keyed knob rows, which are hidden today, are no longer built.
  - verify: phase build; `m508_roto_dope_sheet_rows.py` row checks and the P2.T1 scripts pass.
  - size: L
- [x] M508.P2.T5 — Targeted visibility and layout on keys and inserts
  - files: `Gui/DopeSheetHierarchyView.cpp`, `Gui/DopeSheetHierarchyView.h`, `Gui/DopeSheet.cpp`
  - approach: `onKeyframeSetOrRemoved` re-checks only the changed knob's item row and keeps a per-`DSNode` count of shown item rows so the node row's state is O(1). Every `setHidden` call fires only on a real change. `expandBranches` runs under a `QSignalBlocker` after the visibility check, followed by one redraw. `syncItemRows` gets a fast path for one item inserted at the index `itemInserted` passes.
  - verify: phase build; same scripts as P2.T4.
  - size: M
- [x] M508.P2.T6 — Paint only the Dope Sheet rows in the viewport
  - files: `Gui/DopeSheetView.cpp`, `Gui/DopeSheetView.h`
  - approach: `drawRows` and `drawKeyframes` walk only the rows inside the viewport (first via `indexAt`, then `itemBelow`, looked up through the row index), instead of the whole knob-row map. Summary key times per node and item row come from a per-row cache updated on that knob's key change. Nothing changes in how rows or keys look.
  - verify: phase build; same scripts as P2.T4, screenshots unchanged.
  - size: L
- [x] M508.P2.T7 — Assert on the Dope Sheet's own share of the add cost
  - files: `Tests/gui/m508_roto_dope_sheet_rows.py`
  - approach: run the 200 adds twice, once with the Dope Sheet tab in front and once with the Node Graph tab in front (fresh Roto node each time), and assert that the Dope Sheet's per-add cost (front minus hidden) for the last 20 adds is at most 2x the first 20, with a small absolute floor so noise near zero cannot fail it. Keep printing both raw series, and print the delete-50 time.
  - verify: phase build; the script passes in full.
  - size: M

## Phase 508.3: Gate (PM runs)

- [x] M508.P3.T1 — Timing and behaviour under Xvfb
  - files: none
  - approach: run `m508_roto_dope_sheet_rows.py`, `m261_roto_keys_editors.py`, `m124_dope_sheet_time.py`, `m125_dope_sheet_append_clip.py` and `m421_stroke_markers.py` under Xvfb on the `fast` build. Record the before and after add times as a decision.
  - verify: all scripts pass, and the 200-shape build time is recorded next to the P1.T1 baseline
  - size: S

**Verification gate:** P3.T1 green under Xvfb (ctest alone does not prove a GUI refresh fix); the dope sheet screenshot is shared with the user; full debug PR CI green.

## Decisions

- **Baseline (P1.T1, 2026-12-05):** remote release GUI gate run 47522326117 on a4371afeb4. Every row check passes (setup 7, add 206, edits 18); scaling fails: last-20 adds average 2174.03 ms vs 81.67 ms for the first 20 (26.6x). Row rebuilding is the dominant cost, as assumed.
- **Residual cost after P2.T1-T3 (2026-12-05):** phase gate run 47529567812 on 08aa6e7d44: all row checks and m261/m124/m125/m421 pass; adds average 43.5 ms (first 20) to 113.1 ms (last 20), ratio 2.60 against the 2x limit, down from 2174 ms. An opus consultant traced the rest to hidden per-knob rows on every shape, full-tree visibility re-checks on each key, unconditional `setHidden`/expansion relayouts and unclipped painting in `DopeSheetView`, plus out-of-scope engine and overlay cost (O(N^2) `generateUniqueName`, per-item `refreshNodesConnections` and content hash, full overlay redraw). Added P2.T4-T7. `Gui/DopeSheetView.cpp` joins the scope since it is the Dope Sheet's own painter; rows still look the same. The scaling assertion moves to the Dope Sheet's share (tab in front minus tab hidden), because the engine's own O(N) makes a 2x limit on total add time unreliable. The engine cost goes to an E6 stub via the inbox.
- **Gate result (P3.T1, 2026-12-05):** run 47546141135 on 6059cd5ad9 (release, Xvfb): m508, m261, m124, m125 and m421 all pass. 200-shape add with the Dope Sheet in front: last-20 mean 60.2 ms (baseline 2174 ms on a4371afeb4); with the Node Graph in front 58.4 ms, so the Dope Sheet's share is 3.88 ms for the first 20 adds and 1.80 ms for the last 20. The rest of the growth is engine cost, filed as an E6 stub. Deleting 50 shapes takes 4827 ms (it was 7001 ms on 08aa6e7d44). Phase 3 also caught an `m261` regression: lazy rows missed undo, because `Knob::setKeyFrame(KeyFrame)` doesn't emit `keyFrameSet`. 6059cd5ad9 fixed it by also following `valueChanged` and the multi-key signals. Screenshots were sent to the user for approval.
- 2026-12-05 (natron-executor-4): r2 gate run 47586415678 on abf61fe721 passes all five GUI scripts. The hidden pass now matches the front pass's panels and tabs and only removes the node's Dope Sheet rows (`DopeSheetView::removeNodeRows`, test-only invokable): share 4.26 ms first 20 adds, 8.36 ms last 20, Dope Sheet-free 60.94 ms. The earlier 2x failure came from the Roto panel, overlay and curve editor being open only in the front pass. Deleting 50 shapes takes about 5.3 s, almost all outside the Dope Sheet. User approved the two screenshots (2026-12-05).
- 2026-12-05 (shipped, natron-executor-4): PR CI run 47589802307 green after rerunning its failed jobs (the first attempt failed only `WarpChainAbortLatencyTest`, a main-wide flake now handled by M818 - Warp Chain Abort Test Flake). PR #564 squash-merged into main as 4a5962d6ab.
