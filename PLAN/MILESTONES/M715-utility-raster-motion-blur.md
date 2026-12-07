# M715 - Utility Raster Motion Blur

Utility raster mode's motion blur renders one full pass per time sample, so cost is linear in samples: fine at 1 sample, slow at the 32 fast-moving objects need. The blur must be done in the shader so overlapping edges are correct, not as a post effect.

- **Lead option (user, 2026-11-30): stochastic rasterization.** Draw each moving triangle once as its swept hull over the shutter. Give each pixel sub-sample its own time, using sample-rate shading at 8x or 16x MSAA, so 32 samples take 2-4 passes over moving prims only. The fragment shader tests coverage and computes depth and attributes at that sample's time, so the depth test resolves overlaps per sample. Static prims draw once as usual. Add per-object sample counts by screen-space velocity. References: Akenine-Moller et al. 2007, "Stochastic Rasterization using Time-Continuous Triangles"; McGuire et al. 2010, "Real-Time Stochastic Rasterization on Conventional GPU Architectures".
- **Worth exploring (user): analytic time coverage.** Compute the exact time interval each triangle covers each pixel, keep the intervals in per-pixel lists in the style of order-independent transparency, and resolve visibility by depth over time. Possibly exact and noise-free, but per-pixel memory is unbounded and the resolve is complex. Reference: Gribel et al. 2011, "Analytical Motion Blur Rasterization with Compression".

Phase 715.1 was that measurement: a stochastic prototype scored against a 1024-pass reference, with the decision going to the user before Phases 2-5 start. Utility Raster runs on Vulkan through `Engine/Gpu` with Slang kernels (not OpenGL); every raster pipeline is single-sample today (`GpuRaster.cpp` `rasterizationSamples = 1`). Each per-pass sample costs about 5.6 ms at 1080p and Raster-32 is bound by CPU recording (M514 Decisions), so the expected saving is in per-pass recording, submits and raster setup: shaded samples do not go down.

Acceptance sketch:
- 32-sample-quality motion blur on moving prims costs a few passes, not 32.
- Overlapping moving edges resolve correctly per sample.

## Scope

**In:**
- Stochastic raster motion blur in Utility Raster mode: swept hulls, a time per sample, sample counts by screen velocity, and a fallback to the per-pass path.

**Out:**
- Post-process velocity blur, which cannot get overlaps right.
- Ray-traced time, which belongs to the GPU path tracer rather than this mode.
- Analytic time coverage, unless the user picks it at P1.T4.

**Edge cases:**
- A hull crossing the near plane: that frame uses the per-pass path.
- A moving camera: every prim counts as moving.
- Cutout prims.
- Closed shutter: the per-pass path, unchanged.
- Multi-segment shutter: one hull per segment.
- Rotation: the hull covers the sub-steps of the slerped path.

**Assumptions:**
- NVIDIA and RADV give 8x uint and depth MSAA with sample-rate shading; 16x for uint may not exist; CI's Vulkan device (probably lavapipe) gives at least 4x.

## Phase 715.1: Measurement spike

- [x] M715.P1.T1 — Multisample uint/depth raster in the GPU layer
  - files: `Engine/Gpu/GpuRaster.{h,cpp}`, `Engine/Gpu/GpuTexture.{h,cpp}`, `Engine/Gpu/GpuDevice.{h,cpp}`, `Engine/Gpu/GpuRecord.h`, a GpuRaster test
  - approach: add a sample count and sample shading to `GpuRasterDesc` and the pipeline-cache key; multisample attachments; device info for `sampleRateShading` and per-format sample counts; a kernel that reads per-sample ids into a buffer (multisample images can't be copied to buffers).
  - verify: a GPU test draws one triangle at 4x and 8x (where supported) and the per-sample ids match the standard sample positions.
  - size: L

- [x] M715.P1.T2 — Stochastic visibility prototype behind `NATRON_UTILITY_STOCHASTIC_RASTER=<S>`
  - files: new `Engine/Nodes/Scene/Utility/Kernels/RasterStochastic.slang`, a `RasterHits.slang` variant, `GpuTracer.cpp`, `WavefrontGpu.cpp`, `Wavefront.cpp` (pass loop ~2006)
  - approach: hull = screen box of the triangle's corners at the segment ends plus rotation sub-steps; the fragment runs per sample at a permuted time, does a ray-triangle test at `worldCorners(t)` and writes `SV_Depth`; S hits per pixel go to shading; ceil(N/S) passes; cutout or near-plane prims make the frame per-pass.
  - verify: GPU tests mirroring the translating quad, spin and stripe smear tests in `Tests/Scene/NatronUtilityRaster_Test.cpp` pass in the new mode within a noise bound.
  - size: L

- [x] M715.P1.T3 — Quality and cost measurement test and bench
  - files: `Tests/Scene/NatronUtilityRaster_Test.cpp` (a `[ BENCH ]` part), `tools/bench/utility_raster_bench.py`
  - approach: 4 scenes (overlapping fast quads, spinning card, deforming mesh, static plus moving projected plate); reference = 1024 per-pass passes; RMSE, mean error and error in the overlap region for per-pass-32 and stochastic 4x/8x/16x at N = 32 and 64; passes, submits, raster timestamps and profile stages.
  - verify: runs on lavapipe and prints every record.
  - size: M

- [x] M715.P1.T4 — Cloud GPU run and user decision
  - files: this file's Decisions
  - approach: cloud-gpu skill on an RTX 3060-class VM at 1080p, before and after in one sitting, two reps; put the numbers and the lead / analytic / keep-per-pass trade-offs to the user.
  - verify: the numbers and the user's decision are recorded.
  - size: M

**Verification gate:** P1 GPU tests green in PR CI; VM numbers recorded; user decision recorded. Phases 715.2-715.5 apply only if the user picks the lead option.

## Phase 715.2: Attribution and cleanup

- [x] M715.P2.T1 — Attribute the frame wall outside the renderer and the unstaged time; fix the bench
  - files: `tools/bench/utility_raster_bench.py` (:178-181, :655-657, stage tables), `Engine/RenderScheduler.cpp` (~1864), the host OFX render/fetch path for the Write, `Engine/GpuRegionTask.cpp` (~553), `Engine/Nodes/Scene/Utility/Wavefront.cpp` (~2063), `WavefrontGpu.cpp` (~3195-3330)
  - approach: fix `percentile` (it is called with 95 where it takes 0.95; return None on an empty list). Print the stage tables for frame 1 and frames 2+ separately. Add profile spans for the Write's input fetch, colour transform, encode and file write, and for the scene evaluation between renders (`settings_summary` USDRender.cpp ~903, `prepare_render` ~2328). Add Utility scopes for recorder begin/end, camera steps and per-pass `render()` entry. Add a sequence mode (`app.render(writer,1,N)`) next to the one-frame renders, to see whether Write(n) overlaps render(n+1).
  - verify: in a lavapipe run, named spans cover ≥90% of a warm frame's wall time and per-pass unstaged is ≤0.15 ms; the viewer section completes.
  - size: M
- [x] M715.P2.T2 — Remove the stochastic prototype
  - files: the stochastic files and code from f072043049: `RasterStochastic.slang`, `RasterHitsStochastic.slang`, `RasterDraw.slang`, stochastic paths in `GpuTracer`, `WavefrontGpu.cpp`, `Wavefront.cpp` (~2048-2060), the `NATRON_UTILITY_STOCHASTIC_RASTER` switch, its tests and bench part, and the P1.T1 multisample raster code in `Engine/Gpu` with its test
  - approach: delete outright (no backward compatibility). The per-pass Raster path is unchanged.
  - verify: the per-pass Raster tests (NatronUtilityRaster*, GpuRaster) are unchanged and green.
  - size: M

**Verification gate:** VM rerun prints the attribution tables, frame 1 and frames 2+ split; the bench finishes the viewer section; release gate green.

## Phase 715.3: Per-frame cost

- [x] M715.P3.T1 — Write task cost (conditional on P2.T1 naming the cause: fetch copy, an identity colour transform, single-threaded encode)
  - files: chosen from what P2.T1 finds (Write fetch path, the EXR writer)
  - approach: skip identity colour transforms, avoid the extra host copy, encode on multiple threads sized for the hardware range.
  - verify: the written EXR is byte-identical before and after; the Write span shrinks.
  - size: M
- [ ] M715.P3.T2 — Reuse the settings summary and render setup across frames
  - files: `Engine/Nodes/Scene/USDRender.cpp` (~903, ~2328), the settings/setup reuse counters
  - approach: key reuse on the stage version plus whether each value is time-dependent; a new time sample re-reads only what is animated.
  - verify: `settings_summary_reuse` > 0 on frames 2+; the animated-settings tests stay green.
  - size: M
- [x] M715.P3.T3 — Keep shade tables and textures across render-setting changes
  - files: `Wavefront.cpp` (740, 898), `WavefrontGpu.cpp` (1126, 3236-3276, 1329), the snapshot version source
  - approach: Samples, Seed or Mode changes must not bump the material/texture versions; fold the warm-frame single-table upload (`submitAndWait`) into the first pass's submission.
  - verify: a test changes Samples and asserts `shade_tables_uploaded` is unchanged; `uploads` ≤0.5 ms on a warm frame.
  - size: M
- [ ] ~~M715.P3.T4 — Overlap Write(n) with render(n+1) in sequence renders~~ (cancelled 2026-12-06: they already overlap)
  - files: `Engine/RenderScheduler.cpp`
  - approach: two frames in flight, bounded by the memory budget; cancel stops both.
  - verify: sequence throughput rises; a stop test drops the second frame within the time bound.
  - size: M

**Verification gate (RTX 3060, 1080p):** warm renderer fixed cost ≤5 ms; Write span ≤60 ms (if P3.T1 applies); first frame after a Samples change ≤1.3× a warm frame; frame wall at 1 sample ≤0.15 s (from ~0.30 s).

## Phase 715.4: Per-pass cost

- [x] M715.P4.T1 — One pass loop inside the executor
  - files: `Wavefront.cpp` (2063-2078), `WavefrontGpu.{h,cpp}`
  - approach: hoist the version, table and tracer checks out of the loop; give `WavefrontGpu` a call that records N passes; only the per-pass camera and time change between passes.
  - verify: output bit-identical to per-pass `render()`; per-pass unstaged ≤0.1 ms.
  - size: M
- [x] M715.P4.T2 — Raster and compute in one submission, submissions kept in flight
  - files: `WavefrontGpu.cpp` (2465-2495, Recorder, `keepsOpen` ~1760, `recordWorkFor` 1747), `Engine/Gpu/GpuRecord.{h,cpp}`
  - approach: record a pass's draw into the compute recorder when one queue does both (keep the two-queue path as the fallback); keep two submissions in flight with double-buffered rays/hits so CPU recording overlaps GPU work; size submissions against `kSubmitTargetNs` so cancel stays fast; mind VRAM on modest GPUs.
  - verify: submits per pass ≤0.3; a stop test with a time bound; lavapipe green.
  - size: L
- [ ] M715.P4.T3 — GPU raster cost per pass (conditional on a timestamp split of clear, draw and hits copy)
  - files: `WavefrontGpu.cpp` `rasterHits`, `RasterHits.slang`, `Engine/Gpu/GpuRaster.cpp`
  - approach: clear only what the draw doesn't overwrite, or fuse the hits write into the shading read.
  - verify: `raster_gpu_ms_per_pass` drops; IDs and AOVs bit-identical.
  - size: M

**Verification gate (RTX 3060, 1080p):** ≤2.2 ms per pass on a warm frame (≤1.6 if P4.T3 lands); frame wall at 32 samples ≤0.22 s (from ~0.35 s).

## Phase 715.5: Ship

- [x] M715.P5.T1 — VM bench, GUI check, UAT
  - files: `tools/bench/README.md`, this file's Decisions, a UAT steps `.md`
  - approach: before and after in one sitting, 2 reps, frame 1 and frames 2+ reported separately; release gate with `--gui` (a viewer motion-blur scene, checking what is drawn); UAT AppImage with steps.
  - verify: the gates above met and recorded; UAT accepted.
  - size: M

**Verification gate:** release gate with `--gui` green; VM numbers recorded; UAT accepted.

## Phase 715.6: Analytic time-coverage spike

Behind `NATRON_UTILITY_ANALYTIC_RASTER=<L>`. Bounded, binned analytic coverage: one swept-hull draw per tile replaces the N raster passes; the fragment shader solves each triangle's coverage time intervals in closed form (a quadratic per edge for linear vertex motion, per jitter J = 4) and writes a K-bit time mask (K = N bins) into a fixed L-slot per-pixel list (atomic counter, 16 B per slot, compressed merge for same-placement fragments); a compute resolve recomputes depth per bin with `worldCorners`/`planeHit` and writes the same hit buffers `RasterHits.slang` does, so shading and film are unchanged. Static prims draw first into layer 0 and cull moving fragments. Cutouts test `RasterCutout.slang` per bin (no Project3D fallback). Overflow past L and near-plane hulls fall back to per-pass per tile; cancel keeps the per-tile and per-batch abort checks. P6.T1 and P6.T3 are parallel-safe with Phases 715.3-715.4; P6.T2 lands after P4.T1 (same pass loop and `rasterHits`).

- [x] M715.P6.T1 — Analytic coverage kernel and its GPU test
  - files: new `Engine/Nodes/Scene/Utility/Kernels/RasterAnalytic.slang`, `Kernels/RasterAnalyticResolve.slang`, `UtilityKernels.h` (params mirror), `Engine/Nodes/Scene/Utility/CMakeLists.txt`, a new `Tests/Scene` GPU test
  - approach: quadratic edge solve per (pixel, jitter); K-bit masks; L-slot insert with merge; overflow counter; resolve per bin via `worldCorners`/`planeHit`. Fragment storage writes (`GpuDevice.cpp` ~707 `fragmentStores`).
  - verify: on lavapipe, a translating and a rotating triangle produce masks that match a brute-force per-bin `planeHit` exactly; an L-overflow case raises the flag.
  - size: L
- [x] M715.P6.T2 — Hook into the raster path
  - files: new `Engine/Nodes/Scene/Utility/WavefrontAnalytic.cpp`, a small hook in `WavefrontGpu.cpp` `rasterHits` (~2183) and the `Wavefront.cpp` pass loop
  - approach: static depth pass, moving hull draw, resolve into batched hits, cutout test per bin, overflow and near-plane fallback per tile; tile size from the memory budget (`rasterTileLimit` ~2290).
  - verify: the translating quad, spin and stripe smear tests match per-pass at N = 32 within a bound; a stop test meets the time bound.
  - size: L
- [x] M715.P6.T3 — Bench modes
  - files: `Tests/Scene/NatronUtilityRaster_Test.cpp` `[ BENCH ]`, `tools/bench/utility_raster_bench.py` (the 4 scenes and the 1024-pass reference restored from `git show f072043049`)
  - approach: per-pass 32/64 against analytic L = 4/8 (plus variant B: shade once per pixel-slot at the interval middle, weighted by bit count); report RMSE, mean, overlap and edge error, passes, submits, raster GPU ms, resolve ms, peak scratch MB, overflow pixels.
  - verify: lavapipe prints every record; the projected-plate scene runs analytic with no fallback.
  - size: M
- [x] M715.P6.T5 — Cheaper variants: shading decoupled from visibility
  - files: `Engine/Nodes/Scene/Utility/WavefrontAnalytic.cpp`, `Kernels/RasterAnalyticResolve.slang`, the bench modes from P6.T3
  - approach: the user asked for these on 2026-12-05. Every variant keeps exact analytic visibility and shades less often. B: one shade per (pixel, slot) at the middle of its covered interval, weighted by bit count. C: shade at the interval's first and last covered bin and blend linearly across the covered bins, keeping part of the texture and highlight smear. D: decoupled shading, with visibility at K bins but shading at S < K (8, 16) time buckets per slot, each bucket's result reused by the bins it covers. E: coarser masks (K = 16) with the same per-bin shading. Pick each variant per frame through the env switch; output passes through the same film path.
  - verify: each variant runs on the 4 bench scenes, and the bench reports error against the 1024-pass reference, shading invocations per pixel, and total frame GPU ms for each, next to per-pass 32/64 and full analytic.
  - size: L
- [ ] M715.P6.T6 — Analytic raster modes as experimental render settings, for interactive trial
  - files: the Natron Utility render settings (`UtilityRenderDelegate.{h,cpp}` setting descriptors, and the USDRenderSettings knobs that mirror them), `WavefrontGpu.{h,cpp}` (setters already exist: `useAnalyticRaster`, `setAnalyticTileSide`, `setAnalyticJitters`), `Tests/Scene` (settings round trip), a UAT steps `.md`
  - approach: add Raster Motion Blur settings: Mode (Per Pass, Analytic, Analytic Middle, Analytic Ends, Analytic Buckets, Analytic Coarse), Slots (L), Shading Buckets (S), Jitters (J, 0 = one per sample), Tile Size (0 = auto). Each is a render setting, so a change re-renders without rebuilding tables (P3.T3). Labels are readable script names, and the settings are greyed when the mode doesn't use them. Overflow fallback is shown in the render's stats or a viewer warning, so the user can see when lists overflow.
  - verify: a test sets each mode through the settings and checks the executor used it (analytic stats); the knobs round-trip through project save/load; UAT AppImage with steps.
  - size: M
- [ ] M715.P6.T4 — RTX 3060 VM run and user decision
  - files: this file's Decisions
  - approach: cloud-gpu, 1080p, before and after in one sitting, 2 reps, N = 32/64; present the full analytic mode and the cheaper variants (B-E) against per-pass to the user: ship one, combine, or drop.
  - verify: the numbers and the user's decision are recorded.
  - size: M

**Verification gate:** analytic spike tests green; VM numbers recorded; user decision recorded.

## Phase 715.7: Fused raster passes, hardware samplers, fast approximate blur

Survey: `.local/tmp/m715-fast-motion-blur-options.md`. Per-pass cost looks like buffer traffic (~250-300 B per pixel per pass through RasterHits → ShadeSurface → FilmScatter), not shading maths.

- [x] M715.P7.T1 — Per-stage GPU timing inside a pass, and a constant-colour Project3D switch
  - files: `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp` (`renderBatch` ~2812-3110, timestamps ~1643-1679), `UtilityProfile.{h,cpp}`, `Kernels/Project3D.slang`, `tools/bench` raster bench
  - approach: GPU timestamps around the draw, `RasterHits`, `ShadeSurface` and `FilmScatter` (and the bench's readback) for one pass per batch, reported as per-stage `gpu_ms` in the profile; an env switch that makes Project3D return a constant colour, for an A/B of shading maths against traffic.
  - verify: a test sees non-zero per-stage GPU ms on lavapipe; the bench prints the split; output unchanged with the switch off.
  - size: M
- [x] M715.P7.T2 — VM run of the timing split
  - files: this file's Decisions
  - approach: cloud-gpu, 1080p, production device film (`utility_raster_bench.sh`) and the bench scenes, switch off and on. If `ShadeSurface` arithmetic is over ~60% of the pass, report back before P7.T3. Also a heavy-texture case: a few animated 4K+ textures (a new image per frame, e.g. projected plates from image sequences), measuring per-frame texture cost (decode/convert, `buildTexels` packing, upload) against passes and Write, to confirm or refute the user's expectation that texture movement dominates per frame. Add the bench scene if none exists (synthetic sequences, kept out of LFS).
  - verify: numbers recorded with the go/no-go for P7.T3.
  - size: M
- [x] M715.P7.T3 — Fused visibility→shade→accumulate kernel for unlit raster frames
  - files: new `Kernels/RasterShadeAccumulate.slang`, `WavefrontGpu.{h,cpp}` (`renderBatch` branch), `UtilityRenderBuffer.cpp` (film hook), `Tests/Scene/NatronUtilityRaster_Test.cpp`
  - approach: for raster frames that trace nothing (no lights/shadows/bounces), one compute kernel per pass reads the visibility texel, rebuilds the hit with RasterHits' maths, shades with the same Slang functions and accumulates in registers into the film. Lit frames and data AOVs (ids, cryptomatte, light groups) keep today's path. Cancel stays per pass. Mind the lavapipe pitfalls (few heavy call sites; ForceUnroll small array fills).
  - verify: fused output matches the existing path (bit-identical, or within the documented float tolerance) on the bench scenes, camera motion included; a stop test; lavapipe green.
  - size: L
- [x] M715.P7.T4 — K time samples per fused dispatch
  - files: `WavefrontGpu.{h,cpp}`, `Kernels/RasterShadeAccumulate.slang`, the raster visibility target setup
  - approach: draw K samples into K visibility layers (12 B × K per pixel) and accumulate them in one dispatch; pick K against the VRAM budget, falling back to K=1.
  - verify: output identical to K=1; per-pass GPU time drops in the bench; the VRAM fallback is tested.
  - size: L
- [ ] ~~M715.P7.T5 — Hardware texture samplers with mips~~ (cancelled 2026-12-06 by the user's choice after P7.T2: cheap wins plus a half-float table instead, P7.T8-P7.T10)
- [x] M715.P7.T8 — Animated textures load in parallel, with a fast convert
  - files: `Engine/Nodes/Scene/Utility/UtilityTextures.cpp` (`loadImage`; convert loop ~269-289), `UtilityTexturePool` acquire, `Engine/Nodes/Scene/LiveTextureStore.cpp` (live plate render/export), the shade-table build that requests textures
  - approach: decode, convert and mip the textures a frame needs concurrently, one task per texture on the existing thread pool, instead of one after another. Make convert vectorised and skip it entirely when the source is already linear float RGBA. Check whether live plates can render concurrently or overlap the previous frame's GPU work without breaking cancel.
  - verify: the converted texels match the current output exactly; with three animated 4K plates the profile shows the texture stages overlapping and the per-frame texture time well below the 2.2 s sum; a stop during texture loading returns quickly.
  - size: L
- [x] M715.P7.T9 — Mips on the GPU, persistent staging and per-texture re-upload
  - files: `Engine/Nodes/Scene/Utility/Wavefront.cpp` (`buildTexels` ~1223-1262), `WavefrontGpu.cpp` (`uploadChunked` ~1172-1229), the texel table layout, a mip-generation compute kernel
  - approach: upload only base levels and build mips with a compute kernel into the table; keep a persistent staging buffer and stream chunks without waiting after each one; when only some textures changed, update just their table ranges instead of repacking and re-uploading the whole table. Respect the VRAM budget, and keep cancel fast.
  - verify: the table contents match the CPU-built table (mips within rounding); host upload time drops (target ≥ 8 GB/s effective); a frame where one of three plates changes re-uploads only that plate.
  - size: L
- [x] M715.P7.T10 — Half-float texel table
  - files: the texel table format (`Float4Table` producers in `Wavefront.cpp`, `Kernels/Texture.slang` reads), the CPU renderer's C++ build of the same kernels, goldens
  - approach: store texels as half-float RGBA, halving pack, upload and VRAM; reads convert to float in the kernel. Keep float storage where a texture needs it (HDR values over half range, data textures), chosen per texture.
  - verify: texture and projection tests pass with re-recorded goldens whose diffs are rounding only; pack and upload time and table VRAM about halve in the bench.
  - size: L
- [x] M715.P7.T6 — Opt-in fast approximate motion blur: a few real steps plus a depth-aware gap fill
  - files: Natron Utility render settings (`UtilityRenderDelegate.{h,cpp}`, the USDRenderSettings knobs that mirror them), a new reconstruction kernel, `WavefrontGpu.cpp`
  - approach: render N real time steps (4-8), then fill each gap with a depth-aware tile-max velocity blur over 1/N of the motion. A render setting, off by default, labelled as approximate; the exact path stays the default.
  - verify: a test sets the mode and checks N real passes plus the fill ran; error against the 1024-pass reference is reported by the bench; the setting round-trips through save/load.
  - size: L
- [x] M715.P7.T7 — VM bench and user decision
  - files: this file's Decisions, `tools/bench/README.md`
  - approach: cloud-gpu, 1080p, before and after in one sitting, 2 reps: per-pass, fused K=1/K, with and without samplers, the approximate mode at N=4/8, against the 1024-pass reference; viewer and Write frames.
  - verify: numbers recorded; the user decides what ships (and whether the analytic modes stay).
  - size: M

- [x] M715.P7.T11 — Remove the analytic and approximate raster modes
  - files: `Engine/Nodes/Scene/Utility/WavefrontAnalytic.{h,cpp}`, `Kernels/RasterAnalytic*.slang`, `Kernels/Approximate{Velocity,Blur}.slang`, the CMakeLists kernel lists, `WavefrontGpu.{h,cpp}` and `Wavefront.{h,cpp}` analytic/approximate branches, the Raster Motion Blur settings (`UtilityRenderDelegate.{h,cpp}`, `UtilitySettings.cpp`, USDRenderSettings knobs, docs), analytic/approximate tests and bench modes (`NatronUtilityRaster_Test.cpp` `BenchAnalyticRasterQualityAndCost`, `NatronUtilityMotion_Test.cpp`, `USDRenderSettings_Test.cpp`, `USDRender_Test.cpp`, `tools/bench`)
  - approach: delete both modes and every setting, kernel, branch, test and bench mode that exists only for them. Keep fused exact per-pass with grouped samples as the only raster motion blur, and keep the bench's per-pass quality/cost records. No compatibility shims (clean break).
  - verify: release gate green; no remaining references (grep `analytic`, `approximate`, `realSteps`, `rasterMotionBlurMode`); raster tests still pass.
  - size: L

**Verification gate:** P7 tests green in the release gate and PR CI (lavapipe); VM numbers recorded; user decision recorded.

## Open questions

- Answered 2026-12-05 by the user's decision to drop the stochastic path (see Decisions): the MSAA-free variant, the frame-level fallback and the knob question no longer apply.

## Decisions
- 2026-12-07 (user): UAT approved with one change, which needs no further UAT: Natron Utility defaults to Raster render mode, and the reflection and refraction defaults are 0.
- 2026-12-07 (P5.T1 GUI check, RTX 3060 VM, `.local/vast/runs/cloud-gpu-20261207T183044Z`): `m715_raster_motion_blur.py` passes on the fused and unfused paths.
  - Measurements, fused: card smear 64.5 px, camera-move plate 66 px, both against 75 px expected; Raster Samples 1 and a closed shutter are sharp. The m514 control passes too.
  - CI's GUI runners have no GPU compute, so this check runs on a GPU VM (`build/vast-logs/m715-gui.sh`, with `NATRON_TEST_REQUIRE_GPU=1`).
  - The earlier "1 / 32" stall was a viewer race, not the fused path: after a USD reload, the first viewer request renders nothing and nothing re-requests. It is filed to the inbox as "Viewer Renders After USD Reload". The script forces a re-render after each stage load and accepts only fresh frames.
- 2026-12-07 (user, P7.T7): ship fused exact raster with grouped samples only; drop the analytic and approximate modes (P7.T11).
  - Fused cost per sample: 0.87 against 2.82 ms on an RTX 4060 Ti at 1080p.
  - Three animated 4K plates: from 2.4 s per frame to about 0.7 s.
  - Static textures: 32 samples add about 6 ms of frame wall over 1 sample.
  - Analytic build and resolve alone cost as much as a whole fused frame.
  - Approximate-8 saves about 3 ms at 2.4-11x the error.
  - Report: `.local/tmp/m715-p7t7-results.md`; run: `.local/vast/runs/cloud-gpu-20261207T101444Z`.
  - The cancel cap (a883422b2f) bounds group size per submission. Re-bench group sizes on a slower GPU at P5.T1.
- 2026-12-06 (user, after P7.T2): textures: the cheap wins plus a half-float table. These are parallel loading and fast convert (P7.T8); GPU mips, persistent staging and per-texture re-upload (P7.T9); and half-float texels (P7.T10). Bindless hardware samplers (P7.T5) are cancelled, since sampling maths is about 5 ms of a 32-pass frame.
- 2026-12-06 (P7.T2, RTX 4060 Ti, 1080p, `.local/vast/runs/cloud-gpu-20261206T231816Z`; analysis `.local/tmp/m715-p7t2-results.md`):
  - P7.T3 is a GO. On the production device film, a pass costs raster 1.63 ms, shade 1.18 ms and film_accumulate 1.16 ms. The constant-colour Project3D switch takes only 0.17 ms off shade, so the shading maths is about 4% of a pass and memory traffic is the rest (about 300 B per pixel per pass).
  - Correction to the P6.T4 entries: their "shading dominates" came from the gtest bench's compute time, which is about 97% unattributed (host-film readback). Production is 2.45 ms per pass.
  - Three animated 4K plates cost about 2.2 s per frame against about 0.16 s for the render and 53 ms for the Write. Live render 557, decode 320, convert 362, mips 460, pack 67-89, host upload 329 (device 42) ms, all serial on one thread. Static plates cost nothing; the texture pool caches them.
  - Bench report bugs: the Write column, overlapping stage totals, and a cached frame 1.
- 2026-12-06 (user): P7.T5 is held until P7.T2 measures texture cost. The implementer found that hardware sampling means a bindless texture array: descriptor indexing, GpuKernel/GpuRaster binding changes, GpuTexture mips and cancel-aware upload, with the storage-table path kept as fallback and for the CPU build. The alternatives are a cheaper software table (mip offsets, half texels) or an atlas per mip. The user expects textures to be heavy (4K+), and that with a few animated high-res textures the per-frame texture movement will dominate every other cost. P7.T2 measures that case too, and the P7.T5 option goes back to the user with those numbers.
- 2026-12-06 (user): after the survey, do all of it: the timing split, the fused shade-accumulate kernel (with K samples per dispatch), hardware texture samplers, and an opt-in approximate "few real steps + depth-aware gap fill" mode. The approximate mode is an explicit user exception to Scope's "Out: post-process velocity blur": opt-in only, never the default. Phase 715.7 added; P6.T4's ship/drop call for analytic moves to P7.T7.
- 2026-12-06 (user, P6.T6 UAT): analytic fell back so often in interactive testing that it was about the same as per-pass. Camera motion always falls back: `wavefrontAnalyticBins` requires one camera across samples. The user wants to investigate whether another option gives really fast motion blur; a consultant survey runs before the P6.T4 ship/drop decision.
- 2026-12-06 (user): wants to try the analytic options interactively before deciding. New task P6.T6 exposes them as experimental Natron Utility render settings, with a UAT AppImage and steps.
- 2026-12-06 (P6.T4 run 2, RTX 4060 Ti, 1080p, 2 reps, 256 px tiles, `.local/vast/runs/cloud-gpu-20261206T141215Z`). Full analytic (J = passes) matches per-pass accuracy but saves no GPU time: shading dominates (per-pass-32 GPU 480-600 ms against analytic 506-608 ms; build 26-67 ms plus resolve 22-58 ms replace a raster of ~26 ms). The cheaper variants are the win, because visibility at K bins is decoupled from shading:
  - Spinning card: buckets8 at K=64 has GPU 336 ms and rmse 0.00257, against per-pass-32 at 481 ms and 0.00360. It is both faster and more accurate; per-pass-64 is 971 ms and 0.00184.
  - Fast quads (flat-shaded): middle at K=64 has GPU 251 ms with per-pass-64 accuracy (0.00292), against per-pass-32 at 590 ms and 0.00625.
  - Projected plate (textured): buckets16 at K=64 has GPU 460 ms and rmse 0.0019, against per-pass-32 at 597 ms and 0.00133. It is 23% faster and slightly worse; middle and ends lose texture smear (rmse 0.005-0.011).
  - Deforming mesh: 15-16 of 40 tiles overflow at L=8 and fall back, so there is no win until overflow is fixed.
  - Fewer jitters (J=4) cut build time (60 to 9 ms) but hurt textured accuracy on the plate (0.0024 vs 0.0013).
  Decision with the user.
- 2026-12-06 (P6.T4 first run, RTX 3060, 1080p, `.local/vast/runs/cloud-gpu-20261206T113624Z`): only partly valid. At 1080p the analytic path used one tile for the whole frame, so L=4 overflowed and fell back entirely. Every L=4 row, including all variants B-E, is therefore just per-pass. Where analytic did run (L=8, no fallback on quads, card and plate), frame GPU time was ~260 ms, the same as per-pass at 32 samples: shading dominates and raster is only ~27 ms of it. Accuracy matched on quads and card, but was worse on the projected plate (rmse 0.0034 vs 0.0013 at N=32; 0.0066 vs 0.0008 at N=64). The deforming mesh fell back even at L=8. Two variants ran on the spinning card: C (ends) shaded 11 samples, 101 ms GPU and 2.2x the error; E (coarse) shaded 16, 129 ms and 2x the error. Analytic `raster_ms` read 0, because build and resolve are not attributed. Next: bench fixes (tile cap, variants at L=8, analytic timing stages, the plate-accuracy diagnosis), then a rerun before the user decision.
- 2026-12-06 (after P3.T3 and P4.T1, RTX 4060 Ti, `.local/vast/runs/cloud-gpu-20261206T091234Z`): Raster frame fit 0.060 s fixed + 2.82 ms per pass (r2 0.993), so 32 samples take 0.152 s. Renderer, frames 2+: 5.6 ms fixed + 2.81 ms per pass (r2 1.000). Per-pass unstaged is ~0.001 ms, so P4.T1's ≤0.1 ms is met. Warm uploads take 0.86 ms and shade_tables 0.01 ms, so the Phase 715.3 fixed-cost gate (≤5 ms) is within about 0.6 ms. Per pass: 1.67 submits, `raster` 0.74 ms CPU, `gpu_submit_wait` 1.18 ms. P4.T2 targets the submits.
- 2026-12-06 (after Write pass 2, RTX 3060, `.local/vast/runs/cloud-gpu-20261206T070747Z`): Raster Write frames 2+ at 16/36/64 passes: wall 121/170/257 ms (from 299/352/450 on the first profile); at 32 samples, fitted, 0.165 s (from 0.43). Write per frame is ~36 ms: `write_encode` 15-19, `write_to_half` 7-9, `write_convert` 5-7, `write_render` own ~0.7. That meets the Write ≤60 ms gate and the "32 samples ≤0.22 s" gate. What's left of the frame is mostly the GPU passes (`hydra_converged_wait` 56/113/198 ms), so Phase 715.4 (per-pass) and the analytic spike (715.6) are the remaining levers. P3.T1 done.
- 2026-12-06 (after P3.T1, RTX 3060, `.local/vast/runs/cloud-gpu-20261206T043541Z`): Raster Write frames 2+ at 16/36/64 passes: wall 221/269/354 ms (was 299/352/450 on the first 3060 run); at 32 samples, fitted, 0.36 s (was 0.43). Write spans: `write_encode` 35-40 ms (was 54-65), `write_copy_output` 12-21 (was 33), `write_to_half` ~5, `write_convert` 5-6, plus `write_render` own time of 12-19 ms that no child span covers yet. The Write totals about 75-90 ms, so the ≤60 ms gate is not met. Next: explain `write_render`'s own time, and look at whether the copy can be skipped entirely by writing straight from the source image.
- 2026-12-06 (attribution run, natron-executor-1; this VM was an RTX 4060 Ti, not a 3060): spans cover 98.6-99.5% of every frame and per-pass unstaged is ~0 (P2.T1 verify met). Raster Write frames 2+, 1080p, at 16/36/64 passes: wall 185/249/331 ms; GPU passes `hydra_converged_wait` 54/113/189 ms (~2.2 ms/pass); `write_encode` 54/61/65 ms; `write_copy_output` 33 ms; everything else ~20 ms (settings_summary ~2 ms, scene evaluation ~2-3 ms). Sequence renders already overlap Write(n) with render(n+1) by 55-110 ms. Consequences: P3.T1 (Write cost) is confirmed and is the largest per-frame item (~90 ms). P3.T2 (settings reuse) is worth ~2 ms, so it drops to low priority. P3.T4 (overlap) is already happening and is cancelled. Run: `.local/vast/runs/cloud-gpu-20261206T010335Z`.
- 2026-12-05 (user): also explore cheaper analytic variants. Added P6.T5 (B-E, shading decoupled from visibility), scored in the same bench and VM run.
- 2026-12-05 (user): "10% of frame time" understates the raster cost. In absolute terms it is ~27-56 ms in production at 32-64 samples, ~60-90 ms on the bench scenes, and it becomes the dominant cost once the overhead is cleared. User asked to spike the analytic time-coverage method too (Phase 715.6, scoped by a consultant), alongside the per-frame and per-pass work.
- 2026-12-05 (production profile, natron-executor-1): RTX 3060, 1080p Write via utility_raster_bench.sh (`.local/vast/runs/cloud-gpu-20261205T233558Z`). Raster frames 2+: 0.30/0.35/0.45 s at 16/36/64 passes, fit 0.43 s at 32. The renderer fixed cost is about 80 ms (shade_tables ~40-50 ms rebuilt every frame, uploads ~14 ms, unstaged ~16 ms). Per pass is about 2.3 ms (submits 1.65 ms CPU, raster 0.84, gpu_submit_wait 1.29). About 190 ms per frame is outside the renderer and unattributed. The bench's host-film write_tile/idle-gap numbers do not apply in production: the film is on the device and passes pipeline. The bench's viewer section crashed (percentile on an empty list).
- 2026-12-05 (user): drop stochastic. Keep improving performance in M715, targeting per-pass and per-frame cost. Phases 2-5 are replaced accordingly (consultant draft, then this file).
- 2026-12-05 (P1.T4 numbers, natron-executor-1): RTX 3060, 1080p, 2 reps (`.local/vast/runs/cloud-gpu-20261205T212506Z`, parsed in `.local/vast/m715-results/parsed.txt`). At equal samples the stochastic prototype has error identical to per-pass but costs more: overlapping quads per-pass-32 0.66 s wall / 62 ms raster GPU, vs stochastic-4x-32 1.02 s / 212 ms and 8x-32 1.45 s / 295 ms. Spinning card and deforming mesh show the same pattern. The projected-plate scene falls back to per-pass because of the cutout rule (Project3D sets holes). Opus diagnosis: the raster is about 10% of per-pass wall time. CPU film writes (`write_tile`, ~10 ms/pass) are about 50%, and GPU submit waits are about 40% (174 ms compute shading plus ~100 ms idle gaps). The stochastic boxes overdraw by the swept-area ratio and `SV_Depth` disables early-Z, so hulls can't win back the overhead.
- 2026-12-05 (user): asked "if the raster is fast, where is the time going? Can we close that up?" Direction: profile the production render path (device film or host film) on the GPU VM, then re-plan Phases 2-5 around the overhead around the raster (device film accumulation, pass pipelining, shading cost, then sample counts by velocity) in place of the stochastic phases. The re-plan goes to the user before Phases 2-5 start.
