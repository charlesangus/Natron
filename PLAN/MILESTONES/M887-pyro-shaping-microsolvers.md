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
- [ ] M887.P1.T1 — PyroDisturb and PyroTurbulence
  - files: `Engine/Nodes/Pyro/PyroDisturb.{h,cpp,reg.inc}`, `PyroTurbulence.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroShapeNodes_Test.cpp` (new)
  - approach:
    - Wrap the M883 steps. Noise time is absolute (`PyroSolver.cpp:4627-4631`).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Results with a seed are deterministic and equal the M883 step oracle.
    - The control field masks the effect.
    - GPU matches CPU.
  - size: M
- [ ] M887.P1.T2 — PyroShred and guide export
  - files: `PyroShred.{h,cpp,reg.inc}` (new), `PyroSolver.cpp` (append guide fields to the output in `exportOutput` `:3204`), docs, `Tests/Native/PyroShapeNodes_Test.cpp`
  - approach:
    - The solver collects `guideFields()` from the frame's steps and exports them after Export Fields.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - With the toggle on, the output holds `<scriptName>_guide`. With it off, there is no guide and the solve hash differs.
    - Shred equals its oracle.
    - GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroShapeNodes_Test`; `Tests/gui/m887_pyro_shape.py` passes under Xvfb (Disturb with Export Guide Field → output into VolumeVisualize once M891 has landed, else the viewer's VDB display); screenshot to the user.

## Decisions
- 2026-12-19 — The M882 knob map (`.local/tmp/f35/knob-map.md`, open items listed in M882's Decisions) assigns knobs to this milestone; read it at start.
