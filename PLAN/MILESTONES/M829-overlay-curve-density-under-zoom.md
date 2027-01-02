# M829 - Overlay Curve Density Under Zoom

Two follow-ups from M766 - Roto Overlay Draw Speed (inbox entry 2026-12-06T09:00:00Z, items 1 and 3; item 2 of that entry is handled elsewhere). Adaptive overlay curve density ignores the zoom of a downstream linear transform that the overlay is drawn through, and `OverlaySupport::beginDrawListBatch` opens a GL pass for work that is never drawn. Both follow M766's adaptive Roto curves and PR #596's review.

(1) M766 made the Roto overlay tessellate adaptively: about one point per `Bezier::kOverlayPixelsPerPoint` (4) screen pixels, sized from the viewer's `getPixelScale` through `overlayPixelSize` in `Engine/RotoCurveInteract.cpp` (~3285, used at ~3399 in `drawCurvesOverlay`'s walk and at ~3508 in the per-shape draw). The viewer draws an overlay that sits behind a downstream linear transform (a Transform, CornerPin or similar, as M435 - Overlays Deform Through Warps resolves it) by loading that transform into the GL modelview (`ViewerGL::drawOverlayDrawList`, `glLoadMatrixd(_imp->overlayMapping.modelview)`, `Gui/ViewerGL.cpp` ~4715). The curve is built in the Roto's own canonical space, so under a 2x downstream scale-up its points are twice as far apart on screen: about one per 8 screen pixels instead of 4, and visible corners on curves. The fix folds the modelview scale into the pixel size passed to `Bezier::getOverlayPolygons`.

(3) `OverlaySupport::beginDrawListBatch` (`Engine/OverlaySupport.h` ~230, `ViewerGL::beginDrawListBatch` `Gui/ViewerGL.cpp` ~4723) opens a GL pass (`NodeOverlayRenderer::beginPass`: `glPushAttrib`, `glPushClientAttrib`, state setup) even while `ViewerGL` is collecting scene overlays (`beginOverlayCollection`, ~4852), where `drawOverlayDrawList` returns early at its `collectingOverlays` check. Each scene-overlay refresh therefore pushes and pops the attribute stacks with no draws. Skip the pass while collecting, keeping the depth counter balanced.

M766's code is in `origin/feature/f25-overlay-flow` and reaches main with F25 - Overlay Flow; this milestone starts after that merge.

## Scope

**In:**
- A viewport accessor in `OverlaySupport` for the pixel scale an overlay is effectively drawn at, the viewer's own zoom folded with the modelview an overlay is loaded under, and its use for the Roto overlay's curve density.
- Skipping the batch's GL pass while the viewer collects overlays, with a unit test of the begin/end bookkeeping.

**Out:**
- Hit-testing tolerances: they stay in the viewer's own pixel scale (`RotoCurveInteract::getPixelScale`), since the pen position is mapped back into the overlay's space already.
- Curve density through non-linear warps and projected surfaces: the warped path (`OverlayPointMap` mappers) and the surface path (`OverlaySurfaceDraw::stepFor`) size their own sampling, as M435 - Overlays Deform Through Warps and M436 - Overlays On Projected Geometry built them.
- Other overlays that tessellate (SplineWarp's curves and so on): Roto only, since only Roto's polygons are adaptive.
- The flaky tests listed in item 2 of the same inbox entry.

**Edge cases:**
- No mapping (a plain overlay, or one under a chain with no linear part): the effective scale equals `getPixelScale`, so every existing result and the M766 screenshots stay identical.
- A downstream scale-down (0.5x): the effective pixel size doubles and the curve gets fewer points, as it shows smaller. The floor and cap of `Bezier::kOverlayMinPointsPerSegment` and `kOverlayMaxPointsPerSegment` still apply.
- A non-uniform or rotated modelview: the effective pixel size takes the finer axis, as `overlayPixelSize` already takes `min(x, y)`.
- The curve cache: `Bezier::getOverlayPolygons` keys on its pixel-size step, and the draw-list hash includes the polygons pointer, so a change of downstream scale produces a new result and a new list. No key change is needed; the test below checks it.
- A scene-overlay collection that begins while a batch is open (the batch's outermost `begin` ran before `beginOverlayCollection`): the batch remembers whether it opened a pass, and `end` closes only a pass it opened.

**Assumptions:**
- The overlay mapping and its modelview are set (`ViewerGL::setOverlayMapping`, ~4757) before the node's `drawOverlay` runs, so the accessor sees the right matrix when Roto builds its polygons. Task 1 checks this on the call order.

## Phase 829.1: Density under a downstream scale

- [x] M829.P1.T1 — Overlay pixel scale accessor
  - files: `Engine/OverlaySupport.h` (new virtual next to `getPixelScale`, ~79), `Gui/ViewerGL.h`, `Gui/ViewerGL.cpp` (override near `getPixelScale` ~4518, reusing `overlayPixelsPerUnit` ~4561 and `_imp->overlayMapping`), `Gui/ViewerGLPrivate.h` if the mapping state needs reading
  - approach: add `virtual void getOverlayPixelScale(double& xScale, double& yScale) const` to `OverlaySupport`, defaulting to `getPixelScale`. `ViewerGL` overrides it: with no active `overlayMapping` it returns `getPixelScale`; with one, it divides the viewer's pixel scale by the modelview's linear scale along each axis (the column norms of the 2x2 part, `hypot(m[0], m[1])` and `hypot(m[4], m[5])`), so a 2x scale-up halves it. The surface and warped-chain mappings (`overlaySurfaceMapping`, mapper chains) return `getPixelScale` unchanged. Comments say what the accessor is for: sizing geometry the overlay builds, not hit tolerances. The other `OverlaySupport` implementers (OFX viewport, test viewports) take the default.
  - verify: the build compiles every implementer. A new unit test of the scale arithmetic (a free function `overlayEffectivePixelScale(pixelScale, modelview)` in `Gui/ViewerGL.cpp`'s anonymous namespace moved to `Gui/OverlayMapScale.h`, so a test can include it without a GL context) checks identity, a 2x uniform scale, a 0.5x scale, a non-uniform scale and a 90-degree rotation, in `Tests/OverlayMapScale_Test.cpp` registered in `Tests/CMakeLists.txt`.
  - size: M

- [x] M829.P1.T2 — Roto sizes its curves from the accessor
  - files: `Engine/RotoCurveInteract.cpp` (`drawCurvesOverlay` ~3945, the walk at ~3399 and the per-shape draw at ~3508, `overlayPixelSize` ~3285), `Engine/RotoCurveInteract.h` if the pixel scale is passed through a struct
  - approach: in `drawCurvesOverlay`, read `overlay->getOverlayPixelScale(...)` for the density only (`overlayPixelSize(densityScale)` at both `getOverlayPolygons` calls) and keep `overlay->getPixelScale` for everything else, including the hash part that appends `pixelScale.first / pixelScale.second` (the feather hint lines are as long on screen as the canonical direction they follow, and the pen tolerance stays in the viewer's own scale). If the two walk and draw sites read different pixel scales for one shape, the second `getOverlayPolygons` call would replace the cached result: both use the one `densityScale` value captured once per pass.
  - verify: `RotoCurvesOverlayCache_Test` gains a case with a recording viewport whose `getOverlayPixelScale` returns half its `getPixelScale`: the shape's polygon has twice the points per segment of the plain pass; returning to the plain scale returns the plain polygon and a different draw-list hash in between. Every existing case in that file and in `RotoOverlayDrawSpeed_Test` passes unchanged.
  - size: M

- [x] M829.P1.T3 — Viewer check under a 2x downstream scale
  - files: new `Tests/gui/m829_overlay_density_under_zoom.py`, modelled on `Tests/gui/m435_overlays_through_warps.py` and `Tests/gui/m434_overlay_cache.py`
  - approach: Roto (one rounded Bezier with several curved segments) feeding a Transform, viewed on the Transform. Grab the viewer at Transform scale 1 and at 2 (Roto's overlay shown, the Transform's own gizmo hidden), and read the draw probe's per-pass `vertices` count (`NATRON_OVERLAY_DRAW_LOG`, as `m434_overlay_cache.py` reads it) for the Roto's lists. Check that the vertex count at scale 2 is about twice that at scale 1 (within 25%, outside the floor and cap) and that the plain Roto with no Transform draws the same vertex count at the same effective zoom. Screenshots at both scales go to the user.
  - verify: the script passes on the new AppImage and fails (the vertex counts equal) on the pre-fix AppImage; `m434_overlay_cache.py`, `m435_overlays_through_warps.py` and `m436_overlays_on_geometry.py` and `m766_roto_overlay_draw.py` scripts still pass.
  - size: M

## Phase 829.2: No idle GL pass while collecting

- [x] M829.P2.T1 — Skip the batch's GL pass while collecting
  - files: `Gui/ViewerGL.cpp` (`beginDrawListBatch`, `endDrawListBatch`, `closeOpenDrawListBatch` ~4723-4750), `Gui/ViewerGLPrivate.h` (`drawListBatchDepth`, `drawListPass`), `Gui/NodeOverlayRenderer.h` and `.cpp` for a small GL-free bookkeeping type, `Tests/NodeOverlayRenderer_Test.cpp`
  - approach: factor the depth counter and an `opened` flag into a `DrawListBatchGate` (no GL calls: `bool begin(bool collecting)` returns true only for the outermost call that should open a pass, `bool end()` returns true only when the outermost call closes a pass this gate opened, `bool closeAll()` for `closeOpenDrawListBatch`). `ViewerGL::beginDrawListBatch` calls `NodeOverlayRenderer::beginPass` only when the gate says so, passing `_imp->collectingOverlays`; `endDrawListBatch` and `closeOpenDrawListBatch` call `endPass` only when the gate says so. The depth stays balanced whatever order collection starts and stops in, and a pass opened before a collection began is still closed.
  - verify: `NodeOverlayRenderer_Test` gains cases for the gate: a nested pair while collecting opens nothing; a pair outside collecting opens once and closes once; a batch opened outside collecting and ended during it closes its pass; `closeAll` closes only an opened pass. `Tests/gui/m436_overlays_on_geometry.py` and `Tests/gui/m435_overlays_through_warps.py` (scene overlays) pass on the remote `--gui` gate.
  - size: M

**Verification gate:** `OverlayMapScale_Test`, `RotoCurvesOverlayCache_Test`, `NodeOverlayRenderer_Test`, `RotoOverlayDrawSpeed_Test` and the full ctest suite green on a remote release build with `--gui`, running `m829_overlay_density_under_zoom.py`, `m434_overlay_cache.py` and `m435_overlays_through_warps.py`. `m766_roto_overlay_draw.py` and its four draw-check screenshots must stay pixel-identical (no mapping, so no change), and the 2x screenshots go to the user to approve the denser curve.

## Decisions

- 2027-01-01 — 4fd4864871 (milestone/m829-overlay-curve-density-under-zoom): accessor + `Gui/OverlayMapScale.h` with tests, Roto density from it (P1.T2), `DrawListBatchGate` (P2.T1; draw paths also pass the shared pass only when it is open), and the m829 GUI script (with `NATRON_OVERLAY_PROBE_GL=nodash`, since dashes follow the viewer scale). P1.T1 deviation (PM): an all-linear downstream chain (Transform, CornerPin) never sets `overlayMapping` — `chainOf` returns an empty chain and `ViewerTab::drawOverlays` multiplies `placement.matrix` onto the GL modelview directly — so the planned override would always return `getPixelScale`. Chosen: `ViewerTab::drawOverlays` sets the linear placement matrix on the viewer around each node's overlay draw (set/clear guard) and `ViewerGL::getOverlayPixelScale` folds it in; no glGet in a getter. Adds `Gui/ViewerTab20.cpp` to the milestone.
- 2027-01-01 — Gate: remote release run 53197407344 on ab0aa68f4e, ctest 2022/2022 (CacheStressTest passed on retry), m434/m435/m436/m766 GUI pass (m766 screenshots unchanged: its golden compare passed). m829 script failed only because it reconnected the Roto while the viewer input still held the Transform; fixed in d945f85bf4 and re-run against the same build (run 53227033196): 30/0. Transform scale 1 → 254 overlay vertices per pass, scale 2 → 510. 2x screenshots sent to the user for approval.
- 2027-01-01 — Before/after 2x Transform screenshots approved (user).
- 2027-01-02 — PR #959 squash-merged into feature/f61-roto-performance as 40de4be2b7 (PR CI green on 9b081b1f43); main merged into F61 as 1a5df2b384.
