# M890 - Pyro Field Wrangle

Size L. Deps: M884.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

`PyroFieldWrangle` runs a kernel-language snippet once per active voxel each substep, on the solver's resident fields. It reuses the geometry kernel language front end that `VolumeWrangle` uses (`Engine/Nodes/Geometry/VolumeWrangle.h:40-43`). The existing GPU codegen targets point attributes only (`Engine/Geo/GeoKernelBinding.cpp:1892`, `GeoKernelGpuRunner.cpp:368`), so the field target is new.

## Scope
**In:**
- Snippet, Group (field pattern) and Writable (field pattern), as VolumeWrangle.
- User ch() parameters.
- Bindings: `@density`, `@temperature`, `@Cd`, and `@vel` read and written at the voxel centre (interpolated from faces, scattered back as a delta). `@P`, `@ix/@iy/@iz`, `@Time` and `@TimeInc` = substep dt.
- A second geometry input readable by `volumesample(1, …)`.
- **CPU:** a `KernelRunContext` over `SparseTileField` tiles, multithreaded per tile.
- **GPU:** a new `KernelGpuTarget` for sparse fields. Pointwise bindings are columns. Field buffers are gathered into the column buffer and scattered back, so the codegen in `Engine/Kernel/KernelGpuCodegen.h:56-124` stays unchanged. Compiles happen in the background, as `ParticleWrangle::gpuFormReady` does (`ParticleWrangle.h:104-108`).
- Export Guide Field is not offered (the snippet can write any field).

**Out:**
- Neighbour reads of the resident fields on the GPU. `volumesample(0, …)` makes `cpuOnlyReason` non-empty, and that frame solves on the CPU with a note naming the node.
- Field creation of new vector types beyond scalar/vec3.

**Edge cases:**
- A compile error: a node error with the line, and the frame fails.
- A write to a non-writable field: a compile error.
- A snippet that writes nothing: a no-op step.
- A new field written: ensured as a resident field (scalar 0 or vec3 0) and advected only if it is listed in the Advection fields.
- Runaway loops: the GPU jump budget (`kKernelGpuJumpBudget`) fails the frame with a message.

**Assumptions:**
- Gather/scatter costs about two pointwise passes per substep, which is acceptable next to the pressure solve.

## Phase 890.1: CPU
- [x] M890.P1.T1 — Sparse-field kernel binding (CPU)
  - files: `Engine/Geo/Pyro/PyroFieldKernel.{h,cpp}` (new; mirrors `Engine/Geo/GeoVolumeKernelBinding.{h,cpp}`), `Tests/Native/PyroFieldKernel_Test.cpp` (new)
  - approach:
    - Lay out bindings from the resident field names. Run `kernelRun` per active voxel, with the tile-parallel path in a `KernelRunWorker` per thread.
    - `volumesample(0, …)` reads resident fields trilinearly across tile neighbours. `volumesample(1, …)` reads the side input from the M882 cache.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - `@density *= 0.5` halves density.
    - `@vel += set(0,1,0)*@TimeInc` equals the add-velocity test step.
    - A neighbour read across a tile seam equals a dense reference.
    - A write to a non-writable field is a compile error.
  - size: L
- [x] M890.P1.T2 — PyroFieldWrangle node
  - files: `Engine/Nodes/Pyro/PyroFieldWrangle.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroFieldWrangle_Test.cpp` (new)
  - approach:
    - A microsolver with a snippet knob (the same editor as VolumeWrangle), Group, Writable, user parameters and side input 1. `makeStep` compiles (cached per layout key) and snapshots ch() values at substep time.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - In a solve, `@density *= 0.99` equals PyroDissipate at the matching rate within 1e-5.
    - A snippet edit changes the solve hash.
    - A compile error shows on the node and the solver names it.
  - size: M

## Phase 890.2: GPU
- [x] M890.P2.T1 — Sparse-field GPU target
  - files: `Engine/Geo/Pyro/PyroFieldKernelGpu.{h,cpp}` (new), `Engine/Gpu/Kernels/pyro_field_columns.{slang,cmake}` (new; gather/scatter), `Tests/Native/PyroFieldKernel_Test.cpp`
  - approach:
    - Implement a `KernelGpuTarget` with pointwise bindings as columns, `@Time`/ch() as uniforms, and `volumesample(0,…)` unsupported (CPU reason).
    - Record gather → generated kernel → scatter, then wire `gpuRuns` and `gpuReady` into the step.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - The `@density`, `@vel` and ch() cases match the CPU within 1e-5 on lavapipe.
    - A `volumesample(0,…)` snippet reports the CPU reason naming `volumesample`.
    - A runaway loop fails with the budget message.
  - size: L

- [x] M890.P1.T3 — GUI script `Tests/gui/m890_pyro_wrangle.py` (sphere source, Buoyancy then a z-axis swirl wrangle on Forces; slice screenshot; isosurface bounds move vs a no-op snippet)
  - size: M

**Verification gate:** full ctest green including `PyroFieldKernel_Test` and `PyroFieldWrangle_Test` on CPU and lavapipe; `Tests/gui/m890_pyro_wrangle.py` passes under Xvfb (a wrangle adding swirl to vel visibly bends a rising plume; screenshot to the user).

## Decisions
- Merged feature after M892 - Volume Activate, Vector And Precision Ops (d923af7997; node_icons union minus PyroPostProcess; m881 PYRO_NODES gains PyroFieldWrangle). Gate 4 (run 51419018776) ctest 1582/1582, GUI m890 54/54, m881 21/21 (node_icons only known main-side failures). PR #771 ready; PR CI 51439052865.
- 2026-12-23: Phase 1 (46ad5228ca on milestone/m890-pyro-field-wrangle). `@vel` is not one of the kernel language's built-in vector names, so `KernelBinding` gained an `attributeType()` hook the parser asks first (default: no opinion; existing bindings unchanged).
- 2026-12-23: `PyroMicrosolverInputs` gained `const SparseTileField* field` (set by PyroSolver; null gives an empty layout), so makeStep can compile against the resident fields.
- 2026-12-23: Unlike VolumeWrangle, a knob edit does not abort a running step: a half-written field could be cached, and a step spans one substep.
- 2026-12-23: The Dissipate equivalence test keeps the literal `@density *= 0.99` and derives the matching rate `1 - 0.99^(1/dt)` from the frame rate and Time Scale.
- Until phase 2 lands the step reports a GPU-unavailable reason, so a GPU solve runs frames holding this node on the CPU; phase 2 updates the doc sentence saying so.
- 2026-12-23: Phase 1 gate green: run 51245942904 ctest 1576 (retry-only flakes filed), GUI regate 51258884598 at a111f99644 54/54 (the slice check needed Guides Only on); plume screenshot sent.
- 2026-12-23: Phase 2 (f8cfa41ea9). Side Input (input 1) reads also stay CPU-only on the GPU target, alongside `volumesample(0,…)`, chs/chramp and array/string values. The GPU compile never blocks a frame: until ready, frames solve on the CPU with "its GPU kernel is still compiling". The loop budget is per batch (≥4096, ≤`kKernelGpuJumpBudget`), as in the geometry wrangle; only looping snippets read the status word back (one sync per substep). `@P` is float on the GPU.
- 2026-12-23: Phase 2 gate green: run 51263057344 at f8cfa41ea9, ctest 1576 (retry-only NatronUtilityRasterPart4, USDRenderMoonRayTest filed), GUI 54/54. Draft PR #771; review round 1 (Claude opus, Codex exhausted).
- 2026-12-23: Review round 1: the CPU run polls the solver's abort (PyroSubstep carries the hooks; aborted stays solve-thread-only, abortedOnAnyThread is the render's abort); reading a field as the other kind (volumesample/volumegradient, @opinput1_) is a compile error via a new `KernelBinding::checkLiteralArguments` hook; GPU compile moved to shared `Engine/Geo/GeoKernelGpuCompile`.
- 2026-12-23: Review round 1 on PR #771 (1 high, 1 medium, 6 low), all fixed in e041b041d5: the CPU path stops on cancel via the solver's abort checks carried on each substep; wrong-kind field reads are compile errors with a line; the background GPU compile moved to a shared `GeoKernelGpuCompile` helper; GPU compiles are cached by source. Gate 3 running.
- 2026-12-23: Gate 3 green: run 51281431307 at e041b041d5, ctest 1576 with no retries, GUI m890 54/54 and m887 57/57. Review round 1 closed.

- 2026-12-27: renamed PyroFieldWrangle → PyroFieldKernel at the F35 - Pyro ship to match M1067 - Kernel Node Naming And Creation Fixes; "wrangle" stays a search alias (user).
