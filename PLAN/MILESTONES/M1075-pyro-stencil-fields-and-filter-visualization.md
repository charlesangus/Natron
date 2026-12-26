# M1075 - Pyro Stencil Fields And Filter Visualization

Size L. Deps: M1071 (stacked on milestone/m1071-pyro-wind-and-field-force-controls). Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

## Goal
(1) Stencil Field on the microsolvers that have no Control Field: PyroBuoyancy, PyroWind, PyroFieldForce and PyroDiffuse (the others cover it with their Control Field). (2) Hourglass filter visualisation: Visualize Filter Strength and its plane/mode controls, so the solver's hourglass filter strength can be viewed (today Export Guide Field covers the shaping nodes only), as a guide field drawn by VolumeVisualize.

## Scope
**In:**
- **Stencil Field** (`stencilField`, string, default empty) on PyroBuoyancy, PyroWind, PyroFieldForce and PyroDiffuse. A voxel or face whose stencil value is strictly above 0.5 gets the operation; every other one is left unchanged. Empty or missing field: the operation runs everywhere (a missing name adds a step note). One shared helper, CPU and GPU.
- PyroDiffuse leaves closed voxels out of the diffusion solve, so nothing flows across the stencil edge (user, 2026-12-25).
- **Visualize Filter Strength** (`visualizeFilterStrength`, bool, off) in PyroSolver's `hourglassFiltering` group: exports a scalar guide field `filterStrength` = Hourglass Amount × the per-cell strength from `pyroHourglassStrength()` (user, 2026-12-25), drawn by VolumeVisualize; output whatever Export Fields lists, like microsolver guides (PyroSolver.cpp:2378).
- Docs: PyroBuoyancy, PyroWind, PyroFieldForce, PyroDiffuse and PyroSolver `.md`.
**Out:**
- The reference's Plane Orientation, Plane Position and Visualization Mode: VolumeVisualize's Plane mode covers them (user, 2026-12-25).
- Stencil on microsolvers that have a Control Field (dropped per the audit).
- M1071's Wind and Field Force controls (this milestone composes with them).
**Edge cases:**
- Staggered faces: Buoyancy samples the stencil at the face in scalar index space (`faceIndex`, PyroForces.cpp:180); Wind and Field Force at the face's world position; always from the simulation field, never the side input.
- Wind's velocity background gets the wind only when the stencil's background value is above 0.5; `prepareGpu` follows the same rule.
- Stencil composes before M1071's control and bound weights: a closed face gets nothing.
- Diffuse: closed voxels are excluded from the solved set (`buildDiffusion`, PyroDiffuse.cpp:84) and act as fixed-value, zero-flux boundaries; the multigrid is rebuilt when the stencil changes (it can change per substep); GPU runs read the stencil mask back to the host to build the solved set. Closed voxels are bit-identical to the input.
- A vector-field stencil name is treated as missing with a note.
- Guide on a velocity lattice that differs from the scalar one: each scalar voxel takes the strength of the velocity cell holding its centre (as `pyro_vortex_guide`, PyroVortex.cpp:285); outside velocity tiles or fluid → 0.
- Hourglass Amount 0 skips the filter → guide all 0. With Double Project the guide holds the last filter pass.
- Parity fixtures keep stencil samples away from 0.5.
**Assumptions:**
- M1071 lands first and grows `PyroForcesParams` and the `pyro_forces.slang` bindings; P2.T2 reads that layout.
- The fixed guide name `filterStrength` does not clash with user fields.

## Phase 1075.1: Stencil helper
- [ ] M1075.P1.T1 — Shared stencil helper
  - files: `Engine/Geo/Pyro/PyroControlField.{h,cpp}`, `Tests/Native/PyroFieldPasses_Test.cpp`
  - approach: `PyroStencilSettings{std::string field;}`, `pyroStencilIndex(field, settings)` (-1 when empty, missing or vector), `pyroStencilOpen(float v)` (`v > 0.5f`, NaN closed), `pyroStencilNote()`.
  - verify: gtest covers 0.5 closed, 0.5001 open, empty, missing and vector names.
  - size: M

## Phase 1075.2: Microsolver passes
- [ ] M1075.P2.T1 — Stencil in Buoyancy, Wind and Field Force (CPU)
  - files: `Engine/Geo/Pyro/PyroForces.{h,cpp}`, `Tests/Native/PyroForces_Test.cpp`
  - approach: each settings struct gets `PyroStencilSettings stencil`; `forEachFace` bodies skip closed faces, sampling per Edge cases; wind background rule; `note()` appends the stencil note.
  - verify: a half-open stencil changes only open faces in each pass; wind background follows the stencil background.
  - size: M
- [ ] M1075.P2.T2 — Stencil in the forces kernels (GPU)
  - files: `Engine/Gpu/Kernels/pyro_forces.slang`, `Engine/Gpu/Kernels/pyro_wind.slang`, new `Engine/Gpu/Kernels/pyro_stencil.slang` (import-only, like `pyro_bound.slang`), `Engine/Geo/Pyro/PyroForces.cpp` (params, static_asserts, bindings), `Tests/Native/PyroForces_Test.cpp`
  - approach: a stencil buffer binding plus `useStencil` and `stencilBackground` params; single-return helpers, no push-constant loops.
  - verify: GPU parity for all three passes with the stencil on.
  - size: L
- [ ] M1075.P2.T3 — Stencil in Diffuse (CPU and GPU, closed voxels excluded)
  - files: `Engine/Geo/Pyro/PyroDiffuse.{h,cpp}`, `Engine/Gpu/Kernels/pyro_diffuse.slang`, `Tests/Native/PyroFieldPasses_Test.cpp`
  - approach: `buildDiffusion` takes the stencil and leaves closed voxels out of the solved set, treating them as fixed zero-flux neighbours; rebuild the multigrid when the stencil's open set changes (cache keyed on it); on GPU, read the stencil mask back to build the set, then solve on device. Vector fields per component.
  - verify: closed voxels bit-identical to the input; no flux across the stencil edge (sum over the open region conserved with zero-flux boundaries); with an all-open stencil the result equals the unstencilled solve; CPU/GPU parity.
  - size: L

## Phase 1075.3: Nodes
- [ ] M1075.P3.T1 — Stencil Field knob on the four nodes
  - files: `Engine/Nodes/Pyro/PyroMicrosolverNode.{h,cpp}`, `Engine/Nodes/Pyro/{PyroBuoyancy,PyroWind,PyroFieldForce,PyroDiffuse}.cpp`, matching `docs/*.md`
  - approach: `addStencilFieldKnob(page)` ("Stencil Field"; tooltip gives the 0.5 rule and the missing-field rule) and `readStencilSettings(time)`; each node fills its settings.
  - verify: `Tests/Native/PyroFieldNodes_Test.cpp` checks the knob exists, defaults empty and reaches the step's settings.
  - size: M

## Phase 1075.4: Filter strength guide
- [ ] M1075.P4.T1 — Strength field on the CPU
  - files: `Engine/Geo/Pyro/PyroProject.{h,cpp}`, `Engine/Geo/Pyro/PyroStep.cpp` (`missingCoreFields`, project setup ~494), `Tests/Native/PyroProject_Test.cpp`
  - approach: `PyroHourglassSettings` gets `int strengthField = -1`; `filterHourglass` (PyroProject.cpp:188) writes amount × s per scalar voxel, 0 when it skips; `PyroStepSettings` names the field; the stepper adds it as a core field.
  - verify: the guide matches `pyroHourglassStrength` × amount on a fixture; amount 0 gives zeros; Double Project gives the last pass.
  - size: M
- [ ] M1075.P4.T2 — Strength field on the GPU
  - files: `Engine/Gpu/Kernels/pyro_project.slang`, `Engine/Geo/Pyro/PyroProject.cpp` (`ProjectRecorder::hourglass`, ~676), `Tests/Gpu/PyroProjectGpu_Test.cpp`
  - approach: a `pyro_project_strength_guide` kernel reading the scratch `strength` buffer and writing the device scalar field, mirroring `pyro_vortex_guide`.
  - verify: matches the CPU within tolerance, Scale by Divergence and Relative Divergence on and off.
  - size: M
- [ ] M1075.P4.T3 — PyroSolver knob and guide export
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}` (`initializeHourglassKnobs` ~1546, `readHourglassSettings` ~2151, `guideFieldsAt` ~2398), `Engine/Nodes/Pyro/docs/PyroSolver.md`
  - approach: `visualizeFilterStrength` ("Visualize Filter Strength"); when on, `guideFieldsAt` appends `filterStrength`; docs point to VolumeVisualize Plane mode.
  - verify: `Tests/Native/PyroSolver_Test.cpp`: the output holds a `filterStrength` VDB only when the knob is on.
  - size: M

## Phase 1075.5: GUI check
- [ ] M1075.P5.T1 — Xvfb GUI script
  - files: `Tests/gui/m1075_pyro_stencil_filter.py`
  - approach: Solver → VolumeVisualize (Plane, Group `filterStrength`); toggle the new knobs and check labels; the drawn slice is non-empty; a Buoyancy stencil changes the solve.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** ctest green, including CPU/GPU parity in PyroForces, PyroFieldPasses and PyroProjectGpu; `Tests/gui/m1075_pyro_stencil_filter.py` passes under Xvfb; the five docs pages updated; labels equal readable script names.

## Decisions
- 2026-12-25: Diffuse stencil excludes closed voxels from the solve (user). Filter guide holds Amount × strength (user). Plane/mode controls covered by VolumeVisualize (user).
- 2026-12-25: ships in one combined PR with M1070-M1075 (one PR CI, merge commit, per-milestone review), user.
