# M831 - GPU Pipeline Warm-up

Follow-up from M409 - Particle GPU Path (inbox 2026-12-06T00:30:00Z). lavapipe, the software Vulkan device CI runs on, compiles a pipeline at its first submit, not when the pipeline is created. Real drivers may do the same for some pipelines. That compile then runs inside the device timeout of `GpuRecordContext::submitAndWait` (30 s by default, `Engine/Gpu/GpuRecord.h` ~312; the region recorder passes 30 s explicitly at `Engine/GpuRegionTask.cpp` ~1832 and ~3491; `Engine/RenderScheduler.cpp` ~1590). Before M409 slimmed PopCollide, its first-submit compile took more than 300 s. It timed out, the device was treated as lost (`GpuDevice::abandonInFlightWork`), and the render silently fell back to the CPU. Only the Utility renderer guards against this today. `WavefrontGpu.cpp` (~380-510, ~990-1015) runs one group of each of its kernels on a thread of its own, with no time limit, before the first frame. That works only because every Utility kernel returns at once under zeroed push constants. This milestone moves warm-up into the GPU framework. A pipeline's first compile never counts against a device timeout, for every kernel and raster pipeline and every submit path, and it remains cancellable. A timeout that does happen names its work and is never silent.

## Scope

**In:**
- Findings on where lavapipe and an NVIDIA driver actually compile compute and raster pipelines, and whether an empty dispatch or draw is enough to trigger that compile.
- A framework warm-up of generated kernels, registered and runtime kernels, and raster pipelines, run before any timed submit that uses them, deduplicated across threads and cancellable.
- Timeout messages and render stats that name the kernels involved.
- Moving `WavefrontGpu`'s private warm-up onto the framework one.

**Out:**
- Warming every kernel at application start. That would cost an N100 minutes of CPU on lavapipe at every launch; warm-up stays lazy, at first use.
- A persistent on-disk pipeline cache for generated kernels and raster pipelines (`GpuPipelineCache` keeps runtime shaders only).
- Changing the 30 s limit for the work itself.

**Edge cases:**
- Two threads first using one kernel at once: one warm-up runs and the other waits on it, with its own stop polled.
- A render stopped during a warm-up returns at once (`VK_INCOMPLETE`, as `stop` does today). The submitted warm-up is left to finish (`retireWhenSignalled`), and the next user waits for it rather than submitting again.
- A kernel whose empty dispatch does not trigger the compile on some device: the P1 findings choose another trigger (one group with dummy bindings is safe only for kernels proven to exit on zeroed push constants), or that device's first submit gets a first-use limit instead.
- Device loss or `GpuKernelRegistry::invalidate()`: the warmed set is cleared with the pipelines.
- Particle and region paths that submit with `submit()` and wait on a timeline elsewhere (`ParticleLoopEnd`, on `feature/f19-particles`; `submitChain`) are covered, because warm-up happens inside `submit()` before the work is queued.

**Assumptions:**
- On lavapipe, a compute pipeline is compiled when it is first launched on the queue thread, so a warm-up must reach the queue; creating the pipeline is not enough. P1.T1 confirms this.

## Phase 831.1: Findings

- [ ] M831.P1.T1 — Where lavapipe compiles, and what triggers it
  - files: a new `Tests/Gpu/GpuPipelineWarm_Test.cpp` (measurement cases kept as tests), `Engine/Gpu/GpuKernel.cpp` (`vkCreateComputePipelines` ~442), `Engine/Gpu/GpuRaster.cpp` (~207)
  - approach: in the published CI image (lavapipe), time `vkCreate*Pipelines` against the first submit for the five largest generated kernels and two raster pipelines. Then check which of these makes the following real submit fast: a `{0,0,0}` dispatch, a one-group dispatch with zeroed push constants and dummy bindings, a zero-vertex draw into a 1×1 attachment, or a draw that the scissor fully culls. Write the findings, with numbers, to Decisions.
  - verify: the Decisions entry names, for compute and for raster, the trigger that moves the compile out of the following submit on lavapipe, with timings for each candidate.
  - size: M

- [ ] M831.P1.T2 — The same on an NVIDIA driver
  - files: the measurement cases from P1.T1, run through the cloud-gpu skill; the `## Decisions` of this file
  - approach: run the P1.T1 measurements once on a cloud GPU VM, to learn whether the NVIDIA driver compiles at create or at first submit, and whether the chosen trigger also works there. Keep it to one short VM session.
  - verify: the Decisions entry records create and first-submit times on NVIDIA and whether the trigger holds.
  - size: M

## Phase 831.2: Framework warm-up

- [ ] M831.P2.T1 — Warm-up in the kernel registry and pipeline cache
  - files: `Engine/Gpu/GpuKernelRegistry.{h,cpp}`, `Engine/Gpu/GpuPipelineCache.{h,cpp}`, `Engine/Gpu/GpuRecord.{h,cpp}`
  - approach: add `warm(...)` for a kernel id, a runtime kernel, and a raster key (raster id, format, blend, depth). It creates the pipeline if needed and submits the trigger P1 chose on a context of its own, waiting with no device-loss limit but polling `stop` every 20 ms. Keep a per-device warmed set with an in-flight entry that concurrent callers wait on, as `GpuPipelineCache`'s inflight futures do. A failed or stopped warm-up is not marked warmed. Clear the set on `invalidate()` and device loss.
  - verify: `GpuPipelineWarm_Test`, using a test hook that makes each warm-up take 2 s, shows a following `submitAndWait(1 s)` succeeding. Two threads warming one kernel run one warm-up. A stop during the warm-up returns within 100 ms, and the next caller waits for the in-flight warm-up rather than starting another.
  - size: L

- [ ] M831.P2.T2 — Warm before every timed submit
  - files: `Engine/Gpu/GpuRecord.{h,cpp}` (`dispatch`, `dispatchBindings`, `draw`, `drawIndexedIndirect`, `submitAndWait` ~1380, `submit`)
  - approach: record which kernels and raster pipelines a context uses. In `submit()` and `submitAndWait()`, before queuing the context's work, warm each one not yet warmed, on the same thread, with the caller's `stop`. The timeout then covers only the work. An aborted context skips the warm-up.
  - verify: a `GpuPipelineWarm_Test` case dispatches a never-used kernel with the 2 s warm hook and `submitAndWait(1 s)`, then a `submit()` waited through a timeline with a 1 s limit; both succeed. The `creationCount` and warmed counters show one warm-up per pipeline.
  - size: M

- [ ] M831.P2.T3 — Timeouts name their work
  - files: `Engine/Gpu/GpuRecord.cpp` (`submitFenced` ~1422 timeout message), `Engine/GpuRegionTask.cpp` (`failGpu`), `Engine/RenderStats.{h,cpp}`
  - approach: a device timeout's status message lists the kernels and raster pipelines of the timed-out context. The region's CPU fallback counts the reason "GPU work timed out" in RenderStats and logs it once per device, so a fallback is never silent.
  - verify: a gtest forces a timeout (an injected hang through the existing test hooks or a tiny limit) and checks that the message names the kernel and that RenderStats counts the reason.
  - size: M

- [ ] M831.P2.T4 — Warm every generated pipeline once in a test
  - files: `Tests/Gpu/GpuPipelineWarm_Test.cpp`, `Tests/SuiteProperties.cmake` (timeout for the suite)
  - approach: a test warms every generated `GpuKernelId` and `GpuRasterId` (each raster with the formats and blends its callers use) on lavapipe. This proves the trigger is safe for every kernel: no device fault or validation error. It also reports the slowest compiles. Set the suite's timeout to the measured debug time plus margin.
  - verify: the test passes in debug and release with the Vulkan validation layer on where the image has it, and prints the five slowest compiles.
  - size: M

## Phase 831.3: Adopt

- [ ] M831.P3.T1 — Move the Utility warm-up onto the framework
  - files: `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp` (`WarmUp`, `warmKernels`, `startWarmUp`, the warm-up thread and teardown waiter ~380-510, ~931, ~990-1015)
  - approach: replace the private warm-up thread with calls to the framework warm-up, kept off the render path as now (still before the first frame, on a thread, so a stopped render does not wait). Delete the private code and the teardown waiter it needed.
  - verify: the Utility GPU suites and the Utility GUI scripts pass on the remote gate. A first Utility frame on lavapipe still renders on the GPU (placement counter).
  - size: M

**Verification gate:** a remote gate with full ctest green on lavapipe in debug and release, including `GpuPipelineWarm_Test` and the all-pipelines warm case. A `--repeat-test GpuPipelineWarm:10` on the debug preset ends with zero FAILED lines (count FAILED, not PASSED). The Utility GUI scripts pass. The P1 findings for lavapipe and NVIDIA are recorded in Decisions.
