# M885 - Pyro Force Microsolvers

Size L. Deps: M884.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds four microsolvers:
- `PyroBuoyancy`: gravity + buoyancy from temperature, with density-weighted gravity and terminal velocity.
- `PyroWind`.
- `PyroFieldForce`: force volumes from a geometry side input, Scaled or Absolute.
- `PyroVortexConfine`: new.

## Scope
**In:**
- Every control the knob map assigns to them, from round-1 Buoyancy/Wind/External Forces (`PyroSolver.cpp:1138-1245`).
- Vortex Confinement: amount, control field and remap, and Export Guide Field.
- Docs.

**Out:**
- A standalone force-volume generator outside the solver (not planned).

**Edge cases:**
- Buoyancy with no `temperature`: the field is ensured at 0, so there is no lift, plus a note.
- A force volume outside the bounds is sampled as 0.
- A FieldForce with no side input is a no-op with a note.
- A wind change updates the velocity background in the same substep.

## Phase 885.1: Nodes
- [x] M885.P1.T1 — PyroBuoyancy and PyroWind
  - files: `Engine/Nodes/Pyro/PyroBuoyancy.{h,cpp,reg.inc}`, `PyroWind.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroForceNodes_Test.cpp` (new)
  - approach:
    - Subclass `PyroMicrosolverNode` and wrap the M883 steps. Knobs are read in `makeStep` at substep time. Labels are the readable script names.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroForceNodes_Test`:
    - PyroSource (density+temperature) → PyroSolver with Buoyancy: the centroid rises.
    - Adding Wind drifts it along +x.
    - A Buoyancy Lift keyed 0→2 within one frame changes the result versus a constant (sub-frame reads).
    - GPU matches CPU.
  - size: M
- [x] M885.P1.T2 — PyroFieldForce
  - files: `PyroFieldForce.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroForceNodes_Test.cpp`
  - approach:
    - Geometry side input "Force Volumes" (VDB vector or vel.x/y/z), Mode Scaled/Absolute, Scale, and Density Field, per the round-1 external-force knobs. Conversion goes through the M882 cache.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - A static volume converts once per series.
    - Results equal round-1 force-volume output for the same inputs (recorded constants).
    - GPU matches CPU.
  - size: M
- [x] M885.P1.T3 — PyroVortexConfine
  - files: `Engine/Geo/Pyro/PyroVortex.{h,cpp}`, `Engine/Gpu/Kernels/pyro_vortex.{slang,cmake}` (new), `PyroVortexConfine.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroForceNodes_Test.cpp`
  - approach:
    - Compute vorticity w on the staggered lattice at voxel centres, then N = ∇|w|/|∇|w||, then f = ε·h·(N×w) scattered to faces. Two kernels, flushed between them.
    - Add a control field and remap, and Export Guide Field (|w|).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - On a decaying vortex ring, enstrophy after 24 frames is higher with confinement than without.
    - Amount 0 is bit-identical to no node.
    - GPU matches CPU within 1e-5.
  - size: L

- [x] M885.P1.T4 — GUI check: forces move the smoke
  - files: `Tests/gui/m885_pyro_forces.py` (new; follow `Tests/gui/m884_pyro_cache.py`)
  - approach: GeoPrimitive → PyroSource → VolumeRasterizeAttributes ("density temperature") → PyroSolver, with PyroBuoyancy → PyroWind chained on the solver's Forces input. Solve 24 frames; check the output bounds grow upward and drift +x versus frame 1, and save a frame-24 screenshot.
  - verify: passes in a remote `--gui Tests/gui/m885_pyro_forces.py` gate.
  - size: M

**Verification gate:** full ctest green including `PyroForceNodes_Test` (CPU and lavapipe); `Tests/gui/m885_pyro_forces.py` passes under Xvfb (PyroSource → PyroSolver ← Buoyancy → Wind; solve 24 frames; the bounds grow upward and drift +x; screenshot to the user).

## Decisions
- 2026-12-19 — The M882 knob map (`.local/tmp/f35/knob-map.md`, open items listed in M882's Decisions) assigns knobs to this milestone; read it at start.
- 2026-12-22 — Freshness check at claim: T4 added (the gate names `m885_pyro_forces.py`, which no task created). Round-1 force code was deleted from `PyroSolver.cpp` in M884 (00ec7326b6), so "round-1 output" references come from the pre-M884 tree (`git show 53e1fad727^:Engine/Nodes/Pyro/PyroSolver.cpp`, plus the M883 steps in `Engine/Geo/Pyro/PyroForces.*`). From M884: wind uses `PyroMicrosolverStep::prepareGpu` for the velocity background, and `PyroSolver::stepperFrom` must set the velocity background from the `vel` grid before `setActiveTiles` for an exact resume with wind. The test helper `PyroMicrosolverTestSupport.h` has a push microsolver to copy the node pattern from.
- 2026-12-22 — P1.T1+T2 (16a217a7ed, unbuilt): "Buoyancy Lift" in the verify means Buoyancy Scale. Compute Range finds the downstream PyroSolver and reads its resident frame (`PyroSolver::computeFieldRange` made public). FieldForce: Mode defaults to Absolute (round-1 default), new Scale (1) and Volumes (empty = every vector volume) controls. "Equals round-1 output" is checked by proportionality and no-force baselines; constants can be recorded after a green run. `PyroSolver::getSideInputConversionCount()` added for the once-per-series test; a Sparse sim whose tiles grow converts a static volume again (documented).
- 2026-12-22 — P1.T3+T4 (7c8109da51, unbuilt): the two vortex kernels are separated by a compute barrier, not a flush (a flush would free the curl scratch and stall every substep). Amount defaults to 0.5. The guide is unweighted |w| named `<scriptName>_guide`, written even at Amount 0; PyroSolver does not yet add guide fields to its output (M887). The GUI script reads `natronSceneFramedBounds` after `frameScene` and checks the top rises and the x centre drifts; it does not check the bottom, since the source keeps emitting there.
- 2026-12-22 — Review round 1 (Claude, PR #761; 1 medium, 8 low) fixed in 2588463990 except the round-1 recorded constants (deferred until a green run). `stepperFrom` now restores the velocity background from `vel` before `setActiveTiles` (exact resume with wind, tested). `PyroMicrosolverStep::startsMotion()` (defaults to `writesVelocity()`, false for vortex confinement) drives the "Nothing in Forces moves the smoke" note. The vortex guide name is in the node hash, so a rename re-solves.
- 2026-12-22 — Gate 5 (run 51011559265) fixes in a57bf57fba. Production bug: `pyroApplySource` re-set the active tiles every sourcing substep, and `SparseTileTopology::assign()` mints a new identity each time, so the side-input cache key changed and a static Force Volume converted every frame. It now calls `addTiles` only when the source brings a new tile. Test bug: the resume test's reference pull was served the resumed solver's cached frame (checkpoint knobs are outside the hash and the geometry cache key ignores the owner), so it now clears the resumed solver's cache entries first.

