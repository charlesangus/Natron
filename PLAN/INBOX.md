## Pending



### 2026-12-05T14:50:00Z — change-request
- refs: M766
- New milestone, "Roto Selection Redraw Keeps Unchanged Runs" (E23, F25 candidate). Found in M766 - Roto Overlay Draw Speed's profile: on the no-warp path, the redraw where the roto selection changes rebuilds and re-uploads every draw-list run after the first changed shape. Selection is part of each shape's signature (`Engine/RotoCurveInteract.cpp` ~3305, ~3335–3377), each selected shape gets its own run (~3844), and run caches are matched by position (`Engine/OverlayDrawListPen.h` ~242–252), so selecting one shape shifts every later run's hash. Goal: key run caches by content (e.g. first/last shape identity plus signature) so a selection change rebuilds only the runs whose shapes changed. Verify with a `RotoCurvesOverlayCache_Test` case: with 500 shapes, selecting one rebuilds at most the runs touching it (upload counter), and the overlay stays pixel-identical.
