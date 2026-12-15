# M467 - LensFlare GPU Ghosts

Run LensFlare's ghost path on the GPU: the spectral ghost tracer, preprocessing, triangle weighting and compaction as Slang compute kernels, and the ghost rasterisation through M472 - GPU Raster Pipelines' hardware raster with additive RGBA32F blending — matching M466 - LensFlare Ghost Tracing's CPU path within tolerance. Ported from realflare's `raytracing.comp`, `preprocess.comp`, `flare_prim.comp`, `flare_commands.comp` and `flare.{vert,frag}`, with the per-ghost dispatch loop replaced by dispatches indexed by ghost.

## Scope

**In:**
- Slang kernels for the trace (every surface type of M462 - Shared Optics Library, coatings, per wavelength), preprocessing statistics, triangle weights with atomic index compaction, and indirect draw commands.
- Vertex and fragment stages for the ghost raster, with neighbour-averaged vertex intensity, sub-wavelength blending, the ghost-image lookup and spectral colour; 2x supersampling; wireframe.
- The ghost aperture image on the GPU (M465 - Aperture Model's kernel and M464 - FFT Library's GPU FFT).
- GPU placement for LensFlare, with the CPU path used when `rasterFloatBlend` is false or the GPU fails.

**Out:**
- The starburst on the GPU: M468 - LensFlare Starburst.
- A compute rasteriser: rejected (user, 2026-11-16).

**Edge cases:**
- Device without RGBA32F blend: CPU path, logged once.
- Preprocess statistics need a small readback per light (per-ghost means, CV² and bounds); the traced rays for the final pass stay on the GPU.
- Aspheres: the GPU uses all 8 coefficients like the CPU unless the parity test shows 4 suffice (M462 assumption).

## Phase 467.1: GPU trace

- [x] M467.P1.T1 — Slang ghost tracer and preprocessing
  - files: `Engine/Gpu/Kernels/lensflare_trace.slang` (new), `Engine/Gpu/Kernels/lensflare_trace.cmake` (new), `Engine/Gpu/GpuLensFlare.{h,cpp}` (new), `Engine/Nodes/Generator/LensFlareGhosts.{h,cpp}`, `Tests/Native/NativeLensFlareGpu_Test.cpp` (new)
  - approach: Port `raytracing.comp` with M462's surface layout in a storage buffer (std430), the Ray record (position, direction, rrel, reflectance, stop position) and coatings. One dispatch per pass with the ghost index from the thread id, Y = wavelength. The preprocess pass (16 divisions, 1 wavelength) writes per-triangle area and intensity; a reduction writes per-ghost mean, CV² and bounds, read back once per light for M466's cull and division mapping.
  - verify: parity: traced sensor positions match M462's CPU tracer within 1e-4 mm for every built-in and two database aspheric lenses; preprocessing selects the same ghosts and divisions as the CPU; RADV at the phase build.
  - size: L

- [x] M467.P1.T2 — Triangle weights, compaction and draw commands
  - files: `Engine/Gpu/Kernels/lensflare_prim.slang` (new), `Engine/Gpu/Kernels/lensflare_prim.cmake` (new), `Engine/Gpu/GpuLensFlare.{h,cpp}`, `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: Port `flare_prim.comp` (area, intensity, sliver factor, housing cull) and compact surviving triangles with an atomic counter into an index buffer; port `flare_commands.comp` to write one indexed indirect command per ghost with instances = wavelength sub-steps.
  - verify: parity: surviving triangle count and per-triangle intensities match M466's CPU weights within 1e-5 relative on the default lens.
  - size: M

## Phase 467.2: GPU raster

- [x] M467.P2.T1 — Ghost raster through the graphics pipeline
  - files: `Engine/Gpu/Kernels/lensflare_raster.slang` (new), `Engine/Gpu/Kernels/lensflare_raster.cmake` (new, `slang_add_raster`), `Engine/Gpu/GpuLensFlare.{h,cpp}`, `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: Vertex stage pulls traced vertices, averages neighbour intensities and blends sub-wavelengths as `flare.vert`; fragment stage as `flare.frag` with the ghost image sampled from a buffer image. One `drawIndexedIndirect` per light into an RGBA32F attachment with additive blend (M472); supersampling renders at double size and a compute pass downsamples. Wireframe draws each triangle edge as a thin quad.
  - verify: parity against M466's CPU raster: per-pixel difference ≤ 1e-3 of the peak and total energy within 0.5% for the default lens, an off-axis light, supersampling and an isolated ghost; RADV and llvmpipe.
  - size: L

- [x] M467.P2.T2 — GPU ghost aperture image
  - files: `Engine/Gpu/GpuLensFlare.{h,cpp}`, `Engine/Gpu/Kernels/lensflare_ghostimage.slang` (new, transfer function and normalisation), `Engine/Gpu/Kernels/lensflare_ghostimage.cmake` (new), `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: M465's aperture kernel → M464's GPU FFT → multiply by H → inverse → |·|² → normalise (max reduction) → vignette, all resident; cached on the GPU by the same key as the CPU.
  - verify: parity with M466.P2.T4 within 1e-4 of the peak at 1024².
  - size: M

## Phase 467.3: Placement

- [x] M467.P3.T1 — LensFlare opts into the custom GPU route, with prepare and fallback
  - files: `Engine/Nodes/Generator/LensFlare.{h,cpp}`, `Engine/Gpu/GpuLensFlare.{h,cpp}`, `Engine/Gpu/GpuBuffer.{h,cpp}` (`invalidate()`), `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: Override `opRendersCustomGpu()` to true; `LensFlareOp::gpu()` (now `none()`) returns `custom()`. `canRenderOpOnGpu` refuses when `rasterFloatBlend` is off (→ `NoGpuPath`), for the Diagram output, and when the Depth input is in use. `opGpuRecordsDraws` is true. `prepareOpGpu` runs the CPU preprocess (cull, divisions, grid fit), cached per light direction and lens key, so the GPU selects the same ghosts as the CPU fallback and needs no readback. Add `GpuBuffer::invalidate()` and call it in `lensFlarePreprocessStats` so the GPU preprocess is safe on non-coherent memory. `renderOpGpu` traces, weights, rasterises and adds the starburst over `args.outputRect`; under serial strips each strip re-records with its own viewport, so the device trace is cached per direction in `GpuLensFlareCache` rather than re-traced per strip. Any non-OK status falls back to the CPU. Written against M826 - Raster In The Region Recorder's API (`Tests/RasterRegionTestEffect.h` is the worked example).
  - verify: gtest on lavapipe: the region reports `graphicsQueue` and the node is placed on the GPU; forced strips (`setGpuStripOverridesForTests`) match the whole render; a second render runs no new preprocess; with `rasterFloatBlend` forced off placement is CPU with `NoGpuPath`. End-to-end parity: total energy within 0.5% and every pixel within 1e-3 of the peak on the default lens; energy only (within 0.5%) on a grazing lens such as Sonnar.
  - size: L

- [x] M467.P3.T3 — Chunked ghost draws and abort within 1 s
  - files: `Engine/Gpu/GpuRecord.{h,cpp}` (a keep-contents option on `beginRaster`, which always clears today), `Engine/Gpu/GpuLensFlare.{h,cpp}` (`recordLensFlareRaster` over a ghost range), `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: One raster pass per bounded ghost range and per light, keeping the attachment's contents, with `chargeWork` after each pass so the context splits into bounded command buffers. If a load-op change is not viable, use a scratch attachment per chunk plus a compute add.
  - verify: abort via `GpuRecordContext::setBatchFinishedHookForTests` after the first command buffer: the frame ends aborted within 1 s, fewer command buffers ran than were recorded, the device is not lost, and the next render matches. A ×10 repeat of NativeLensFlareGpu_Test has zero FAILED lines.
  - size: M

- [x] M467.P3.T4 — Ghost and Starburst Aperture inputs read on the GPU
  - files: `Engine/Nodes/Generator/LensFlare.{h,cpp}` (`getOpGpuInputRoI`/`getOpGpuInputScale`/`getOpGpuInputLayer`: the whole input RoD, channel 0, as the CPU path requests), `Engine/Gpu/GpuLensFlare.{h,cpp}` (pack an input view into the aperture image), `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: A GPU source on an aperture input runs in the same region ahead of LensFlare; the device ghost image and starburst texture are keyed like the CPU `imageKey`.
  - verify: a GPU CheckerBoard on each aperture input: no upload of the aperture input, and the result matches the CPU within the P2.T2/P3.T2 tolerances.
  - size: M

- [x] M467.P3.T5 — Every layer in one GPU task, plus the timing line
  - files: `Engine/Nodes/Generator/LensFlare.cpp`, `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: The engine makes one region member per plane of one task, and prepare and render run per member. Serve every plane from the per-direction and device caches so that only the ghost raster repeats per plane. Cover every Output choice except Diagram.
  - verify: a parity case per layer (flare, starburst, ghost, ghostAperture, starburstAperture) with all planes requested together; the node appears in one task in `RegionReport`. The test prints a 2K default GPU-vs-CPU time line for information only.
  - size: M

- [x] M467.P3.T2 — Starburst on the GPU
  - files: `Engine/Gpu/Kernels/lensflare_starburst.slang` (new), `Engine/Gpu/Kernels/lensflare_starburst.cmake` (new), `Engine/Gpu/GpuLensFlare.{h,cpp}`, `Tests/Native/NativeLensFlareGpu_Test.cpp`
  - approach: M465's GPU aperture → M464's GPU FFT → power spectrum and fftshift → mip chain, resident and cached; the sampler as one compute pass with the same PCG hash and maths, adding into the flare image from M467.P3.T1. Follow the existing `.cmake` registration pattern.
  - verify: parity with M468.P1.T2 within 1e-3 of the peak at 2K with 7 sample bits, on RADV and llvmpipe.
  - size: M

**Verification gate:** build and ctest green on the release preset and in PR CI's debug job (lavapipe). NativeLensFlareGpu_Test covers GPU placement, `NoGpuPath`, strips, per-layer parity, aperture inputs on the GPU and abort within 1 s, with a ×10 repeat at zero FAILED lines. GPU parity on a hardware driver as well as lavapipe: the gate build's NativeLensFlareGpu_Test run on a split-family NVIDIA cloud VM (device, driver and pass count recorded in Decisions); this first hardware run covers P1–P3. Existing GPU suites unchanged.

## Decisions

- 2026-11-16 — **Hardware raster via M472 - GPU Raster Pipelines (user, after a pros/cons comparison):** parity with the CPU within tolerance, not bit-exact.
- 2026-12-04 — **Starburst on the GPU joins this milestone (PM).** Moved from M468 - LensFlare Starburst (its P1.T3) because it adds into this milestone's flare image; M468 ships the CPU starburst first.

- 2026-12-05 — **Scope addition from M469 (PM):** the GPU path renders every layer M469 added (flare, starburst, ghost, ghostAperture, starburstAperture) and every Output choice except Diagram, with a parity test per layer.
- 2026-12-07 — **GPU trace parity is conditioned per ray (PM, from the gate1 diagnosis):** a double-precision host port of the GPU kernel matches the CPU within 3e-8 mm, so the trace has no port bug. Float32 cannot meet a flat 1e-4 mm, because grazing and near-total-internal-reflection rays amplify rounding (Sonnar 50 reached 1240 mm). Each ray's limit is max(1e-4 mm, 128·2^-24·(R0·S_pos + S_dir)) from its own central-difference sensitivity. Typical rays stay within microns.
- 2026-12-07 — **Shared clear-aperture tolerance (PM):** a ray up to 1e-5 of the element radius past a rim counts as inside, on both CPU and GPU (`kClearApertureTolerance`). Rim rays had been rounding to opposite sides, which flipped ghost bounds in preprocessing.
- 2026-12-07 — Phase 1 code 4a726c45f8 + ff0e51dc93; gate2 run 47748709716 green (ctest 1333/1333; worst trace error 0.226 of its per-ray limit; weights within 1e-5).
- 2026-12-07 — Phase 2 code 66a88c6cbb; gate3 run 47758086818 green (1333/1333): raster on-axis, off-axis, supersampled and isolated-ghost parity, wireframe energy, ghost image at 1024². Raster parity compares meshes built from the GPU trace on both sides, because float32 tracing moves grazing rays by more than a pixel.
- 2026-12-07 — **GPU placement goes through raster in the region recorder (user, option B over a node-recorded hook):** the engine region recorder gains raster capability, so LensFlare draws inside the region's own submission, ordered after upstream work. This also orders aperture-image inputs, so the "aperture input" question is moot. P3.T1 waits on that engine milestone (filed to the inbox). The per-light preprocess readback must be supported there (a mid-region submit and wait), or the culling must move fully onto the GPU.
- 2026-12-07 — **GPU starburst uses a split-float summed-area table (user):** float32 high + low parts, keeping the CPU's exact box integral; parity within 1e-3 of the peak. This replaces the spec's mip chain.
- 2026-12-07 — P3.T2 code 27123296a6; gate4 run 47821984199 green (1333/1333; starburst at 2K and with blur and rotation). Blocked: P3.T1 waits on the engine milestone "Raster In The Region Recorder" (inbox 2026-12-07T09:00). Branch milestone/m467-lensflare-gpu-ghosts is pushed with phases 1–2 and P3.T2.
- 2026-12-08 — From M813 (natron-executor-6): LensFlare is multi-planar on the CPU (one draw for all requested layers, opt-in `hostPlansMultiPlanarLayers`). When P3.T1 adds GPU placement, render all requested planes in one GPU task rather than one per plane.
- 2026-12-15 — P3.T1 re-planned after M826 - Raster In The Region Recorder landed (consultant): split into P3.T1 (opt-in, prepare, fallback), P3.T3 (chunked draws and abort; `beginRaster` always clears, so it needs a keep-contents option), P3.T4 (aperture inputs on the GPU) and P3.T5 (every layer in one task, timing log line). End-to-end parity cannot use P2.T1's tolerance, which compared meshes built from the GPU trace on both sides. GPU timings are a log line only, per the no-GPU-host-timing-gates rule. No hardware (RADV) run has happened yet for P1–P2.
- 2026-12-15 — **Depth input: refuse on the GPU (user):** a frame with LensFlare's Depth input connected renders on the CPU (`NoGpuPath`); a GPU visibility kernel is a follow-up milestone (inbox).
- 2026-12-15 — **End-to-end parity bar (user):** default lens — total energy within 0.5% and every pixel within 1e-3 of the peak; grazing lenses such as Sonnar — energy within 0.5% only.
- 2026-12-15 — **Multi-layer (user):** one GPU task; trace, preprocess and starburst served from per-direction caches, the ghost raster repeats per requested layer. No shared raster pass across region members.
- 2026-12-15 — **Hardware parity run (user):** a split-family NVIDIA cloud VM stands in for RADV, as in M826 - Raster In The Region Recorder's P4.T1.
- 2026-12-15 — P3 implementation choices (PM, from the implementers): prepare finishes the device trace with `submitAndWait` before the region records and leaves it in a device buffer shared across queue families, which the render reads directly (no host round trip, no mid-region sync). Ghosts draw 8 per raster pass (`kGhostsPerPass`; each pass loads and stores the whole attachment), the first clearing and later ones keeping contents through the new `GpuRecordContext::beginRasterKeep`. Each ghost is charged as covering the whole attachment, an upper bound, through the new `chargeWork(work, false)`, which splits command buffers but never trains the device-wide learned batch size (a consultant confirmed the shared learner would otherwise lengthen every other node's buffers). Images built from a connected aperture input are rebuilt per strip and never cached, because region work is not known finished when a later strip reads a cache. 3-channel layer planes are written without alpha.
- **Trace validity flips at a rounding boundary (PM, 2026-12-15).** The first NVIDIA run (RTX 3060) found one planar50 ray the CPU calls invalid (total internal reflection, k = -8.8e-7) and the GPU valid, through FMA contraction. `TracedPositionsMatchTheCpu` now accepts a validity mismatch only when the CPU's own double trace flips under a start move of the float32 rounding budget (128 × 2^-24); every other mismatch still fails. Across the 9 built-in lenses, 10 of ~394k rays sit that close to a boundary. No kernel change: the GPU's boundary test is the CPU's formula.
- **Ghost aperture parity on Comp (PM, 2026-12-15).** Holding the ghosts-only render to 1e-3 of its own dim peak failed on lavapipe (1.42e-3). Probes showed both paths build the same aperture image (rounding ≤ 7.8e-7 of its maximum); float32 stop coordinates (up to ~3e-5 off) sample the checkerboard image's steep fringes. `GhostApertureInputIsReadOnTheGpu` holds the Comp render to the user's bar (0.5% energy, 1e-3 of the peak per pixel) and keeps the ghosts-only render as a supplementary check at 2e-3 of the ghost-only peak.
- **Hardware parity run (PM, 2026-12-15).** Gate 6 build (effe0d3699) on a Vast RTX 3060 (driver 580.95.05, split queue families) with Vulkan validation and sync validation: NativeLensFlareGpu_Test (`LensFlareGpu` 11/11, `LensFlareGpuRegionTest` 12/12), `GpuRegionRasterTest` 11/11 and `Gpu.GpuRasterTest` 24/24, zero validation messages. Trace parity worst position ≤ 0.26 of its tolerance on every built-in lens, one accepted boundary flip (planar50). Raster parity worst pixel ≤ 1.1e-6 of the peak. The later Dekker-split triangle area (37032c1df4, for the kernel fma lint) ran only on lavapipe, in PR CI.
- **Review round 1 (Codex, PR #672).** Declined: gating `rasterFloatBlend` for outputs that draw nothing. Starburst, Ghost and the aperture outputs are compute-only, and an every-layer request containing a drawn layer already goes to the CPU; the no-blend test now proves both. Fixed: narrated kernel headers.
