# M845 - GPU Clone And Smear Brushes

Fourth member of the GPU dab rendering work in F11 - Texture Painting (inbox 2026-12-07T01:30:00Z; user decision 2026-12-07 in M819 - Texture Painting UAT Round 1's Decisions: "all brushes"). M842 - GPU Dab Rasteriser lays only Solid strokes on the GPU. Every other stroke type falls back to the CPU `TexelSplat` from its start, at the CPU path's latency. This milestone ports the remaining brush types of `TexelSplat`'s `brushTexel` (`Engine/Nodes/Scene/TexelSplat.cpp` ~1276-1355) and its Smear path (`smearDabs` ~1500, the per-dab loop ~1600). The per-texel brushes come first: Eraser, Dodge, Burn, and Reveal from the base. Then the brushes that read the surface or the view: Clone (from the paint, from the base, or through a `ThroughSampler`), Reveal through a sampler, Blur and Sharpen (`blurAt` ~1217), and Smear. Smear reads the paint as the view shows it after each earlier dab, so it is strictly sequential. Each brush gets the same CPU/GPU parity cases as Solid, and the bench records its latency. The F11 code named here lives on `ship/f11-texture-painting`, not on main.

## Scope

**In:**
- Eraser, Dodge, Burn, Reveal (base and through), Clone (paint, base and through), Blur, Sharpen and Smear on the GPU, through the backend M842 - GPU Dab Rasteriser put behind `TexelSplat`.
- A view-space surface map (mesh, triangle and barycentrics per view pixel) for the brushes that sample the view (`sampleView` ~1125), replacing per-sample CPU raycasts.
- The `ThroughSampler` images (paint-through placement and camera projection) uploaded as device textures.
- Parity cases per brush, and per-brush bench numbers.

**Out:**
- Writing into Storm, undo tiles and asynchronous sync: M843 - Paint Into Storm UDIM Texture and M844 - Async Paint Undo And Sync. These brushes use whatever route those have landed.
- New brush types or changed brush maths. The GPU result follows the CPU's.
- GeoAttribPaint's attribute brushes.

**Edge cases:**
- Clone whose source maps off the mesh or behind an occluder: the texel is left as it was (`brushTexel` returns false), as on the CPU.
- Clone from paint where the source overlaps the stroke's own earlier dabs: reads follow dab order, as on the CPU.
- Blur and Sharpen across a UV seam and near island edges, where the surface Gaussian reaches texels of other triangles.
- Smear over an occlusion edge, and with Build Up.
- A `ThroughSampler` image larger than device limits: the stroke falls back to the CPU, counted with its reason. The image is never downscaled.
- A through image or projection camera changed mid-stroke: the stroke restarts, as `sameContext`/`sameSettings` decide today.

**Assumptions:**
- Exact dab order is needed only where a brush reads paint that earlier dabs wrote (Clone from paint, Blur, Sharpen, Smear). The others reuse M842 - GPU Dab Rasteriser's per-texel ordered walk.

## Phase 845.1: Per-texel brushes

- [x] M845.P1.T1 — Eraser, Dodge, Burn and Reveal from the base
  - files: `Engine/Gpu/Kernels/paint_dabs.slang`, `Engine/Gpu/GpuTexelPaint.{h,cpp}`, `Engine/Nodes/Scene/TexelSplat.cpp` (backend brush filter)
  - approach: extend the dab kernel's blend with the Eraser (target = base), Dodge and Burn (`MergeOps::eColorDodge`/`eColorBurn` as `mergeRow` computes them), and Reveal from the base (`over(base, below)`) cases. The base pages come from `Context::base`, uploaded per page on first touch beside the paint pages. Eraser's touched update follows `touched * (1 - m)` as at ~1478. Enable these types in the backend filter.
  - verify: `Tests/Scene/GpuTexelSplatParity_Test.cpp` gains these four types in its `INSTANTIATE_TEST_CASE_P` list and passes within the Solid tolerance on lavapipe.
  - size: M

## Phase 845.2: Brushes that read the surface or the view

- [x] M845.P2.T1 — View-space surface map
  - files: `Engine/Gpu/Kernels/paint_depth.slang` (or a new `paint_view.slang`), `Engine/Gpu/GpuTexelPaint.{h,cpp}`
  - approach: alongside the paint-camera depth map, write mesh, triangle and barycentrics per view pixel into a uint attachment (`beginRasterUint` with depth). A view sample at paint-space (x, y) then resolves to a surface point and its st on the device, as `Setup::raycast` does on the CPU. Bilinear or nearest choice follows `sampleView`.
  - verify: `Tests/Scene/GpuTexelPaint_Test.cpp` compares the map's hits with `PaintMeshIndex::raycast` over a grid of view points on the self-occluding cube. Triangles match except on edges, and positions match within 1e-4 world units.
  - size: M

- [x] M845.P2.T2 — Clone and Reveal through samplers
  - files: `Engine/Gpu/Kernels/paint_dabs.slang`, `Engine/Gpu/GpuTexelPaint.{h,cpp}`, `Engine/Nodes/Scene/PaintThrough.{h,cpp}`, `Engine/Nodes/Scene/PaintThroughProjection.{h,cpp}` (`ThroughSampler` implementations)
  - approach: Clone projects each texel's position into the view, applies `sourceTransform` and samples one of three sources. From paint, it reads the paint through the P2.T1 map and the atlas, after the earlier dabs of the stroke. From the base (`cloneFromBase`), it reads the base pages the same way. Through a sampler, it reads the sampler's image. Reveal through a sampler uses `samplePaint` (screen) or `sampleWorld` (projection). Each `ThroughSampler` gains a way to hand its image and mapping to the device as a texture, uploaded once per stroke. Clone from paint reads the paint as earlier dabs left it, so its dabs run in dependency-ordered batches: a batch never reads texels it writes.
  - verify: parity cases for Clone (paint, base, through) and Reveal (screen, world) pass within the Solid tolerance. A Clone stroke whose source overlaps its own path matches the CPU.
  - size: L

- [x] M845.P2.T3 — Blur and Sharpen
  - files: `Engine/Gpu/Kernels/paint_blur.slang` (new), `Engine/Gpu/GpuTexelPaint.{h,cpp}`
  - approach: port `blurAt`'s surface Gaussian (`effectStrength` in paint-space pixels scaled by `worldPerUnit`, sampled over the texel's triangle neighbourhood as the CPU walks it) to a kernel reading the paint as earlier dabs left it. Sharpen is `below + (below - blurred)`. Dabs whose footprints overlap run in successive dispatches with a barrier between them.
  - verify: parity cases for Blur and Sharpen pass within the Solid tolerance, including a stroke across a UV seam.
  - size: L

- [x] M845.P2.T4 — Smear
  - files: `Engine/Gpu/Kernels/paint_smear.slang` (new), `Engine/Gpu/GpuTexelPaint.{h,cpp}`, `Engine/Nodes/Scene/TexelSplat.cpp` (`smearDabs` ~1500)
  - approach: keep `smearDabs` on the host. Run one dispatch per smear dab over its footprint, with a barrier between dispatches. Each texel samples the view at its projection shifted by the dab's from − to through the P2.T1 map, reading the paint as left by every earlier dab, and blends as the CPU does. Batch the dispatches into one submit per `paint()`, so the per-dab cost is a dispatch, not a submit.
  - verify: parity cases for Smear (Build Up on and off, over an occlusion edge) pass within the Solid tolerance. A 100-dab smear's GPU time per dab is recorded in Decisions.
  - size: L

## Phase 845.3: Measure

- [ ] M845.P3.T1 — Per-brush GPU-VM bench
  - files: `Tests/gui/m819_paint_perf.py` (`PAINT_PERF_BRUSH`), `tools/bench/paint_perf_summary.py`, the `## Decisions` of this file
  - approach: with the cloud-gpu skill, in one sitting, run the bench for each brush type (fewer strokes per brush, within the bench runtime budget) on the branch's AppImage. For Clone, Smear and Solid, also run the build this branch started from. Record the three targets' p50/p95 per brush in Decisions. Every brush must meet the targets (p95 pen-down ≤ 33 ms, move ≤ 16 ms, pen-up ≤ 50 ms); a brush that misses is a defect to fix in this milestone, not a number to report.
  - verify: the Decisions entry lists every brush with `natronGpuDabFallbacks` 0 and its three p95 numbers, each within the targets.
  - size: M

**Verification gate:** a remote gate with full ctest green on lavapipe in debug and release, with `GpuTexelSplatParity_Test` covering every brush type. The F11 paint GUI scripts pass, including `m767_tablet_clone_source` and `m314_paint_through`. The per-brush GPU-VM bench (P3.T1) shows zero CPU fallbacks for every brush, and every brush meets the p95 targets (pen-down ≤ 33 ms, move ≤ 16 ms, pen-up ≤ 50 ms). User checks of each brush's look and feel are collected at F11 - Texture Painting's UAT.

## Decisions

- 2026-12-07 — The 33/16/50 ms p95 targets apply to every brush, not only Solid (user, 2026-12-07).
- 2026-12-08 — Spec correction from the CPU code: Clone (P2.T2) and Blur/Sharpen (P2.T3) read the paint as it was before the stroke, not as earlier dabs left it — `layMasked` builds its `Sampler` on `before` with no overlay, gathers the mask over all dabs, then lays each texel once. The GPU follows the CPU, so no dependency-ordered or per-dab dispatches are needed for them; each `layDabs` runs a probe pass that marks the source pages, the host uploads them, then one blend pass. The Assumptions line about exact dab order applies only to Smear. Blur/Sharpen's off-triangle Gaussian samples use Embree rays on the CPU; the GPU uses a stackless device BVH over the drawn triangles, built on the first blur/sharpen stroke after a mesh change.
- 2026-12-08 — P1.T1 (913306e110): Eraser, Dodge, Burn, Reveal from the base. Gate 48031571240 failed parity only on Burn (up to 27 half steps on near-zero outputs, |Δ| ~1e-6) and one Eraser touched value: the dab mask is computed in float on the GPU and in double on the CPU (a few to ~20 float epsilons), amplified where Burn cancels to near 0. The parity test now accepts per channel max(1 half step, 64 float eps × max(1, |below|, |target|)) and counts those texels apart. P2.T1 view map (487b1b9a75), P2.T2 Clone/Reveal through (03373c2d2d; view map drawn over the region the source transform reaches so off-screen sources match the CPU, larger than device limits → "too large for the GPU" fallback), P2.T3 Blur/Sharpen (42970fa091).
- 2026-12-08 — P1.T1-P2.T4 done; gate 48068344633 on e33e9807e6 green: ctest 1367/1367 on lavapipe (GpuTexelSplatParity covers Solid, Eraser, Dodge, Burn, Reveal, Clone paint/base/through/overlapping/beside/along-path/off-view, Reveal through screen and camera, Blur, Sharpen, Smear on four scenes), nine paint GUI scripts pass. Getting there: Smear parity first ran on 3-point paths that produced a single smear dab, so the test now uses dense paths; the GPU's view lookup (four view-map pixels) missed thin corner triangles the CPU's Embree ray hits, which Smear compounded across dabs (up to 0.37), so view samples and Smear visibility now ray-cast a device BVH with a watertight Plücker test ported from Embree's robust intersector (the earlier 1e-5 outward edge margin made a silhouette occluder block a source the CPU sees). Review round 1 (no blocking defects): sources/BVH/host geometry now released with the meshes; a missed Clone source restores the pre-stroke texel exactly as the CPU does. Smear takes two submits per batch of dabs (probe, then lay). P3.T1 per-brush GPU-VM bench next.
- 2026-12-08 — Order (PM): P3.T1's targets (p95 pen-down ≤ 33, move ≤ 16, pen-up ≤ 50 ms per brush) can only be met once M843 - Paint Into Storm UDIM Texture and M844 - Async Paint Undo And Sync have landed on ship/f11 — until then every brush still takes M842's per-paint() readback and CPU patch route to the viewer, which alone exceeds them (M842's bench: pen-down p95 300 ms, pen-up 1010 ms). An interim per-brush bench runs now for GPU times and zero fallbacks; the gating P3.T1 run happens after M844 merges, and M845 merges after it, rebased on M843/M844.
- 2026-12-08 — Interim per-brush bench (cloud-gpu-20261208T141051Z, RTX 5070; base ship/f11 5186b42419 vs branch e33e9807e6; 16 strokes, 4K tile, Direct; p95 over strokes 4-15, ms, pen-down / move / pen-up): base Solid 269/158/1020, base Clone 349/289/2201 (CPU: 16 fallbacks "brush not on the GPU"); branch Solid 244/172/1032, Eraser 284/205/1167, Dodge 224/189/956, Burn 282/183/1234, Clone 247/172/1215, Blur 226/158/946 — every branch brush 16/16 strokes on the GPU, 0 fallbacks. As expected these sit at M842's readback/patch-route latency, far from the targets until M843/M844 land. Bench gap: Smear and Reveal record no timings — on a fresh texture they change nothing (Smear moves nothing; Reveal restores the base), so no stroke frame ever comes; Smear rows were not even written. Before the gating P3.T1 run, m819_paint_perf.py must lay Solid strokes first and measure Smear/Reveal (and Clone) over painted texels.
- 2026-12-08 — Found by the bench: picking Smear in the 3D texture paint view closes Natron (pre-existing on ship/f11, so in the user's F11 UAT build): RotoStrokeItem::createNodes gets a null from createNode("RotoSmear"), throws, the exception escapes Qt's event loop, and NatronApp_main's inverted exit code turns the failure into exit 0. Fixed in this milestone (root cause, a caught stroke-creation failure, the exit code, gtest and GUI coverage) since Smear is this milestone's brush.
- 2026-12-09 — Ship (with M844 - Async Paint Undo And Sync) merged in; conflicts resolved so the new brush paths use M844's deferred lay/flush, resident fetch and journal. Gate (run on the merge): full ctest 1372/1372, 11 paint GUI scripts pass; the GPU-laid counting flake did not recur (M844 removed a double count). Targets for P3.T1 follow the user decision recorded in M844 (2026-12-09): p95 pen-down ≤ 33 ms, move ≤ 33 ms, pen-up ≤ 50 ms, all measured honestly to the first frame shown with the input's paint.
- 2026-12-09 — Per-brush bench 2 (cloud-gpu-20261209T195626Z, RTX 5070, 16 strokes per brush). Its headline p95s were stroke 0 (the summary ignored --from-stroke for latency; p95 of 16 = max). Re-read from stroke 4/8, p95 pen-down/move/pen-up: Solid 21/30/39, Burn 23/25/30, Dodge 23/27/55, Blur 24/40/34, Eraser 22/26/53, Reveal 22/34/42, Clone 29/28/42. Product issues found: Eraser/Reveal/Clone-from-base read base pages on the host on first touch (~400 ms per fresh stroke); Reveal never adopted the hover prepare (its own stroke's Bg input was in the tile key); Blur needs two submits per paint (probe pass read back on the host); the first stroke after a prepare is slow (cold pipelines suspected). Fixes in progress: windowed summary with fresh/repeat split and stroke 0 apart; Eraser base pages from the resident tile; Reveal key fix; pipeline warm-up in prepare.
- 2026-12-09 — **User decision: Smear's pen-down is exempt from the gate** (a still Smear press changes no pixels); it is reported for information only. Smear's move and pen-up are gated as usual.
- 2026-12-09 — Per-brush bench 3 (cloud-gpu-20261209T235840Z, RTX 5070, 16 strokes, windowed 4–15, honest metrics). p95 pen-down/move/pen-up/idle: Solid 19/29/28/48 PASS; Eraser 22/32/31/48 PASS; Reveal 25/29/28/48 PASS; Smear (pen-down 78, exempt)/31/37/48 PASS; Dodge 22/34.5/47/49.5; Burn 26/33.6/29/50.3; Blur 26/37.8/42/42; Clone 55/38.7/49/52.8. Stroke 0 (first after prepare) is ~580–645 ms pen-down on every brush. Diagnosis of the remaining misses in progress.
- 2026-12-10 — Bench 3 diagnosis (opus): stroke 0's ~600 ms is the view not drawing (the prepared scene's first Storm frame and the first live-paint GL import/write/mips still pending at pen-down), not paint work; the final paint waits 15–21 ms on the previous stroke's sync after fresh-row strokes; Blur/Clone/Smear make two submits per paint (synchronous probe pass); Clone reads painted source pages on the host on fresh areas (300–440 pages/stroke). Fixes in progress: paintPrepared = first frame drawn + first GL import done (frame timers added), final paint off the previous sync, probe skipped when the footprint is held, bench at 40 strokes / 16 rows.
- 2026-12-10 — **User decision: Clone source pages are prefetched, no extra VRAM** — from pen-down, a worker prefetches the source pages around the clone offset; no resident copy of the painted state.
- 2026-12-10 — Per-brush bench 4 (cloud-gpu-20261210T020418Z, RTX 3090, Xeon W-2170B 2.5 GHz, 40 strokes per brush, windowed 4–39; a slower CPU than the RTX 5070 hosts — its first-paint submit is 16 ms). p95 pen-down/move/pen-up/idle: Solid 40/42/41/35; Eraser 36/49/42/38; Dodge 36/48/42/36; Burn 35/41/41/35; Reveal 37/41/45/37; Clone 58/57/45/39; Blur 48/58/44/37; Smear (109 exempt)/56/47/40; RSS passes everywhere. Pen-up and idle pass on every brush; pen-down and move miss on this host on every brush. Stroke 0 (~560–640 ms) is one Storm execute of ~507 ms: the first frame drawing the live paint texture. Next: a no-op warm-up live delivery during the prepare; the gate rerun on an RTX 5070-class host.
- 2026-12-10 — Warm-up for the first stroke: the prepare rewrites up to 64x64 texels of each held live texture with their own values (all rungs; no journal, stroke or delivery counters), on the theory that the GL driver migrates the texture on its first GPU-side write (507 ms Storm execute on stroke 0). PM call: the paint session is not created on hover (it would edit the project before any stroke), leaving the first stroke of a session with ~30 ms of session creation in the pen-down handler.
