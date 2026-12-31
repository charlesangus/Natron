# M1000 - Utility Staging Readback Invalidate

Every GPU readback in Natron Utility reads mapped staging memory after the device wrote it, without invalidating the mapping. `GpuBuffer::createStaging()` does not ask for coherent memory, so on a discrete GPU the CPU may read old values. M484 - Image Kernel Binding And Wrangle added a checked `GpuBuffer::invalidate(offset, bytes)` (`Engine/Gpu/GpuBuffer.h:76`, on main as of 93424c738d); this milestone uses it after each readback and makes `GpuTransfer.cpp` check its result. From natron-executor-5's review of M484 (PR #751), read from code, not seen to fail.

## Scope

**In:**
- An `invalidate` of exactly the range read, checked, after every wait that precedes a read of a staging buffer's `mapped()` pointer in `Engine/Nodes/Scene/Utility/`: `GpuTracer.cpp`, `UtilityRenderBuffer.cpp`, `WavefrontGpu.cpp`.
- `Engine/Gpu/GpuTransfer.cpp` ~1281: the existing `vmaInvalidateAllocation` return value checked and a failure reported as a transfer failure.
- A counter of invalidates and a test that each path calls it.

**Out:**
- Upload paths (`mapped()` written then copied to the device): the host-write flush is the allocation's job and the entry does not report them.
- Readbacks outside Natron Utility other than `GpuRegionTask.cpp` ~818, which already invalidates with a check.

**Edge cases:**
- `invalidate` rejects a buffer that is not staging or a range out of bounds: the readback fails with that message, never reads stale data.
- Coherent memory (most integrated and software devices): `vmaInvalidateAllocation` is then a no-op, so there is no cost.

**Assumptions:**
- Confirmed in the code: `GpuBuffer::invalidate` exists with the signature above. Line numbers from the entry confirmed on main: `GpuTracer.cpp` 1793 and 1796; `UtilityRenderBuffer.cpp` 650, 855, 998; `WavefrontGpu.cpp` 2121, 4294, 4304, 4324-4337, 4979; `GpuTransfer.cpp` 1281. `WavefrontGpu.cpp` 4979 reads `readback.mapped()` into `texels` and was not read beyond its `memcpy`.
- llvmpipe has coherent staging memory, so no test here can show the fault; only the calls themselves are testable.

## Phase 1000.1: Invalidate before each read

- [x] M1000.P1.T1 — Count invalidates and make a readback helper (4d8493350c, milestone/m1000-utility-staging-readback-invalidate; built with T2)
  - files: `Engine/Gpu/GpuBuffer.{h,cpp}`, new `Tests/Gpu/GpuBufferInvalidate_Test.cpp` (or the nearest existing GpuBuffer test)
  - approach: Add a process-wide atomic count of successful `invalidate()` calls with a static reader for tests (named `invalidateCountForTests`). Add `GpuBuffer::mappedForRead(offset, bytes, const void** out)`, which calls `invalidate` and returns the pointer, so each call site is one checked call instead of two.
  - verify: `GpuBufferInvalidate.CountsCalls` and `RejectsDeviceLocalAndOutOfRange` (an out-of-range range returns a failed status and no pointer).
  - size: M

- [x] M1000.P1.T2 — Use it in GpuTracer, UtilityRenderBuffer and WavefrontGpu, and check GpuTransfer (afb2ca4fbc)
  - files: `Engine/Nodes/Scene/Utility/GpuTracer.cpp` (1793, 1796), `UtilityRenderBuffer.cpp` (650, 855, 998), `WavefrontGpu.cpp` (2121, 4294, 4304, 4324-4337, 4979), `Engine/Gpu/GpuTransfer.cpp` (1281)
  - approach: After each `submitAndWait`/`sync`/`waitSemaphore` and before the first read, map through the helper for the range actually read (`n * sizeof` for the tracer, `bytes` for the film and pick readbacks, the planes' sizes for the wavefront tile; for 4324-4337 invalidate each readback buffer the tile exposes, before `tile` is built). On failure report through each file's existing failure path (`fail(...)`, `record(failure(...))`, `return fail(status.message)`). In `GpuTransfer.cpp` test the `VkResult` and raise the same error the surrounding wait failure raises.
  - verify: build; existing tracer, wavefront and film tests pass; a new `UtilityReadbackInvalidates` test renders a small scene through each of the tracer entry, the film readback, a pick and a wavefront tile and asserts `invalidateCountForTests()` rose for each.
  - size: M

**Verification gate:** remote `tools/ci/remote/build.sh fast --tests`, PR CI green. llvmpipe cannot show the fault: the user's GPU host should render a Utility scene once and compare against the CPU tracer; note that in the PR. Not applicable: GUI check.

## Decisions

- T2 sites: GpuTracer batch readback (ids, values), UtilityRenderBuffer downloadFilm / UtilityPickSnapshot::readPlane / prim-id table, WavefrontGpu readFlags / bounce flags / deep bins / every tile plane / texel table, GpuTransfer drainLoop checked. Test `NatronUtilityRasterPart4.UtilityReadbackInvalidates` (Tests/Scene/NatronUtilityRaster_Test.cpp). Gate 1: fast --tests on afb2ca4fbc.
- PR #923 round 1 (Claude, opus; Codex exec failing): 1 medium + 5 low, all test/clarity fixes in 16732c7620. resolveIds and deep-bin readbacks stay without a count test (heavy fixtures).
