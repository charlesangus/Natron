# M884 - PyroSolver Core With Forces Input

Size L. Deps: M882, M883.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

PyroSolver becomes the core solver with a Forces microsolver input. Every per-substep option leaves it, and round-1's fused passes are deleted.

## Scope
**In:**
- Inputs: Sourcing, Collision, and Forces (network).
- Pages kept, per design call 11: Setup, Bounds, Sourcing, Collision, Combustion (from Flame, `:1577`), Simulation (Time Scale, Calculate Speed Field, Viscosity), Advanced/Advection, Checkpoints, Output.
- Per-frame chain collection and per-substep `makeStep` (design calls 4 and 7).
- The CPU-fallback note.
- The info note for "nothing moves the smoke" (design call 12).
- Guide-field export.
- Combustion defaults that fix round-1 defects: Emit Density From Flame on, operation Max, scale 0.5 (diagnosis §3).
- Deleting:
  - The Buoyancy, Wind, External Forces, Density, Temperature, Color, Shape, Field Guides, Look and Post-Process pages, and their members (`_look`, `_post`, guides).
  - `PyroGuides.{h,cpp}` and `PyroGuides_Test` (solver-only).
  - The fused passes (`pyroApplyFieldsPointwise`, `pyroApplyFieldsGpu`, `pyro_fields.slang`) and the `forces`/`forcesGpu` hooks.
  - The force-volume entries of the Sourcing list.
  - `Tests/gui/m542-m546` (replaced in M885–M887 and M895).

**Out:**
- The microsolver nodes (M885–M890).
- Checkpoint status UI (M894).
- Deleting `PyroBake.*` and `PyroPost.*`, which still serve PyroBakeVolume and PyroPostProcess (M893, M892).

**Edge cases:**
- Forces disconnected: advect and project only.
- A foreign node in a loaded project: the frame fails, naming it.
- A microsolver edited mid-series: the solve hash changes, the series resets and checkpoints are stale.
- Two shaping nodes exporting guides: names come from the script names, so they are distinct.
- The GPU is refused by one step: that frame solves on the CPU, with a note naming the node. The next frame tries the GPU again.

## Phase 884.1: Solver
- [x] M884.P1.T1 — Forces input, chain run and notes
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}` (`kInputs` `:354-356`, `pullsInputInRender` `:3649`, the substep loop `:4560-4690`), `Tests/Native/PyroSolver_Test.cpp`
  - approach:
    - Add input 2 "Forces" (`eDataKindNetwork`, optional, `InputTime::Any`), refusing non-microsolvers via `refusesInputNode`. `pullsInputInRender` is true for it.
    - Collect the chain per frame, build steps per substep, and fill `hooks.microsolvers`. Side inputs go through the M882 cache.
    - Report failures with `fail()`/`postMessage` (`:3763-3780`).
    - Test microsolvers come from M882.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroSolver_Test`:
    - With an add-velocity test microsolver, the density centroid moves.
    - The solve hash changes on a microsolver knob edit, a reorder, a bypass and a side-input edit.
    - Inserting a Dot does not change results.
    - With no microsolver writing velocity, the solver posts the note when temperature is present.
    - GPU matches CPU.
  - size: L
- [x] M884.P1.T2 — Strip pages and fused passes
  - files: `PyroSolver.{h,cpp}` (pages listed in Scope; `readForceSettings`, `readShapeSettings`, `readFieldSettings`, `readGuideSettings`, `readShapeGuideSettings`, `refreshEnabledKnobs`), `Engine/Geo/Pyro/PyroFields.{h,cpp}`, `PyroStep.{h,cpp}`, `Engine/Gpu/Kernels/pyro_fields.*`, `Engine/Nodes/Pyro/PyroGuides.{h,cpp}` (delete), `Tests/Native/PyroFields_Test.cpp` (delete; covered by `PyroFieldPasses_Test`), `PyroGuides_Test.cpp` (delete), `PyroSourcing_Test.cpp`, `PyroCombustion_Test.cpp`, `Tests/gui/m54[2-6]_pyro_*.py` (delete), CMake
  - approach:
    - Remove the per-substep pages and their readers, and move Combustion and Simulation onto new pages per the knob map. The stepper runs M883 - Pyro Field Pass Split's combustion pass as the core stage.
    - The Sourcing list keeps field entries only.
    - Rewrite `Engine/Nodes/Pyro/docs/PyroSolver.md` fresh.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - The build has no references to the deleted symbols.
    - `PyroCombustion_Test`: a fuel ball burns into flame, makes density by default, and expands (positive divergence integral).
    - `PyroSourcing_Test` passes.
    - Every M882 knob-map row assigned to PyroSolver exists, with its label equal to the readable script name.
  - size: L
- [x] M884.P1.T3 — Checkpoint identity over the chain
  - files: `PyroSolver.cpp` (`:4462`, `:4789`), `Engine/Geo/Pyro/PyroCheckpoint.{h,cpp}`, `Tests/Native/PyroCheckpoint_Test.cpp`
  - approach:
    - No new hashing (design call 10). The test proves it.
    - Resume rebuilds the chain and the side-input cache.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroCheckpoint_Test`, rewritten with a test microsolver connected:
    - Solve to 20 with interval 5, clear the cache and request 22. Only 21–22 are stepped, and frame 22 equals an uninterrupted run.
    - Editing the microsolver knob makes the checkpoints stale, with the existing info message.
  - size: M
- [x] M884.P1.T4 — Timeline cache GUI script
  - files: `Tests/gui/m841_pyro_timeline_cache.py` → `Tests/gui/m884_pyro_cache.py`
  - approach: Port to PyroSource → PyroSolver with a test-free chain: a PyroMerge with nothing connected.
  - verify: under Xvfb, scrubbing does not re-solve, and bypassing the PyroMerge resets the cache line.
  - size: M

**Verification gate:** full ctest green including `PyroSolver_Test`, `PyroCombustion_Test`, `PyroSourcing_Test` and `PyroCheckpoint_Test` on CPU and lavapipe; `Tests/gui/m884_pyro_cache.py` passes under Xvfb.

## Decisions
- 2026-12-19 — The M882 knob map (`.local/tmp/f35/knob-map.md`, open items listed in M882's Decisions) assigns knobs to this milestone; read it at start.
- 2026-12-19 — From M882 - Pyro Microsolver Interface: move the speed-field computation before the microsolver slot (design call 5); M882 left it after projection to keep round-1 results unchanged.
- 2026-12-20 — From M883 - Pyro Field Pass Split: the wind step needs the field's velocity background set on the host before GPU recording; add a host-side prepare hook to PyroMicrosolverStep (or set it when wiring wind). Steps report missing-field notes through per-step note() methods; give the base step a note channel the node can post.
- 2026-12-21 — P1.T1 (69317a4be2, unbuilt): the solver fills `hooks.makeMicrosolvers`, called per substep, because `hooks.microsolvers` is fixed for the frame. `prepareGpu` and `note` are virtuals on the base step. The node-level GPU match is tested at stepper level. Guide naming waits for the shaping nodes (M887). T2 must keep a reset of the velocity background to 0 when no wind step runs, which `hooks.forces` does today.
- 2026-12-21 — For M886: a node that keeps a `PyroDiffuseCache` across frames must call `releaseGpu()` itself before its GPU runtime goes.
- 2026-12-21 — P1.T2 (00ec7326b6, unbuilt; CPU pass tests run in a scratch build): `pyroFilterColor` and `PyroGuides` are deleted, so M889 needs an independent reference for its blur checks. The solver's Look tests left `PyroBake_Test` with the page. `m547_pyro_look.py` stays, but its smoke no longer rises without a buoyancy microsolver; the milestone that reworks the look (M893, M895) owns it.
- 2026-12-21 — P1.T3 (fa7a56eb4b): no production change; the chain is already in the solve hash. For M885's wind node: `PyroSolver::stepperFrom` does not restore the velocity background, so a resumed run with wind differs by rounding (about 2e-20 in density); set it from the `vel` grid before `setActiveTiles` for an exact resume.
- 2026-12-21 — P1.T4 (3c26dcf7e5): the chain has a VolumeRasterizeAttributes between PyroSource and PyroSolver, since PyroSource emits points and Sourcing reads volumes.
- 2026-12-21 — Execution deviation (67b50f64f2): the sync from main (bebb6cbad2) broke PyroSource, whose group API M633 replaced. PyroSource moved to the shared group knobs here; Group Type now lists Points, Primitives, Guess from Group.
- 2026-12-21 — Gate 3 (run 50899627328) failures fixed in 1edfb5911d: `PyroPostProcessTest.SolverPostKnobsEditTheOutputWithoutSolvingAgain` deleted (the solver lost its Post-Process page); `PyroStep.BuoyancyMakesDensityRise` measures frames 2 to 6, since microsolvers run after advection and frame 1 starts at rest; `PyroSolverForcesTest` segfaulted because the test `PushMicrosolver` overrode `getMakeSettingsPanel()` (no disabled knob). Production bug: `PyroSolver::outputKeptFrame` called the last solved frame unkept when the geometry cache served it on a scrub back; fixed with a flag. GeoSolverEnd has the same logic, filed as M979.
