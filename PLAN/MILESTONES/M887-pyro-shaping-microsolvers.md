# M887 - Pyro Shaping Microsolvers

Size L. Deps: M884.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds the `PyroDisturb`, `PyroTurbulence` and `PyroShred` microsolvers, each with Export Guide Field. These replace the round-1 Shape page and Shape Guides (`PyroSolver.cpp:1846-2030`).

## Scope
**In:**
- Every Shape-page control per node, including Shape Advanced (`:1952`) where it applies to that force.
- Control fields and threshold fields.
- Export Guide Field (design call 13).
- Docs.

**Out:**
- Drawing guides (M891).
- Vortex confinement (M885).

**Edge cases:**
- On the GPU path the guide is read back with the frame output only, never per substep.
- Base Block Size is clamped to the voxel size, with the round-1 note (`PyroShape.h:135`).
- Two nodes of one type with the same seed give identical noise. The doc says to change the seed.

## Phase 887.1: Nodes
- [x] M887.P1.T1 — PyroDisturb and PyroTurbulence
  - files: `Engine/Nodes/Pyro/PyroDisturb.{h,cpp,reg.inc}`, `PyroTurbulence.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroShapeNodes_Test.cpp` (new)
  - approach:
    - Wrap the M883 steps. Noise time is absolute (`PyroSolver.cpp:4627-4631`).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Results with a seed are deterministic and equal the M883 step oracle.
    - The control field masks the effect.
    - GPU matches CPU.
  - size: M
- [x] M887.P1.T2 — PyroShred and guide export
  - files: `PyroShred.{h,cpp,reg.inc}` (new), `PyroSolver.cpp` (append guide fields to the output in `exportOutput` `:3204`), docs, `Tests/Native/PyroShapeNodes_Test.cpp`
  - approach:
    - The solver collects `guideFields()` from the frame's steps and exports them after Export Fields.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - With the toggle on, the output holds `<scriptName>_guide`. With it off, there is no guide and the solve hash differs.
    - Shred equals its oracle.
    - GPU matches CPU.
  - size: M

- [x] M887.P1.T3 — GUI check
  - files: `Tests/gui/m887_pyro_shape.py` (new)
  - approach: build PyroSource → PyroSolver with PyroBuoyancy → PyroDisturb (Export Guide Field on) on Forces, view the solver output in VolumeVisualize (M891 landed), save a screenshot; follow `Tests/gui/m885_pyro_forces.py` and `m886_pyro_fire.py`.
  - verify: passes under Xvfb in the remote gate; the output lists `<scriptName>_guide`; with Disturb's amount at 0 the framed bounds differ from amount on.
  - size: M

**Verification gate:** full ctest green including `PyroShapeNodes_Test`; `Tests/gui/m887_pyro_shape.py` passes under Xvfb (Disturb with Export Guide Field → output into VolumeVisualize once M891 has landed, else the viewer's VDB display); screenshot to the user.

## Decisions
- 2026-12-19 — The M882 knob map (`.local/tmp/f35/knob-map.md`, open items listed in M882's Decisions) assigns knobs to this milestone; read it at start.
- 2026-12-22 — Freshness check at claim: M883 steps, M884 solver (Forces input, `startsMotion`), M885 guide naming (`<scriptName>_guide`, guide name in the hash) and M891 VolumeVisualize are all on `feature/f35-pyro` (fa032e51c6). PyroSolver does not yet export guide fields, so T2 owns it for every microsolver, including PyroVortexConfine. Added T3 for the gate's GUI script.
- 2026-12-22 — P1.T1-T3 (c62cceab0d, unbuilt): shared base `PyroShapeForceNode`; `PyroMicrosolverInputs` gained `secondsPerFrame` for absolute noise time. Knob-map departures: Seed added to Disturb and Shred (the same-seed edge case needs a changeable seed on every node); Threshold Range defaults follow round 1; Shred has no Scale (round 1); Hourglass stays on PyroSolver (map recommendation). PyroSolver adds every microsolver's guide fields (PyroVortexConfine's included) after Export Fields, deduplicated. Known gap: a checkpoint-loaded frame carries no guide until re-solved.
- 2026-12-22 — Gate 1 (run 51142474532, c62cceab0d) green: 1571/1571, GUI 49/49; guide screenshot sent. The density screenshot shows an empty viewer (to fix in review). Draft PR #767; review round 1 (Claude, Codex exhausted until 2026-12-26).
- 2026-12-22 — Review round 1 (Claude, PR #767; 3 medium, 7 low) all fixed in 5948357f9a. Guides a frame outputs now derive from the microsolver chain at output time, so checkpoint-loaded frames keep them. Guide/control-field code is shared with PyroVortexConfine; an empty Control Field now leaves the force at full strength on every shape node (as PyroVortexConfine did; the default field stays `density`). GPU-vs-CPU tests compare guide values and velocity; the GUI amount-0 check meshes density with VDBConvert and needs the surface to move over half a voxel.
- 2026-12-22 — Gate 2 (run 51158592746, 5948357f9a): ctest 1571/1571 (USDRenderNodeTest retry-only, filed); GUI failed only because the viewer input was still taken. Fixed in 92703e52a3; GUI-only regate 51171921948 green (57/57), density screenshot sent. Next: merge M886 into feature, then this branch, PR CI.
