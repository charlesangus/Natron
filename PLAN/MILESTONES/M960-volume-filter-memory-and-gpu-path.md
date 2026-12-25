# M960 - Volume Filter Memory And GPU Path

Raised by natron-executor-8, 2026-12-18 and 2026-12-19 (refs M888 - Volume Blur And Sharpen, F35 - Pyro). The code lives on `feature/f35-pyro`.

VolumeBlur and VolumeSharpen use more memory than they need and run on the CPU only:
- `volumeFilterApply` (`Engine/Nodes/Geometry/VolumeFilterOps.cpp` ~297) builds a sparse tile field that also allocates velocity storage it never uses. Let the field be created scalar-only or vector-only for filtering.
- Each filtered grid is deep-copied twice, to keep the input's active voxels and ignore inactive values, so peak memory roughly triples per grid on large volumes. Rework this to a single copy, for example by filtering into the tile field from the active values only and writing back into one copy, when the nodes move to the GPU path (natron-executor-8, 2026-12-19).
- The nodes run CPU only. Wire them to the GPU path of `SparseTileFilter`.

Acceptance sketch:
- The peak memory of VolumeBlur on a large grid, measured before and after, drops to about one input-sized copy plus the tile field.
- VolumeBlur and VolumeSharpen run on the GPU when one is available, with CPU/GPU parity tests.
- The existing VolumeFilterNodes tests stay green.

## Scope

**In:**
- A `SparseTileField` that can be built without the velocity lattice, used by VolumeBlur/VolumeSharpen.
- One deep copy per filtered grid: active values imported straight from the input into the tile field, results written back into a single copy of the input at its own precision (no exported grid, no float round-trip copy for double grids, mask blend at write-back with no `before` buffer).
- GPU path via `sparseTileBlurGpu`/`sparseTileSharpenGpu`, cancelling through the node's abort, falling back to CPU when no GPU, device lost or out of device memory.
- A per-pass abort hook in the CPU `sparseTileBlur`/`sparseTileSharpen`, so a large CPU filter cancels promptly.
- CPU/GPU parity tests and a peak-memory test.

**Out:**
- GPU masking (mask blend stays on CPU at write-back).
- SDF filtering; pyro's own sharpen/diffuse steps.

**Edge cases:**
- Double and Vec3d grids keep their type; values read as float (same rounding as today), so `VectorAndDoubleGridsKeepTheirTypes` holds.
- Inactive input voxels holding a non-background value still read as background (`TheInputsActiveVoxelsAreKeptAndInactiveValuesIgnored` stays green).
- Blur still grows active voxels where the filtered (and masked) value differs from background; sharpen keeps the input topology exactly.
- No GPU / GPU off in prefs / no-Vulkan build / lost device / `isOutOfDeviceMemory` → that grid runs on CPU with the same result; fallback is per grid, never a failure.
- Abort during a GPU submit or a CPU pass → returns false with "aborted", replaces no grid.
- Grids below the GPU size threshold stay on CPU (same `kGpuRegionMinPixels` rule as PyroSolver::chooseGpu).

**Assumptions:**
- CPU and GPU kernels evaluate the same float expressions (SparseTileFilter.h:61), so 1e-5 relative parity (1e-3 floor) holds at node level as in `SparseTileFilter.GpuMatchesCpu`.
- `/proc/self/clear_refs` "5" works on the CI runners (RawLarge_Test relies on it).

## Phase 1.1: Lean CPU path

- [x] M960.P1.T1 — Let a SparseTileField be built without the velocity lattice
  - files: Engine/Geo/Sparse/SparseTileField.{h,cpp}, Engine/Geo/Sparse/SparseTileFieldGpu.cpp, Engine/Geo/Sparse/SparseTileVDB.cpp, Tests/Native/SparseTileField_Test.cpp
  - approach: Add a constructor flag (e.g. `SparseTileField::Lattices::eScalarOnly`), default = today's behaviour so pyro is unchanged. When set, `setActiveTiles` (SparseTileField.cpp:301) skips `velocityCoordsOf`/`assignVelocityTopology`; `velocityTileCount()`==0, velocity arrays empty; velocity reads return background; `sparseTileImportVelocity` refuses with an error. Confirm `SparseTileFieldGpu::upload` binds empty lattices with 0 velocity tiles. Switch `filterGrid` (VolumeFilterOps.cpp:239) to the flag.
  - verify: new `SparseTileFieldTest.ScalarOnlyFieldHoldsNoVelocity` (velocityTileCount()==0, byteSize() == scalar/vector data + tables); all existing SparseTileField_*, SparseTileVDB_*, SparseTileFilter_*, Pyro*, VolumeFilterNodesTest.* pass.
  - size: M

- [x] M960.P1.T2 — Filter each grid with a single copy; measure peak memory
  - files: Engine/Nodes/Geometry/VolumeFilterOps.cpp, Engine/Geo/Sparse/SparseTileVDB.{h,cpp}, Tests/Native/VolumeFilterNodes_Test.cpp
  - approach: Replace `activeValuesOnly` (:183) + import + export (:283) + `withInputTopology` (:208) with: (1) an import reading only `beginValueOn()` voxels, templated over Float/Double/Vec3f/Vec3d grids (no narrowing copy); (2) filter; (3) deep-copy the input once at its own precision, voxelize its active tiles, and for blur activate voxels of field tiles whose value differs from background; (4) set each active voxel from the field, blending by mask against the input value there (replaces `applyMask` and the `before` vector at :268). Keep transform/metadata handling (:289-292). Port `peakResidentBytes`/`resetPeakResident` (Tests/Native/RawLarge_Test.cpp:171-203) into a test helper.
  - verify: new `VolumeFilterNodesTest.BlurPeakMemoryIsAboutOneCopy`: dense float grid ~128 MB, reset peak, blur radius 1, assert peak growth ≤ 2.6 × `grid->memUsage()` and print the ratio (old code ≈7×; record the before figure in the PR from one run on the parent commit). All existing VolumeFilterNodesTest.* pass.
  - size: L

- [x] M960.P1.T3 — Abort hook in the CPU sparse tile filters
  - files: Engine/Geo/Sparse/SparseTileFilter.{h,cpp}, Engine/Nodes/Geometry/VolumeFilterOps.{h,cpp}, Tests/Native/SparseTileFilter_Test.cpp, Tests/Native/VolumeFilterNodes_Test.cpp
  - approach: Add an optional `std::function<bool()> aborted` to `sparseTileBlur`/`sparseTileSharpen`, checked between passes/iterations and per tile batch inside the parallel loops; on abort return false and leave the field undefined (caller replaces nothing). `volumeFilterApply` takes the node's abort and passes it through; nodes pass `[this]{ return aborted(); }`.
  - verify: new `SparseTileFilter.CpuBlurStopsWhenAborted` and `VolumeFilterNodesTest.CpuAbortReplacesNothing` (aborted() true from the start → false, grids unchanged); all other SparseTileFilter.* pass.
  - size: M

## Phase 1.2: GPU path

- [x] M960.P2.T1 — Run VolumeBlur and VolumeSharpen on the GPU with CPU fallback
  - files: Engine/Nodes/Geometry/VolumeFilterOps.{h,cpp}, Engine/Nodes/Geometry/VolumeBlur.cpp, Engine/Nodes/Geometry/VolumeSharpen.cpp
  - approach: Add a `Use GPU` knob (Auto/On/Off, same labels, default and tooltip pattern as PyroSolver's) to VolumeBlur and VolumeSharpen; Off = CPU, On = GPU whenever available regardless of size (still falling back), Auto = size threshold. `VolumeFilterExec` (added in P1.T3) gains `gpu::GpuRuntime* runtime` (null = CPU). Nodes get the runtime like PyroSolver::chooseGpu (PyroSolver.cpp:2871): `appPTR->getGpuContext()`, `isAvailable`, `holdRuntime` for the cook. Per grid ≥ kGpuRegionMinPixels voxels: `SparseTileFieldGpu::upload`, `newRecordContext`, `setAbortCheck`, record blur/sharpen with explicit ping-pong scratch, `submitAndWait(timeout, aborted)`, `download`. Any non-abort failure (incl. `isOutOfDeviceMemory`) re-runs that grid on CPU from the intact host field. Release device buffers on every path; check abort between grids; add a node note when a grid fell back. No slang changes expected; if one is needed, avoid early returns in inlined helpers and push-constant loops with variable-index array fills (lavapipe).
  - verify: existing VolumeFilterNodesTest.* pass with null runtime; `SparseTileFilter.GpuMatchesCpu` passes.
  - size: L

- [x] M960.P2.T2 — CPU/GPU parity and abort tests for the volume filters
  - files: Tests/Native/VolumeFilterNodes_Test.cpp
  - approach: Mirror SparseTileFilter_Test.cpp:454: `createRuntime(rt)`, return if it fails (no GTEST_SKIP). Run VolumeBlur/VolumeSharpen apply with and without runtime on seam-crossing grids above the GPU threshold: float box and gaussian ×2 iterations, Vec3f, double, sharpen with threshold, alpha mask. Compare active topology and values, worst relative error < 1e-5 (1e-3 floor). TEST or INSTANTIATE_TEST_CASE_P; no ASSERT_TRUE on a pointer.
  - verify: new VolumeFilterNodesTest.GpuBlurMatchesCpu, GpuSharpenMatchesCpu, GpuAbortReplacesNothing pass on CI lavapipe; all other VolumeFilterNodesTest.* pass.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests` green incl. SparseTileFieldTest.ScalarOnlyFieldHoldsNoVelocity, VolumeFilterNodesTest.BlurPeakMemoryIsAboutOneCopy (ratio ≤ 2.6; before/after in the PR), SparseTileFilter.CpuBlurStopsWhenAborted, VolumeFilterNodesTest.CpuAbortReplacesNothing, VolumeFilterNodesTest.GpuBlurMatchesCpu, GpuSharpenMatchesCpu, GpuAbortReplacesNothing, all existing VolumeFilterNodesTest.*, SparseTileFilter.*, Pyro*; then PR CI (debug asserts) green.

## Decisions

- 2026-12-24: CPU abort hook included in this milestone (not a follow-up), per the standing rule that every render path cancels promptly.
- 2026-12-25: Use GPU knob Auto/On/Off on VolumeBlur and VolumeSharpen, like PyroSolver (user, 2026-12-25).
- 2026-12-25: Phase 1.1 in 2b29495df9 (milestone/m960-volume-filter-memory-and-gpu-path). Test suite is `SparseTileField`, not `SparseTileFieldTest`; extra test SparseTileVDBTest.ScalarOnlyFieldRefusesVelocity. Sharpen still peaks ~3× (its own blurred copy); only blur is bounded.
- 2026-12-25: Phase 1.2 in 5c34c0043f. Knob script name `useGpu`, label "Use Gpu" (matches PyroSolver). Grid size for Auto = activeVoxelCount() vs kGpuRegionMinPixels. Blur uses sparseTileBlurGpu's context-allocated ping-pong buffers (one record context per grid). Extra tests: VolumeFilterNodesTest.UseGpuPicksGridsBySize, VolumeFilterNodeTest.UseGpuDefaultsToAutoAndOffKeepsTheCpu. Gate 1 (51798779968, P1 only) cancelled as superseded.
- 2026-12-25: gate 4 green on ca43b6d146 (ctest 1766/1766); review r1 replies posted (8 fixed, 1 deferred → M1069); PR CI on 400ad560d9.
- 2026-12-25: PR #827 PR CI green; merged into feature/f35-pyro as 8f3763a3e8.
