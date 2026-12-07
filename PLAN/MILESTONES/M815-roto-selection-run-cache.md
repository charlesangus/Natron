# M815 - Roto Selection Run Cache

On the no-warp path, the redraw where the Roto selection changes rebuilds and re-uploads every draw-list run after the first changed shape. M766 - Roto Overlay Draw Speed's profile found it. Selection is part of each shape's signature (`Engine/RotoCurveInteract.cpp` ~3305, ~3335-3377), each selected shape gets its own run (~3844), and run caches are matched by position (`Engine/OverlayDrawListPen.h` ~242-252), so selecting one shape shifts every later run's hash. This milestone keys run caches by content so a selection change rebuilds only the runs whose shapes changed. M815 is a member of F25 - Overlay Flow and branches off `feature/f25-overlay-flow` after M766 - Roto Overlay Draw Speed merges there.

## Scope

**In:**
- Content-keyed run caches in `Engine/OverlayDrawListPen.{h,cpp}` (for example first and last shape identity plus signature) and the matching use in `RotoCurveInteract::drawCurvesOverlay`.
- A `RotoCurvesOverlayCache_Test` case counting uploads on a selection change.

**Out:**
- Remapping on selection through a warp chain (M435 - Overlays Deform Through Warps; mapping exists only for a non-empty chain).
- Per-redraw signature walk and bbox costs (M766 - Roto Overlay Draw Speed).

**Edge cases:**
- Reordering, inserting or deleting a shape in the middle: only runs touching the change rebuild.
- Deselecting, selecting several shapes, select-all and a hovered feather bar draw exactly as before (pixel-identical).
- A shape selected twice in a row without change rebuilds nothing.
- Cache size stays bounded: entries for runs no longer present are dropped.
- The warped path's cached redraw is not slower.

**Assumptions:**
- Run identity by first/last shape plus signature is sufficient; if two runs can collide, include the run's shape count in the key. The implementer settles this and records it.

## Phase 815.1: Content-keyed run caches

- [x] M815.P1.T1 — Add a failing selection-change upload test
  - files: `Tests/RotoCurvesOverlayCache_Test.cpp`
  - approach: build 500 shapes, redraw to warm the cache, select one shape in the middle, redraw, and read the upload counter the existing tests use. Assert at most the runs touching the selected shape rebuild, and that the drawn overlay equals a fresh cache's output. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, `ASSERT_TRUE(ptr != nullptr)`.
  - verify: the test builds and fails on the current code (every later run uploads); record the counts.
  - size: M

- [x] M815.P1.T2 — Key run caches by content instead of position
  - files: `Engine/OverlayDrawListPen.h` (~242-252), `Engine/OverlayDrawListPen.cpp`, `Engine/RotoCurveInteract.cpp` (~3305, ~3335-3377, ~3844)
  - approach: look a run's cache up by a content key (first/last shape identity plus signature) rather than its index; drop entries not used in the pass. Keep the per-list shadow-then-colour order and the draw order unchanged.
  - verify: the P1.T1 test passes; the other `RotoCurvesOverlayCache_Test` and `OverlayDrawList_Test` cases still pass, including the no-upload-on-unchanged-redraw check.
  - size: L

**Verification gate:** `RotoCurvesOverlayCache_Test`, `OverlayDrawList_Test` and `RotoOverlayDrawSpeed_Test` green; `m434_overlay_cache.py` and `m766_roto_overlay_draw.py` green with 0 differing pixels; one remote gate.

## Decisions
- 2026-12-07 — P1.T1 (65aedd2ce3): on the position-keyed cache, selecting shape 252 among 500 (every fifth selected) rebuilt 101 runs (gate 47807809594, bound 3). P1.T2 (397fdb58b5): run caches keyed by first item, last item and item count; the signature is left out of the key so an edited run keeps its list address and rebuilds in place through `rebuildFor(signature)`; entries not looked up in a pass are erased. `DeletingTheFirstShapeRebuildsTheListsThatShifted` became `DeletingTheFirstShapeRebuildsNoOtherList` (0 rebuilds). Gate 47814676816: 1343/1343, `m434_overlay_cache.py` and `m766_roto_overlay_draw.py` green.
