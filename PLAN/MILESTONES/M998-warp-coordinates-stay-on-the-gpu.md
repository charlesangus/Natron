# M998 - Warp Coordinates Stay On The GPU

A warp chain driven by a UV image that the GPU rendered runs with no download of the UV and no upload of packed coordinates: the kernels that consume the chain read the UV from the device buffer it already sits in. M492 - Image-Driven Warp Providers packs coordinate fields on the CPU (`CoordinateFieldWarpMap::packGpu`, M492.P3.T1) and uploads them. For a UHD UV image that is about 66 MB up, preceded by a download of the UV when the GPU made it, and a chain over the device's buffer limit falls back to the CPU. From natron-executor-5's inbox entry of 2026-12-21 (user-requested), filed while elaborating M492; the user chose CPU packing for M492 and this milestone as the follow-up. M492's CPU packing stays as the path for UVs made on the CPU.

## Scope

**In:**
- A GPU probe that finds the source footprint of a device-resident UV field and reads back only its bounds (a handful of words), so the continuation can still request only the footprint (M492's behaviour).
- A device-buffer coordinate binding in every kernel that consumes a warp chain (`stmap`, `iwarp`, `lensdistortion`, `resamplechain`, `splinewarp`, all importing `warpchain.slang`): a new chain tag whose block names the field (grid origin, size, wrap, crop) and reads the coordinates from a bound storage buffer instead of inline words.
- Placement and binding in `GpuRegionTask`: the image step's UV (and Map) input, when it is a device image of a GPU task, is bound as the field; otherwise M492's packing runs unchanged.
- A short before/after bench of a GPU-rendered UHD UV showing the upload and download of the field gone.

**Out:**
- Image-step chains whose UV was made on the CPU: they keep M492's CPU packing and upload (it is the only path that can serve them without an upload anyway).
- Fields held in device memory across frames or kept in a cache.
- New provider nodes (M492 owns IDistort, STMap and IWarp).

**Edge cases:**
- UV render for the probe is at a region the GPU rendered only partly (strips): the bounds reduction runs per strip and the host takes the union; a field over `maxStorageBufferRange` is bound strip by strip as every other image is, or falls back to the CPU packing path as M492 does.
- NaN points and points with no source: excluded from the bounds by the reduction (min/max over finite values only); a field with no finite point returns an empty footprint, as on the CPU.
- A UV that M492's CPU path would pack at another window than the GPU binds (the +2 px for interpolation and Jacobian): the device field uses the same grown window, so interpolation at the tile edge matches.
- Two image providers in one chain: each field binds its own buffer; the number of simultaneously bound fields is limited by the kernels' binding slots, and a chain with more falls back to packing.

**Assumptions:**
- Unconfirmed: M492.P3.T1 and P3.T2 land the names used here (`CoordinateFieldWarpMap`, `kGpuTagImage = 4`, `eGpuStepImage = 16`, `warpChainImage`, `report.continuationInputs`). On main (93424c738d) none of them exists yet; recheck every `files` entry at promotion (PLAN-FORMAT 5a).
- Unconfirmed: a task's input image is available to the consuming task as a device buffer with no copy (`GpuImageView` in `Engine/Nodes/Image/GpuRender.h:165` is a buffer, byte offset, bounds and stride); `GpuRegionTask::planInputs` (`Engine/GpuRegionTask.cpp` ~1300) decides which slot is device-resident.
- Confirmed on main: chains reach the kernels as one `StructuredBuffer<uint>` built by `stageGpuChainView` (`Engine/Nodes/Image/StagePlan.cpp:2172`) from `GpuInputChain::appendGpuWords`, uploaded through `GpuRecordContext::updateBuffer` in 64 KiB chunks.

## Phase 998.1: Probe

- [ ] M998.P1.T1 — Write the bounds-probe kernel and its host entry
  - files: new `Engine/Gpu/Kernels/fieldbounds.slang` and `fieldbounds.cmake` (copy the pattern of `warpchain.cmake`), new `Engine/Gpu/GpuFieldBounds.{h,cpp}`, `Engine/Gpu/CMakeLists.txt`, new `Tests/Native/GpuFieldBounds_Test.cpp`
  - approach: One compute pass over a device coordinate field (`GpuImageView`, two floats per pixel, plus the provider's crop and wrap flags as push constants) that reduces the min and max x and y of the finite points with workgroup reductions and one atomic per group into a 4-word device buffer (ordered-int encoding for float atomics). The host entry records the pass, copies the 16 bytes to a staging buffer, submits, calls `GpuBuffer::invalidate` on the staging range (checked) and returns a `RectD`. No early returns inside inlined helpers and no push-constant loops (lavapipe crashes on both).
  - verify: `GpuFieldBounds.MatchesTheCpuReduction` over random fields with NaN holes, `AllNaNFieldIsEmpty`, `NegativeAndLargeCoordinates`, and that the readback is 16 bytes (counted through the transfer profile).
  - size: L

## Phase 998.2: Device binding

- [ ] M998.P2.T1 — Add the device-field tag to `warpchain.slang` and the chain packer
  - files: `Engine/Gpu/Kernels/warpchain.slang`, `Engine/InverseWarpChain.{h,cpp}`, `Engine/CoordinateFieldWarpMap.{h,cpp}` (from M492), `Tests/Native/WarpChainGpu_Test.cpp`, `Engine/Gpu/Kernels/warpchain_test.slang`
  - approach: Add `kGpuTagImageDevice = 5`. Its block holds the same header as M492's image block (flags, crop rect, grid origin and size, wrap modes, domain) and a binding index in place of the inline coordinate words. `warpChainImage` reads coordinates from a second `StructuredBuffer<float2> warpField` when the tag is 5, with identical FF arithmetic, so a device field gives the same points as the packed one. `CoordinateFieldWarpMap` gains `packGpuDevice(words)` for the header, used when the field is bound rather than uploaded.
  - verify: `WarpChainGpuTest.DeviceFieldMatchesPackedField` (every wrap and crop, NaN holes, Jacobians) on lavapipe, bit-equal to the packed result since both read the same floats.
  - size: L

- [ ] M998.P2.T2 — Bind the field in every consumer kernel
  - files: `Engine/Gpu/Kernels/{stmap,iwarp,lensdistortion,resamplechain,splinewarp}.slang` and their `.cmake`, `Engine/Nodes/Transform/WarpGpu.h` (`recordWarpGpu` ~226-320, `views[3]` at 317), `Engine/Nodes/Transform/IWarp.cpp` (~1324), `Engine/Nodes/Transform/LensDistortion.cpp` (~1568), `Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp` (~2960), `Engine/Nodes/Image/ResampleExecutor.cpp` (~1021-1071), `Engine/Nodes/Image/StagePlan.{h,cpp}` (`stageGpuChainView`)
  - approach: Add the `warpField` storage buffer binding to each kernel next to its chain binding. `stageGpuChainView` returns a second view for the field when the chain has a device-bound step (`GpuInputChain` gains the bound field view). Every consumer passes it as an extra view; kernels that never see tag 5 bind a one-word dummy.
  - verify: the existing `WarpChainGpuPlacementTest.*` and node GPU goldens unchanged; `WarpChainGpuTest.DeviceFieldMatchesPackedField` through each consumer's kernel entry.
  - size: L

- [ ] M998.P2.T3 — Place, probe and bind in `GpuRegionTask`; keep the CPU packing path
  - files: `Engine/GpuRegionTask.cpp` (`planInputChains` ~1225-1290, `planInputs` ~1300, the image-step continuation M492.P3.T2 adds), `Engine/GpuPlacement.cpp` (image-step weights), `Engine/InverseWarpChain.cpp`, `Tests/WarpChainGpuPlacement_Test.cpp`, `Tests/GpuRegionFallback_Test.cpp`
  - approach: When the image step's UV input is a device image of a GPU task, run T1's probe for the footprint (replacing the CPU scan of the downloaded UV), request only that Source region, and bind the UV buffer as the field with the tag from P2.T1. Otherwise M492's packing runs as before. A test hook (`setForcePackedFieldsForTests`, like `setMaxStorageBufferBytesForTests`) turns the device path off so tests and the bench compare both in one binary. The CPU build of the footprint and the probe's must agree: the request equals the CPU request within the filter radius.
  - verify: `WarpChainGpuPlacementTest.GpuMadeUVIsNotDownloaded` (the region's `downloadBytes` for the UV is 0 and `uploadBytes` has no field), `GpuMadeUVMatchesPackedResult` (pixels within M492's GPU tolerance), `CpuMadeUVStillPacks`, `ProbeFootprintEqualsCpuFootprint`; `GpuRegionFallback` case with a UV over the buffer limit.
  - size: L

## Phase 998.3: Bench

- [ ] M998.P3.T1 — Bench the two paths on a GPU-rendered UHD UV
  - files: `tools/bench/graph_bench.py` (a new `stmapgpu` case beside `build_xfchain` ~383: a GPU-rendered UV generator, STMap, then Transform, UHD), `tools/bench/BASELINE.md` (or the notes the bench README keeps)
  - approach: One session on the GPU host, one command: run the case with the device path on and with `setForcePackedFieldsForTests` on (an environment switch read once at start), 3 reps, GPU on, with the GPU region profile kept. Summarise with `python3 -I tools/bench/gpu_region_summary.py <out>.prof`. Record `uploadBytes`, `downloadBytes` and the warm render time of each path. Keep it under about 10 minutes; do not run on the dev host beyond a smoke run.
  - verify: the table shows the field upload (about 66 MB) and the UV download gone on the device path, and the warm time not slower; both results saved with the commit.
  - size: M

**Verification gate:** remote `tools/ci/remote/build.sh fast --tests` with full `ctest` including the lavapipe GPU legs, PR CI green. lavapipe in CI cannot show transfer-time or coherence faults on a discrete GPU: run P3.T1's bench on the GPU host and check the numbers there. Not applicable: GUI bench.
