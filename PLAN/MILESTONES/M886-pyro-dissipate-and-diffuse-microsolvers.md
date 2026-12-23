# M886 - Pyro Dissipate And Diffuse Microsolvers

Size M. Deps: M884.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds the `PyroDissipate` and `PyroDiffuse` microsolvers.

## Scope
**In:**
- **PyroDissipate:**
  - A multi-row field list (Field, Rate, Control Field and remap). Defaults: `density` 0.1; `temperature` 0.5 (cooling).
  - Clamp Below and its threshold.
  - Cd/alpha toward a default colour, with Only Dissipate Alpha.
- **PyroDiffuse:** a field list (Field, Rate in world units² per second; default `temperature` 0), Tolerance and Max Iterations.
- Round-1 Density, Temperature and Color knobs per the map.

**Out:**
- Cd sharpening (M889).

**Edge cases:**
- An empty list: no-op.
- A vector field named: per component.
- A missing field: a no-op note, never created.

## Phase 886.1: Nodes
- [x] M886.P1.T1 — PyroDissipate
  - files: `Engine/Nodes/Pyro/PyroDissipate.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroFieldNodes_Test.cpp` (new)
  - approach:
    - Wrap the M883 dissipate step. Labels are the readable script names.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Density decays as (1 - rate)^t per second, independent of the substep count (the round-1 law).
    - Temperature cools below the source value away from the source.
    - The control field masks the effect.
    - GPU matches CPU.
  - size: M
- [x] M886.P1.T2 — PyroDiffuse
  - files: `PyroDiffuse.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroFieldNodes_Test.cpp`
  - approach:
    - Wrap the M883 diffuse step.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: total temperature is conserved within tolerance while the peak drops; GPU matches CPU.
  - size: M

- [x] M886.P1.T3 — GUI check: fire cools above the flame
  - files: `Tests/gui/m886_pyro_fire.py` (new; follow `Tests/gui/m885_pyro_forces.py`)
  - approach: PyroSource with flame and temperature → VolumeRasterizeAttributes → PyroSolver, with PyroBuoyancy → PyroDissipate on the Forces input. Solve 36 frames; check flame is present, density rises from combustion, and temperature above the flame is below the source temperature; save a frame-36 screenshot.
  - verify: passes in a remote `--gui Tests/gui/m886_pyro_fire.py` gate.
  - size: M

**Verification gate:** full ctest green including `PyroFieldNodes_Test` (CPU and lavapipe); `Tests/gui/m886_pyro_fire.py` passes under Xvfb (PyroSource flame+temperature → PyroSolver ← Buoyancy → Dissipate, 36 frames: flame present, density rising from combustion, temperature cooling above the flame; screenshot to the user).

## Decisions
- 2026-12-22 — Freshness check at claim: T3 added (the gate names `m886_pyro_fire.py`, which no task created). Round-1 Density/Temperature/Color knobs are in the pre-M884 tree (`git show 53e1fad727^:Engine/Nodes/Pyro/PyroSolver.cpp`) and the knob map `.local/tmp/f35/knob-map.md`. From M884: a node that keeps a `PyroDiffuseCache` across frames must call `releaseGpu()` itself before its GPU runtime goes; `PyroDiffuseCache` re-prepares when the runtime or its generation changes. From M885: copy the node pattern from `PyroBuoyancy`/`PyroWind`; `PyroMicrosolverStep::startsMotion()` should stay false for these (they move no smoke); test solves that compare two solvers must clear the other solver's cache entries (the geometry cache key ignores the owner).
- 2026-12-22 — P1.T1-T3 (64b3997056, unbuilt): knob-map departures, each backed by the map: the Dissipation on/off bool is a row (a row with a rate), Create Cd And Alpha Fields is dropped (map open item 2 recommends it; a missing field is never created), Blur/Blur Radius become a Cd row on PyroDiffuse. Row knobs use the repeated-row script names (`dissipate1Field`...), so single-knob names from the map cannot match exactly. `NativeKnobRepeat` gained Button and Parametric row types. PyroDissipate has its own step (the M883 pass creates missing fields) that still calls `pyroApplyDissipate`/`pyroApplyDissipateGpu`. Defaults: rows density 0.1 and temperature 0.5; clamp threshold 0.001; default colour 1,1,1, alpha 0, colour dissipation 0, Only Dissipate Alpha on; Diffuse tolerance 1e-5, max iterations 50. Known gaps: PyroDiffuse rebuilds its multigrid cache every substep (performance); PyroSource names its alpha field "Alpha" while dissipate uses "alpha".
- 2026-12-22 — Review round 1 (Claude, PR #765; 1 high, 2 medium, 4 low) fixed in b854ff0388, the decay-law wording declined (code matches round 1; plan corrected). The pyro alpha field is `alpha` everywhere (PyroSource wrote `Alpha`, so colour dissipation never found it). PyroDiffuse keeps one multigrid cache per node across substeps and frames, registered with `GpuContext::addLossReleaser`/`addTeardownWaiter` and released in the destructor. Clamp Below applies to density only (round-1 behaviour; signed fields are never zeroed). A row's Field may list several names. The fire GUI check compares against a re-solve with the temperature rate at 0.

- Gate 2 (run 51114913542): the alpha test read the solve through a density/temperature-only field, so `alpha` was skipped on import; the test now asks for it (ad431efc58). Production already carries `alpha` through the solve. Gate 3: run 51135763322.
- 2026-12-22 — Gate 3 (run 51135763322, ad431efc58) green: 1568/1568, `USDRenderNodeTest` retry-only (filed). Merged the synced `feature/f35-pyro` (36f185861f, clean); PR #765 ready, PR CI 51148825981.
- 2026-12-23 — PR CI 51148825981 green after a release link OOM rerun; squash-merged PR #765 into `feature/f35-pyro` as 6c162aec84.
