# M751 - Traced Lens Off-Axis And Virtual Focus

Two accuracy gaps left in the traced lens by the F13 - ZDefocus Rework review rounds. First, when the
2D anamorphic field table blends between grid points, `toFrame` turns the kernel's map and spot mesh into
the lookup's frame but leaves the decentre shift, the centroid and the rim outline in each neighbour's own
frame, because they are scalars along the field direction; off the lens's axes the blended kernel's coma
and vignetting cut point the wrong way (found in M476 - Traced Anamorphic Bokeh, PR #521 review round 1).
Second, a negative Filmback Offset (focus past infinity) or one focusing nearer than the focal length is
clamped before the lens table is built, so M473 - Lens Camera And Focus Controls' edge cases hold only for
the thin lens (PR #505 review round 1; M473's 2026-12-03 decision deferred it here). This milestone
carries a vector shift and a 2D rim centre through `LensTable`, `BokehKernel` and `TracedLens`, and lets
the table build at a virtual focus. Work happens on the Feature branch `feature/f13-zdefocus-rework`
(epic E24, member of F13 - ZDefocus Rework).

## Scope

**In:**
- A 2D decentre shift (tangential and sagittal components, relative to the thin-lens radius like `a`) and a 2D rim-outline centre on `TracedKernel`, `KernelLookup` and `RimOutline`, turned by `toFrame` together with the map and the mesh, mirrored by the mirrored lookups, blended by `blendKernel` / `blendLookup` / `addLobes`, and drawn by `BokehKernel::fromTraced` and `TracedLens` (`stopScale`).
- An off-axis test on the anamorphic fixture comparing a blended 2D lookup between grid points with the spot traced directly at that point.
- Traced Filmback Offset without a clamp: the offset goes into `LensTableParams` and the `LensTableCache` key; the table places the sensor at the infinity focus plus the offset; `Optics::focusTo()` accepts a virtual focus; the table's u axis reaches past 1 when the focus is virtual; a negative radius at infinity is handled in `tracedRadiiAtInfinity`, the kernel caps and the traced GPU stages, in both Defocus and ZDefocus.

**Out:**
- The thin-lens Filmback Offset path: already follows the image equation (M473 - Lens Camera And Focus Controls).
- New knobs: none; the existing `focusMethod` / `filmbackOffset` knobs drive it.
- GPU lens-grid tracing (`Engine/Gpu/Kernels/lenstable.slang`): it traces at the build's sensor plane already and only needs the new sensor position passed through `LensGridJob::sensorZ`.

**Edge cases:**
- On-axis and on the lens's x or y axis the rotation is zero: lookups must be bit-identical to today (`LensTable.FieldGridMatchesTheRadialTableAtMatchingRadii` keeps passing unchanged).
- A radial (rotationally symmetric) table: the sagittal shift and the rim centre's y stay 0; results unchanged.
- Mirrored quadrants (`(x < 0) != (y < 0)`): the sagittal shift and the rim centre's y flip sign with the mirror.
- Filmback Offset exactly 0: focus at infinity, identical table and cache key to Focal Plane at infinity.
- Negative offset (past infinity): no depth is in focus; every depth, infinity included, is on one side of the virtual focus, so u for all depths has one sign and infinity's radius is non-zero with the opposite sign to today's.
- Offset focusing nearer than the focal length: traced as is, no clamp (M473's no-close-focus-clamp decision).
- Kernel caps (Max Size): scale the kernel's size only; shape comes from the true defocus (project rule: traced bokeh keeps its accurate character).

**Assumptions:**
- `RimOutline` stays a polar outline (`r`, `rLow` over 0..π about its centre); turning it means moving the centre in 2D and resampling the angles, not a new representation.
- `Optics::focusTo()`'s callers outside `LensTable::buildTable` (`TracedLensKnobs::focusDistanceForOffset`) keep their meaning for a real focus.

## Decisions

- 2026-12-04 — Two phases, rotation first (planner): the rotation work changes the lookup structs that the virtual-focus phase's kernel caps also read, so landing it first avoids a second pass over `BokehKernel::fromTraced`.
- 2026-12-04 — Accurate character (project rule, user 2026-12-04): caps scale size only; neither phase may flatten the traced shape to fit a cap.
- 2026-12-31 — GPU parity added as P1.T3 (PM, freshness check): `zdefocus_traced.slang` re-implements `toFrame`/`blendLookup`/`fromTraced`, so a CPU-only change breaks `LensLookupGpu.FieldGrid*MatchTheCpu`; the phase lands CPU and GPU together.
- Phase 751.2 landed as 9c19766da5 on milestone/m751-traced-lens-off-axis-and-virtual-focus: negative Filmback Offset builds a virtual-focus table (CPU and GPU).
- Gate 1 (run 53013939721) showed the Phase 1 bake dropped the sagittal intercept, so off-axis entries had no sideways component to rotate. abd454b46b bakes shiftY and a density-weighted centroidY for non-symmetric lenses (CPU+GPU entry layout grew two slots) and replaces the out-of-coverage blend test with one against a coincident grid node (centre ≤2%, measured 0.95%). The anamorphic ZDefocus golden change is intended (corner spots only); re-recorded by gate 2.
- 2026-12-31 — **Sub-focal-length focus renders with a warning (user):** a traced Focal Plane nearer than the lens can focus (no real image) renders at the closest focus the traced lens can reach and shows a node-status warning, instead of failing. Same for a Filmback Offset that would put the sensor inside the lens.

## Phase 751.1: Turn shift and rim with the kernel

- [x] M751.P1.T1 — Vector shift and 2D rim centre in LensTable, turned by toFrame
  - files: `Engine/Nodes/Filter/LensTable.h` (`RimOutline` ~60-128, `TracedKernel::shift`/`centroid` ~144-146, `KernelLookup` ~176-179), `Engine/Nodes/Filter/LensTable.cpp` (`fitKernel` sets `k->shift` ~1376 and `centroid` ~1368; `toFrame` ~2626-2658 and its comment; `mirrorMesh` callers in `kernel(u, x, y, ...)` ~2737-2778 and `lookupPlain(u, x, y, ...)` ~2949-3003; `blendKernel` ~2780; `addLobes` ~2873-2900; `blendLookup` shift ~3030-3036 and rim centre ~3063-3075; reach ~2317 and the mesh fallback ~990, ~3106), `Tests/Native/LensTable_Test.cpp`
  - approach: replace `shift` with `shiftX` (along the field direction, today's value) and `shiftY` (sagittal), `centroid` with `centroidX`/`centroidY`, and give `RimOutline` a `cy` beside `cx`. Fit still fills the X parts and 0 for Y. `toFrame(e, delta, ...)` turns (shiftX, shiftY), (centroidX, centroidY) and (cx, cy) by delta, and resamples `r`/`rLow` (the full 0..2π outline) at t − delta about the turned centre. The mirror branches negate `shiftY`, `centroidY` and `cy` alongside `rim.mirror()`. Blends weight every component. Reach bounds use `hypot(shiftX, shiftY)`. Rename every reader on the branch (`git grep -n -E "\.shift\b|->shift\b|centroid|rim\.cx"`), including `Tests/Native/LensTableGpu_Test.cpp` ~101-468. Add a `tracePoint(u, x, y, channel, grid, hx, hy)` overload that passes both image coordinates to `_sampler` (the radial one passes y = 0, ~3143). New test `LensTable.OffAxisBlendMatchesTheDirectlyTracedSpot` on `kAnamorphic` with `fieldGrid`: at an off-axis point between grid nodes (e.g. (0.55, 0.4)) and several u, the blended `lookup()`'s spot centre (map applied to the stop centroid plus shift, scaled by the thin-lens radius) and rim centre direction match the centroid of `tracePoint(u, x, y, ...)` hits within a tolerance the test documents, and today's code (scalar shift) fails it.
  - verify: `LensTable.*` and `LensTableGpu.*` ctest pass on the branch; `LensTable.FieldGridMatchesTheRadialTableAtMatchingRadii` and `LensTable.MirroredLookupsMirrorTheKernel` pass unchanged; the new off-axis test passes.
  - size: L

- [x] M751.P1.T2 — Draw the 2D shift and rim centre in BokehKernel and TracedLens
  - files: `Engine/Nodes/Filter/BokehKernel.cpp` (`fromTraced` offset ~1433-1435, `TracedShape::setRim` ~594, rim finiteness ~1278, mesh path ~1290), `Engine/Nodes/Filter/BokehKernel.h` (~252-276 docs), `Engine/Nodes/Filter/TracedLens.cpp` (`lookup->shift *= stopScale` ~639 and ~936), `Tests/Native/BokehKernel_Test.cpp`
  - approach: the kernel offset becomes the field-direction rotation (c, s) applied to (shiftX, shiftY), scaled by (rx, ry) and signed by `beyondFocus` and the character blend exactly as today's X term. `setRim` places the outline at (cx, cy) turned by (c, s). `TracedLens` scales both shift components and the centroid by `stopScale`. Update existing tests that set `lens.shift` (`BokehKernel_Test.cpp` ~1005) and `rim.cx` (~971).
  - verify: existing `BokehKernel.Traced*` tests pass; new `BokehKernel.TracedSagittalShiftMovesTheKernelOffTheFieldAxis` (a lookup with shiftY ≠ 0 puts the kernel's light centroid off the field direction by the expected amount, mirrored for a mirrored field position); `NativeDefocus*` and `NativeZDefocus*` traced tests pass (radial lenses: bit-identical output).
  - size: M

- [x] M751.P1.T3 — GPU parity for the 2D shift and rim centre
  - files: `Engine/Gpu/Kernels/zdefocus_traced.slang` (`entryMap`, `cellScalars`, `cellRim`, the lookup output layout `kOutShift`/`kOutCentroid`/`kOutRimCx`, `buildTraced` offset `K.off` and the rim edge test), the C++ host code that sizes/reads the lookup output, `Tests/Native/LensLookupGpu_Test.cpp` (output-layout constants and readers)
  - approach: mirror P1.T1/P1.T2 on the GPU. Per entry, turn (shift, 0), (centroid, 0) and (cx, 0) by delta into the lookup frame before blending, and resample the rim at t − delta in `cellRim`; add sagittal output slots; `buildTraced` uses the 2D offset rotated by (c, s) and a 2D rim centre. The packed per-entry table block (`appendGpuBlock`) stays X-only.
  - verify: `LensLookupGpu.FieldGridLobesMatchTheCpu` and `LensLookupGpu.FieldGridTracedKernelsMatchTheCpu` pass (off-axis, off-diagonal points); `NativeZDefocusGpu*` traced tests match the CPU; slangc compiles every traced entry point.
  - size: L

## Phase 751.2: Virtual focus for traced lenses

- [x] M751.P2.T1 — Build a lens table at a sensor offset, including a virtual focus
  - files: `Engine/Optics/Paraxial.h` (`focusTo` ~69), `Engine/Optics/Paraxial.cpp` (~160), `Engine/Nodes/Filter/LensTable.h` (`LensTableParams` ~203), `Engine/Nodes/Filter/LensTable.cpp` (focus ~1503-1561, u axis ~1564), `Engine/Nodes/Filter/LensTableCache.cpp` (`tableKey` ~91), `Tests/Native/LensTable_Test.cpp`, `Tests/Native/OpticsTrace_Test.cpp` (already exercises `focusTo`/`paraxialFacts`)
  - approach: add `LensTableParams::filmbackOffsetMm` (optional; NaN or unset = focus by `focusDistanceMm` as today) and append it to the cache key. With an offset, put the sensor at the best-focus position for infinity plus the offset instead of focusing at `std::max(p.focusDistanceMm, 1.01 * p.focalLengthMm)` (~1503; remove that clamp too for the distance path). Let `Optics::focusTo()` return the image plane of a virtual object (point at or inside the front focal point, or beyond infinity as a negative distance) instead of failing; keep its error only for a lens without focusing power. When the focus is virtual, u = r / rInf no longer lies in (−∞, 1) for real depths: extend `_u` past 1 (and the sign convention documented at ~1563) so every real depth up to infinity has table rows; keep the current axis for a real focus so existing tables are unchanged.
  - verify: new tests `LensTable.NegativeFilmbackOffsetBuildsAVirtualFocus` (the table builds, `backFocusMm()` equals the infinity table's plus the offset within 1e-6 mm, and kernels at the depths' u are valid) and `LensTable.FilmbackOffsetZeroMatchesTheInfinityTable` (same kernels as focus at infinity); a `focusTo` test for a virtual object; `LensTable.*` passes.
  - size: L

- [x] M751.P2.T2 — Defocus and ZDefocus pass the offset through and handle a negative radius at infinity
  - files: `Engine/Nodes/Filter/Defocus.cpp` (`getParams` ~1006-1031, `offsetFocusDistanceMm` ~1037-1054, `readTracedLens` ~1056-1070, `tracedRadiiAtInfinity` callers ~1130, ~1376, ~1789), `Engine/Nodes/Filter/ZDefocus.cpp` (`table->focusDistanceMm` ~1397, the kernel caps ~1610-1625 which require `cocAtInfinity > 0`, `tracedCocAtInfinity` ~1816, ~1837, ~2725), `Engine/Nodes/Filter/TracedLens.cpp` (`tracedFocusDistanceMm` ~497, `tracedRelativeDefocus` ~513, `tracedRadiiAtInfinity` ~520-536, `beyondFocus = u > 0.` ~621), `Engine/Nodes/Filter/TracedStagesGpu.cpp`, `Engine/Gpu/Kernels/lensstages.slang`, `Tests/Native/NativeDefocus_Test.cpp`, `Tests/Native/NativeZDefocus_Test.cpp`
  - approach: with Filmback Offset chosen and a traced lens, fill `LensTableParams::filmbackOffsetMm` from the knob instead of converting to a clamped focus distance. `tracedRadiiAtInfinity` keeps the sign of a negative CoC at infinity (focus past infinity) instead of returning 0; `tracedRelativeDefocus` and `beyondFocus` follow the virtual focus's side. The caps scale the kernel's size only (shape from the true u), for either sign. Check the traced GPU stages for any assumption that the radius at infinity is positive (abs, sqrt, divisions) and make them sign-aware, with CPU/GPU parity. No legacy import paths.
  - verify: new `NativeZDefocusTest.TracedNegativeFilmbackOffsetPutsEveryDepthInFront` and `NativeDefocusTest.TracedNegativeFilmbackOffsetBlursInfinity` (mirroring the thin-lens `NegativeFilmbackOffsetPutsEveryDepthInFront` ~1087: no depth sharp, blur grows towards the camera, infinity blurred); a sub-focal-length offset renders without a clamp; the existing `TracedFilmbackOffsetFocusesAtTheParaxialDistance` tests (~1311, ~1175) pass; the GPU traced tests in `NativeDefocusGpu_Test.cpp` / `NativeZDefocusGpu_Test.cpp` match the CPU for a negative offset.
  - size: L

**Verification gate:** the branch builds; ctest `LensTable.*`, `LensTableGpu.*`, `BokehKernel.*`, `NativeDefocus*`, `NativeZDefocus*`, `NativeDefocusGpu*` and the Optics tests pass, including the new off-axis and virtual-focus tests; PR CI green against `feature/f13-zdefocus-rework`.
- 2026-12-31 — Phase 751.1 f33888c324 (milestone/m751-traced-lens-off-axis-and-virtual-focus): new tests LensTableFieldGrid.OffAxisBlendMatchesTheDirectlyTracedSpot, BokehKernel.TracedSagittalShiftMovesTheKernelOffTheFieldAxis; GPU lookup output gains shiftY/centroidY/rimCy slots (kTracedLookupFloats 17). The centroid is not scaled by stopScale (stop coordinates; the GPU never scaled it). C++ first compiled by the remote gate.
- 2027-01-01 — (user) Manual Size scales the whole traced kernel, aberrations included, to the requested size, not only the defocus disc. Shape is kept and cost stays bounded at far focus. Before this, a negative Filmback Offset with a manual size (focus mapped to 1e6 mm) enlarged aberrations about 10,000x, giving 2048 px kernels and 139 s frames.
