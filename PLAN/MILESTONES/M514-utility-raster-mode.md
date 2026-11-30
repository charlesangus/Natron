# M514 - Utility Raster Mode

A raster render mode in Natron Utility that is faster on simple setups, mostly projections with motion blur (F7 - Natron Utility Core UAT round 1, item 6).

**How Utility renders today.** It draws each frame one sample per pixel per pass (`wavefrontDrawSamples`, `Engine/Nodes/Scene/Utility/Wavefront.h:303-322`, `Wavefront.cpp:1526`).
- On the GPU, each pass runs RayGen, then `GpuTracer::recordIntersect` for the camera rays (`WavefrontGpu.cpp:1242-1246`), then ResolveHits, Shade and the bounces (`:1162`, `:1418`, `:1478`).
- Each ray carries its own shutter time, and moving geometry is traced through swept-bounds structures (M283 - Utility Sampling And Motion Blur, Phase 3).
- Device fallback lives in `UtilityRenderPass.cpp:666-739`. The settings are in `Engine/Nodes/Scene/UtilitySettings.cpp` (`pixelSamples` :56, `shutterSegments` :185).

**What the GPU layer offers.** M472 - GPU Raster Pipelines gives `GpuRecordContext::createRaster/beginRaster/draw/drawIndexedIndirect` (`Engine/Gpu/GpuRecord.h:52-101`).
- It supports only R32F/RGBA32F attachments, with no depth (`GpuRaster.cpp:44`, `:130`).
- On NVIDIA and AMD the compute queue is an async family (`GpuDevice.cpp:383-415`), and a raster context on another family refuses textures (`GpuRecord.h:46-54`).

**What raster mode does.** It works one pass at a time. Each pass picks one shutter time and one sub-pixel jitter for the whole frame. It rasterizes a visibility buffer of instance and primitive ids, then rebuilds exact hits (t, u, v) for the jittered camera rays in compute. Everything from ResolveHits onwards stays the same code.

## Scope
**In:**
- New settings: `renderMode` (Ray/Raster) and `rasterSamples`.
- A depth attachment and uint colour attachments in the GPU raster layer.
- A raster visibility pass, with motion evaluated at each pass's time.
- Hit reconstruction into the existing hit layout.
- Ray-path fallback with a node warning, per-pass cancel, and progressive passes.

**Out:**
- Storm oversampling and blur: M515 - Storm Oversample And Motion Blur.
- A CPU rasterizer.
- Velocity post-blur.
- MSAA.
- Raster for the Spherical, Cylindrical and UV Unwrap projections, which render with Ray.
- Deep output: M286 - Utility Renderer Deep Output, on the ray path, used by both modes.

**Edge cases:**
- Depth and id AOVs take the heaviest sample, as the film does today (M283 decision, 2026-11-14). They are never averaged.
- Cutouts, Project3D discards and transmission go on through ResolveHits and the tracer.
- These render with Ray and warn: Device=CPU with Raster, a device without the raster capability, and a device without ray queries.
- Auto out-of-memory fallback goes to CPU Ray and warns.
- Frames over the VRAM budget or over `maxImageDimension2D` rasterize in bands or tiles, and shade in the executor's existing row batches.
- A closed shutter gives one time for every pass.
- A low `rasterSamples` steps visibly; the tooltip says so.
- A camera that moves or changes projection uses `wavefrontFrameAt` (`Wavefront.h:290`) at each pass's time. Lights stay at shutter centre.

**Assumptions:**
- Unconfirmed: D32_SFLOAT depth and R32G32_UINT attachments work on RADV, NVIDIA, ANV and llvmpipe. P1.T1 logs it.
- Unconfirmed: raster beats Ray mode on projection scenes. P3.T2 benches this; it is not gated.
- Unconfirmed: GpuTracer can share its device end-point buffers with raster without copying. P1.T2 assumes it.

## Phase 514.1: Visibility raster
- [x] M514.P1.T1 — Depth attachments and uint colour attachments in the raster layer
  - files: `Engine/Gpu/GpuRaster.{h,cpp}`, `Engine/Gpu/GpuTexture.{h,cpp}`, `Engine/Gpu/GpuRecord.{h,cpp}`, `Engine/Gpu/GpuDevice.{h,cpp}`, `Tests/Gpu/GpuRaster_Test.cpp`
  - approach:
    - Add a `GpuRasterDepth { None, Less }` pipeline option using a D32_SFLOAT attachment. `beginRaster` takes an optional depth texture and clear value.
    - Allow R32G32_UINT and R32G32B32A32_UINT colour attachments, Replace only, with no blend.
    - Add a `rasterVisibility` capability, queried through format features.
    - The pipeline cache key includes the depth mode.
  - verify: gtest on llvmpipe.
    - With depth, two overlapping triangles keep the nearer one's uint ids exactly, in both draw orders.
    - The capability is logged.
    - The existing raster tests are unchanged.
  - size: L
- [x] M514.P1.T2 — Device tables and visibility kernel for raster scenes
  - files: `Engine/Nodes/Scene/Utility/GpuTracer.{h,cpp}`, `Engine/Nodes/Scene/Utility/Kernels/RasterVisibility.slang` (new), `RasterVisibility.cmake` (new), `UtilityKernels.{h,cpp}`
  - approach:
    - GpuTracer exposes its device end-point point arrays, indices and per-instance end-point transforms, without copying.
    - Vertex shader: pulls vertices and interpolates at the pass's time. Points are linear; translation and scale are linear and rotation is slerped, matching M283 Phase 3. It then applies the jittered view-projection.
    - Fragment shader: writes (instance slot, primitive id), with depth Less.
    - Draws: one `drawIndexedIndirect` per geometry, with instances from a per-geometry instance list. Check for abort between draws.
  - verify: gtest.
    - In a static 3-cube scene, the visibility ids equal `recordIntersect`'s for the same un-jittered rays on every pixel except silhouette edges, which use the top-left rule.
    - A translating quad at time 0.5 sits at its interpolated position.
  - size: L

## Phase 514.2: Hits and passes
- [x] M514.P2.T1 — Rebuild hits from the visibility buffer
  - files: `Kernels/RasterHits.slang` (new), `.cmake` (new), `WavefrontGpu.cpp`
  - approach:
    - For each batch pixel, generate the jittered camera ray at the pass time, as RayGen does, into the same ray arrays, including its time.
    - Intersect the identified triangle, interpolated at that time. Write `hitValues` and `hitIds` with `recordIntersect`'s layout. An empty texel is a miss.
    - In the raster context, draw, then run RasterHits.
    - Release the hit and ray buffers to the compute family (`releaseToOtherQueue`). The compute context acquires them and continues from ResolveHits. When both queues are the same family, no ownership transfer is needed.
  - verify: gtest. For a static textured card and cube scene at 1 sample with jitter off:
    - colour, depth and the id AOVs from raster match Ray mode within 1e-4;
    - the ids match exactly.
  - size: L
- [x] M514.P2.T2 — Pass schedule: one time and one jitter per pass
  - files: `Wavefront.{h,cpp}` (`WavefrontFrame` gains `raster` and the pass fields), `WavefrontGpu.cpp`
  - approach:
    - Pass i of N gets a jitter from scrambled Halton (2, 3) under `seed`.
    - Its time is (perm(i) + 0.5)/N over the shutter, where perm is a seed-driven permutation that decorrelates time from jitter.
    - The film splats with the existing pixel filter, and `passDrawn` fires after each pass.
    - Rasterize in bands sized to the pool budget and the device's image limits.
  - verify: gtest.
    - A quad moving one pixel per frame gives a box smear, within a 1/N step tolerance.
    - A closed shutter equals the static render.
    - A frame larger than a forced small band limit equals the single-band render.
  - size: M
- [x] M514.P2.T3 — Render Mode and Raster Samples settings, with fallback
  - files: `Engine/Nodes/Scene/UtilitySettings.cpp`, `UtilityRenderDelegate.h`, `UtilityRenderPass.cpp`, `Tests/Scene/NatronUtilityRaster_Test.cpp` (new)
  - approach:
    - New knobs, both hashed:
      - `renderMode`, "Render Mode": Ray/Raster, default Ray.
      - `rasterSamples`, "Raster Samples": default 32, shown only in Raster.
    - Where Raster can't run (CPU device, no `rasterVisibility` or `rasterFloatBlend`, a non-Camera projection), render with Ray and report through `setFrameReport` with a warning naming the reason.
  - verify: gtest.
    - Each fallback gives the Ray image plus its warning.
    - Switching modes changes the hash.
  - size: M

## Phase 514.3: Hardening
- [x] M514.P3.T1 — Cancel and secondary-effect tests
  - files: `Tests/Scene/NatronUtilityRaster_Test.cpp`, `Tests/Scene/NatronUtilityCancel_Test.cpp`
  - approach:
    - Cancel mid-pass and mid-draw on a 4096-wide frame; it must stop within the existing cancel budget.
    - Shadows, a mirror reflection and a refracting sphere appear in Raster mode, loosely matching Ray (0.05 mean).
    - The bundled gtest is old: no GTEST_SKIP, and `INSTANTIATE_TEST_CASE_P` only.
  - verify: pass on llvmpipe in ctest.
  - size: M
- [x] M514.P3.T2 — Bench and node docs
  - files: `Engine/Nodes/Scene/docs/` (the Utility renderer page), `tools/bench/` (an env-gated bench, like `NATRON_UTILITY_MOTION_BENCH`)
  - approach:
    - Document Render Mode, Raster Samples, the fallbacks and the stepping.
    - Bench a projected-card shot with blur in Ray mode against Raster mode, and record the result in Decisions.
  - verify: the docs build; the numbers are recorded.
  - size: M

## Phase 514.4: Interactive Raster speed

Raster replaces only raygen and intersect; each pass still runs the shared wavefront pipeline (~95 ms/pass at 1080p on an RTX 3060: 8 batches with two blocking waits each, ~40 MB AOV readback, single-threaded CPU `AovFilm::writeTile`, full-frame `publishPass`, Shade/Resolve/bounce dispatches) plus ~0.7 s fixed per frame (incl. a BVH build Raster never uses). The same per-pass overhead hits Ray on every sample (~97 ms/sample), so T1-T3 and T5 apply to both modes and must speed up Ray too; T4 is Raster-only (Ray could still reuse an unchanged BVH), T6 is Raster-only. Diagnosis 2026-11-27: `WavefrontGpu.cpp:163, 1311, 1380, 1462-1747, 1914-1927, 1959-2015`, `Wavefront.cpp:1690, 1707-1727`, `UtilityRenderPass.cpp:147-175`, `UtilityRenderBuffer.cpp:938-1001, 1112-1185`.

- [x] M514.P4.T1 — Per-stage profile and a fixed-vs-per-pass bench
  - files: `Engine/Nodes/Scene/Utility/` (an env-gated `NATRON_UTILITY_PROFILE` timer around tracer update, table upload, and per pass: raster, shade, readback, writeTile, publishPass), `tools/bench/utility_raster_bench.py`/`.sh`
  - approach: profile records go to a JSONL path from the env var; the bench renders N consecutive frames per session, fits time against pass counts (1, 4, 16, 64) to separate fixed and per-pass cost, and times the render without the 1080p PNG encode (EXR or no Write).
  - verify: a local llvmpipe run of the bench prints fixed and per-pass figures per mode and a per-stage table; no cost when the env var is unset.
  - size: M
- [x] M514.P4.T2 — Keep every AOV on the device and publish once per frame
  - files: `WavefrontGpu.cpp` (depth/primId/instanceId accumulation like colour's `recordDeviceBatch`), `UtilityRenderPass.cpp`, `UtilityRenderBuffer.cpp`, `HydraRenderImpl.cpp` AOV mapping if needed
  - approach: accumulate depth, primId and instanceId on the device as colour already is; read back once per frame; in offline renders publish at frame end (progressive viewer keeps a timer-paced publish).
  - verify: Raster and Ray AOVs unchanged (NatronUtilityRaster, Golden, Motion tests); profile shows no per-pass readback/writeTile.
  - size: M
- [x] M514.P4.T3 — One submission per Raster pass and one raster context per frame
  - files: `WavefrontGpu.cpp` (batch loop, raster context creation, submitAndWait points)
  - approach: render a Raster pass as one batch (or several passes per submission) and reuse one raster context per frame; drop the per-batch CPU waits.
  - verify: tests unchanged; profile shows one submit per pass.
  - size: M
- [x] M514.P4.T4 — Skip the BVH build when Raster needs no secondary rays
  - files: `WavefrontGpu.cpp:1914` (`tracer.update`), the Raster setup
  - approach: when Render Mode is Raster and the frame needs no secondary rays (no bounces, shadows, holes needing resolve), skip `tracer.update`; build lazily if a later pass needs it.
  - verify: NatronUtilityRaster tests pass, incl. shadowed/bounce cases still tracing correctly; profile shows no BVH time in the emissive case.
  - size: M
- [x] M514.P4.T5 — Cache per-frame setup across unchanged frames
  - files: `Wavefront.cpp:1690` (shutter snapshot), `WavefrontGpu.cpp:1922-1927` (shade tables and uploads)
  - approach: reuse the shutter snapshot and tables when the stage version and render settings are unchanged; check whether a Seed change forces a Hydra resync or BVH rebuild and avoid it if so.
  - verify: tests unchanged; profile shows the fixed cost drop on a second identical-stage frame.
  - size: M
- [x] M514.P4.T6 — Emissive fast path: shade in the fragment shader into a float accumulation attachment (014faa42f7; as built: visibility raster + one ShadeSurface pass with no light batch, bounces, BVH or Resolve; cutout raster discards hole texels; existing film accumulates — an additive blend mis-orders overlapping surfaces)
  - files: the Raster pipeline (`GpuRaster*`, the raster shaders), `WavefrontGpu.cpp` Raster path
  - approach: when the bounce limit is 0 and there are no shadow-casting lights or holes, the fragment shader shades directly (emissive/flat, projections) and additively blends into an RGBA32F accumulation attachment (`rasterFloatBlend` is already required); skip RasterHits/Shade and readback per pass. Other cases keep the shared pipeline.
  - verify: fast-path images match the shared-pipeline Raster render within noise (unit test); bench shows the per-pass cost at 1080p in single-digit ms on the vast RTX 3060.
  - size: L

## Phase 514.5: Per-frame fixed cost

After P4 the per-pass cost is 5.6 ms (Raster) and 10.8 ms (Ray), but every frame pays ~0.5 s fixed: ~150 ms resolving depth/primId/instanceId on the CPU (UtilityDeviceAovs::resolve, readback of the 41 MB pick buffer) that the caller often never reads, and ~310 ms outside the profiled renderer (host clears, 10 ms Render() poll, colour download, single-threaded cpuFrame/decodeIds over every plane, cpuWindow copy, per-frame texture rebuild). Diagnosis 2026-11-28 (consultant) in the progress notes.

- [x] M514.P5.T1 — Instrument the outside: clear, shutter snapshot, Render() count/time, map download, cpuFrame, cpuWindow, Write encode; the bench gains a viewer-equivalent output (colour only, no EXR encode)
  - files: `Engine/Nodes/Scene/Utility/UtilityProfile.{h,cpp}`, `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `tools/bench/utility_raster_bench.{py,sh}`
  - size: M
- [x] M514.P5.T2 — Resolve depth and ids lazily or on the GPU; read back only planes that are mapped
  - files: `UtilityRenderBuffer.cpp` (~883-960, ~1290-1320), `UtilityRenderPass.cpp` (~254-275), `Kernels/FilmPick.slang`
  - size: L
- [x] M514.P5.T3 — HydraRender converts only the requested plane, in parallel, memcpy for float32, decodeIds only when ids are asked for
  - files: `HydraRenderImpl.cpp` (~2260-2470)
  - size: M
- [x] M514.P5.T4 — No host clears or publish copies for device-resident buffers
  - files: `UtilityRenderBuffer.cpp` (~1064-1135)
  - size: M
- [x] M514.P5.T5 — Wait on frame completion instead of the 10 ms Render() poll, keeping fast cancel
  - files: `HydraRenderImpl.cpp` (~164, ~2069-2129)
  - size: M
- [x] M514.P5.T6 — Reuse unchanged textures across frames (live texture keyed by content; per-asset texel rebuild)
  - files: `Wavefront.cpp` (~836-842, ~1115-1150), `LiveTextureStore.cpp` (~428-437)
  - size: M
- [ ] M514.P5.T7 — Batch several passes per submission (raster/shade/accumulate for K passes in one command buffer), keeping stop latency
  - files: `WavefrontGpu.cpp` (~1145, ~1561)
  - size: L

- [x] M514.P5.T8 — Measure the interactive USDRender(Utility) → Viewer loop on the GPU path: confirm placement stays on the device, the viewer takes deviceColor at the ZeroCopy rung, zero device downloads; a GUI bench (real Xorg on the VM) reporting per-frame time for 1 and 16 passes
  - files: `tools/bench/gui/` (new utility viewer bench), `HydraRenderImpl.cpp` (~3494 UtilityProfileHydraCall), viewer RenderStats
  - size: M
- [x] M514.P5.T9 — Event-driven convergence wait for Utility (buffer publish signals) instead of the 10 ms poll; check whether the 250 ms kIdleSettle loop applies to Utility
  - files: `HydraRenderImpl.cpp` (~2038, ~2050-2140, ~168), `UtilityRenderBuffer.*`
  - size: M
- [ ] M514.P5.T10 — Device depth/primId for the GPU path (GetResource per AOV, a picks recordWindow, primId hash paths handed back)
  - files: `USDRender.cpp` (~1527), `HydraRenderImpl.cpp` (~3502), `UtilityRenderBuffer.*`
  - size: M
- [ ] M514.P5.T11 — Key the DeviceFrame cache by view as well as owner
  - files: `HydraRenderImpl.cpp` (~3466-3481)
  - size: S
- [x] M514.P5.T12 — A check that a Utility root gives the viewer deviceColor with zero deviceDownloadCount and no legacy fallback
  - files: Tests/gui (natron_utility_viewer.py or a new script), `UtilityRenderBuffer.cpp` (~1239)
  - size: S

- [x] M514.P5.T13 — Instrument the edit loop end to end: stamps at knob change, viewer render request, task-graph build, region begin, prepareRender begin/end, hydra_profile start, SceneStage::sync, viewer paint/swap; GPU timestamp queries per submit; the bench samples nvidia-smi clocks/pstate
  - size: M
- [x] M514.P5.T14 — Colour-only viewer renders skip the pick-film copy and its submit (picks lazy)
  - files: `UtilityRenderBuffer.cpp` (~1278-1330), `UtilityRenderPass.cpp` (~266)
  - size: S
- [x] M514.P5.T15 — prepareRender without recomposition: cache active settings and frustum by key; skip primIdTableOf on colour-only renders
  - files: `USDRender.cpp` (~1164-1327)
  - size: M
- [x] M514.P5.T16 — After converge take the AOV without extra Render() calls
  - files: `HydraRenderImpl.cpp` render loop
  - size: S
- [x] M514.P5.T17 — Progressive frames on the GPU viewer path: the device window returns after the first published pass, the viewer re-requests until converged; partial frames never cached as final
  - files: `HydraRenderImpl.cpp` (~2082-2150, DeviceFrame cache), `USDRender.cpp` renderGpu, `ViewerInstance.cpp`
  - size: L
- [x] M514.P5.T18 — Cut the ~30 ms before the region: the settings summary survives camera-only edits
  - files: `USDRender.cpp` (getSettingsSummary ~621-640, summarizeSettings), `ViewerInstance.cpp` (~4257-4400)
  - approach: add sub-spans (`settings_summary`, `rod_lookup`, `request_pass`) inside viewer_prepare; key the settings summary on a digest of the /Render subtree (and whatever else it really reads), not the node hash, so a camera move doesn't recook upstream under `_settingsNothingContextId` or borrow a stage
  - size: M
- [x] M514.P5.T20 — prepare_render reuses its setup across camera edits: split renderSetupKey so settings/format exclude the camera stack hash; take the camera from the render thread's synced SceneStage (or one prim query); pass ActiveSettings from T18 instead of evaluating the scene again
  - files: `USDRender.cpp` (renderSetupKey ~1213-1255, readRenderSetup, prepareRender ~1275)
  - size: M
- [x] M514.P5.T21 — One Render() per frame: waitForConverged loops on the converge signal (checking cancel) instead of returning after kConvergencePoll and re-calling Render()
  - files: `HydraRenderImpl.cpp` (~169, ~2203-2224)
  - size: S
- [x] M514.P5.T22 — Upload only changed shade tables (content key, as textures do); no settlePasses when nothing uploads
  - files: `WavefrontGpu.cpp` (uploadTables ~972)
  - size: M
- [x] M514.P5.T25 — Settings summary without an upstream cook: key on time, view, overrides and the input's settings-scope digest (getHashNamespaces / appendNodeContentHash), look it up before evaluateSettingsPrimScene, cook only when the digest is uncertain; single-flight so the render thread and readGivenSettingsSummaries never cook it twice
  - files: `USDRender.cpp` (getSettingsSummary ~802-850, summarizeSettings ~747-760, evaluateSettingsPrimScene ~579-605, readGivenSettingsSummaries ~903-938)
  - size: M
- [x] M514.P5.T26 — One upstream cook per edit: spans per node in EffectInstance::evaluateScene; share cooks that don't depend on the load set across context ids (settings "nothing"/"prim only" and prepare_render's)
  - size: L
- [x] M514.P5.T27 — Measurement: sub-spans in computeRequestPass; batch-3/T25 cache counters in utility_profile records; the bench credits a frame to the last edit applied before its knobs were read (not before task_graph_build)
  - files: `ViewerInstance.cpp` (~4403), `UtilityProfile`, `tools/bench/gui/utility_bench.py` (~654-668)
  - size: M
- [-] M514.P5.T28 — Edits apply while a frame renders and frames overlap — deferred (user, 2026-11-28): finish M514 on per-frame cost; interactive drag fps becomes a follow-up milestone
  - size: L
- [ ] M514.P5.T23 — One blocking submit per frame, viewer hand-off by GPU semaphore rather than a CPU fence wait (with T7); spans around the clock-dependent gaps either side of the region
  - size: M
- [x] M514.P5.T24 — Bench: continuous-drag mode (one edit per 33 ms, steady state), per-edit GPU pstate, `first_ms` as the interactive headline at >1 pass; segment labels name the gap's span
  - files: `tools/bench/gui/utility_bench.py`
  - size: M
- [x] M514.P5.T19 — No full stage resync per transform edit (stable edit-layer identity / TransferContent so only the edited prim's notices fire) — check pxr notice granularity first
  - files: `SceneOps.cpp` (~265), SceneLayerMemo, `SceneStage.cpp` sync
  - size: L

**Phase 514.5 target (user, 2026-11-28):** Raster interactive at 20–30 fps until IO-bound — ≤50 ms per steady frame at 1080p for an RGB render in the viewer path (stretch ≤33 ms); the GPU does the resolve, the CPU only copies colour; Ray keeps ≤33 ms per pass. Replaces "Raster ≥5× Ray at 32 passes".

**Verification gate:**
- Build and ctest green on both legs.
- GpuRaster, NatronUtilityRaster, NatronUtilityCancel, Motion and Golden pass on llvmpipe.
- GPU parity suites and the GPU bench unchanged.
- Xvfb check of the Render Mode and Raster Samples knobs.
- RADV and NVIDIA capability results recorded in Decisions.
- Interactive Raster: on the vast RTX 3060 bench (1080p blurred projected card), Raster per-pass cost in single-digit ms and the Phase 514.5 target met (≤50 ms per steady 1080p frame in the viewer path, stretch ≤33 ms; Ray ≤33 ms per pass), with the per-stage profile recorded in Decisions.
- Ray sheds the shared overhead too: Ray per-sample cost on the same bench at most a third of the 2026-11-27 figure (~97 ms/sample), recorded before/after.
- UAT AppImage with a steps .md.

## Decisions

- 2026-11-22 — A raster mode inside Natron Utility, not a new delegate (user, grilling): one renderer to maintain, sharing scene translation, AOVs and settings. Storm also gets oversampling and shutter accumulation, in M515 - Storm Oversample And Motion Blur.
- 2026-11-22 — Motion blur by accumulating time samples along the shutter segments (user, grilling): exact, and cheap per sample on raster.
- 2026-11-22 — Raster primary, ray secondary (user, grilling): the speed of raster with the ray look.
- 2026-11-22 — Without a usable GPU, render through the Ray path and warn (user, grilling): no CPU rasterizer to maintain.
- 2026-11-22 — Anti-aliasing by sub-pixel jitter on each accumulation sample. Raster mode does not have to match Ray mode; at most a loose parity check (user, grilling).
- 2026-11-26 — Visibility buffer from a depth attachment plus uint id attachments added to M472's raster layer (user). Deep output stays on the ray path in M286 - Utility Renderer Deep Output and covers both modes. A raster A-buffer for deep is a possible later follow-up reusing M286's compaction library.
- 2026-11-26 — A separate Raster Samples knob, default 32, shown only in Raster mode (user).
- 2026-11-26 — Secondary rays keep M283's swept motion structures; no per-pass rebuild (user).
- 2026-11-26 (PM) — P1.T1/T2 deviations: rasterVisibility also needs the geometryShader feature (SV_PrimitiveID), enabled when present; uint attachments open through beginRasterUint(); GpuPipelineCache carries the depth mode in its key; drawIndexedIndirect takes firstCommand for one draw per geometry; RasterVisibility is registered in Engine/Nodes/Scene/Utility/CMakeLists.txt (no per-kernel .cmake there); UtilityKernels.cpp unchanged (CPU raster is out of scope); NatronUtilityRaster_Test.cpp created in P1 rather than P2.T3.
- 2026-11-27 (PM) — First build of P1–P3 (m514-gate3) failed 5 raster tests, all test bugs (coverage edge, a texel-centre tie, an unreachable texel count, mirror/glass rendered with 0 bounces); the raster path was unchanged. m514-gate4 (4d113c5262): GpuRaster/NatronUtilityRaster/Cancel/USDRenderSettings 11/11. Effects: mirror 0.262 (Raster−Ray 0.0000), 0.267 (0.0018), 0.116 (0.0482 — close to the 0.05 bound, watch it). P3.T2's bench numbers need a real GPU: batched with M299's roto bench on one cloud GPU session.
- 2026-11-27 (PM) — First vast run of utility_raster_bench (RTX 3060, run cloud-gpu-20261127T232121Z) is invalid: the card renders without any motion blur and each timed render wrote the whole 1-250 frame range, so Ray ≈ Raster (1.60 vs 1.56 s at 9 spp, 4.66 vs 4.66 at 36). Bench script sent back for fixing (blur must show, one frame per render, fail without blur).
- 2026-11-27 (PM) — Bench fixed (blur shows, one frame per render, blur gate). It found a Raster-mode quality bug: with the default Blackman-Harris filter each Raster pass gets its single jitter offset's filter weight for the whole frame, so the pass nearest the pixel centre dominates and blur collapses to one or two steps (9 samples: Raster plate-edge smear 2.0 px vs Ray 5.6; Box filter 12.0 vs 9.6). PM call: fix the per-pass weighting in the renderer rather than bench with Box.
- 2026-11-27 (PM) — Ray vs Raster bench (vast RTX 3060, cloud-gpu-20261128T024440Z, gate7 build with the per-pass weighting fix): blurred projected card at 1920x1080 — 9 spp: Ray 2.00 s vs Raster 1.56 s median (Raster 1.28x faster; p95 1.27x); 36 spp: Ray 4.62 vs Raster 4.13 s (1.12x; p95 1.23x). Both modes pass the blur gate (plate-edge smear 9 spp Ray 22.7 / Raster 33.0 px; 36 spp 38.0 / 39.2 px).
- 2026-11-27 (PM) — Capability: NVIDIA (RTX 3060, driver 580.95.05) has rasterVisibility — the vast bench rendered Raster on the GPU with no fallback warning. RADV result still to record (needs an AMD GPU, e.g. the GPU host).
- 2026-11-27 — **Interactive Raster in M514 (user):** Raster as first built was only 1.12-1.28x faster than Ray because it shares the whole per-pass pipeline; the speed work goes into M514 as Phase 514.4 before it ships. Targets (PM default, reversible): single-digit-ms per pass at 1080p and ≥5x faster than Ray at 32 samples on the vast RTX 3060 bench.
- 2026-11-27 — **Ray gets the shared fixes (user):** the per-pass pipeline overhead also slows Ray on every sample; Phase 514.4's shared fixes (profiler, device-side AOVs + once-per-frame publish, one submission per pass, cached per-frame setup) must speed up Ray as well, and the gate checks Ray's per-sample cost.
- 2026-11-27 (PM) — P4.T1 profiler+bench in 38129aefad (gate8 = the profiled baseline build). P4.T2 in 2027b6ef68: FilmPick.slang keeps each pixel's heaviest depth/primId/instanceId on the device (CPU film's rule), one download + resolve per frame; offline renders publish once at frame end, progressive viewer renders publish the first pass then at most every 50 ms (natron:progressive). ~40 MB extra device + staging at 1080p.
- 2026-11-27 (PM) — P4.T3 (ce549ce3cd) batches sized to free memory and a learned ~50 ms submission budget, one raster context per batch, stop-aware waits; Raster still has one CPU wait per pass. P4.T4+T5 (9aade23855): raster-only tracer update (no BVH) when nothing traces, shutter-snapshot reuse, and sampling-only setting changes (seed, samples, filter, mode, depths) keep the Utility engine instead of a resync. Finding: Project3D always sets holes and the default reflection depth is 1, so T4 rarely triggers for projections — the T6 fast path must handle holes and decide by what materials need. T2-T5 checked off pending the gate.
- 2026-11-28 (PM) — m514-gate9 (run 46107115855, 014faa42f7): build, the three fast-path gtests and GUI m514_raster_knobs / m288_projection_modes / natron_utility_viewer pass; only USDRenderMoonRayTest failed, passing on ctest rerun (M639 flake). Before/after bench (gate8 vs gate9 AppImages) staged as one vast job, queued after M299's VM.
- 2026-11-28 — Before/after bench (vast RTX 3060, run cloud-gpu-20261128T053047Z; before 38129aefad, after 014faa42f7, 1080p): Ray 0.42 s + 109 ms/pass → 0.52 s + 10.8 ms/pass; Raster 0.38 s + 105 ms/pass → 0.52 s + 5.6 ms/pass. 64 passes: Ray 7.18 → 1.17 s, Raster 6.71 → 0.85 s. Targets: Raster per pass single-digit ms — met; Ray per pass ≤ 1/3 of 97 ms — met; Raster ≥5× Ray at 32 passes — not met (1.9× per pass, ~1.2× per frame): the fixed ~0.5 s per frame (write_tile 123 ms, ~300 ms outside the profiled renderer) dominates both. Consultant analysing the fixed cost.
- 2026-11-28 — P5.T1–T4 in 3ce490ce24; m514-gate10 green. Bench deferred until P5.T8–T12 (GPU viewer path) land, one sitting.
- 2026-11-28 — VM run (cloud-gpu-20261128T103501Z, gate12 AppImage c4b3da5307): device path confirmed — Ray and Raster, 4/4 viewer frames as device roots at the zerocopy rung, 0 fallbacks, 0 colour downloads. The viewer-loop bench failed at setup (camera menu never listed /World/Cam); fixing the driver, then rerun for timings.
- 2026-11-28 — Viewer-loop bench on a real GPU (cloud-gpu-20261128T104320Z, RTX 3060, 1080p, camera edits, zerocopy, 30/30 device roots, 0 downloads): edit→frame median 101.8 ms at 1 pass (p95 259; Hydra call 40.8 ms, render_call ~9.6 ms), 195.9 ms at 16 passes (Hydra 132 ms). ~5× better than the 0.5 s CPU path; target ≤50 ms not yet met. Consultant attributing the rest.
- 2026-11-28 — Breakdown (consultant) at 1 pass ≈ 30 ms before the region (unrecorded) + 19 ms prepareRender + 41 ms Hydra call (render_call ~10, delegate frame ~28: uploads 4–6, two blocking submits 13–16, publish with pick copy 10–13) + ~10 ms tail. p95 from GPU-wide slowdowns in a sawtooth (likely clocks/P-state). Per pass at 16 passes ≈ 6.7 ms of CPU-side waits. Plan: P5.T13–T19, with P5.T7 batching.
- 2026-11-28 — P5.T17 design (consultant): pull model — each current-frame viewer request advances the engine by one published pass, all strips read it (DeviceFrame keyed by request sequence), AbortableRenderInfo carries acceptsRefinement/refining bits, the viewer re-requests once in showFrame after a complete frame is displayed (age-checked, coalesced, forceRender), partials never enter the viewer/node caches. In progress (T17a–d).

- 2026-11-28 — vast g16 (RTX 3060, HEAD 417fa53331): 1 pass median 101.5 ms (hydra 30.7), 16 passes first 81 / last 133 (was 196); results in build/m514-bench-g16. Consultant timeline: ~35 ms inside viewer_prepare before the task graph (settings summary recook), prepare_render 19 ms (setup cache never hits on camera edits), Hydra 31 ms of which 3 Render() calls and table uploads; the ~200 ms outliers are GPU P-state decay during the bench's 400 ms gaps, not Hydra. Ranked fixes → T18, T20–T24; estimate 30–40 ms at P0. Refine stall (weak pointer to the shown request expired before the follow-up) fixed in 9215c8a696.
- 2026-11-28 — vast g18 (RTX 3060, ec2d23472b): device tests all green (refine stall fixed); 1 pass 95 ms, 16 passes first 99 / last 149, drag 80 ms at 11.3 fps (results build/m514-bench-g18). Consultant: T20/T21/T22 took effect; T18 didn't help because the digest is checked after a fresh upstream cook (two cooks per frame, ~30 ms); prepare_render still cooks (~9 ms). fps is capped by the single in-flight viewer render plus edits queued while the edit node renders (a request only every third 33 ms edit). Next: T25–T27, then T19/T23; T28 put to the user.
- 2026-11-28 — vast g20 (42a2d18b2d): playback 1 pass 34.5 fps uncached (render 27 ms, frames overlap), 57 cached; 16 passes 6 fps uncached. Edits: 1 pass 99 ms, drag 83 ms/11 fps; 16-pass drag 1 s (slow windows of unknown cause, all stages 5–15×). Consultant: T25 works (0 summary cooks in drag); remaining per-frame cost: specAovs keyed on the render hash cooks twice in warm RoD (17 ms), prepare_render's full cook (15 ms), Hydra 19.5 ms, concurrent settings-worker/menu cooks after each frame; 16-pass playback is mostly per-pass fence waits (T23). Batch 5: specAovs on the scope key, instrumentation (thread ids, CPU/steal/RSS), debounce worker/menu cooks, one submit per frame, camera out of shade tables.
- 2026-11-28 (user): drag-time frame overlap (T28) deferred to a follow-up milestone; M514 finishes on per-frame cost.
- 2026-11-28 — vast g21 (246a85593c, batch 5 without the specAovs cache fix): edit 1 pass 78 ms (was 99), 16 passes first 65 ms; drag 1 pass 77 ms/10.9 fps, 16 passes 78 ms/13.4 fps (16-pass slow windows gone); playback 1 pass 25.8 fps uncached (was 34.5), 16 passes 14.7 fps (was 6.1). Results build/m514-bench-g21.
- 2026-11-28 — gate22: settings worker (T25/batch 5 path: readWantedSpecAovs → specKey → settingsScopeKey → getUpstreamContextReadSet) raced a project reset and crashed in Node::getContextReadSuccessors (effect nulled mid-walk); fixed by walking with effectForWorker() copies. Open: drain/drop a node's settings and menu jobs before teardown to close the race fully.
- 2026-11-29 — g22 (2ca88bba2c): AOV-spec fix removed the warm-RoD cook (21 → 0.15 ms). g21 vs g22 difference is mostly the VM (2.8 GHz 9 vCPU vs 2.2 GHz 21 vCPU); the process spins in proportion to core count (2–6 cores busy while mostly idle; 57k–145k involuntary switches/s) — source unknown (TBB/USD workers or fence waits), needs eu-stack on a VM. 1-pass drag ≈62 ms request→frame + ~25 ms queue wait (T28). Batch 6: USDAssignMaterial graft/match memo on structure digest (8–11 ms), spans for the un-spanned gaps, setup_camera from the synced stage, drain worker jobs before node teardown. Then T23 (needs frame-scoped scratch).
- 2026-11-29 — vast g24 (4ac0d0f111, batch 6; same E5-2699 v4 host class as g22): edit 1 pass 73 ms (g22 87); drag 1 pass 62.7 ms @ 15.4 fps (g22 87 @ 13.7); drag 16 passes 68 ms @ 18.2 fps; edit 16 passes first 50 ms; playback 1 pass 43.6 fps uncached (render 18.2 ms), 59.5 cached; playback 16 passes 16.8 fps uncached. Results build/m514-bench-g24.
- 2026-11-29 — g24 analysis: 1-pass drag request→paint 45.7 ms median (p75 49): the ≤50 ms per-frame target is met at the median; the 62.7 ms headline adds ~17 ms of waiting for the next edit tick (single in-flight render; T28 deferred). AssignMaterial reuse took effect (graft/match ~0.1 ms). Batch 7 targets ≲33 ms request→paint: prim_sync on camera edits (5.5 ms), GPU-region overhead (~8 ms), T23-lite (one submit at 1 pass; per-mode pass estimates + scratch-bounded deferral for 16 passes), hand-offs, persistent delegate worker, per-thread spin sampling.
- 2026-11-29 — batch 7: camera edits resync every prim because USDEditTransform makes a new anonymous layer each evaluation and SceneStage::sync swaps the root's sublayers (a resync of /) — T19 is the real fix; meanwhile Utility mesh/material sync skips unchanged content. GPU timestamps are now always on (cheap) to learn per-mode pass times; ≤3 passes in flight.
- 2026-11-29 — vast g25 (60b940c8db, batch 7; E5-2680 v2 9 vCPU, the g21 host class): edit 1 pass 58.8 ms (g21 78.4, g24 72.9), 16 passes first 45.6 ms; drag 1 pass 46.1 ms @ 16.6 fps, request→paint median 39.4 / p75 43.3 (g24 46.7 / 51.6); drag 16 passes 58.9 ms @ 18.6 fps (request→paint 53.6); playback 1 pass 36.6 fps uncached / 41.2 cached, 16 passes 18.1 / 55.9. Batch 7: prim_sync 5.95 → mesh_sync 0.7 + material_resource 3.5 (skips hit 60/61 meshes, 57/58 materials; GetMaterialResource still pulled per resync of /); Hydra device_window 18.0 → 14.8 ms. ≤50 ms met at 1 pass (median and p75), not the 33 ms stretch, not at 16-pass drag. 1-pass drag frame: request→region 5.7, profile-only blocking query-pool reset 2.5 (10.4 at 16 passes), prepare_render 4.5, Hydra 14.8 (converged_wait 6.4), finish/submit/publish 4.0, posted→paint 2.6. Edit mode ran 21/30 edits at P3. Ray ≤33 ms/pass not measured by this bench (device check n=4 cold: 41.7 ms) — needs a Ray bench. Checked off as covered by batches 1-7 (consultant, from g25 counters): T5, T8, T9, T12, T13, T14, T15, T16, T25, T26, T27; T6 likely done (shade tables constant) but unconfirmed. Batch 8: query reset off the blocking path, T23+T7, T19, viewer hand-off trim.
- 2026-11-29 — vast g26 (4d90948b24, batch 8; E5-2680 v2 ×9 + RTX 3060, same class as g25): drag 1 pass 31.8 ms @ 23.8 fps, request→paint 33.0 / p75 39.9 (g25 39.4 / 43.3); drag 16 passes 45.7 ms @ 25.8 fps, request→paint 37.9 / 43.5 (g25 53.6 / 57.5); edit 1 pass 66.5 ms (g25 58.8; every CPU span ~2× with more P5 edits — clocks/idle wake, not the renderer); playback 1 pass 33.5 fps uncached / 50.5 cached, 16 passes 17.2 / 46.5. Query-pool reset gone (2.5 → 0.01 ms); 16-pass submits 41 → 21; T19 effective (mesh/material syncs flat at 2 over 72 frames, material_resource 2/72 frames, Hydra device_window 14.8 → 8.6 ms). ≤50 ms met at 1 and 16 passes (median and p75); stretch ≤33 ms only at the 1-pass drag median. **Regression:** full multi-pass convergence slower (device check Raster 32 passes 46 → 68 ms, gpu_submit_wait 4.2 → 9.4; 16-pass playback render 92 → 106). 1-pass drag frame: request→region 6.3, prepare_render 4.5, Hydra 8.6 (converged_wait 7.0; 3 submits, 3.9 ms waiting on 1.8 ms GPU), region tail ~7 (publish 2.2, device_tier 2.1), posted→paint 3.3. This bench can't measure Ray (drags Raster only): needs utility_bench drag/playback with Render Mode = Ray, and the offline per-sample cost re-recorded. Gate line "Raster ≥5× Ray at 32 samples" replaced by the Phase 514.5 target (user, 2026-11-28). Checked off T6, T19. Batch 9: K-per-submission convergence regression, one submit at 1 pass, prepare_render per camera edit, then the viewer semaphore hand-off; a Ray bench.
- 2026-11-29 — Batch 9 analysis (PM + implementer, from g25/g26 profiles): the Raster-32 46 → 68 ms is not a batching regression — g25 also had a 68 ms frame unbatched (46.4, 46.3, 68.6; g26 68.7, 68.2, 67.1) with the same stage profile, so the device has two states; benches need several reps per build before calling a regression. 16-pass playback +14 ms is outside the GPU render (utility total 50.5 → 51.4) — Hydra device window +9.6 ms (+6.9 untimed, +2.7 scene_stage_sync), suspected T19's per-frame TransferContent during animation. One submit at 1 pass is not worth it: raster (graphics family) and shading (compute family) are on different queues and textures can't cross without ownership transfers; most of the 1-pass gpu_submit_wait is untimed raster GPU time. Decision (PM): keep two submissions + one timeline wait, add raster timestamps to the profile and the K sizing. prepare_render: 80% is the upstream cook (USDEditTransform 1.57 ms opens a full stage per edit; unchanged nodes re-run 0.9 ms) — candidates for later.
- 2026-11-29 — 16-pass playback 92 → 106 ms is queueing, not slower rendering: throughput flat (55.5 → 57.2 ms/frame), wait for the previous frame's device window 24.4 → 35.6 ms because the removed 10 ms query reset no longer spaces frames; host CPU spans 10-20% slower on g26 (cached playback also fell). T19 isn't on the playback path (layer key from curves, authored once). scene_stage_sync in device-window records is unreliable when windows overlap (process-wide totals reset). Batch 9 (ba87480698, 7a1… see branch): raster timestamps always on (feed K sizing; same as compute timestamps since batch 7), frame lock wakes on release, device-window spans.
- 2026-11-29 — **Prelim UAT (user, batch-8 build):** alpha doesn't blend correctly — shapes have a black outline, as if alpha were solid wherever there is any alpha. Investigating.
- 2026-11-29 — Alpha bug cause: the Project3D branch of ShadeSurface.slang always ended the path at the plate, so a plate with alpha < 1 kept its premultiplied (darkened) colour and blocked what was behind it — the dark ring. Both modes and devices (same kernel); already on main, not from M514. Fix: the path continues through the card weighted by 1 - alpha; textures record whether any texel has alpha < 1 and only such Project3D materials are flagged translucent, so opaque-plate scenes keep Raster's untraced fast path. Known limits: an opaque plate's half-texel border fringe (black wrap) still blocks; shadow rays treat Project3D as opaque. Gate31 + AppImage for the user's re-check.
- 2026-11-29 — vast g27 (839ef70789, batch 9; same host class as g25/g26; two reps per mode): rep-to-rep spread ~6 ms on request→paint and up to 11 ms on drag latency, so batch 9 is neutral on drag. Drag 1 pass request→paint 39.5 / 33.4 (p75 50.4 / 42.4), 19.8 / 22.3 fps; drag 16 passes 36.3 / 41.1 (p75 46.1 / 50.4), ~23.5 fps; edit 16-pass first frame 41.6 / 41.7 (g26 50.0, both reps agree); playback flat (1 pass ~35 fps uncached, 16 passes ~18). raster_gpu_ms visible: 1.31 ms at 1 pass, with compute 1.8 explains 77% of gpu_submit_wait; K sizing unchanged in practice (submits 21-22 at 16 passes). Raster-32 device check 54-79 ms across reps is CPU-recording bound, not a regression. prepare_render 4.8-5.7 ms, 84% upstream cook (layer_author 1.8). **Target status:** ≤50 ms met on the median at 1 and 16 passes in both reps, p75 borderline (50.4 in one rep each); stretch ≤33 ms only at one rep's 1-pass median. **Decision (PM, consultant):** Phase 514.5 is done enough for Raster — another batch buys ~3 ms, under the bench's noise. Remaining: a Ray bench at 1080p (the device check shows Ray 1-pass edits spending 35-43 ms in gpu_submit_wait on ~1.4 ms GPU — check if it holds at 1080p), Ray per-sample re-record, RADV result, final gate, UAT.
- 2026-11-29 — gate31 (328974d44b) green 62/62 incl. NatronUtilityProjectedAlpha on Cpu, Gpu, GpuRaster. Prelim AppImage updated for the user's alpha re-check. Ray bench g28 launched (UTILITY_BENCH_MODE=ray, Pixel Samples 1 and 2, two reps; one Raster drag rep for reference).
- 2026-11-29 — vast g28 Ray bench (328974d44b + 7f5aa3d7ef; same host class; Pixel Samples 1 and 2, two reps): drag PS1 request→paint 37.7 / 43.8 (p75 41.2 / 47.2), 19.3 / 15.4 fps; PS2 41.7 / 47.2, 24.3 / 20.6 fps; playback PS1 34.6 / 38.4 fps uncached (render ~32 ms), ~51 cached; edit PS1 request→paint 63.7 / 60.2 (GPU at P3/P5). Ray per pass at 1080p 9-17 ms in drag/playback, 25.6-33.0 ms in edit at low clocks; per added sample 8.5-13.3 ms. **Gate: "Ray ≤33 ms per pass" met** (worst edit-mode first pass 33.0 at P3/P5); **"Ray per-sample ≤ 1/3 of ~97 ms" met** (8.5-13.3 ms). The 1-pass submit-wait excess is GPU-side latency between Ray's ~4 batch submissions per pass (worse at low clocks), not a CPU wait; possible later lever: one submission per Ray pass (est. 4-6 ms at P0). Raster drag rep ≈ g27, renderer unchanged: the alpha fix costs ~0 on an opaque plate. Remaining gate items: RADV capability result, final gate on current main, UAT.
- 2026-11-29 — Main merged (3a50c5d3da). m514-final1 release gate green: ctest 1116/1116, GUI m288_projection_modes, m514_raster_knobs, m514_utility_device_viewer, natron_utility_viewer. Draft PR #419; Codex review round 1 running. Release AppImage staged for UAT (with an RADV check on the user's AMD host); Needs: uat.
- 2026-11-29 — Codex review r1 (PR #419): 1 major (GPU sync: exclusive buffers read by both compute and graphics families) + 2 minor, all fixed in dd3209f68c (buffers concurrent-shared across compute/transfer/graphics when graphics is a separate family; Auto CPU fallback names the missing extension; m514_raster_knobs docstring). m514-final2 release: ctest 1115/1116 (USDRender settings-count flake, passed rerun; fixed in e0f2822fb4), 4 GUI green. NVIDIA check (vast, separate graphics family): device viewer, raster knobs, Raster and Ray drag green (natron_utility_viewer can't run there: no PySide6). Round closed. Remaining: UAT (+ RADV check on the user's AMD host), then a merge-time gate.
- 2026-11-30 — **UAT (user, RTX 3070):** very slow (<1 fps), maybe not on the GPU; asked how to tell which device it runs on. Investigating.
- 2026-11-30 (user) — The slow (<1 fps) project did render on the GPU; project saved as .local/test-rasterizer.ntpz (two cards: one with USDProject3D of a Roto → Defocus → Grade → Premult chain, one emissive; Raster, GPU, shutter override on). Profiling it on a cloud NVIDIA VM. Separately, Auto CPU fallbacks will always warn with their reason.
- 2026-11-30 — Cloud profile (RTX 4060 Ti, test-rasterizer.ntpz, USDRender1): 1.0 fps as saved; Defocus1 live texture re-renders every frame (~1.3 s) because one-keyframe Roto makes the chain 'animated' and the URI per-frame, plus texture reprocess ~250 ms/frame; Roto off 3.4 fps with ~300 ms/frame Utility raster (gpu_submit_wait dominated); shutter off no change. **User:** fix both in M514 now.
- 2026-11-30 (PM) — 2a776baff8: Curve::isConstant (one-value flat keys aren't animation) so still Roto chains key live textures/image cache once; conditional rendering replaces host flag reads (NATRON_GPU_NO_CONDITIONAL_RENDERING=1 disables). m514-final5 release: full ctest 1116/1116, 4 GUI green. Cloud profile p2 (RTX 3060, 960x540 proxy): play 1.0 → 9.3 fps; live textures render once (n=0 during play); Utility frame ~128 ms, ~95 ms GPU time — now GPU-bound. UAT round 2 AppImage staged; Needs: uat.
