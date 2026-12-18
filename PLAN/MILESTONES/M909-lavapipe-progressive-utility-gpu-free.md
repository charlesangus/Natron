# M909 - Lavapipe Progressive Utility GPU Free

`USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` fails on CI's lavapipe (Mesa software Vulkan). It was found in the gate of M749 - USDRender Settings Freshness (run 49922113033) and failed in all 4 repeat iterations that ran. Each failure followed the same sequence:
- The progressive Natron Utility render forced onto the GPU never converged within 60 s.
- One detached progressive worker was still ending 60 s later.
- A SIGSEGV inside `libvulkan_lvp.so` then killed the run. It hit either in that test or in `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`.

Plain ctest passed the same test once. The failure was confirmed pre-existing on main f0f9b544e1: a control run on a throwaway branch failed 2 of 4 iterations, and the crash stopped the repeat. It also failed on M749 with main merged (run 49934366451). A consultant found no M749 code on this path. The same gate showed `USDRenderViewerRefineTest` passing only on retry.

This milestone finds why the render does not converge on lavapipe, and stops worker teardown from crashing the driver. Both fixes are in the renderer and the GPU layer. The test timeouts are not widened.

## Scope

**In:**
- Diagnostics that say where a progressive GPU render stands when it times out, and what a detached worker is still doing.
- The cause of the non-convergence on lavapipe, fixed. Candidates:
  - first-submit kernel compilation exceeding the wait;
  - a 60 s fence timeout turned into device loss with abandoned work, leaving the render unable to finish;
  - an unworked-around Mesa miscompile.
- No GPU device or runtime is destroyed, or recreated, while a progressive worker may still be inside a lavapipe submit or fence wait.
- Both tests pass repeatedly on lavapipe.

**Out:**
- Widening `kProgressiveTimeout` (60 s, `Tests/Scene/USDRender_Test.cpp` ~5840) to hide a slow or stuck render. A warm-up before the timed wait is allowed if compile time turns out to be the cause (see Decisions).
- `USDRenderViewerRefineTest`'s retry-pass flake, which is filed with M835 - Gate Flakes And Weak Checks's viewer refine flakes.
- Real-GPU hosts: no change of behaviour there beyond the teardown ordering.

**Edge cases:**
- **Device loss injected by the second test while a worker is mid-pass:** recovery (`GpuContext::recoverIfLost`, `Engine/GpuContext.cpp` ~408) still waits for `holdRuntime()` tokens to be released, and a worker never holds one across a lost device indefinitely.
- **A fence timeout:** `GpuRecordContext::submitAndWait` (`Engine/Gpu/GpuRecord.cpp` ~1452-1485) treats it as loss and leaks the fence (`abandonWork`, ~1477). The device must not be destroyed while lavapipe threads may still run that work.
- **Free GPU Memory during a pass:** `AppManager::freeGpuMemory()` (`Engine/AppManager.cpp` ~1910) reaches `ProgressiveRender::releaseAllGpu()` (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~8017). The worker runs the release in `runGpuReleases` (~6919) between passes, so the release never runs alongside a submit.
- **Process-global worker counts (`workerCounts()` ~6255):** a worker left over from the first test must not be counted against the second.

**Assumptions:**
- CI's lavapipe is Mesa 25.2 or later. That is the version with the push-constant-loop, variable-index-fill and inlined-early-return crashes already worked around in `Engine/Nodes/Scene/Utility/Kernels/ShadeHit.slang` ~174, `RasterDraw.slang` ~123, `RasterShadeAccumulate.slang` ~135 and `Engine/Nodes/Scene/Utility/GpuTracer.cpp` ~299.
- The failure still reproduces on current main, which includes M807 - Cycles Cancel Without Blocking Teardown. P1.T1 checks this first.
- `LitRender::render()` in `Tests/Scene/NatronUtilityLights_Test.cpp` (~215) allows 180 s because "the first GPU frame in a process compiles the wavefront kernels, which on a loaded software Vulkan device has taken longer than 30 s". Kernel compilation is therefore a plausible part of the 60 s miss.

## Phase 909.1: Diagnose

- [ ] M909.P1.T1 — Say where a timed-out progressive render and a lingering worker stand
  - files: `Tests/Scene/USDRender_Test.cpp` (`convergedFrame` ~5901-5928, `~StageProgressiveRender` ~5855-5864), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`ProgressiveRender::waitForDetachedWorkers` ~8105, the worker loop `run`/`runWorker` ~6937-7015), `Engine/Nodes/Scene/HydraRenderImpl.h` (~1054)
  - approach:
    - On timeout, `convergedFrame` prints:
      - `status.converged`, `restarts`, `error`, and samples of the last frame;
      - whether the GPU context is lost (`GpuContext::isLost` or its equivalent);
      - whether the device has abandoned work;
      - the elapsed time to the first published frame.
    - Each progressive worker records a phase string under the counts mutex: "first submit", "pass", "gpu release", "dropEngine", "ended".
    - `waitForDetachedWorkers` logs each lingering worker's phase and how long it has been in that phase.
    - No behaviour change.
  - verify:
    - A remote gate run with `--repeat-test '^USDRenderNodeTest$:4'` on current main plus this task prints the new lines for any failure.
    - The PM records in `## Decisions` which candidate cause the output points to, and whether the SIGSEGV still follows.
  - size: M

## Phase 909.2: Fix

- [ ] M909.P2.T1 — Make the progressive GPU render converge on lavapipe
  - files: depends on P1.T1's finding.
    - Kernel compilation: `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp` (pipeline creation, `kMinBatchRays` ~176), `Tests/Scene/USDRender_Test.cpp` (`startUtilityOnGpu` ~5880).
    - Fence timeout or device loss: `Engine/Gpu/GpuRecord.cpp` (~1452-1485), `Engine/Gpu/GpuRuntime.cpp` (`recreate` ~535-690).
    - Miscompile: the offending kernel in `Engine/Nodes/Scene/Utility/Kernels/*.slang`.
  - approach: Fix the cause P1.T1 found.
    - If it is kernel compilation: compile the progressive pipelines before the first timed submit, through a warm-up the tests call before `convergedFrame`, mirroring `LitRender`. Better still, the delegate compiles once per process, off the submit's fence wait, so a slow compile is never taken for a hung fence.
    - If it is a fence timeout turned into loss: make the progressive render surface it as `status.error`, so the wait ends at once with the reason, and let recovery restart the render.
    - If it is a miscompile: restructure the kernel in the style of the existing Mesa workarounds, and reproduce in the published image with `docker run --rm ghcr.io/charlesangus/natron-dev:<hash>`. The local `natron-dev` lacks EGL.
    - Do not widen `kProgressiveTimeout`.
  - verify:
    - On a remote gate, `FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` converges within 60 s in every iteration of `--repeat-test '^USDRenderNodeTest$:4'`.
    - `ctest -R 'NatronUtility|ProgressiveRender'` passes.
  - size: L

- [ ] M909.P2.T2 — No device teardown under a running progressive worker
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (worker loop ~6937-7015, `runGpuReleases` ~6919, `ProgressiveRender::releaseAllLostGpu` ~8029), `Engine/GpuContext.cpp` (`holdRuntime` ~377, `recoverIfLost` ~408), `Engine/Gpu/GpuRuntime.cpp` (`~GpuRuntime` ~443, `recreate`), `Tests/Scene/USDRender_Test.cpp` (`OwnGpuContext` ~2812)
  - approach:
    - Each progressive worker holds a `holdRuntime()` token for as long as it uses the device: from its first submit until `dropEngine` has released its GPU resources.
    - Recovery and runtime destruction wait for the tokens to be released (bounded and cancellable), or refuse, as `recoverIfLost` already does for holders.
    - A runtime with abandoned work is never destroyed while lavapipe threads may still run that work. Leak it, as `abandonWork` leaks its fence.
    - The test's `OwnGpuContext` restores the shared context only after `waitForDetachedWorkers` returns true.
    - Use P1.T1's phase log to confirm which teardown the SIGSEGV hit.
  - verify:
    - The remote repeat of `^USDRenderNodeTest$` shows no SIGSEGV and no "workers are still ending" line.
    - `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover` passes in every iteration.
    - The `Tests/Gpu` suites pass.
  - size: L

**Verification gate:**
- A remote gate passes: `tools/ci/remote/build.sh release --tests --repeat-test '^USDRenderNodeTest$:8'`.
- No FAILED iteration (grep FAILED), no crash, and no lingering-worker warning.
- The full ctest is green, including `Tests/Gpu`, `NatronUtility*` and `ProgressiveRender*`.
- PR CI (debug) is green.

## Decisions

- 2026-12-16 — Confirmed pre-existing on main f0f9b544e1, by a control run of 2 failures in 4 iterations, and on M749 with main merged (run 49934366451). No M749 code is on the path (consultant).
- 2026-12-18 — A warm-up that compiles the kernels before the timed wait is not a widened bound (planner). The timeout measures convergence, not a one-off per-process compile. If compilation is the cause, the delegate should also stop counting it against the fence wait.
