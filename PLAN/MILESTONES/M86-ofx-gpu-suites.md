# M86 - GL Context Cleanup

Since M108 the engine uses GL only for the viewer and for OFX plugins that render through the OpenGL suite, yet every render still attaches and releases a shared pool GL context, the per-frame render args still carry a GL context, and the scheduler still checks for GL-texture planes that can no longer exist. Make per-thread contexts the only render contexts, created only when a GL-suite plugin renders through GL, and delete the dead plumbing.

Shrunk on 2026-12-17 (user): the original "OFX 1.5 GPU Suites" plan's spikes, GL-suite output caching and GL-suite plugins inside GPU regions are cancelled. See Decisions.

## Scope

**In:**
- Render GL contexts come only from `GPUContextPool::getOrCreateContextForCurrentThread()`, for scheduled tasks and direct pulls alike. `attachGLContextToRender`, `releaseGLContextFromRender`, `NATRON_RENDER_SHARED_CONTEXT` and the shared pool are deleted. A `getNumContextsCreated()` counter proves that a project with no GL-suite plugin creates no render context.
- The frame-level GL plumbing is deleted: the GL context in `ParallelRenderArgs`, its attach and release in `createParallelRenderArgs`, the `OSGLContextPtr` parameters and their callers, and the scheduler's GL-texture-plane check.
- The GL tests are reworked around per-thread contexts.

**Out:**
- Caching GL-suite output and rendering only the requested window (cancelled, user 2026-12-17).
- GL-suite plugins as GPU region members, `GlBoundary`, a GL→Vulkan `GlInterop` direction (cancelled, user 2026-12-17).
- The compute-API interop spike; it belongs to M162 - OFX CUDA And OpenCL Suites if that milestone is pursued.
- The startup GL probe context and M108's per-renderer UUID probe: they still create and destroy contexts at launch. "No GL context" means no render context.
- A headless EGL backend (M68 - Headless GL EGL). Viewer and GUI GL.

**Edge cases:**
- **The thread-context limit (`kMaxRenderGLContexts`) is reached:** the GL-suite render falls back as it does today.
- **A GL-suite render on a direct pull** (no scheduled task) gets its thread context lazily, like a scheduled task.

## Phase 86.2: GL contexts only for GL-suite renders

- [ ] M86.P2.T1 — Make per-thread contexts the only render contexts and delete the shared pool
  - files: `Engine/GPUContextPool.h`, `Engine/GPUContextPool.cpp`, `Engine/AppManager.cpp`, `Engine/EffectInstance.cpp`, `Tests/OSGLContext_Test.cpp`
  - approach:
    - Delete `attachGLContextToRender`, `releaseGLContextFromRender`, `NATRON_RENDER_SHARED_CONTEXT` and the shared pool members (`glContextPool`, `attachedGLContexts`, `lastUsedGLContext`, `glShareContext`, `glContextPoolEmpty` or their current names).
    - Move the one-time `GL_MAX_TEXTURE_SIZE` read into `getOrCreateContextForCurrentThread` (first context made current), or take it from the picked renderer's `OpenGLRendererInfo::maxTextureSize`.
    - Add `std::size_t getNumContextsCreated() const` (an atomic, bumped on each creation).
    - The startup probe (attach near `AppManager.cpp:1441`, release near `:1490` on main f21fba5266) builds its probe `OSGLContext` directly (same config, version and default renderer), makes it current, loads glad, checks the version and destroys it.
    - `EffectInstance::getRenderGLContext` (`EffectInstance.cpp:1416-1425`) always returns the thread context. The parameter stays until P2.T2.
    - Delete `GPUContextPool.DISABLED_Basic` in `OSGLContext_Test.cpp`, which calls the deleted attach.
  - verify: remote gate builds; ctest green (GL tests skip on CI); `git grep -n attachGLContextToRender Engine Gui Tests` is empty.
  - size: L

- [ ] M86.P2.T2 — Delete the frame-level GL context plumbing
  - files: `Engine/ParallelRenderArgs.h`, `Engine/ParallelRenderArgs.cpp`, `Engine/EffectInstance.h`, `Engine/EffectInstance.cpp`, `Engine/FrameRenderContext.cpp`, `Engine/ViewerInstance.cpp`
  - approach: a mechanical removal. Delete the GL context member of `ParallelRenderArgs`; its attaches in `ParallelRenderArgs.cpp` (near `:2603-2611` and `:2839-2853`) and release (near `:2871-2875`); the `OSGLContextPtr` parameter of `createParallelRenderArgs` (`EffectInstance.h:1217-1235`) and of the args-map builder, with the arguments passed at `ViewerInstance.cpp:2010` and `FrameRenderContext.cpp:638-639`. `getRenderGLContext()` loses its parameter. `currentOpenglSupport` stays.
  - verify: remote gate builds; `git grep -nE '\bopenGLContext\b|_openGLContext' Engine` is empty; ctest `RenderScheduler|ViewerScheduler|GLScheduler` green.
  - size: M

- [ ] M86.P2.T3 — Delete the scheduler's GL-texture plane check
  - files: `Engine/RenderScheduler.cpp`
  - approach: delete the GL-plane detection, its failure and the texture-deletion branch (near `RenderScheduler.cpp:1963-1985`); task storage is always RAM since M108. Keep the bind-count check and `OSGLContext::unsetCurrentContextNoRender()`. Add a check that no plane is `eStorageModeGLTex` (an `assert`; release builds define NDEBUG, so tests must not rely on it).
  - verify: ctest `RenderScheduler|GLScheduler` green.
  - size: M

- [ ] M86.P2.T4 — Rework the GL tests around per-thread contexts, and prove there is no context without a GL-suite plugin
  - files: `Tests/GLScheduler_Test.cpp`, `Tests/OSGLContext_Test.cpp`
  - approach:
    - Add `GLScheduler.NoGlContextWithoutAGlSuitePlugin`: force the GL suite on (`setRenderingEnabledForTests(true)` plus the project knob); render a graph of native nodes only, once as scheduled tasks and once as a direct pull; assert that `getNumContextsCreated()` is unchanged.
    - Add `GLScheduler.DirectPullGlNodeUsesItsThreadContext`: a direct pull renders `GlHostWrapTestEffect` (`Tests/Native/`) through GL on its thread context, and the result matches its CPU render. The OFX OCIOColorSpace plugin no longer exists (M145).
    - Turn `OSGLContext.DISABLED_Basic` into a test of a per-thread context: create it, make it current, `glGetString(GL_RENDERER)` is non-null, unbind it.
    - All of these use the existing `skipWithoutOpenGL` pattern.
  - verify: `Tests/gui/run-gl-tests.sh 'GLScheduler.*:OSGLContext.*'` passes with no skips where GL is available (natron-dev or the published image); CI prints skips and passes.
  - size: M

**Verification gate:** release gate green (full ctest); the strict GL run `Tests/gui/run-gl-tests.sh 'GLScheduler.*:OSGLContext.*:GlHostWrap.*'` green with no skips; full debug PR CI green.

## Decisions

- 2026-10-22 — **Claimed by the gpu PM for the lane M108 freed; elaborated at claim by a consultant on main `13f12edca`.** Stubs pass the claim's overlap test; the recheck after elaboration finds M107 overlaps (handled by ⚑ flags, M107 being earlier on the board) and M64 overlaps (accepted by the user, below). No overlap with M154.
- 2026-10-22 — **GL suite only; CUDA and OpenCL go to a follow-up milestone (user).** No host here can run CUDA. OpenCL zero-copy with Vulkan needs `cl_khr_external_memory_opaque_fd`, which rusticl has not started, and ROCm OpenCL is not installed. The GL boundary is fully testable and covers the bundled GL plugins; the follow-up reuses its region boundary. Proposed through the inbox for `/cat-plan` to file, with its stub text. P1.T1's spike feeds its elaboration.
- 2026-10-22 — **The M64 file overlap is accepted (user),** as it was for M108: M86 runs, M64 rebases over it if it resumes.
- 2026-10-22 — **GL-suite output on the CPU path is cached and renders only the requested window (user; M108 deferred this to M86).** The output has been a RAM image since M108, so the texture-era reasons no longer apply.
- 2026-10-22 — **The radeonsi zero-copy rung is proven by hostsync under Xvfb plus `GlInterop`'s radeonsi ctest (user).** No desktop-session script; the full engine-context radeonsi check comes with M68 - Headless GL EGL. The device-memory headroom measurement moves to the CUDA/OpenCL follow-up, where out-of-pool plugin memory is in scope.
- 2026-10-22 — **The GL boundary copies through per-context `GlInterop` buffers rather than an exportable region pool (planner).** Thread contexts share nothing, and GL objects must be deleted on their own context, so importing pool buffers once per buffer would need a cache per context. A device-side copy of a UHD float plane costs about 0.15 ms on the 7900 XTX. This also avoids `GpuRuntime.*`/`GpuBufferPool.*`.
- 2026-10-22 — **"No GL context without a GL-suite plugin" means render contexts (planner).** The startup probe context, which must exist before `QApplication` because of X11, and M108's per-renderer UUID probe stay.
- 2026-10-22 — **Placement decides boundary availability without creating a context (planner),** from M108's stored renderer UUID against the Vulkan UUID. Extension gaps found at run time latch it off.
- 2026-10-22 — **GL-suite members in a region are RGBA-only, have no host mask/mix/channel/unpremult stages and never pipeline strips (planner).** No bundled plugin needs the host stages, which therefore couldn't be tested. Everything else stays on M108's path.
- 2026-10-22 — **GL-suite tasks are priced by the transfers they save (planner).** Their GPU work runs on both paths; the M108-path wall time minus the modelled transfers stands in for the GPU time.
- 2026-10-22 — **P2.T3 sized M, not S (PM):** it deletes logic in `executeTask` and adds an assert, beyond a spelled-out mechanical edit.
- 2026-10-22 — **Paused and released (user).** No task is checked. `milestone/m86-ofx-gpu-suites` is pushed at main `13f12edca` with no commits of its own, and the lane worktree `.worktrees/m86` is kept. P1.T1's spike was stopped mid-run: its unreviewed probe sources and logs are in `.local/m86/p1/` on the gpu host (CUDA in natron-dev, a HIP↔RADV probe, four pocl-on-CI attempts). The throwaway `spike/m86-pocl` branch, which has a temporary worktree at `.local/m86/p1/wt`, is still on the remote and must be deleted, never merged. The next claimant re-runs or finishes P1.T1 from that data.
- 2026-12-17 — **Freshness check at claim (natron-executor-6), main f21fba5266.** 1 task fresh, 11 rewrite, 2 drop: the legacy scheduler is gone (M199), the OCIO OFX plugins were purged (M145, native OCIO from M127), `GpuCostModel` is gone (M239), and M20's HydraHandoff already runs the GL→Vulkan ladder. Full notes: `.local/tmp/cat-pm-M86-freshness.md` on the dev host.
- 2026-12-17 — **Shrunk to the GL context cleanup (user).** Kept: P2.T1–P2.T4, rewritten against current code. Cancelled: P1.T1/P1.T2 (spikes; P1.T1 belongs to M162 if pursued), P3.T1 (GL-suite output caching), all of Phase 86.4 (GL-suite region members). Renamed from "OFX 1.5 GPU Suites". The earlier Decisions about the boundary, transfer pricing, caching and the radeonsi rung no longer apply. M162's dependency on M86 is satisfied by this cleanup.
- 2026-12-17 — **The old `spike/m86-pocl` and `milestone/m86-ofx-gpu-suites` (at `13f12edca`, no commits) remote branches are stale;** the new lane reuses the milestone branch name from current main.

Shipped: PR #701 squash-merged into main as aa59091c1a on 2026-12-18; gate 2 green (1422 + GL suites under Xvfb with REQUIRE_GL, 5 s); PR CI green.
