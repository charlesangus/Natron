# M1151 - LensFlare Biconic Surfaces

LensFlare traces lenses with biconic and toroidal surfaces (the cinema anamorphics from M1150 - Cinema And Anamorphic Lenses On Main) on CPU and GPU, lists and previews them in the lens browser, and ships regenerated thumbnails, so F31 - Lens Flares lands with anamorphic flares (user, 2026-12-28).


Deps: M1150 - Cinema And Anamorphic Lenses On Main (merged to main, then main merged into `feature/f31-lens-flares`).

## Scope

**In:**
- LensFlare's CPU ghost/starburst paths and its own GPU trace (`Engine/Gpu/Kernels/lensflare_trace.slang`: today sphere, CylinderX/Y, even/odd asphere) gain the biconic/toroidal shapes, the CPU side reusing `Engine/Optics` from M1150, the GPU side porting the biconic/toroidal intersection math from M478's `opticsTrace.slang` hunks (ade5b7e941) into `lensflare_trace.slang`, with a LensFlare CPU/GPU parity test on an anamorphic lens.
- Ghost preprocessing and M961's small-pupil seeding work for non-rotationally-symmetric lenses (meridional scan assumptions checked).
- Lens browser lists and previews anamorphic lenses in LensFlare; thumbnails regenerated for the new lenses.
- Tests: CPU/GPU parity on an anamorphic lens; a GUI check rendering an anamorphic flare (stretched ghosts/starburst), screenshots to the user at F31's UAT.

**Out:**
- New lens data (M1150).

## Phase 1151.1: GPU biconic/toroidal trace

The CPU trace already handles biconic and toroidal surfaces (`TraceSystem::intersect` → `intersectFreeform`, Engine/Optics/Trace.cpp ~516). The GPU is silently wrong: `describeLensFlareLens` (Engine/Gpu/GpuLensFlare.h ~154-176) has no biconic/toroidal case, so they fall through to Sphere (or Plane), and curvatureX/conicX/rotationRadius are never uploaded.

- [x] M1151.P1.T1 — Trace biconic and toroidal surfaces in lensflare_trace.slang
  - files: Engine/Gpu/Kernels/lensflare_trace.slang, Engine/Gpu/GpuLensFlare.h, Tests/Native/NativeLensFlareGpu_Test.cpp
  - approach: Add kShapeBiconic=6 / kShapeToroidal=7 and GpuLensFlareShape::Biconic/Toroidal. Add curvatureX, conicX, rotationRadius (+1 pad) to LensSurface and GpuLensFlareSurface; update the size static_assert (64 → 80). In describeLensFlareLens, test Biconic/Toroidal before the `curvature == 0` Plane branch and copy the toroidal y^(2i+2) coefficients (refuse past 8, as for aspheres). Port opticsBiconicSag/opticsToroidalSag and the Newton intersect from `git show ade5b7e941 -- Engine/Gpu/Kernels/opticsTrace.slang` into the kernel's float, vertex-relative frame. Keep the CPU's one-extra-step convergence; write toroidal `R - side*root` without cancellation. Add kAnamorphicLenses {"Panavision/c50-50mm-t2.3", "Atlas/orion-40mm-t2"} to parityLenses() and assert lens.isAnamorphic().
  - verify: remote gate `tools/ci/remote/build.sh release --tests`; LensFlareGpu.TracedPositionsMatchTheCpu and TriangleWeightsMatchTheCpu pass for the anamorphic lenses at offAxis() (diagonal azimuth); every existing LensFlareGpu test passes unchanged.
  - size: L
- [x] M1151.P1.T2 — Toroidal and raster parity tests on an anamorphic lens
  - files: Tests/Native/NativeLensFlareGpu_Test.cpp
  - approach: Toroidal traced-position parity on a small synthetic Prescription built in the test (the archive has no TOROIDAL lens), R≠0 and R=0. Add RasterMatchesTheCpuForAnAnamorphicLens (Panavision/c50-50mm-t2.3, off-axis, low divisions for lavapipe) using the existing raster comparison helper. INSTANTIATE_TEST_CASE_P only, no GTEST_SKIP.
  - verify: remote gate `--tests`; the new tests pass on lavapipe.
  - size: M

## Phase 1151.2: CPU ghost preprocessing for non-symmetric lenses

- [x] M1151.P2.T1 — Beam footprint search off the meridional line
  - files: Engine/Nodes/Generator/LensFlareGhosts.cpp, Engine/Nodes/Generator/LensFlareGhosts.h, Tests/Native/LensFlareGhosts_Test.cpp
  - approach: beamFootprint (~306-388) and meridionalReach (~391) scan only local y=0 along the light's azimuth, so M961's seeding assumes the footprint crosses that line. When the lens isAnamorphic() and the meridional scan finds nothing or few rays, scan a coarse 2D lattice over the front surface and start the 16-direction extent walk from the best 2D cell. Rotationally symmetric lenses stay byte-identical. DiscMesh grid, measureGhost bounds and selection are already 2D.
  - verify: new test, a small-pupil anamorphic lens (Sirui/anamorphic-1.33x-24mm-f2.8 or whichever fails today) at diagonal azimuth: initialGrid has hasStopTriangles for every ghost a brute-force 2D scan finds lit; existing LensFlareGhosts tests unchanged; remote gate `--tests`.
  - size: L
- [x] M1151.P2.T2 — Light direction uses each meridian's focal length
  - files: Engine/Nodes/Generator/LensFlareGhosts.cpp, Tests/Native/LensFlareGhosts_Test.cpp
  - approach: lightDirection (~123) maps the light's pixel to an angle with the y-z focal length only; for anamorphics the x angle needs the x-z focal length (`paraxialFacts(..., Meridian::XZ)`), else the flare misses the light's pixel in x. Use the per-meridian focal length for x; rotationally symmetric lenses get identical values.
  - verify: test that the traced chief ray of an off-axis light lands on the light's pixel in x and y within a pixel, for Panavision/c50-50mm-t2.3 and dgauss50; remote gate `--tests`; no non-anamorphic golden moves.
  - size: M
- [x] M1151.P2.T3 — CPU anamorphic flare renders elongated ghosts
  - files: Tests/Native/NativeLensFlare_Test.cpp
  - approach: Render LensFlare on CPU with Panavision/c50-50mm-t2.3 and an off-axis light; measure each lit ghost's bbox in the isolated-ghost output; assert at least one ghost has bbox aspect outside [0.9, 1.1]; dgauss50 on-axis stays within 0.02 of round.
  - verify: remote gate `--tests`; no non-anamorphic golden moves.
  - size: M
- [x] M1151.P2.T4 — Diagram toroidal profile
  - files: Engine/Nodes/Generator/LensFlareDiagram.cpp
  - approach: sag() (~52-75) leaves out the toroidal y^(2i+2) terms; add them (the biconic y-section already uses curvature/conic).
  - verify: unit check on the P1.T2 synthetic toroid against Trace.cpp toroidalSag at x=0; remote gate `--tests`.
  - size: M

## Phase 1151.3: Browser, thumbnails, GUI check

- [x] M1151.P3.T1 — GUI check: anamorphic flare from the lens browser
  - files: Tests/gui/m1151_anamorphic_flare.py (pattern: Tests/gui/m961_small_pupil_ghosts.py, Tests/gui/m471_lens_browser_previews.py)
  - approach: LensFlare → Grade → Viewer. Open the lens browser from LensFlare, set Anamorphic=Yes; the list is non-empty and shows "Panavision/c50-50mm-t2.3" with a non-placeholder thumbnail. Pick it, put the light off-axis, render on CPU then GPU. Diff against the no-light frame, label ghost regions, check at least one ghost with ≥ N pixels has bbox aspect outside [0.85, 1.18]; check CPU vs GPU mean error. Save m1151_browser.png, m1151_flare_cpu.png, m1151_flare_gpu.png.
  - verify: `tools/ci/remote/build.sh release --tests --gui Tests/gui/m1151_anamorphic_flare.py --appimage`; checks pass; screenshots go to the user at F31's UAT.
  - size: M
- [x] M1151.P3.T2 — Confirm regenerated thumbnails
  - files: none expected (tools/release/stage-lens-thumbnails.sh, tools/optics/render_thumbnails.py)
  - approach: the renderer digest covers lensflare_trace.slang, Engine/Optics and LensFlare*, so P1/P2 force a re-render. Read the gate log for "Rendering lens thumbnails"; check thumbnails.zip's placeholder list has no anamorphic id (any rendered since M1150 used the wrong GPU sphere mapping).
  - verify: the `--appimage` gate log from P3.T1; `unzip -l` on the staged thumbnails.zip.
  - size: S

## Phase 1151.4: Light size and energy-preserving thin ghosts

A point light images a y-flat cylinder ghost to a zero-height line, and the area floor and sliver fade then drop its energy. Real streaks take their height from the light's angular size.

- [x] M1151.P4.T1 — Light Size knob and per-ghost source blur
  - size: L
  - files: Engine/Nodes/Generator/LensFlare.cpp, Engine/Nodes/Generator/LensFlareGhosts.cpp, Engine/Nodes/Generator/LensFlareGhosts.h, Engine/Nodes/Generator/LensFlareUsdLights.cpp, Engine/Gpu/Kernels/lensflare_trace.slang, Engine/Gpu/GpuLensFlare.h
  - approach: add `lightSize` (angular radius, degrees, default 0) knob; per ghost, trace two nearby source directions to get the ghost's image Jacobian w.r.t. source direction, and blur the ghost by the elliptical image of the source disc (USD light shape extent when present overrides the knob). Default 0 renders exactly as before. CPU and GPU match.
  - verify: remote gate; new tests: anamorphic Panavision streak gains height ~ proportional to lightSize; lightSize 0 bit-identical to before; CPU/GPU parity.
- [x] M1151.P4.T2 — Energy-preserving thickening below a pixel
  - size: M
  - files: Engine/Nodes/Generator/LensFlareGhosts.cpp, Engine/Nodes/Generator/LensFlareRaster.cpp, Engine/Gpu/Kernels/lensflare_trace.slang
  - approach: a triangle collapsed smoothly (no orientation flip with neighbours) below the minimum footprint (one pixel, or the source image size) is widened to that footprint with total energy kept, instead of the minArea brightness cap plus sliver fade; the sliver fade stays for real fold-overs. Mirrored on GPU.
  - verify: remote gate; test that a zero-height streak's integrated energy matches its unclipped beam energy within tolerance; spherical golden moves shown to the user before/after.
- [x] M1151.P4.T3 — GUI check shows the streak
  - size: M
  - files: Tests/gui/m1151_anamorphic_flare.py
  - approach: set Light Size on the Panavision flare; assert a horizontal streak region with aspect > 4 and height > 2 px; screenshot m1151_streak.png.
  - verify: remote --gui run.

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui Tests/gui/m1151_anamorphic_flare.py --appimage` green: LensFlareGpu anamorphic and toroidal parity, LensFlareGhosts off-meridian seeding and per-meridian light direction, NativeLensFlare elongation, every existing LensFlare test unchanged, no non-anamorphic golden re-recorded, anamorphic thumbnails not placeholders; PR CI green.

## Decisions

- 2026-12-28 (user): F31 waits for this member so it ships with anamorphic flares.
- 2026-12-29 (PM): elaborated. CPU trace already supports biconic/toroidal; GPU silently mapped them to Sphere/Plane. Light direction moves to per-meridian focal length (accuracy fix, no prior shipped behaviour). Starburst is aperture-FFT based; any stretch comes only from per-meridian placement.
- 2026-12-29 (user): anamorphic streaks are zero-height because lights are point beams and the area floor + sliver fade drop the energy (optics/parsing verified correct). User chose Light Size knob (two-direction per-ghost source blur, USD light shape when present) plus energy-preserving thickening below a pixel; spherical goldens may move slightly, shown before/after. Phase 1151.4; F31 UAT waits for it.
- 2026-12-29: Phase 1151.4 thickening changes every thin ghost, so LensFlare spherical goldens are re-recorded (user-accepted on 2026-12-29); this supersedes the gate's no-non-anamorphic-moves rule. Before/after shown to the user. Code: de7aca7683, 70046cc56e (gate2 fixes), e9b239a949 (Phase 4).
- 2026-12-30: Light Size widens a thin triangle across its line only (by the source disc mapped through the ghost's Jacobian), not along it; line ends are not softened by the source size. Widening applies only to triangles that would lose light or when the source image exceeds a pixel, so healthy sub-pixel meshes are untouched (fixes CPU/GPU parity flips on near-equal edges). Code 08df5d9293.
- 2026-12-30 — NativeLensFlareTest gets a 900 s ctest timeout: the first PR CI run passed all 32 cases but took 298 s in debug, past the 300 s default (code: ce85f59879 on milestone/m1151-lensflare-biconic-surfaces).
