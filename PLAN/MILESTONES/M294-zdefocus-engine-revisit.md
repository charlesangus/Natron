# M294 - ZDefocus Engine Revisit

Revisit ZDefocus's layered gather using whatever M291 - Defocus Reference Harness shows beats it. The candidates are Niik-l's quality ideas (`niikl/RB-2.6:Engine/Dev/PostFX/DefocusCore.cpp`):
- splitting edge pixels into front and back samples ("Unmix", estimated from clean neighbours);
- forced slice boundaries at depth edges;
- a distance-transform fill behind the foreground, weighted by alpha;
- coverage renormalisation;
- per-sample row-span scatter in place of the gather;
- P/N-aided occlusion edges, if the harness shows they help.

Edge Split, Surface Edges and the `defocusError` plane join ZDefocus's `output` choice for whichever stages are adopted. The engine stays **fully GPU-resident** (user, 2026-11-01): slicing, fill and scatter (or gather) all run on the GPU, with no CPU round-trip.

Deps: M291 - Defocus Reference Harness (results), M292 - Traced Lens Bokeh, M293 - ZDefocus Debug Outputs, M473 - Lens Camera And Focus Controls, M474 - Traced Lens Creative Aberrations, M475 - Aperture Maps And Front Filter and M476 - Traced Anamorphic Bokeh (the revisited engine must keep every traced-lens feature, image stage and debug mode working).

Direction: M291 - Defocus Reference Harness settled the direction on 2026-11-22 (user): keep layers, port fill + edge split, prototype on the CPU and re-run the harness first; reframed eclipsedBokeh; acceptance better in four scenes, no worse on grazingFloor and sharpFgBlurBg.

Inputs found during M475 - Aperture Maps And Front Filter (natron-executor-6, 2026-12-04), to measure and decide while elaborating:
- **Kernel quantisation drops asymmetric tails.** `BokehKernel::quantised` (kTextureLevels = 32) rounds traced and textured kernel weights to multiples of peak/32 and drops tails below about peak/64 (for 3–17× fewer runs). On asymmetric kernels (Pupil Phase, coma, cat-eye) only part of the true centroid shift survives, against the rule that traced bokeh keeps its accurate character. Candidates: error-diffused quantisation, more levels for traced kernels, or a separate low-weight tail pass.
- **The gather does not conserve light for asymmetric kernels.** A lone highlight on black totals 1.973 without and 1.865 with a Pupil Phase ramp (−5.5%), with the centre-cell kernel weight exactly 1 in both; on a constant-alpha background the same phase reads +2.5%, and even the plain highlight loses ~1.3%. Decide whether the depth/coverage-normalised gather should conserve energy (scatter-equivalent normalisation).

Acceptance sketch:
- The harness's edge-band RMSE and halo/hole energy improve on today's ZDefocus for every fixture scene, at the chosen quality settings.
- Eclipsed bokeh: in M291's eclipsedBokeh scene, background discs are cut along the defocused foreground's edge as in the truth, not blended through it (user, 2026-11-16, Higx Optics parity).
- An Auto layer count (`layers` 0) picks enough slices that bokeh-size steps are invisible on a depth ramp, so ramps and hard cut-outs need no manual tuning.
- Every existing ZDefocus control, M133's aberrations, M292's traced lenses and stages, M473–M476's camera, creative, aperture, front-filter and anamorphic features, and M293's debug modes keep working. Any golden changes are explained.
- The GPU path is resident end to end and passes parity against the CPU path. Performance is measured on modest and many-core hosts and stays within budget at 4K with a 256 px maximum blur.
- The harness numbers become a ctest regression bound.

## Scope

**Out:**
- Deep input: M295 - Native DeepDefocus.
- A separate LensDefocus node: not wanted (user, 2026-11-01).
- Tilt focus, World Point, camera focus link, extra depth conventions and CleanBg: not requested (user, 2026-11-01); revisit only if the harness shows CleanBg is needed for fill quality.


## Phase 294.1: Baseline and diagnosis

- [x] M294.P1.T1 — Refresh the harness baseline and let it score ZDefocus variants
  - files: `Tests/Native/DefocusReference/ZDefocusCandidate.{h,cpp}`, `Tests/Native/DefocusHarness_Test.cpp`, `Tests/Native/DefocusReference/{Scenes,DefocusMetric}.{h,cpp}`, `docs/defocus/harness-results.md`
  - approach: `ZDefocusCandidate::render` takes a list of knob overrides (script name → value), so later tasks add configurations without touching the harness. Add an `eclipsedDisc` metric: halo and edge RMSE inside a mask of the pinhole-visible discs within one foreground blur radius of the foreground edge (mask from the analytic scene). Re-run the full mode on the reframed eclipsedBokeh and refresh the report's baseline rows.
  - verify: `ctest -R DefocusHarness` passes; the full run rewrites `results.csv`; no eclipsedBokeh row says "re-run pending".
  - size: M
- [x] M294.P1.T2 — Find why ZDefocus's edge error grows with layer count
  - files: `Engine/Nodes/Filter/ZDefocus.cpp` (a test-only internal switch, not a knob), `docs/defocus/harness-results.md`
  - approach: test three suspects through the harness: (a) adjacent slices of one surface occluding each other under the tent split and over-composite (`weightRow`, `compositeWorker`); (b) aliased intermediate-depth pixels isolated in their own slice at higher counts; (c) slices spread over the camera's full CoC range instead of the image's populated range (`ZDefocus::slices`). Prototype one variant per suspect (hard assignment, additive compositing of adjacent slices, populated-range spacing) and score each at 8, 16 and 32 layers.
  - verify: the report gains a section naming the cause with numbers, and one variant under which grazingFloor and aliasedEdge edge RMSE do not rise from 8 to 16 to 32 layers.
  - size: L
- [-] ~~M294.P1.T3 — Find where the gather loses light~~ (cancelled: user leaves light behaviour as is)
  - files: `Tests/Native/NativeZDefocus_Test.cpp`, `docs/defocus/harness-results.md`
  - approach: render a lone highlight on black and on constant alpha with a plain, Pupil Phase ramp, coma and cat-eye traced kernel, and total the image after each stage: kernel sum, cell gather, centroid split and bilinear blend, band crop to the halo, finish divide. Reproduce M475's −1.3% / −5.5% / +2.5% and attribute each to a stage.
  - verify: the per-stage losses in the report add up to the measured totals within 0.1%; the test records today's totals as expected values.
  - size: M

## Phase 294.2: CPU prototype (user, 2026-11-22: prototype on the CPU and re-run the harness before GPU work)

- [x] M294.P2.T1 — Edge split on the CPU path
  - files: `Engine/Nodes/Filter/ZDefocus.{h,cpp}`, `Engine/Nodes/Filter/ZDefocusEdgeSplit.{h,cpp}` (new), `Tests/Native/NativeZDefocus_Test.cpp`
  - approach: an `edgeSplit` choice (Off / Snap / Unmix), label "Edge Split". A per-pixel pass finds depth-edge pixels and estimates front/back colour and front coverage from clean neighbours (as Niik-l's Unmix). `ZDefocusState` grows a second sample per pixel (slice, weight, colour); `weightRow` and the prefix rows read it. While on, the GPU recorder returns eStatusFailed until P5.T1.
  - verify: a unit test on a synthetic aliased two-depth edge recovers front coverage within 0.02; harness aliasedEdge edge RMSE ≤ 0.027 (baseline 0.03526) with no regression on grazingFloor or sharpFgBlurBg.
  - size: L
- [x] M294.P2.T2 — Fill behind nearer slices on the CPU path
  - files: `Engine/Nodes/Filter/ZDefocus.{h,cpp}`, `Engine/Nodes/Filter/ZDefocusFill.{h,cpp}` (new), `Tests/Native/NativeZDefocus_Test.cpp`
  - approach: a `fillBehind` bool, label "Fill Behind". Per slice, fill holes only within the band where nearer slices' blur can reveal them, with an alpha-weighted distance-transform extension of the slice's own colour, using the same jump-flood algorithm P5.T2 will run on the GPU.
  - verify: harness blurFgSharpBg edge RMSE ≤ 0.035 (baseline 0.060859) and hole energy below 0.011349, with no regression on grazingFloor or sharpFgBlurBg; a unit test checks fill is a no-op with nothing nearer.
  - size: L
- [x] M294.P2.T3 — Apply the layer-count fix from P1.T2
  - files: `Engine/Nodes/Filter/ZDefocus.cpp`
  - approach: make grouped occlusion with a fixed 3 px gap (scaled by render scale) the engine's only behaviour: slices whose signed centre radii differ from the group's farthest slice by less than 3 px add colour and coverage into a group accumulator, and groups over-composite. Remove the diagnosis env switches (`hard`, `additive`, `populated`, the group-gap overrides) from the engine; keep the harness's grouped comparison only as recorded numbers.
  - verify: harness edge RMSE does not rise from 8 to 16 to 32 layers in any scene; `NativeZDefocus` changes are explained.
  - size: L
- [x] M294.P2.T4 — Re-run the harness and check it with the user
  - files: `docs/defocus/harness-results.md`, at most 10 crops under `docs/defocus/harness/` (half-float, ≤256 px)
  - approach: score the prototype (Off / Snap / Unmix × fill on/off) against the baseline, state the acceptance check per scene, and recommend defaults for Edge Split and Fill Behind.
  - verify: edge RMSE better on blurFgSharpBg, aliasedEdge, highlightsBehindEdge and eclipsedBokeh, and no worse on grazingFloor and sharpFgBlurBg; the `eclipsedDisc` halo falls; report and crops sent to the user and their go-ahead for GPU work recorded in ## Decisions.
  - size: M
- 2026-12-25 — **VM run 3 and traced 4K plan:** thin 4K branch beats main (GPU 4.2 vs 7.1 s, CPU 7.2 vs 11.9 s). Traced 4K still no frame in 900 s; table bake is ~1 s, so the time is after it. Consultant: CPU traced gather scales with runs per kernel (Accurate gives 3-10x the 32-level count) and the GPU path builds every kernel (~5.4M at 4K, run table likely over the scratch range, so probably falls back to CPU after a full build). Exact fixes first: per-frame stats (env-gated), GPU fail-fast before the build, cheaper tracedQuantised with the same choice; then VM run 4. Output-changing options (looser Accurate rounding above a radius, faster cell growth at High) and a GPU occupancy route go to the user with measured numbers. Abort-test failure: the composite's minimum 8-row band held a whole traced gather; bands now also split by columns.
- 2026-12-25 — **Big traced kernels use an FFT gather (user):** VM run 4 measured the CPU traced gather as the whole cost (up to 48k runs per kernel; a 4K Max Size 256 frame ~18-26 min on 19 cores). The user chose an FFT (tile) convolution per lens cell with the dense traced kernel, above a size threshold, on CPU and GPU: exact (~1e-6), no Accurate rounding needed, goldens and CPU/GPU tolerances re-recorded. Rejected: Fast rounding above a radius (breaks accurate character), leaving it.
- 2026-12-25 — **GPU generates traced kernels (user):** rather than the CPU fallback, the GPU builds each used slice's dense kernels from the baked lens table on the GPU itself (skipping unused slices there, no readback, no scheduler change) and feeds the FFT gather. This reverses the 2026-12-24 preference for coarser cells over GPU kernel building. Rejected: CPU fallback only, host depth through the GPU scheduler.
- 2026-12-25 — **Composite batching:** the column split made a cold 4K frame record ~21k tiny command buffers per slice (each a fence round trip), timing out the FourK test. Bands now floor at 32768 threads, slice taps are charged from mean runs, and a recording is capped at ~2048 command buffers. Every charge is at most 8x the batch, so the abort tests' bound becomes `largestBatchWork < 9 * kBatchWork`, still ~800x below a whole near-slice gather; `abortToEndMs < 2000` is unchanged.
- 2026-12-25 — **FFT applies above a cost threshold (user):** small traced kernels keep the Accurate run gather; the FFT path takes over where it is faster. The rounding seam at the switch radius stays within Accurate's 1-2% shape bounds. Goldens: parity tests and one traced golden force the FFT path so it is covered even when the small golden scenes never cross the threshold.
- 2026-12-25 — **Defocus node FFT is a follow-up (user):** Defocus shares the traced gather; its FFT path is filed to the inbox, not done in M294.
- 2026-12-25 — **GPU FFT fallbacks:** a frame whose FFT slices need host-only kernels (aperture layers, more than 16 blades) renders on the CPU (stats reason fft-host-kernel) rather than sending that slice through the GPU run table, whose Kernel Precision rounding would differ from the CPU's exact FFT. A conservative host-side bound on mesh samples past 1<<24 also falls back (fft-mesh-budget), as does FFT scratch over the device limit.

## Phase 294.3: Auto layers

- [x] M294.P3.T1 — Auto layer count (`layers` 0) with empty-slice skipping
  - files: `Engine/Nodes/Filter/ZDefocus.{h,cpp}` (layers knob, `slices()`), `Tests/Native/NativeZDefocus_Test.cpp`
  - approach: at 0, derive the slice count from a new `autoLayerStep` choice, label "Auto Layer Step": Hybrid (default; 1 px radius steps up to ~16 px, ~5% relative above), Absolute (≤1 px between slices), Relative (~5% radius ratio per slice), over the CoC range, from parameters alone so the GPU needs no readback. Skip slices with no members in the render window via a per-slice occupancy mask written by the CoC pass. Knob minimum 0, default 0 (no backward compatibility).
  - verify: on a depth ramp of highlights, Auto matches a 128-layer render within 1% L1 per row with no step in an R-channel derivative plot; every harness scene at Auto is within 2% of the best fixed count.
  - size: L

## Phase 294.4: Kernel fidelity and light conservation (CPU)

- [-] ~~M294.P4.T1 — Light-conserving gather for spatially varying kernels~~ (cancelled: user leaves light behaviour as is)
  - files: `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Nodes/Filter/BokehKernel.{h,cpp}`
  - approach: fix the stage(s) P1.T3 blames; the expected fix is scatter-equivalent normalisation (gather a constant 1 with the transposed cell kernels and divide the source by it before the slice's gather), only for traced, aperture and aberration kernels.
  - verify: P1.T3's lone-highlight totals within ±0.2% for plain, Pupil Phase, coma and cat-eye kernels, and on constant alpha.
  - size: L
- [x] M294.P4.T2 — Keep asymmetric tails through quantisation
  - files: `Engine/Nodes/Filter/BokehKernel.{h,cpp}` (`quantised`, kTextureLevels), `Tests/Native/BokehKernel_Test.cpp`
  - approach: measure a residual tail pass (weights below peak/64 quantised against the tail's own peak into extra runs) against more levels for traced kernels, and ship the cheaper one that meets the bound; error diffusion is the fallback.
  - verify: the quantised centroid keeps ≥95% of the exact kernel's centroid shift and its second moment is within 2% for Pupil Phase, coma and cat-eye fixtures; the run-count increase is recorded.
  - size: M

## Phase 294.5: GPU residency

- [x] M294.P5.T1 — Edge split on the GPU
  - files: `Engine/Gpu/Kernels/zdefocus.slang`, `Engine/Nodes/Filter/ZDefocus.cpp` (`recordPassesGpu`), `Tests/Native/NativeZDefocusGpu_Test.cpp`
  - approach: one classification compute pass writing the second sample, mirroring `ZDefocusEdgeSplit`.
  - verify: GPU/CPU parity on aliasedEdge and blurFgSharpBg at the existing ZDefocus GPU tolerance, with no CPU fallback logged.
  - size: L
- [x] M294.P5.T2 — Fill on the GPU by jump flooding
  - files: as P5.T1
  - approach: log2(size) jump-flood passes per slice with holes, limited to the holes' bounding box, then the alpha-weighted local gather; no readback.
  - verify: parity with P2.T2 on blurFgSharpBg and eclipsedBokeh.
  - size: L
- [x] M294.P5.T3 — Layer fix and occupancy skip on the GPU
  - files: as P5.T1
  - approach: mirror P2.T3 and P3.T1's occupancy mask (empty slices exit early).
  - verify: parity on every harness scene and on the traced Pupil Phase fixture.
  - size: L
- [x] M294.P5.T4 — VRAM budget instead of fixed GPU size limits; cancel between slices (608dc731c2 code; 4K wide22 GPU-vs-CPU run still to do)
  - files: `Engine/Nodes/Filter/ZDefocus.cpp` (`kGpuMaxHalo`, `kGpuMaxLensBytes`, `fitsGpu`), `Engine/Gpu/Kernels/zdefocus.slang`
  - approach: find what bounds the 256 px halo (block prefix, run tables) and raise it or tile the gather so the only limit is a VRAM budget; check abort between slice dispatches.
  - verify: a 4K wide22 traced render at Max Size 256 runs fully on the GPU and matches the CPU; an abort mid-render returns before the next slice.
  - size: L

## Phase 294.6: Debug outputs and docs

- [x] M294.P6.T1 — Edge Split output and `defocusError` plane (fa80ac496a; GUI 50/50 in gate22 and gate24; screenshots approved 2026-12-24)
  - files: `Engine/Nodes/Filter/ZDefocus.{h,cpp}` (output choice), `Engine/Gpu/Kernels/zdefocus.slang`, `Tests/gui/m293_zdefocus_debug_outputs.py`, `Tests/Native/NativeZDefocus{,Gpu}_Test.cpp`
  - approach: Edge Split shows front coverage; `defocusError` holds R = filled fraction, G = clamped by Max Size; both ignore Mask and Mix like M293's outputs. Surface Edges is dropped (it only shows P/N decisions, which are not ported).
  - verify: CPU/GPU parity tests; a remote `--gui` run of the script; screenshots approved by the user.
  - size: M
- [x] M294.P6.T2 — Update the node docs (fa80ac496a; re-checked 2026-12-24 against the coarser-cell and VRAM-budget code, no changes needed; reviewer check in the PR review)
  - files: `Engine/Nodes/Filter/docs/ZDefocus.md`, knob tooltips
  - approach: document Edge Split, Fill Behind, Auto layers and the new outputs; labels match script names; no other applications named.
  - verify: a reviewer checks the docs against the knobs.
  - size: M

## Phase 294.7: Regression bound and performance

- [x] M294.P7.T1 — Harness numbers as a ctest bound (608dc731c2; DefocusHarnessBoundTest at 32 samples, gate22 run 51500576661 green)
  - files: `Tests/Native/DefocusHarness_Test.cpp`
  - approach: a CI mode at 256×144 with 64 samples asserts per-scene edge RMSE ≤ recorded × 1.05 for the shipped defaults, and strictly below the P1.T1 baseline in the four scenes; debug-CI runtime under 120 s.
  - verify: `ctest -R DefocusHarness` passes in PR CI's debug leg.
  - size: M
- [x] M294.P7.T2 — Re-record goldens with explanations (gate22 --record-goldens at 0bfdd27a61 moved no ZDefocus golden; earlier re-records 50e5da97d2, 03e571d284)
  - files: `Tests/fixtures/native-golden/ZDefocus/*`
  - approach: re-record only changed goldens and explain in the PR why each moved (fill, split, layer fix, normalisation, tails).
  - verify: `NativeZDefocus`, `NativeZDefocusGpu`, `BokehKernel`, `LensTable*` pass.
  - size: M
- [x] M294.P7.T3 — Benchmark before and after
  - files: `tools/bench/zdefocus_focus_rack.py` (a 4K, 256 px, zero-alpha-background preset)
  - approach: main and the branch in one sitting on the N100 and the GPU host, CPU and GPU, within the 30 min bench budget; look into M475's 8× slowdown on a zero-alpha background.
  - verify: numbers recorded in ## Decisions; no timing gate.
  - size: M

## Phase 294.8: FFT gather for big traced kernels

Above a size threshold, traced slices gather by FFT. Each lens cell × colour group is convolved with its exact dense kernel (user, 2026-12-25), on the CPU first, then on the GPU with kernels built there from the baked lens table. Everything else stays as it is.

- [x] M294.P8.T1 — Vendor pocketfft (8dd155da4d, 8c7417206f)
  - files: `libs/pocketfft/{pocketfft_hdronly.hpp,LICENSE,VERSION}`, `Engine/CMakeLists.txt`, `tools/license/components/README.md`, `tools/license/components/LICENSE-pocketfft.txt`
  - approach: header-only C++ pocketfft (BSD-3) from mreineck/pocketfft `cpp` branch at a pinned commit; VERSION like `libs/xxhash/VERSION`; README entry with licence, path, commit.
  - verify: syntax-check on a TU that includes it; licence entry present.
  - size: M
- [x] M294.P8.T2 — Exact dense traced kernels in the cache (8dd155da4d, 8c7417206f)
  - files: `Engine/Nodes/Filter/LensAberration.{h,cpp}`, `Engine/Nodes/Filter/TracedLens.{h,cpp}`, `Tests/Native/BokehKernel_Test.cpp`
  - approach: `BokehRunCache::tracedDense()` returns `fromTracedExact` weights with halo and cell centre; same key as `tracedRuns` minus Kernel Precision; build-once, cancellable, failed builds not kept.
  - verify: dense equals `fromTracedExact`; concurrent requests build once; a cancelled wait returns.
  - size: M
- [x] M294.P8.T3 — CPU cell convolution primitive (8dd155da4d, 8c7417206f)
  - files: new `Engine/Nodes/Filter/BokehFft.{h,cpp}`, new `Tests/Native/BokehFft_Test.cpp`, CMake lists
  - approach: convolve a padded block (per EdgeMode) with one dense kernel by real pocketfft; output covers the cell's blend region widened by the kernel's move bounds; one kernel spectrum serves all planes; per-thread reused scratch.
  - verify: matches `bokehGatherRow` over exact runs to 1e-6 relative for every EdgeMode, odd/asymmetric/off-centre kernels, frame-edge blocks; orientation pinned.
  - size: L
- [x] M294.P8.T4 — CPU FFT gather path in ZDefocus (24e239bf1e; gate27 pending)
  - files: `Engine/Nodes/Filter/ZDefocus.{h,cpp}`, `Engine/Nodes/Filter/LensAberration.{h,cpp}`, `Engine/Nodes/Filter/docs/ZDefocus.md`
  - approach: per slice take the FFT path above a kernel-extent / runs×pixels threshold (test hook forces it); no run table there; per needed cell and group run T3 then blend exactly as `lensBlendGatherRow` (same weights and whole-pixel moves); band by band; cancel per cell; stats gain fft fields; docs note Kernel Precision applies below the threshold.
  - verify: with FFT forced every NativeZDefocus traced test passes; a new test matches the run gather over exact runs to 1e-6.
  - size: L
- [x] M294.P8.T5 — CPU abort, memory and goldens checkpoint (24e239bf1e; gate27 pending)
  - files: `Tests/Native/NativeZDefocus_Test.cpp`, `Tests/fixtures/native-golden/ZDefocus/ZDefocus_traced_*`
  - approach: CPU 4K Wide22 Max Size 256 abort test on the FFT path (`abortToEndMs < 2000`); peak FFT scratch ≤ threads × one block set; re-record moved goldens with reasons.
  - verify: remote gate green with `--record-goldens`.
  - size: M
- [x] M294.P8.T6 — Slang FFT kernels (3e949f1953; gate27 pending)
  - files: new `Engine/Gpu/Kernels/zdefocus_fft.{slang,cmake}`, new `Tests/Native/ZDefocusFftGpu_Test.cpp`
  - approach: Stockham radix-4/2 in groupshared memory, one entry per size via `-DFFT_N` (compile-time loop bounds), row/column passes, two real planes per complex, pointwise multiply; twiddles from `sincos`; no early returns in helpers, no push-constant loop bounds (lavapipe pitfalls).
  - verify: forward/inverse and convolution match pocketfft to 1e-5 on lavapipe (PR CI) and the GPU host.
  - size: L
- [x] M294.P8.T7 — Lens table lookup on the GPU (ae65257680; gate27 pending)
  - files: `Engine/Nodes/Filter/LensTable.{h,cpp}`, new `Engine/Gpu/Kernels/zdefocus_traced.{slang,cmake}`, GPU test
  - approach: upload the baked LensTable once per table hash; port `lookup`/`lookupAtAngle` with lobes, stopScale and coverage.
  - verify: GPU lookups equal the CPU's to 1e-6 for dgauss50, petzval colour and a pupil-phase table.
  - size: L
- [x] M294.P8.T8 — Dense traced kernels built on the GPU (6560d4d5d1, d753b20a06; aperture layers stay host-built)
  - files: `Engine/Gpu/Kernels/zdefocus_traced.slang`, `Engine/Nodes/Filter/BokehKernel.{h,cpp}` (shared constants only), GPU test
  - approach: port `buildTraced` (analytic and mesh splat paths, rim, rings, texture, character, normalise) writing dense kernels to scratch; a GPU needed-cells pass over the `zdefocus_needed` marks masks unused cells; no readback.
  - verify: per-kernel match with `fromTracedExact` to 1e-5; unmarked cells untouched.
  - size: L
- [x] M294.P8.T9 — GPU FFT gather wired into recordPassesGpu (1206603933, d39bfc2ac4; unbuilt)
  - files: `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Gpu/Kernels/zdefocus.slang`, `Tests/Native/NativeZDefocusGpu_Test.cpp`
  - approach: threshold slices skip the run table and estimate; per cell batch build kernels, FFT, multiply, inverse, blend with the same moves; scratch within `maxScratchBytes()`; batches charged N²logN under the command-buffer cap; stats gain fft fields.
  - verify: traced CPU/GPU parity tests pass (tolerance re-recorded with a reason if needed); abort tests keep `largestBatchWork < 9 * kBatchWork` and `abortToEndMs < 2000`.
  - size: L
- [x] M294.P8.T10 — Re-record and bench (superseded by P9.T6)
  - files: `Tests/fixtures/native-golden/ZDefocus/*`, `tools/bench/zdefocus_focus_rack.py`
  - approach: re-record moved goldens and tolerances; VM run 5: 4K traced GPU and CPU, branch vs main in one sitting.
  - verify: remote gate green; VM numbers and fft stats in ## Decisions; no timing gate.
  - size: M

## Phase 294.9: GPU run rounding

Traced run-gather slices build their run tables on the GPU, only for cells the needed-cell mask marks: GPU dense kernels per row-build (as P8.T8), a rounding pass per kernel (one 256-thread workgroup per slot) mirroring `tracedQuantised()`, then a runs-blend into the slice sums. The host builds only one probe kernel per slice and colour group, so the GPU's FFT-or-runs choice is `tracedGathersByFft()` exactly as on the CPU.

- [x] M294.P9.T1 — Fast rounding, run emit and cell centre on the GPU
  - files: `Engine/Gpu/Kernels/zdefocus_traced.slang` (or new `zdefocus_round.{slang,cmake}`), `Engine/Nodes/Filter/TracedGpu.{h,cpp}`, new `Tests/Native/TracedRoundGpu_Test.cpp`, CMake lists
  - approach: one workgroup per slot; mirror `quantised(kTextureLevels)` and `normaliseWeights`; emit 4-word runs (`appendLensRunTable` layout) via a groupshared row prefix scan; header with `lensCellCentre` of the rounded runs. Run area 4 × taps words per slot. Exact passthrough for `exactTracedRuns()`. Double-precision variant when `shaderFloat64`, single-precision variant otherwise (user 2026-12-27). Constant loop bounds; no early returns in helpers; no push-constant loops with variable-index fills. Test entry uploads CPU `fromTracedExact` kernels.
  - verify: on lavapipe the double variant's runs are bit-identical to `quantised(32).runs()` for dgauss50, coma, cat-eye and Pupil Phase kernels; centres match to 1 ulp; unmarked slots untouched; the single variant meets Accurate's bounds.
  - size: L
- [x] M294.P9.T2 — Accurate (octave-ladder) search on the GPU
  - files: as T1, plus `Engine/Nodes/Filter/BokehKernel.{h,cpp}` (shared kTraced* constants; test-only accessor for the chosen steps/ladder)
  - approach: port `tracedQuantised` (stats pass; 3 steps × 7 ladders as (steps, ladder, sum) with weights recomputed; integer run counts; fixed-tree reductions; the CPU's look-ahead as a uniform state machine; unrounded when nothing qualifies). Double and single variants as T1.
  - verify: double variant picks the same candidate and bit-identical runs as `tracedQuantised().runs()` on T1's fixtures plus a near-symmetric and an all-rejected kernel (any allowed difference stated with its reason); single variant meets Accurate's centroid, spread and harmonic bounds.
  - size: L
- [x] M294.P9.T3 — GPU chooses FFT or runs per slice exactly as the CPU does
  - files: `Engine/Nodes/Filter/ZDefocus.cpp`, `Tests/Native/NativeZDefocusGpu_Test.cpp`
  - approach: remove `capChoice`/`kGpuTracedFftMinCap`; every blurred pair uses `tracedGathersByFft` with a host-built probe at cell (0,0); per-slice choice stat.
  - verify: on Pupil Phase, dgauss50 and Wide22 the GPU's per-slice choices equal the CPU's; traced parity tests pass; `TracedMidSizeSliceByAutoBuildsNoHostRuns` rewritten for the new rule.
  - size: M
- [x] M294.P9.T4 — Run-gather slices use GPU-built run tables
  - files: `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Gpu/Kernels/zdefocus.slang` (new `zdefocus_runs_blend`), `Tests/Native/NativeZDefocusGpu_Test.cpp`, `Engine/Nodes/Filter/docs/ZDefocus.md` if wording changes
  - approach: per run slice: dense per row-build under the needed-cell mask (reuse `GpuFftBuild`'s edge-row rule unchanged), round (T1/T2), blend with `fft_blend`'s moves and band weights reading runs. Remove host runs, estimate, tally and the run-table-over fallback for non-host-built shapes (aperture layers stay host-built). Scratch dense + 4×taps per slot within `maxScratchBytes()`; charge rounding at taps × `kTracedQuantiseCostPerTap` and the blend at area × min(taps, 4 × probe runs), split into row bands under `batchWork()` (measure the 4× cap). Stats gpuRoundedKernels, probeKernels.
  - verify: traced CPU/GPU parity tests in Auto pass (re-recorded tolerance with reason); host kernels ≤ slices × groups; TileSkip bit-identical tests pass; `largestBatchWork < 9 * kBatchWork`; `abortToEndMs < 2000`; obsolete TracedRunTable* budget tests deleted or retargeted to aperture layers.
  - size: L
- [x] M294.P9.T5 — Single-precision rounding route tested on lavapipe
  - files: `Engine/Nodes/Filter/ZDefocus.cpp`, `Tests/Native/NativeZDefocusGpu_Test.cpp`
  - approach: test hook forcing the no-float64 variant on lavapipe; stats name the variant.
  - verify: with the hook on, traced parity tests pass at the traced tolerance and stats show the single variant.
  - size: M
- [x] M294.P9.T6 — 4K check, goldens and bench (supersedes P8.T10)
  - files: `Tests/fixtures/native-golden/ZDefocus/*`, `tools/bench/zdefocus_focus_rack.py`
  - approach: remote gate with `--record-goldens` (reason per moved golden); VM run: 4K dgauss50 and Wide22 at Max Size 256, GPU and CPU, branch vs main in one sitting.
  - verify: gate green; the 4K GPU frame shows no CPU fallback and no host run prep; numbers in ## Decisions; no timing gate.
  - size: M

## Phase 294.10: GPU traced execution cost

VM run 10: GPU traced frames spend ~28-31 s of a 35 s 2K frame executing on the GPU (FFT blocks ~8 s, ~20 s fixed in traced builds and run rounding/gather).

- [x] M294.P10.T1 — GPU timestamp phases in ZDefocus stats
  - size: M
  - files: Engine/Nodes/Filter/ZDefocus.cpp, tools/bench/zdefocus_focus_rack.py
  - approach: GpuTimer/writeTimestamp around FFT, traced build (mesh/splat), run rounding, runs_blend, gather; report per-phase GPU ms in the stats line.
  - verify: remote gate; VM run reports gpu phase ms.
- [x] M294.P10.T2 — Exact FFT work cuts
  - size: L
  - files: Engine/Nodes/Filter/ZDefocus.cpp, Engine/Gpu/Kernels/zdefocus_fft.slang
  - approach: kernel spectrum once per cell piece reused across its blocks; twiddle table from the same twiddle() formula; coalesced column passes via groupshared tiles; add radix-3/5 sizes to kSizes (ulp-level change only).
  - verify: remote gate; GPU/CPU parity tolerances unchanged.
- [x] M294.P10.T3 — Dispatch traced builds over wanted kernels only
  - size: M
  - files: Engine/Nodes/Filter/ZDefocus.cpp, Engine/Nodes/Filter/Kernels/zdefocus_traced.slang
  - approach: compacted wanted-kernel list for mesh sums and splat; splat threads walk only their tile's samples where possible. Output identical.
  - verify: remote gate; bit-identical traced GPU tests.

**Verification gate:** build and ctest green, including the DefocusHarness bound, DefocusReference, NativeZDefocus{,Gpu}, BokehKernel and LensTable*; the full harness report shows better edge RMSE in blurFgSharpBg, aliasedEdge, highlightsBehindEdge and eclipsedBokeh and no worse in grazingFloor and sharpFgBlurBg, and the user has it; a remote `--gui` gate runs `m293_zdefocus_debug_outputs.py` with screenshots approved; bench numbers recorded; every traced-lens, aperture, front-filter, anamorphic and debug-output test green on CPU and GPU. Phase 294.8: BokehFft and ZDefocusFftGpu green; a 4K traced frame finishes on GPU and CPU on the VM; abort bounds hold on both paths. Phase 294.9: TracedRoundGpu green; GPU per-slice gather choices equal the CPU's; a 4K traced GPU frame on the VM runs with no CPU run prep; abort bounds hold.

## Decisions

- 2026-11-01 — **GPU residency (user, /cat-plan):** asked whether the GPU should do only the scatter, as Niik-l's does, the user chose fully GPU-resident.
- 2026-12-08 — Elaborated (PM, opus consultant). Code lives on feature/f13-zdefocus-rework. Open for the user before the named tasks: the Auto step rule (P3.T1), the performance budget (P7.T3) and whether light normalisation's cost is acceptable (P4.T1). P2.T3 is re-briefed from P1.T2's finding. M478 may touch BokehKernel/LensTable (P4.T2 rebase risk).
- 2026-12-08 — **User answers:** Auto layer spacing is user-controllable via an Auto Layer Step choice (Hybrid default, Absolute, Relative), not a fixed rule. The gather's light behaviour stays as is, so P1.T3 and P4.T1 are cancelled and P5.T3 drops normalisation. Performance is record-only, with no timing gate.
- 2026-12-08 — P1 diagnosis switches: env `NATRON_ZDEFOCUS_ENGINE_VARIANT` = `additive` for suspect (a), `hard` for (b), `populated` for (c); they can be combined. Numbers come from ctest `DefocusHarnessDiagnosisTest.LayerVariants` (stdout block).
- 2026-12-08 — **P1.T2 diagnosis (gate2 run 48009500216, 256×144):** the edge error grows because a continuous surface occludes itself. The tent split spreads it over neighbouring slices, and back-to-front over-compositing lets nearer slices hide farther slices of the same surface. Layer count acts only through slice spacing: populated at N layers equals shipping at 2N. Hard assignment is refuted (worse at every count). `additive` fixes the nearest boundary up to 16 layers, but breaks at 32 and weakens real occlusion (blurFgSharpBg). No variant passes the verify. Next: prototype **grouped occlusion** (slices add within a group whose blur radii differ by less than a gap G; groups over-composite), with G tried as a fraction of the radius and as a fixed pixel gap, run at 512×288 over 8/16/32/64 layers on grazingFloor, aliasedEdge, blurFgSharpBg and eclipsedBokeh, before briefing P2.T3. eclipsed_disc_halo reads 0 everywhere and needs fixing.
- 2026-12-08 — Grouped variant: a group starts at its farthest used slice and takes nearer slices whose signed radius differs from it by less than G, so opposite sides of focus never merge. G_px candidates are 3 and 6 (aliasedEdge's real occluder gap is about 8.2 px). eclipsed_disc_halo now measures positive error where the truth is dark: the old alpha-weighted form was always 0 over the opaque backdrop. The diagnosis suites run in PR CI for now and move behind an env opt-in before merge (P7.T1 replaces them with a CI bound).
- 2026-12-08 — **P1 done; P2.T3 adopts grouped occlusion with G = 3 px (PM, from gate3 run 48026342617 at 512×288).** Edge RMSE across 8/16/32/64 layers: aliasedEdge 0.0390/0.0386/0.0387/0.0385 (shipping 0.0363/0.0425/0.0441/0.0450), grazingFloor 0.0288/0.0282/0.0282/0.0279 (shipping 0.0253/0.0352/0.0315/0.0278), blurFgSharpBg unchanged at 0.0611 (occlusion kept), eclipsedBokeh 0.1284/0.1283/0.1282 at 16+ (shipping 0.1364/0.1390/0.1299). The 6 px gap breaks blurFgSharpBg (0.0675). Relative 0.25 still rises on aliasedEdge. Grouped is slightly behind shipping at 8 layers on aliasedEdge and grazingFloor, but flat and better at every denser count, which is the regime Auto layers uses.
- 2026-12-08 — P2.T3 done: grouped occlusion (3 px) is the CPU engine (bb3d359b38); ZDefocus Result renders on the CPU until P5.T3 groups on the GPU. The front-filter parallax test had put its point at a different depth from the plane and measured compositing, so it now puts the point at the plane's depth (1dc735fd05). 59 ZDefocus goldens re-recorded. Gate5 run 48056341668 green (1347/1347).
- 2026-12-08 — P2.T1/T2 first scores (gate8 run 48102431895, 256×144, 32 spp, edge RMSE at 16 layers; base / Unmix / Fill / Unmix+Fill): grazingFloor 0.0407/0.0381/0.0489/0.0454; aliasedEdge 0.0379/0.0354/0.0351/0.0295; blurFgSharpBg 0.0637/0.0575/0.0405/0.0346; eclipsedBokeh 0.1202/0.1202/0.0992/0.1843; sharpFgBlurBg 0.0631/0.0479/0.0675/0.0478. Unmix helps or is neutral everywhere. Fill regresses grazingFloor (hole 0.0120→0.0240) and sharpFgBlurBg, and Unmix+Fill breaks eclipsedBokeh. Fill is being fixed before P2.T4 goes to the user. Snap is near-identical to Off.
- 2026-12-08 — Fill fixed (532b9048bc): it fills only across real depth steps, the reach comes from the occluder's own blur, and split pixels never seed. Gate9 run 48122462482 (256×144, 32 spp, 16 layers), Unmix + Fill against the base engine: aliasedEdge 0.0288/0.0379, blurFgSharpBg 0.0326/0.0637, eclipsedBokeh 0.0979/0.1202 (eclipsed disc halo 0.50/0.68), sharpFgBlurBg 0.0479/0.0631, grazingFloor 0.0411/0.0407 (+1
- 2026-12-08 — **P2.T4 checkpoint (user):** defaults are Edge Split = Unmix and Fill Behind = on; the 1% grazingFloor difference is accepted; go ahead with P3–P5 (Auto layers, kernel tails, GPU port). The table was put to the user in chat, without crops: the full harness mode can't run remotely.
- 2026-12-08 — **Kernel Precision (user):** the traced-kernel quality trade-off is a node setting. `kernelPrecision` is Accurate (default, octave-step rounding that keeps faint tails, up to ~10× runs on Pupil Phase) or Fast (32-level rounding).
- 2026-12-08 — P3.T1 and P4.T2 done (code e74ca5a3d7 + f97d3f9d94, goldens 03e571d284; gate14 run 48211813209 1350/1350). Auto: Hybrid gives whole-pixel slices up to 16 px, then 5% steps (59 per side at radius 128). Auto edge RMSE is within 2% of 64 layers (on grazingFloor, fewer layers score better). Traced kernels use octave-step rounding that keeps centroid, spread and angular harmonics m=2..6 (Accurate); runs are x9.85 the 32-level count for Pupil Phase, x3.7 coma, x3.0 cat-eye. The Kernel Precision knob (user) adds a Fast option with 32-level rounding. The ramp slope test filters a ±1% 2-px ripple from fractional slice radii (1-2-1) before comparing.
- 2026-12-09 — P5.T1–T3 done (485a395b1a + a249e77081; gate16 run 48242658858 1350/1350 on lavapipe). The Result output now runs resident on the GPU: edge split, jump-flood fill, grouped occlusion, occupancy skip. Parity needed exact slice placement against the CPU's double centres (one flipped used-slice regroups the whole image) and a double-precision CoC load kernel where shaderFloat64 exists (ties in edge split). On devices without float64 the float kernel can differ from the CPU in rare one-ulp ties.
- 2026-12-24 — Resumed (user). F13 synced with main (db27363a9f) and merged into the lane (0bfdd27a61). Gate22 run 51500576661 green 1735/1735 (USDRenderMoonRayTest retry-only), m293_zdefocus_debug_outputs 50/50, no ZDefocus golden moved. Code for P5.T4, P6.T1/T2 and P7.T1 was already on the branch (608dc731c2, fa80ac496a); P7.T1 runs at 32 samples, not 64. Left: P6.T1 screenshot OK, P5.T4 4K GPU check, P7.T3 bench, PR review.
- 2026-12-24 — **4K traced-lens cost: coarser lens cells for big blur (user).** A cloud RTX 3060 run found a 4K wide22 frame at Max Size 256 never finishes: both paths build one traced kernel per 32 px lens cell x slice x colour group (hundreds of thousands, up to ~257 px), single-threaded and not cancellable on the GPU path. Fixed now: the build is cancellable and leases CPU threads (20cdc2d73b). User chose (over rotating kernels for symmetric lenses, building kernels on the GPU, or per-slice pipelining) to grow the lens-cell size with kernel radius; shape still comes from the true defocus at each cell. Goldens move.
- 2026-12-24 — **Lens cell rule (PM, within the user's choice):** cell side = base cell x the power of two nearest radius / base cell, never below the base cell (`kLensCellRadiusFraction` = 1), shared by CPU and GPU (f263ddb811). Half the radius cut the Draft build cost only ~1.7x; a full radius gives ~4x at Draft and ~13x at High. Coarse centres sit on base centres; the existing four-cell blend handles seams. Defocus still uses base cells.
- 2026-12-24 (PM): gate24 (run 51589341208, f263ddb811..05eabce799) green: ctest 1736/1736, GUI 50/50. Coarser traced cells moved no ZDefocus golden (golden scenes stay under the base cell radius); all recorded goldens were unrelated and discarded. VM rerun requires >=12 CPU cores and adds branch traced GPU/CPU runs.
- 2026-12-24 (user): Edge Split and Defocus Error screenshots approved. The GUI script's Defocus Error caption wrongly puts the Max Size (green) area on the near ground; in the frame it is the red sphere. Caption corrected with the next commit.
- 2026-12-24 — **GPU slice-occupancy readback (user):** the GPU path reads back a small per-slice tile mask after the depth pass and builds kernels and gathers only where a slice has pixels within its kernel reach. One small GPU→CPU sync per frame is accepted; output stays identical. CPU path gets the same occupancy skip. Also output-neutral: bench disables the disk cache (VM run 2 CPU figures for frames 1-5 were cache hits), run-table quadratic reserve removed, run table uploaded through the staging path, CPU Fill Behind bounded to the holes' box.
- 2026-12-24 — **GPU occupancy route revised (user):** a mid-recording readback is impossible (GpuRegionTask records all members before submit; GpuRecordContext cannot pause). Instead: when depth is in host memory at record time, a CPU pre-pass computes the slice mask, so only needed kernels are built and the GPU gathers only needed tiles; when depth is GPU-resident, a GPU pass skips empty gather tiles but all kernels are built. Exact output; no scheduler change.
- 2026-12-24 (PM): CPU pre-pass not implemented. The GPU recorder only gets device views (PassGpuIO), so host depth is not reachable without threading host images through GpuRegionTask::setInputs, and occupancy depends on each slice's layer after edge split, fill and boost, not on depth alone. The GPU tile skip (c43ea24d8c) applies to every graph; all kernels are still built on the GPU path. Revisit after VM run 3 measures the effect of the linear run table and staged upload.
- 2026-12-26 — **VM run 6** (RTX 3060, 38 cores, gate 51972197416 at c3fc8cc311), 4K zero-alpha focus rack, median render: thin lens main GPU 7.28 s / branch GPU 4.34 s; main CPU 10.80 s / branch CPU 7.19 s. Traced (dgauss50, Max Size 256): GPU fell back every frame (run-table-over, estimate 3.12 GB vs 3.22 GB limit, ~100 s CPU prep); CPU frame 1 37 s wall (11 FFT slices), frame 2 381 s wall (0 FFT slices, 1.34M kernels, 385M runs). 4K GPU gtests: Wide22AtMaxSize256 and Abort pass; Wide22ByFft fell back (fft-cap).
- 2026-12-26 — **GPU traced gathers by FFT (user):** to avoid ~100 s of CPU run rounding for unused slices (the GPU route can't see slice occupancy), every traced slice on the GPU above a few pixels uses the GPU FFT (GPU-built kernels, empty cells free, exact); small kernels keep the run gather. The CPU path keeps the cost-threshold choice, so GPU and CPU can differ on mid-size kernels within Accurate's rounding bounds.
- 2026-12-27 — **GPU run rounding (user):** measured GPU FFT for all traced slices costs ~8× (cap 32) to ~92× (cap 256) the run gather's math, since each 32 px cell gets its own exact transform. The user chose to port the run-table rounding to the GPU: run tables built on the GPU only for used cells, no CPU prep, no 42 GB table, and the GPU picks the same gather per slice as the CPU (FFT above the cost threshold, runs below). Supersedes the 2026-12-26 all-FFT route once it lands; until then big traced GPU frames use the batched FFT (100bdac453).
- 2026-12-27 — **GPU run rounding details (user):** rounding proven bit-identical to the CPU given the same kernel, full renders held to the traced tolerance (GPU dense kernels are within ~1e-5, not bit-exact); GPUs without shaderFloat64 round in single precision (may pick a different step than the CPU for some cells, within Accurate's bounds); the host builds one probe kernel per slice and colour group for the FFT-or-runs choice.
- 2026-12-27 — **Inbox info (M1147):** traced frames on an RTX 5070 at 320×180 High ran 20.8 s (Orion 50mm) and 74.9 s (Master Anamorphic 50mm) with the GPU on against 0.47/0.74 s off, card idle and 11 CPU cores busy — host kernel/run prep on the GPU route. Phase 294.9 removes that prep (host builds only probes); the P9.T6 VM run should re-check a small traced frame GPU vs CPU so M1147 - Traced ZDefocus Slower On GPU can be confirmed fixed or narrowed.
- 2026-12-28 — **VM run 8** (RTX 3060 12 GB, 11 cores, gate43 17f29bf43b): thin lens 4K median GPU main 7.22 s → branch 4.01 s, CPU 23.27 → 10.76 s. Traced still failing: FourKWide22AtMaxSize256 GPU dispatch > 60 s watchdog; 2K (rack, Max Size 96) traced GPU produced no frame in 900 s; 2K traced CPU ~85 s/frame (build 492 s CPU-time vs gather 261 s, ~405k kernels, 113M runs); 4K traced GPU fell back on fft-scratch, 4K CPU 43 s then 332 s. Diagnosis in progress.
- 2026-12-28 — **Traced cell size follows the traced kernel (user):** lens-cell side grows with max(thin-lens radius, traced cap), extending the 2026-12-24 coarser-cells rule to the real kernel extent; kernel shape stays exact, sampling across the frame gets sparser on slices with big aberrations; traced goldens re-record. Kernel reuse across slices by quantising focus distance is not done (would change character). VM8 diagnosis (consultant): GPU route host-bound — ~18 s per region of serial per-cell host queries before recording, fft-scratch fails late at 4K because region work buffers fill the 3 GiB budget, batches planned before the work floor is set; fixes: early scratch check, band 4K GPU regions to fit the budget, cache/move per-cell queries, set the work floor before batch planning, reason on every fallback.
- 2026-12-28 — **Scheduler hook for oversize regions (user):** scope widened from 2026-12-24 for one contained change: a GPU node can report "region too big" and the GPU scheduler retries it as narrower strips through its existing out-of-memory retry path, so 4K traced ZDefocus regions whose FFT buffers exceed the 3 GiB budget stay on the GPU. Output unchanged.
- 2026-12-28 — **VM run 9 (RTX 3060, 19 cores, gate46 ed87dac994; results .local/vast/runs/cloud-gpu-20261228T175653Z):** 4K GPU tests pass (MaxSize256 16.4 s, ByFft 13.8 s, abort 2.7 s). Thin 4K median: GPU main 7.08 s → branch 4.19 s; CPU main 11.71 s → branch 6.62 s. Traced now renders frames: 2K CPU 22–28 s/frame (was ~85 s; FFT ~170 s of ~225 s CPU build time), 2K GPU 43–84 s/frame, 4K CPU 77–217 s/frame, 4K GPU ~265 s/frame. GPU traced is slower than CPU: GPU fft_cells 0.3–1.9M per frame vs CPU 16k–60k (empty cells not skipped on the GPU FFT path), and every frame hits strip retries (fft-buffers-oom, work-scratch-oom, meta-scratch-oom). Bench timeouts (124) are the 900 s cap over several frames, not hangs.
- 2026-12-29 — **GPU traced occupancy via the continuation probe (user):** no scheduler change. ZDefocus adds Source to renderContinuationReadsInput() for the traced lens only; the CPU probe computes slice/cell occupancy from depth (after edge split/fill/boost as the CPU does) and passes it via RenderContinuation::state → PassGpuIO::continuationState, so the GPU records only occupied cells. Accepted cost: Source does not fuse into ZDefocus's GPU region, and a GPU-rendered Source is downloaded. Measure on the next VM run. (2026-12-28 scratch-aware strip planning: 7c4eaca0cf.)
- 2026-12-30 — VM run 10 (gate50 52656289205 on 77cd758c34, RTX 3060, results .local/vast/runs/cloud-gpu-20261230T031340Z; traced benches hit the 900 s cap): thin 4K GPU med 4.1 s (main 7.1), CPU 6.9 s (main 10.4). Traced 2K: CPU med 27.5 s, GPU 35.7 s; traced 4K: CPU 96.6 s, GPU 122.7 s. Source probe works: GPU fft_cells 8.8k-47k (2K) / 7k-19k (4K), below the CPU's 21k-129k / 16k-45k; record_ms dropped from ~72 s to 2-6 s. Scratch estimate covers actual (2K est 1.24-1.54 GB vs 0.57-1.24 GB used; 4K est 2.9-5.0 GB vs 2.6-3.2 GB), one 4K frame fell back on work-estimate. GPU traced is still slower than CPU: time is now in GPU execution, not recording.
- 2026-12-30 — **VM run 11 (Phase 294.10, prep from run 52687028159, RTX 3060):** median s/frame — thin 4K GPU 1.8 (main 3.5), CPU 6.3 (main 9.7); traced 2K rack GPU 13.9 vs CPU 21.1; traced 4K GPU 60.8 vs CPU 97.1. GPU traced now beats CPU. GPU execution per window 0.4–3.7 s (FFT blocks dominate); 3 of 18 4K windows fell back on work-estimate, rest none. Results .local/vast/runs/cloud-gpu-20261230T084506Z.
- 2026-12-30 — Closed out: P9.T1–T3 b3e980b571, P9.T4–T5 35c8dfc539/91f2959b7a, verified by gate51 (52687028159, 1812/1812, no ZDefocus golden moves); P5.T4 VRAM budget and P7.T3/P9.T6 bench covered by VM runs 8–11 (numbers above).
- 2026-12-30 — Review round 1 closed (7 fixed, gate54 green on ef959c138a). F13 - ZDefocus Rework moved CI inputs under the PR, so F13 was merged into the milestone branch (ffe352f392) rather than rebased, since per-commit replay conflicted in Tests/SuiteProperties.cmake while the whole-tree merge was clean; gate55 re-runs on it.
- 2026-12-31 — PR CI fixes fd77a562d7: traced determinant uses a Dekker-split compensated product instead of `fma` (kernel rule), aperture transmission cached per layer/parallax/blades/size (the debug KernelBuildTest "hang" was the clean frame rasterising it twice per traced kernel), NativeZDefocusGpuTest timeout 900 s. gate56 green (52923326930, 1936/1936), PR CI green (52932014372). Squash-merged into feature/f13-zdefocus-rework as 90f2a5bf39.
