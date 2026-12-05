# M715 - Utility Raster Motion Blur

Utility raster mode's motion blur renders one full pass per time sample, so cost is linear in samples: fine at 1 sample, slow at the 32 fast-moving objects need. The blur must be done in the shader so overlapping edges are correct, not as a post effect.

- **Lead option (user, 2026-11-30): stochastic rasterization.** Draw each moving triangle once as its swept hull over the shutter. Give each pixel sub-sample its own time, using sample-rate shading at 8x or 16x MSAA, so 32 samples take 2-4 passes over moving prims only. The fragment shader tests coverage and computes depth and attributes at that sample's time, so the depth test resolves overlaps per sample. Static prims draw once as usual. Add per-object sample counts by screen-space velocity. References: Akenine-Moller et al. 2007, "Stochastic Rasterization using Time-Continuous Triangles"; McGuire et al. 2010, "Real-Time Stochastic Rasterization on Conventional GPU Architectures".
- **Worth exploring (user): analytic time coverage.** Compute the exact time interval each triangle covers each pixel, keep the intervals in per-pixel lists in the style of order-independent transparency, and resolve visibility by depth over time. Possibly exact and noise-free, but per-pixel memory is unbounded and the resolve is complex. Reference: Gribel et al. 2011, "Analytical Motion Blur Rasterization with Compression".

Phase 715.1 is that measurement: a stochastic prototype scored against a 1024-pass reference, with the decision going to the user before Phases 2-5 start. Utility Raster runs on Vulkan through `Engine/Gpu` with Slang kernels (not OpenGL); every raster pipeline is single-sample today (`GpuRaster.cpp` `rasterizationSamples = 1`). Each per-pass sample costs about 5.6 ms at 1080p and Raster-32 is bound by CPU recording (M514 Decisions), so the expected saving is in per-pass recording, submits and raster setup: shaded samples do not go down.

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

- [ ] M715.P1.T3 — Quality and cost measurement test and bench
  - files: `Tests/Scene/NatronUtilityRaster_Test.cpp` (a `[ BENCH ]` part), `tools/bench/utility_raster_bench.py`
  - approach: 4 scenes (overlapping fast quads, spinning card, deforming mesh, static plus moving projected plate); reference = 1024 per-pass passes; RMSE, mean error and error in the overlap region for per-pass-32 and stochastic 4x/8x/16x at N = 32 and 64; passes, submits, raster timestamps and profile stages.
  - verify: runs on lavapipe and prints every record.
  - size: M

- [ ] M715.P1.T4 — Cloud GPU run and user decision
  - files: this file's Decisions
  - approach: cloud-gpu skill on an RTX 3060-class VM at 1080p, before and after in one sitting, two reps; put the numbers and the lead / analytic / keep-per-pass trade-offs to the user.
  - verify: the numbers and the user's decision are recorded.
  - size: M

**Verification gate:** P1 GPU tests green in PR CI; VM numbers recorded; user decision recorded. Phases 715.2-715.5 apply only if the user picks the lead option.

## Phase 715.2: Swept hulls

- [ ] M715.P2.T1 — Production hull generation
  - files: `RasterStochastic.slang`, `GpuTracer.cpp`
  - approach: a convex hull (up to 6 vertices) per triangle per segment; bound the slerp path conservatively; detect near-plane crossings; handle camera motion.
  - verify: a GPU test where every covered sample of the per-pass render at the same time falls inside the hull.
  - size: L

- [ ] M715.P2.T2 — Multi-segment, moving-camera and near-plane fallback tests
  - files: `Tests/Scene/NatronUtilityRaster_Test.cpp`
  - approach: one test per edge case above.
  - verify: they pass on lavapipe.
  - size: M

**Verification gate:** Raster tests green in PR CI; a hull-overdraw counter in the profile.

## Phase 715.3: Time per sample, shaded per sample

- [ ] M715.P3.T1 — Sample time and jitter scheme with film weights
  - files: `Wavefront.{h,cpp}`, the FilmPick/FilmScatter kernels
  - approach: per-pixel permuted strata across passes; filter weights for fixed sample positions keep every sample weighing the same.
  - verify: a unit test of the strata and weights.
  - size: M

- [ ] M715.P3.T2 — Per-sample `RasterHits` with the camera at the sample's time
  - files: `RasterHits.slang`, `WavefrontGpu.cpp`
  - approach: batch sizing holds S times the rays.
  - verify: the stripe and overlap tests match per-pass within bounds.
  - size: L

- [ ] M715.P3.T3 — Cutouts in the stochastic pass
  - files: `RasterCutout.slang` logic, `RasterStochastic.slang`
  - approach: reuse the cutout test per sample.
  - verify: the holes test passes in stochastic mode.
  - size: M

- [ ] M715.P3.T4 — AOV parity in stochastic mode
  - files: `Tests/Scene/NatronUtilityRaster_Test.cpp`
  - approach: depth, ids, Cryptomatte and motion-vector AOVs compared with per-pass.
  - verify: the parity tests pass.
  - size: M

**Verification gate:** NatronUtilityRaster and the AOV tests green in PR CI with stochastic as the default path.

## Phase 715.4: Static prims and sample counts by velocity

- [ ] M715.P4.T1 — Static prims (camera static) drawn with plain MSAA, no hull or sample shading
  - files: `GpuTracer.cpp`, `RasterStochastic.slang`
  - approach: split static and moving draws.
  - verify: ids match per-pass.
  - size: M

- [ ] M715.P4.T2 — Per-pixel sample target from screen velocity
  - files: `Wavefront.cpp`, `WavefrontGpu.cpp`, film kernels
  - approach: the target comes from the largest screen velocity covering the pixel; converged pixels stop shading; the film normalises by samples taken.
  - verify: a static plus moving test shows fewer shaded samples and equal error.
  - size: L

**Verification gate:** PR CI green; the profile shows samples shaded per frame.

## Phase 715.5: Fallback, cancel, ship

- [ ] M715.P5.T1 — Per-frame choice between stochastic and per-pass (capability, near plane), with the reason in the profile and warning; the env switch becomes the agreed control.
  - size: M
- [ ] M715.P5.T2 — Cancel: a third cost mode in learned pass sizing (`WavefrontGpu.cpp` ~1716-1744) and a stop test with a time bound.
  - size: M
- [ ] M715.P5.T3 — Overlap scene references: ≤256 px half-float compressed crops recorded in the published image, plus a final VM bench.
  - size: M
- [ ] M715.P5.T4 — Docs and a UAT AppImage with its steps .md.
  - size: M

**Verification gate:** release gate with `--gui` green; VM bench shows 32-sample-quality error at fewer passes and lower GPU time; UAT accepted.

## Open questions (for the user, at P1.T4 at the latest)

- Spike also an MSAA-free variant (one fragment per pixel loops over N samples and resolves with 64-bit atomic-min into a sample buffer; no multisample images, 32 samples in one pass, needs int64 atomics)?
- A frame-level fallback to per-pass when any moving prim can't use the stochastic path: acceptable, or must one frame mix both?
- Automatic, or a visible Raster Motion Blur knob?

## Decisions
- 2026-12-05 (production profile, natron-executor-1): RTX 3060, 1080p Write via utility_raster_bench.sh (`.local/vast/runs/cloud-gpu-20261205T233558Z`). Raster frames 2+: 0.30/0.35/0.45 s at 16/36/64 passes, fit 0.43 s at 32. The renderer fixed cost is about 80 ms (shade_tables ~40-50 ms rebuilt every frame, uploads ~14 ms, unstaged ~16 ms). Per pass is about 2.3 ms (submits 1.65 ms CPU, raster 0.84, gpu_submit_wait 1.29). About 190 ms per frame is outside the renderer and unattributed. The bench's host-film write_tile/idle-gap numbers do not apply in production: the film is on the device and passes pipeline. The bench's viewer section crashed (percentile on an empty list).
- 2026-12-05 (user): drop stochastic. Keep improving performance in M715, targeting per-pass and per-frame cost. Phases 2-5 are replaced accordingly (consultant draft, then this file).
- 2026-12-05 (P1.T4 numbers, natron-executor-1): RTX 3060, 1080p, 2 reps (`.local/vast/runs/cloud-gpu-20261205T212506Z`, parsed in `.local/vast/m715-results/parsed.txt`). At equal samples the stochastic prototype has error identical to per-pass but costs more: overlapping quads per-pass-32 0.66 s wall / 62 ms raster GPU, vs stochastic-4x-32 1.02 s / 212 ms and 8x-32 1.45 s / 295 ms. Spinning card and deforming mesh show the same pattern. The projected-plate scene falls back to per-pass because of the cutout rule (Project3D sets holes). Opus diagnosis: the raster is about 10% of per-pass wall time. CPU film writes (`write_tile`, ~10 ms/pass) are about 50%, and GPU submit waits are about 40% (174 ms compute shading plus ~100 ms idle gaps). The stochastic boxes overdraw by the swept-area ratio and `SV_Depth` disables early-Z, so hulls can't win back the overhead.
- 2026-12-05 (user): asked "if the raster is fast, where is the time going? Can we close that up?" Direction: profile the production render path (device film or host film) on the GPU VM, then re-plan Phases 2-5 around the overhead around the raster (device film accumulation, pass pipelining, shading cost, then sample counts by velocity) in place of the stochastic phases. The re-plan goes to the user before Phases 2-5 start.
