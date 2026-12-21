# M883 - Pyro Field Pass Split

Size L. Deps: M882.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Splits round-1's fused per-voxel field update and force/shape passes into independent engine passes. Each pass has a CPU function and a Slang entry, and each is a `PyroMicrosolverStep` implementation the nodes wrap. Round-1 functions stay as test oracles and are deleted in M884.

## Scope
**In:**
- Passes for:
  - combustion (core: burn, emit temperature, emit density, expansion divergence)
  - dissipate (named fields, with an optional control field and Clamp Below)
  - diffuse (implicit multigrid, any scalar or Cd)
  - buoyancy + gravity
  - wind
  - force volumes
  - disturbance, turbulence, shredding
- Each pass has `-fp-mode precise` Slang kernels importing `sparse_tiles`, a mirrored multithreaded CPU path and step adaptors.

**Out:**
- Vortex confinement, speed limit and sharpen (new kernels in M885 and M889).
- Wrangle codegen (M890).
- Node UI (M884–M887).

**Edge cases:**
- Cooling is dissipation of `temperature` toward 0 (ambient, in the normalized temperature). It is checked against round-1 `coolingRate` (`PyroFields.h:101`) as the oracle.
- The Cd blur is diffusion with standard deviation per second. It is checked against `pyroFilterColor` (`PyroFields.h`).
- A pass naming a missing field: the field is ensured at its background, or the step is a no-op for read-only fields. The step reports this as a note string.

## Phase 883.1: Passes
- [x] M883.P1.T1 — Combustion and dissipate passes
  - files: `Engine/Geo/Pyro/PyroCombustion.{h,cpp}`, `Engine/Geo/Pyro/PyroDissipate.{h,cpp}` (new), `Engine/Gpu/Kernels/pyro_combustion.{slang,cmake}`, `pyro_dissipate.{slang,cmake}` (new), `Tests/Native/PyroFieldPasses_Test.cpp` (new)
  - approach:
    - Lift the pointwise kernel's flame section and the dissipation/Clamp Below/cooling/Cd-dissipation sections (`PyroFields.h` order comment, `pyroApplyFieldsPointwise`, `pyro_fields.slang`) into separate passes.
    - Dissipate takes a list of (field, rate, control).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroFieldPasses_Test`:
    - Each pass equals `pyroApplyFieldsPointwise` with only its feature enabled, within 1e-6 on CPU.
    - GPU matches CPU within 1e-5.
    - Dissipation matches exp(-rate·t) analytically.
  - size: L
- [x] M883.P1.T2 — Diffuse pass
  - files: `Engine/Geo/Pyro/PyroDiffuse.{h,cpp}` (new, from `pyroDiffuseTemperature` and `_fields.diffuseGpu`), `Tests/Native/PyroFieldPasses_Test.cpp`
  - approach:
    - Generalise the temperature diffusion to any scalar field and to Cd per component.
    - The GPU step uses `PyroMicrosolverGpu::flush()` for the implicit solve.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Temperature results equal `pyroDiffuseTemperature` within the solver tolerance.
    - Cd diffusion of a delta spreads symmetrically.
    - GPU matches CPU.
  - size: M
- [x] M883.P1.T3 — Force passes as steps
  - files: `Engine/Geo/Pyro/PyroForces.{h,cpp}`, `Engine/Gpu/Kernels/pyro_forces.slang`, `Tests/Native/PyroForces_Test.cpp`
  - approach:
    - Split `PyroForceSettings` (`PyroForces.h:48-65`) into buoyancy+gravity and wind settings. Wind also sets the velocity background, as `PyroSolver.cpp:4620-4623` does.
    - Force volumes take tiles from the M882 side-input cache instead of the Sourcing input's names.
    - Each gets a step adaptor.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroForces_Test` is rewritten so that each step equals round-1 `pyroApplyForces`/`pyroApplyForceVolumes` with only its feature on, and GPU matches CPU.
  - size: M
- [x] M883.P1.T4 — Shape passes as steps
  - files: `Engine/Geo/Pyro/PyroShape.{h,cpp}`, `Engine/Gpu/Kernels/pyro_shape.slang`, `Tests/Native/PyroShape_Test.cpp`
  - approach:
    - Make disturbance, turbulence and shredding (`PyroShape.h:88-127`) independent steps, each with an optional guide-field output (design call 13): the effect's mask written to a named scalar.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - `PyroShape_Test` (rewritten): each step equals `pyroApplyShape` with only it active.
    - With a seed, results are deterministic.
    - The guide field equals the mask the step applied.
    - GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroFieldPasses_Test`, `PyroForces_Test` and `PyroShape_Test`, on CPU and the lavapipe GPU leg.

## Decisions
- 2026-12-20 — P1.T1 (a6033f8312, unbuilt): round-1 dissipation keeps (1 − rate)^t, so that is the oracle; the analytic test checks exp(−λt) with λ = −ln(1 − rate). Clamp Below is one setting per dissipate step and zeroes every listed scalar below it. Expansion reads flame before the burn, as round-1 did; feeding it to the projection's goal divergence is M884's. `PyroDensityEmission`/`PyroTemperatureEmission` moved to `PyroCombustion.h` (PyroFields.h includes it). Steps expose notes through a per-step `note(field)`; the base step class has no note channel yet — M884 decides how notes reach the node.
- 2026-12-20 — P1.T3 (1287f56c99, unbuilt): PyroForceSettings now inherits PyroBuoyancySettings + PyroWindSettings so round-1 callers are unchanged. The stepper hands GPU steps a read-only host field, so the wind step cannot set the velocity background on the GPU itself; the GPU path refuses to record unless the caller set `velocityBackground()` first. M884 adds a stepper hook (a step's host-side prepare) or sets it when wiring wind. GPU field force accumulates in float (tested to 1e-4).
- 2026-12-20 — P1.T4: shape steps write their applied mask through guideFields() (0 when the force is off); a guide named after a field the pass reads is refused. note() sits on PyroShapeStep for now (see the note-channel item handed to M884).
- 2026-12-20 — P1.T2: a diffuse step whose listed field is missing does nothing and notes it (never creates it — a uniform background would not change under diffusion), matching the diffuse node's rule in M886. The Cd blur maps to diffusion rate s²/2 via pyroDiffusionForBlur. An optional shared PyroDiffuseCache keeps the solver setup between substeps.
- 2026-12-21 — Merged into `feature/f35-pyro` as d3820e2e5c (PR #744). `ShaderMissingTest` needed `Node::refusesInputNode` to skip missing-plug-in placeholders. `PyroDiffuseCache` keys its GPU hierarchy on the runtime and its generation; call `releaseGpu()` before the runtime it was last used on is recreated or destroyed, which M884 must do if the node keeps the cache.
