# M842 - GPU Dab Rasteriser

First member of the GPU dab rendering work in F11 - Texture Painting (inbox 2026-12-07T01:30:00Z; user decision 2026-12-07, recorded in M819 - Texture Painting UAT Round 1's Decisions). 3D texture painting must be interactive on every machine from an N100 laptop to a workstation. The user's p95 targets, for a drag paced at 60 Hz on a 4K UDIM tile, are: pen-down → first dab drawn ≤ 33 ms, move → displayed frame ≤ 16 ms, pen-up → final frame drawn and paint idle ≤ 50 ms. The CPU texel path (`TexelSplat`) cannot reach them. The opus consultant put its ceiling at about 40-60 / 30-50 / 80-150 ms on an 11-core EPYC and about 3× that on an N100, because every displayed frame waits on CPU paint, patch and upload. M819's final GPU-VM bench (cloud-gpu-20261207T035506Z: RTX 3060, 9-core Xeon E5-2680 v2) measured p50/p95 pen-down → first frame 193/332 ms, move → frame 240/315 ms, pen-up → final frame 813/1321 ms and settle 1055/1539 ms. The earlier run cloud-gpu-20261207T004419Z (RTX 5060 Ti, EPYC 7K62) measured 146/272, 169/254 and 364/1137 ms. The user chose exact GPU paint, with no provisional screen-space overlay.

This milestone builds a texel-space GPU rasteriser in the GPU framework (`Engine/Gpu`, Slang kernels, M472 - GPU Raster Pipelines' raster contexts). Visibility comes from a depth map rendered from the paint camera, and the Solid brush is laid into a device page atlas that mirrors `TexelPages`. A parity test checks it against `TexelSplat`. The milestone then puts it behind `TexelSplat::LiveStroke` and `TexelSplat::paint`. In this milestone, touched pages are still read back into `TexelPages` after each `paint()`, so the existing patch and upload path keeps working. M843 - Paint Into Storm UDIM Texture and M844 - Async Paint Undo And Sync remove that readback. The F11 code named here lives on `ship/f11-texture-painting`, the branch PR #502 ships, not on main.

## Scope

**In:**
- Device kernels for the paint-camera depth map, a UV-space surface map of a tile region with the seam gutter, and an ordered per-dab Solid kernel, all laid into a device page atlas.
- A GPU backend inside `TexelSplat` used by `LiveStroke::paint()` and `paint()` for Solid strokes, with a counted CPU fallback.
- A CPU/GPU parity test, bench extensions and a before/after GPU-VM bench.

**Out:**
- Writing paint into Storm's texture and removing `patchFrozen`: M843 - Paint Into Storm UDIM Texture.
- Undo tiles, asynchronous page and EXR sync, and the final latency gate: M844 - Async Paint Undo And Sync.
- Eraser, Dodge, Burn, Reveal, Clone, Blur, Sharpen and Smear on the GPU: M845 - GPU Clone And Smear Brushes.
- A screen-space provisional overlay (user, 2026-12-07: exact GPU paint only).
- GeoAttribPaint's attribute painting, which does not go through `TexelSplat`.

**Edge cases:**
- No GPU, no `rasterVisibility` or `rasterFloatBlend`, device lost mid-stroke, or atlas allocation refused: the stroke is laid on the CPU from its start. The fallback is counted with its reason and never refused or capped.
- An unsupported brush (until M845): that stroke goes to the CPU. Each stroke uses one backend from start to finish, including its restarts and replays.
- Several UDIM tiles in one stroke, several target meshes, a mesh occluding itself, a dab across a UV seam, and texels within `kSeamGutter` of an island edge.
- Footprint Surface and View; Build Up on and off; channel masks; opacity below 1.
- A stroke carried across sub-strokes (Multi-Stroke) keeps its atlas pages, as `LiveStroke` keeps its state today.
- Cancel: `Context::cancelled` is polled between dab batches. A cancelled `paint()` leaves the pages as the last `paint()` left them, as on the CPU.

**Assumptions:**
- The device rasteriser follows Vulkan's texel-centre rule, and `TexelSplat` tests texel centres. Owners of texels on shared triangle edges can still differ, so the parity test allows edge ties. Any other texel must match.
- `PaintMeshIndex::visible()` and a depth map with `depthBias` agree except within about a texel of an occlusion edge.
- The app's `GpuContext` runtime is reachable from the paint baker's thread, as the region recorder reaches it.

## Phase 842.1: Bench

- [x] M842.P1.T1 — Bench per-move latency and brush choice
  - files: `Tests/gui/m819_paint_perf.py`, a new `tools/bench/paint_perf_summary.py`
  - approach: have the view record every move's move → frame time for each stroke (a list property beside `natronStrokeMoveToFrameMaxMs`), so the bench reports a true p95 over moves rather than over per-stroke maxima. Add `PAINT_PERF_BRUSH` (default Solid) to pick the stroke type. The summary script reads the JSONL and prints p50/p95 for pen-down → first frame, move → frame, and pen-up → final frame plus paint idle, along with the RSS steady-window check from M819 - Texture Painting UAT Round 1's Decisions (strokes 8-39, growth minus `natronPaintPagesBytes` growth ≤ 64 MB). It prints one line per target with pass or fail. Timings never fail the GUI script itself.
  - verify: a remote `build.sh --gui Tests/gui/m819_paint_perf.py` run on the ship base writes per-move lists, and the summary script prints all three targets and the RSS line from its JSONL.
  - size: M

## Phase 842.2: Device kernels

- [x] M842.P2.T1 — Paint-camera depth map
  - files: new `Engine/Gpu/Kernels/paint_depth.slang` + `.cmake` (`slang_add_raster`), new `Engine/Gpu/GpuTexelPaint.{h,cpp}`, `Engine/Gpu/CMakeLists.txt`
  - approach: record a raster pass that draws every target mesh's triangles, from positions and index buffers pulled in the vertex stage, into an R32_SFLOAT colour attachment of view depth with a D32 depth attachment (`GpuRasterDepth::Less`, `GpuRecordContext::beginRaster`). The camera is `SceneRaster::ExplicitCamera` (perspective and orthographic, near and far clip). The map is at view resolution and is rebuilt only when the camera or meshes change (`TexelSplat`'s `sameContext`).
  - verify: a new gtest `Tests/Scene/GpuTexelPaint_Test.cpp` on lavapipe renders an occluder in front of a quad and matches analytic depths within 1e-5 in both projections.
  - size: M

- [x] M842.P2.T2 — UV-space surface map with seam gutter
  - files: new `Engine/Gpu/Kernels/paint_surface.slang` + `.cmake`, `Engine/Gpu/GpuTexelPaint.{h,cpp}`
  - approach: raster the target triangles in texel space. The vertex stage maps st to the texel coordinates of one UDIM tile region, laid out as `TexelPages` lays a tile (bottom-up rows, texel centres at (x + 0.5) / size). The pass writes mesh, triangle and barycentrics into an R32G32B32A32_UINT attachment (`beginRasterUint`, the `rasterVisibility` path). A compute pass then grows owners `TexelPages::kSeamGutter` texels into uncovered texels, with the same rule `Coverage::owners` uses. The map covers the stroke's candidate pages only, never the whole tile, and is cached per page for the stroke, as the CPU visibility cache is.
  - verify: `GpuTexelPaint_Test` compares owners and barycentrics with `Coverage` and `PaintMeshIndex` texel hits on a UV-seamed cube and a two-tile mesh. Owners match except ties on shared edges, and barycentrics match within 1e-5.
  - size: L

- [x] M842.P2.T3 — Ordered Solid dab kernel into a page atlas
  - files: new `Engine/Gpu/Kernels/paint_dabs.slang`, `Engine/Gpu/GpuTexelPaint.{h,cpp}`
  - approach: keep a device page atlas, slots of 64×64 texels holding RGBA plus touched as float, with a page-key → slot table. Dispatch one compute pass per dab batch over the batch's dirty pages. Each texel takes its surface point from the P2.T2 map and tests visibility against the P2.T1 map with `depthBias`, as `TextureProjection::Args::depthBias` does. It then walks the batch's dabs in stroke order (centre, radius, hardness and the other `RotoStrokeDabs::BrushParams`, opacity, Build Up) with Surface or View footprint distance, and applies the Solid blend and touched update exactly as `TexelSplat`'s `brushTexel`/`blendTowards` do. Walking dabs in order inside one texel keeps the result order-exact without per-dab barriers. Upload and readback are page-granular. Readback rounds to half, so results match `TexelPages`.
  - verify: `GpuTexelPaint_Test` lays one dab and a 10-dab stroke on a flat quad and matches a CPU reference of the same formula within one half-float ulp.
  - size: L

- [x] M842.P2.T4 — Parity test against TexelSplat
  - files: new `Tests/Scene/GpuTexelSplatParity_Test.cpp`, `Tests/CMakeLists.txt` (or the Scene suite list)
  - approach: lay the same strokes through `TexelSplat::paint` on the CPU and through the P2 kernels into separate `TexelPages`, and compare page by page. Fixtures are synthetic: a quad, a self-occluding cube, a seamed mesh and two UDIM tiles. Parameterise with `INSTANTIATE_TEST_CASE_P` over footprint × Build Up × opacity × channel mask. Tolerance: on texels both backends see, max |Δ| ≤ one half ulp. Texels whose visibility differs must lie within one texel of an occlusion edge and number at most 0.5% of the painted texels. The test prints the observed maxima so the bound can be tightened.
  - verify: the suite passes on lavapipe in the debug and release presets, and fails when the kernel's opacity is perturbed by 1% (a checked mutation, reverted).
  - size: M

## Phase 842.3: Wire into painting

- [x] M842.P3.T1 — GPU backend behind TexelSplat
  - files: `Engine/Nodes/Scene/TexelSplat.{h,cpp}` (`LiveStroke::paint` ~2067, `paint` ~2349), `Engine/Gpu/GpuTexelPaint.{h,cpp}`, `Engine/GpuContext.h`
  - approach: when the app's `GpuContext` is available, the device has `rasterVisibility` and `rasterFloatBlend`, and the stroke is Solid, `LiveStroke` and `paint()` lay the stroke on the GPU. Pages are uploaded on first touch from `TexelPages`, base fill included. `beforeWrite` is called before the first write, as now, so journals stay correct. The touched pages are read back into `TexelPages` at the end of each `paint()` (interim; M843 - Paint Into Storm UDIM Texture moves this). Restarts, `takeJournal`, carried sub-strokes and `cancelled` keep their CPU semantics. Any GPU failure before the first write falls back to the CPU for the whole stroke. A failure after it restores the journalled pages and relays the stroke on the CPU. The backend is chosen once per stroke.
  - verify: the existing `TexelSplat_Test`, `USDTexturePaint_Test` and `LiveTexture_Test` pass on lavapipe with the GPU backend active. A new case in `GpuTexelSplatParity_Test` drives `LiveStroke` over growing sub-strokes and matches the CPU `LiveStroke`. A forced device failure mid-stroke ends with pages equal to a CPU-only run.
  - size: L

- [x] M842.P3.T2 — GPU paint counters
  - files: `Engine/Nodes/Scene/TexturePaintBase.{h,cpp}` (`PaintPhaseCounters` ~458), `Gui/SceneViewport.cpp` (counter publishing ~14701), `Tests/gui/m819_paint_perf.py` (`PROPERTIES`)
  - approach: count strokes laid on the GPU, CPU fallbacks by reason, and GPU time per `paint()` (timestamp queries or the submit wait). Publish them as view properties (`natronGpuDabStrokes`, `natronGpuDabFallbacks`, `natronGpuDabMs`) and add them to the bench's properties.
  - verify: the remote Xvfb run of the bench on lavapipe reports GPU strokes equal to the stroke count and zero fallbacks. With the GPU disabled, it reports every stroke as a fallback with the reason "no GPU".
  - size: M

## Phase 842.4: Measure

- [x] M842.P4.T1 — Before/after GPU-VM bench
  - files: `Tests/gui/m819_paint_perf.py`, `tools/bench/paint_perf_summary.py`, the `## Decisions` of this file
  - approach: with the cloud-gpu skill, in one sitting on one VM, run the bench on a ship-base AppImage and on this branch's AppImage (40 strokes, Solid, 4K, Direct). Record the summary's p50/p95 for the three targets, the phase timers and the RSS line in Decisions. Also note where the time now goes (in-stroke paint, readback, patch and upload), so M843 - Paint Into Storm UDIM Texture starts from data. No latency threshold applies here.
  - verify: the Decisions entry names both runs' data directories and shows the in-stroke paint phase below the ship base's.
  - size: M

**Verification gate:** a remote gate with full ctest green, including `GpuTexelPaint_Test`, `GpuTexelSplatParity_Test` and the existing TexelSplat, TexelPages, LiveTexture and USDTexturePaint suites on lavapipe in debug and release. The F11 paint GUI scripts pass (`m53_usd_texture_paint`, `m53_usd_texture_paint_overlay`, `m314_paint_through`, `m315_direct_texel_paint`, `m427_geo_texture_paint`, `m430_viewer_2d_3d_switch`, `m767_tablet_clone_source`, `m819_paint_perf`). On the GPU-VM bench (P4.T1), every Solid stroke is laid on the GPU with zero fallbacks, and the RSS steady-window line passes. Latency numbers are recorded, not gated. User checks are collected at F11 - Texture Painting's UAT.

## Decisions

- 2026-12-07 — The dab rasteriser runs in Vulkan on the GPU framework with the GlInterop hand-off into Storm's GL texture, not in Storm's GL context (user confirmed /cat-plan's default, 2026-12-07).
- 2026-12-08 — P1.T1 (9a0690ce75) and P2.T1-T3 (888a8a333d) implemented; gate pending. Interpretations taken by the implementer: the seam gutter follows the CPU's actual `gutterOf` rule (two passes, each unlaid, unowned texel takes the mean of its laid neighbours), since `Coverage::owners` grows nothing; the depth map draws occluders too, matching `PaintMeshIndex::visible`, and occlusion is a depth lookup at the floor-clamped pixel; one owner per texel (last triangle drawn), with ≤ 0.5 % of covered texels allowed to differ on shared edges; GPU maths is float where the CPU uses double. Extra kernels `paint_surface_store.slang` and `paint_gutter.slang`. Gutter targets are candidate pages ±1 and the surface map covers ±2. Bench: per-move list property `natronStrokeMoveToFrameMs`, `PAINT_PERF_BRUSH`, `tools/bench/paint_perf_summary.py` (RSS window = stroke rows 8→39).
- 2026-12-08 — Gate 47990117638 on 3002a4a07a green: full ctest 1367/1367 on lavapipe (GpuTexelPaint, 64 parity cases with 0 coverage diffs and ≤ 1 half step, GpuLiveStrokeParity growing-stroke and device-failure cases, texel/USD paint suites with the GPU forced) and all eight F11 paint GUI scripts. P1.T1, P2.T1-T4 and P3.T1 done. Fixes on the way: surface triangles dilated half a texel so shared-edge texels follow the CPU owner (lavapipe's edge rule dropped the quad diagonal); seam-cube residual are float/double ties at tile 160, counted apart; a pre-existing race in `RotoStrokeItem::evaluateStroke` (looped the stroke vector unlocked while `appendPoint` reallocated it; SIGSEGV in m314) now walks a copy taken under the lock. Bench summary on the gate (llvmpipe, CPU path): pen-down p95 266 ms, move p95 175 ms, pen-up p95 1106 ms, RSS window +5.0 MB PASS. P3.T2 open: fallbacks counted once per run instead of per stroke, and the GUI run never takes the GPU (Auto refuses llvmpipe).
- 2026-12-08 — P3.T2 done (e108b7667f; gate 47996621155): GPU strokes and fallbacks are counted per pen stroke (a multi-stroke item kept one count). New `Tests/gui/m842_gpu_dab_paint.py` runs with a `<script>.environment` sidecar read by `run-gui-test.sh` (`NATRON_GPU=force`, `NATRON_GPU_DEVICE=llvmpipe`): 4 Solid strokes → 4 GPU strokes, no fallbacks, GPU time > 0, pure-red texels in the rendered tile. The CPU bench run reports `{'no GPU': 40}`. Full ctest 1366/1367 — the one failure, `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort`, is an unrelated roto timing test that passed on its retry and on gate 47990117638. P4.T1 VM bench queued (base 1d937a4f77 vs branch e108b7667f).
- 2026-12-08 — P4.T1 first bench (cloud-gpu-20261208T064421Z, RTX 3060, base 1d937a4f77 vs e108b7667f): branch 40/40 strokes on GPU, 0 fallbacks, RSS window PASS (base +34.4 MB, branch −16.1 MB), in-stroke paint p50 387 vs 414 ms, later strokes pen-up p50 318 vs 737 ms — but strokes 0-6 regressed to 6-8 s pen-up (base 1.2-2.2 s), ~6 s each in the device path. Diagnosis (opus consultant): first-touch page reads go one at a time in column-major PageKey order through a 4-band decode cache, so each page re-decodes a 4096×64 band serially; and nothing device-side persists across strokes (meshes, depth map, surface map, pipelines, staging rebuilt per stroke, many submit-waits). Not merged with that regression; fixes in progress: batched row-major parallel page reads, a painter kept per paint context, pipeline cache and pooled staging, one submit per batch, per-page dab lists, and device/host timers plus decode/upload/readback/submit counters. Slimming the interim readback is left to M843, which removes it.
- 2026-12-08 — Perf fixes (0c134ae1e8, rename 56cfaa3391; gate 48010686202 green: ctest 1367/1367, nine GUI scripts): first-touch pages read in row order in parallel under a band hold; one device painter per paint context (meshes, depth and surface maps kept while the context holds); pipeline cache and grow-only staging; one submit per dab batch with the readback folded in; per-page dab lists; device/host timers and decode/page/submit counters.
- 2026-12-08 — P4.T1 done. Bench cloud-gpu-20261208T081449Z (RTX 3060, Xeon E5-2680 v2, one sitting; base 1d937a4f77 vs 56cfaa3391; 40 Solid strokes, 4K, Direct). Branch: 40/40 strokes on the GPU, 0 fallbacks; RSS window PASS (base +23.7 MB, branch −18.8 MB). p50/p95 base → branch: pen-down → first frame 190/321 → 127/300 ms; pen-up → final frame 659/1503 → 323/1010 ms; paint idle 893/1760 → 568/1245 ms; move → frame (branch only, 1081 moves) 36/157 ms. Phases p50: after-pen-up paint 503 → 140 ms; patchFrozen 144 → 208 ms; in-stroke paint 365 → 367 ms (level, not below — the verify line's one miss). Where the time goes now: GPU path 18.7 s over 40 strokes = 5.1 s device + 13.6 s host; 33,306 pages read back (≈ 830 per stroke) against 3,219 read/uploaded, 223 submits, 262 band decodes, 45 surface chunks. The in-stroke phase is dominated by the interim per-paint() readback and its half conversion, which M843 - Paint Into Storm UDIM Texture removes; slimming it here would optimise code M843 deletes, so the miss is accepted and handed to M843 with these numbers. Earlier bench cloud-gpu-20261208T064421Z (before the perf fixes) showed the early-stroke regression these fixes removed.
- 2026-12-08 — Review round 1 (opus; 3 important, 4 nits, 1 pre-existing) all fixed in d63afe1a89: device-memory budget before atlas growth with clean CPU fallback and atlas shrink, cancel/teardown stop during GPU submits, 32 MiB chunked readback, counter fixes, `.environment` names limited to NATRON_*, and the `RotoStrokeItem::clone` unlocked walk. Gate 48021616713 green (ctest 1367/1367, nine GUI scripts). Merged into ship/f11-texture-painting as 5186b42419 (PR #625). User checks are collected at F11's UAT.
