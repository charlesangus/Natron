## Pending


### 2026-12-05T14:50:00Z — change-request
- refs: M766
- New milestone, "Roto Selection Redraw Keeps Unchanged Runs" (E23, F25 candidate). Found in M766 - Roto Overlay Draw Speed's profile: on the no-warp path, the redraw where the roto selection changes rebuilds and re-uploads every draw-list run after the first changed shape. Selection is part of each shape's signature (`Engine/RotoCurveInteract.cpp` ~3305, ~3335–3377), each selected shape gets its own run (~3844), and run caches are matched by position (`Engine/OverlayDrawListPen.h` ~242–252), so selecting one shape shifts every later run's hash. Goal: key run caches by content (e.g. first/last shape identity plus signature) so a selection change rebuilds only the runs whose shapes changed. Verify with a `RotoCurvesOverlayCache_Test` case: with 500 shapes, selecting one rebuilds at most the runs touching it (upload counter), and the overlay stays pixel-identical.

### 2026-12-05T17:10:00Z — change-request
- refs: M412, M407
- Follow-up for F19 - Particles (before the Feature ships, or as a task in M409 - Particle GPU Path): nothing tests PopCollide with the solver in 2D mode. `PopCollide_Test.cpp` always steps without the planar flag. `GeoParticles::step`'s `flatten()` zeroes P.z/v.z after integration, so z from a collision response is cleared within the substep, but a 3D SDF collider whose normals have a z component could still skew the in-plane response before that. Add a test: a 2D-mode particle stream hitting a collider whose surface is oblique in z, asserting in-plane bounce/slide matches the projected normal and that P.z/v.z stay 0; fix the response (project the normal into the plane in 2D mode) if it fails. Found while merging M407 - Particle Collisions into M412 - 2D Image Particles.

### 2026-12-05T19:00:00Z — change-request
- refs: M436, M435
- New milestone, "Overlay Press Waits For The Pen Map" (E23, F25 candidate). `ViewerTabPrivate::mapPenThroughChain` (`Gui/ViewerTab20.cpp` ~382–405) refuses a press when the prepared map for the chain's current state (e.g. SplineWarp) isn't ready yet, so the press falls through to the viewer's rectangle selection, clears the Roto selection and the drag does nothing. Seen once in `m435_overlays_through_warps.py`'s roto-splinewarp case (run 47540314362), passing on re-run. Users hit it too when they press quickly after a change. Goal: a press on a mapped overlay while the pen map is pending is held (or the map prepared synchronously for the press) rather than refused; the GUI test waits for the pen map as well as the drawing.

### 2026-12-05T23:00:00Z — info
- refs: M508
- Re-filed by /cat-plan from a 20:30 change-request ("Dope Sheet Adds Roto Shapes Incrementally"), which duplicates M508 - Incremental Roto Dope Sheet Rows. An extra repro for its gate: M766 - Roto Overlay Draw Speed's GUI test, building 500 shapes with the Roto's settings panel open, saw `DopeSheet::onCurveContextItemsChanged` (`Gui/DopeSheet.cpp` ~1350) call `DSNode::rebuildItemRows` (~2310–2409) per new shape, deleting and recreating every row and reconnecting signals, with a cleanup loop searching the full row list per entry: at least quadratic, about 381 squares in 10 minutes under Xvfb. Useful check: adding the 500th shape to a 499-shape Roto with its panel open costs about the same as adding the first.
