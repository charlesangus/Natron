# M544 - Pyro Shaping Forces

`PyroSolver`'s Shape tab: disturbance, turbulence and shredding forces on a shared noise library with continuous and block-based modes, threshold and control fields, the hourglass filtering knobs, and the Shape Guides overlays.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-11-22-vdb-pyro-solver.md`.

## Scope

**In:**
- Disturbance: Disturbance, Mode (Continuous, Block-Based), Reference Scale, Base Block Size, Roughness, Pulse Length, Max Octaves, Lacunarity, Threshold Field, Threshold Range, Use Control Field, Control Field, Control Range, Compute Range, Remap Control Field.
- Turbulence: Turbulence, Swirl Size, Roughness, Pulse Length, Max Octaves, Seed, Threshold Field, Influence Range, Use As Range, Use Control Field, Control Field, Control Range, Compute Range, Remap Control Field.
- Shredding: Shredding, Mode, Base Block Size, Roughness, Pulse Length, Max Octaves, Lacunarity, Threshold Field, Threshold Range, Use Control Field, Control Field, Control Range, Compute Range, Remap Control Field.
- Advanced Hourglass Filtering knobs (Amount, Scale By Divergence, Use Relative Divergence, Divergence Scale) driving M541 - Pyro Advection And Pressure's filter.
- Shape Guides: Shape Guide (No Guide, Disturbance, Turbulence, Shredding, Hourglass Filtering), Visualize As (3D, Plane), Plane Orientation, Plane Position, Guide Range, Compute Range, Divisions, through M543 - Pyro Fields And Combustion's guide builder.

**Out:**
- Wind and buoyancy (M542 - PyroSolver Node And Sourcing).

**Edge cases:**
- Block-based mode at a block size below one voxel: clamped to one voxel, with an info message.
- Seed and time: the noise is a function of world position, seed and time, so results are identical across thread counts, tile layouts and CPU/GPU within tolerance.

## Phase 544.1: Noise and forces

- [x] M544.P1.T1 — Shaping noise library on CPU and GPU
  - files: `Engine/Geo/Pyro/PyroNoise.{h,cpp}`, `Engine/Gpu/Kernels/pyro_noise.slang` (an importable module with no entry points, so no `.cmake`), `Tests/Native/PyroNoise_Test.cpp`
  - approach: build on the existing 4D noise (`Engine/Nodes/Generator/NoiseCore.h`, `libs/noise/Noise4D.h`; GPU mirror `Engine/Gpu/Kernels/noisecore.slang`), with w = time / pulse length and the seed through its params. Fractal octaves, roughness and lacunarity. Curl by finite differences as in `GeoAttribNoise.cpp:120-134`. Block mode hashes `floor(world / blockSize)`, with the block size clamped to one voxel. Noise time is (frame − 1 + fraction) × timeScale / fps, from `PyroSubstep` (`PyroStep.h:110`). Same order of operations on CPU and Slang; no fused multiply-add on the CPU side; kernels build with `-fp-mode precise`.
  - verify: `PyroNoise_Test`: curl noise is divergence-free within discretisation error; values are identical for shifted or split tile layouts; a `GpuMatchesCpu` test in the same file matches within 1e-4 relative with a floor, as in `PyroForces_Test.cpp:240,317` (it returns early with no GPU runtime).
  - size: M
- [x] M544.P1.T2 — Disturbance, turbulence and shredding forces engine
  - files: `Engine/Geo/Pyro/PyroShape.{h,cpp}`, `Engine/Gpu/Kernels/pyro_shape.slang`, `Engine/Gpu/Kernels/pyro_shape.cmake`, `Tests/Native/PyroShape_Test.cpp`
  - approach: a `PyroShapeSettings` with the three forces, each with a `PyroRemapSettings` control field (`PyroControlField.h`) and its threshold field and range. Work per face on the staggered velocity like `forEachFace` (`PyroForces.cpp:154`). Disturbance adds noise force gated by the threshold range. Turbulence adds curl noise scaled by the influence range. Shredding stretches velocity along its gradient in high-temperature regions, reading a copy of the velocity so the result doesn't depend on update order or tile layout. Add `pyroApplyShape` (CPU) and `pyroApplyShapeGpu` in the `pyroApplyForcesGpu` style (`PyroForces.h:120`). On the GPU, the remap is copied into the kernel as `pyro_fields.slang:87` does.
  - verify: `PyroShape_Test`: disturbance 0 leaves the velocity identical to off; a threshold range excludes cells outside it; turbulence raises vorticity magnitude in the influence range only; shredding is the same for two tile layouts; CPU/GPU parity at 1e-4 relative.
  - size: L
- [x] M544.P1.T3 — Shape page and solver wiring
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}`, `Tests/Native/PyroSolver_Test.cpp`
  - approach: a new Shape page after Speed And Viscosity (`initializeShapeKnobs`; pages are at `PyroSolver.cpp:294-315`), using `addRemapKnobs` (`:862`) and `labelOf` (`:130`). Script names are prefixed per force, so nothing clashes with existing knobs (`PyroSolver.h:140-191`): e.g. `turbulenceControlField` → "Turbulence Control Field", `disturbanceThresholdRange`. Add `readShapeSettings`, and compose the shape forces into the force hooks the solver builds (`PyroSolver.cpp:2742-2776`, both the CPU `forces` and the `forcesGpu` lambda), so the GPU path never round-trips to the host. Compute Range uses `startRangeJob`. The block-size clamp info joins the per-frame `postMessage` chain (`:2778-2788`) instead of replacing it.
  - verify: `PyroSolver_Test`: all shape forces at 0 give the same result as the same scene without them; a non-zero turbulence changes the result; the knob labels match their script names.
  - size: M

## Phase 544.2: Guides and filter knobs

- [x] M544.P2.T1 — Hourglass Filtering knobs and Shape Guides
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}`, `Engine/Nodes/Pyro/PyroGuides.{h,cpp}`, `Tests/Native/PyroGuides_Test.cpp`, `Engine/Nodes/Pyro/docs/PyroSolver.md`
  - approach: the four hourglass knobs live in an Advanced group on the Shape page. They feed `p.project.hourglass` (`PyroHourglassSettings`, `PyroProject.h:76`) in `readStepSettings` (`PyroSolver.cpp:1794`), with knob ranges that keep the filter's validation (`PyroProject.cpp:438`) from throwing. Generalise `GuideSampler` (`PyroGuides.cpp:168`) to take a callable, and add `pyroAppendShapeGuide(..., PyroShapeSettings, time)` with its own prefixed knobs (`shapeGuide`, `shapeGuideVisualizeAs`, `shapeGuideRange`, …). The shape guide draws alongside the field guide, not instead of it. Where a threshold or control field it needs is missing from the solved frame, the guide draws the ungated force and says so in the node's info. Docs: a new "### Shape" section.
  - verify: `PyroGuides_Test`: the Turbulence plane guide is zero outside the influence range; the hourglass knobs reach the step settings.
  - size: M
- [x] M544.P2.T2 — GUI check: shaped smoke
  - files: `Tests/gui/m544_pyro_shape.py`
  - approach: based on `Tests/gui/m542_pyro_smoke.py`. M542's plume with disturbance (block-based), turbulence and shredding on, with the Turbulence shape guide.
  - verify: the script passes under Xvfb; screenshots sent with SendUserFile for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green including `PyroNoise_Test`, `PyroShape_Test`, `PyroSolver_Test` and `PyroGuides_Test`; `Tests/gui/m544_pyro_shape.py` passes under Xvfb.

## Decisions

- 2026-12-08 — **Freshness re-plan at claim (PM, from an opus consultant's check):**
  - The hourglass filter already exists in `PyroProject` on CPU and GPU, so only its knobs are new.
  - Noise builds on the existing NoiseCore/noisecore 4D noise.
  - Shape forces get their own GPU kernel composed into `forcesGpu`, so the GPU path never downloads per substep.
  - Shredding reads a velocity copy.
  - Knob script names are prefixed per force to avoid clashes.
  - CPU/GPU parity uses the pyro tests' 1e-4 relative convention.
  - Shape guides draw alongside the field guide.
  - The hourglass knobs sit in an Advanced group on the Shape page (Scope says "Advanced Hourglass Filtering").
- 2026-12-08 — **Shredding follows the temperature-gradient model (user):**
  - The first implementation stretched velocity along its own direction. The user chose to rework it to the reference model: the velocity component along the gradient of the Threshold Field (temperature by default) is stretched where the field is below the Threshold Range and squashed above it, blended across the range.
  - The noise (Mode, Block Size, Roughness, Pulse Length, octaves) modulates that strength.
  - There are no extra knobs: Threshold Range is the stretch-to-squash blend.
- 2026-12-09 — **Screenshots approved (user):** the Shape page, the shaped plume and the Turbulence shape guide from the GUI check are OK for F35 - Pyro's UAT.
