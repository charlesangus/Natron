# M435 - Overlays Deform Through Warps

Overlays follow the image through every warp between the overlay node and the viewed node. A Roto drawn upstream of a LensDistortion, SplineWarp, STMap or IDistort is drawn bent exactly as the image is, and dragging its points works through the warp. It brings together:
- M432 - Overlays Off The Render Path's path resolver, which finds the legs;
- M433 - Overlay Point Maps' chain, which maps the points;
- M434 - Interacts On The Overlay Draw List's deformable primitives, which give the geometry to map.

OFX overlays, which draw raw GL, get a fallback: they are rendered to an offscreen texture and that texture is warped.

**Performance comes first.** Phase 435.0 benchmarks the candidate ways of doing the warp before the deformation pipeline is built. The approach is chosen on measured cost across the hardware range, both modest machines and many-core ones, not on the planned design by default.

## Scope

**In:**
- The resolver from M432 - Overlays Off The Render Path returns an `OverlayMapChain` in place of a single matrix whenever any leg's `overlayMapKind()` is non-linear. The matrix path stays as the fast path when every leg is a matrix.
- Draw-list overlays: every `deformable` primitive is mapped through `mapPolyline` at the viewport's pixel tolerance. Handles, points, text and anchored shapes are mapped at their anchor only, so they stay screen-sized. An anchored shape's direction is mapped by the local Jacobian.
- Pen and key events: the viewport pen position is inverse-mapped through the chain into the node's space. Hit tolerances, which the interacts express as canonical units per screen pixel, use the chain's local Jacobian at the pen, so a handle in a compressed region is as easy to grab as anywhere else.
- `ePending` legs: the overlay draws through the remaining legs, treating the pending ones as identity, with a viewer cue ("overlay mapping pending"). It redraws when `overlayMapChanged` fires.
- OFX overlay fallback: when the chain is non-linear, render the OFX overlay into an offscreen RGBA texture in the node's canonical frame, matrix-mapped, at viewport resolution. Draw that texture through the chain as a tessellated grid mesh, with grid vertices mapped forward. Pen events inverse-map the same way.
- An `eUnmappable` region: vertices there are dropped, and the polyline breaks.

**Out:**
- Maps through 3D projection and render nodes: M436 - Overlays On Projected Geometry.
- Render-side concatenation: M153 - Distortion Concatenation.
- Interacts not ported in M434 - Interacts On The Overlay Draw List: none remain native. Third-party OFX overlays use the texture fallback.

**Edge cases:**
- A warp that folds (a SplineWarp overlap): the drawn curve may cross itself, as the image does. A pen preimage is chosen nearest the handle's last known position.
- A drag that crosses into an unmappable region: the last mappable position holds and the drag continues once the pen is back in the domain.
- A heavy chain (several non-linear warps, thousands of Roto points): mapping runs at most once per redraw per overlay and is cached by (chain hash, time, zoom bucket). If it exceeds the frame budget it degrades to coarser tolerance, never to a stall.
- A viewer zoom change: re-tessellates at the new tolerance.
- An OFX overlay with a non-linear chain at extreme zoom: the texture size is capped at viewport size, so it never exceeds it.

**Assumptions:**
- Unconfirmed: a 4 px viewport tolerance for polyline subdivision looks smooth. P2.T3's screenshots settle it with the user.

## Phase 435.0: Warp approach spike

- [x] M435.P0.T1 — Benchmark the ways of warping overlay geometry
  - files: new `Tests/bench/OverlayWarpBench.cpp` (or a gtest-driven bench under `Tests/`, following the existing bench layout), throwaway prototypes in the same file or a spike branch, a write-up at `PLAN/DESIGN/2026-11-14-overlay-warp-approaches.md` (plan worktree)
  - approach:
    - Prototype and time, on synthetic chains (a LensDistortion, a SplineWarp, an STMap and all three chained) with M434's 500-shape Roto list:
      - (a) CPU per-vertex `OverlayMapChain::mapPolyline` with adaptive subdivision, as M433 - Overlay Point Maps builds it;
      - (b) a composed displacement grid: sample the whole chain once per (chain hash, time, view) on a coarse grid over the visible region, refined where it bends, then map each vertex by bilinear lookup. That is O(1) per vertex, and the grid is reused across redraws and drags;
      - (c) GPU vertex mapping: upload the grid from (b), or lens-model parameters as uniforms, and displace vertices in a vertex shader. CPU cost is unchanged by the warp;
      - (d) multithreaded (a) over the thread pool.
    - Report for each the per-redraw cost at 1, 100 and 500 shapes, the cost when the chain changes (a knob drag on the LensDistortion), and accuracy against exact mapping in viewport pixels. Measure on the dev host and through the remote runner, so a 4-core figure and a many-core figure are both recorded.
    - Also cover pen inverse-mapping: per-event Newton through the chain against an inverse grid.
    - Recommend one approach, or a combination such as grid-by-default with exact mapping for handles.
    - If the recommendation departs from the planned CPU per-vertex pipeline, put it to the user before P1 starts.
  - verify: the write-up gives timings and accuracy for (a)–(d) at each shape count, and the recommendation is recorded in `## Decisions` (with the user's choice when it departs from the plan).
  - size: L

## Phase 435.1: Resolver and drawing

- [x] M435.P1.T1 — Resolver returns map chains
  - files: `Engine/OverlayPath.{h,cpp}` (from M432), `Engine/OverlayPointMap.{h,cpp}` (from M433), `Tests/OverlayPath_Test.cpp`
  - approach:
    - Extend `resolveOverlayPath` to record each leg as (node, inputNb, direction).
    - Build an `OverlayMapChain` when any leg is non-linear. Otherwise keep the composed matrix.
    - Upstream and sibling inverse legs use the inverse direction.
    - Keep time mapping per leg as before.
  - verify: gtest — Read → LensDistortion → Roto viewed at Read gives a chain whose forward point matches LensDistortion's inverse; an all-matrix path still yields a matrix and no chain.
  - size: M

- [x] M435.P1.T4 — Prepared per-leg overlay maps
  - files: `Engine/OverlayPointMap.{h,cpp}`, `Engine/EffectInstance.{h,cpp}` (the `mapOverlayPoint` interface), `Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp`, `Engine/Nodes/Transform/LensDistortion*.cpp`, `Engine/Nodes/Transform/STMap.cpp` (and any other node implementing `mapOverlayPoint`), `Tests/OverlayPointMap_Test.cpp`
  - approach: add a prepared map per leg, built once per (chain hash, time, view) on the calling thread and then read-only and thread-safe: it hoists everything `mapOverlayPoint` recomputes per point today (settings and knob reads, SplineWarp's `readSettings`/`computeWarp` and its `SplineWarpField`, LensDistortion's `getGeometry`/`buildModel`, STMap's map fetch) and exposes forward and inverse point mapping. `OverlayMapChain` builds and caches the prepared legs and `mapPoint`/`mapPolyline`/`inverted()` go through them; nodes without a prepared form keep the current per-point call. No knob read may happen inside the per-point path.
  - verify: gtest — mapping through prepared legs equals the current per-point path within 1e-6 px for lens, spline, stmap and all three chained; a knob change invalidates the prepared map (new chain hash); mapping from several threads at once gives identical results; the bench quick mode still passes.
  - size: L

- [x] M435.P1.T2 — Deform draw-list primitives
  - files: the viewport draw-list drawer (`Gui/ViewerGL*.cpp`, `drawOverlayDrawList`), `Gui/ViewerTab20.cpp` (`drawOverlays`), `Engine/OverlayDrawList.{h,cpp}` (mapped-copy helper)
  - approach:
    - P0.T1 chose the CPU per-vertex baseline (see `PLAN/DESIGN/2026-11-14-overlay-warp-approaches.md`): map through the P1.T4 prepared legs, threaded on the pool and off the GUI thread, cached per primitive by (list version, chain hash, time, zoom bucket), so editing one shape remaps only it; until a remap lands, draw the last good result (or a coarser tolerance), never stall the GUI thread.
    - With a chain, produce a mapped copy of the list: deformable geometry goes through `mapPolyline` at 4 px tolerance (viewport scale from the GL projection), and anchors go through `mapPoint`.
    - Draw it with an identity modelview.
    - Cache by (list version, chain hash, time, zoom bucket).
    - Show a small "mapping pending" viewer cue while any leg is pending, and redraw on `overlayMapChanged`.
  - verify: syntax-check; under Xvfb, a Roto square upstream of a LensDistortion (k1 = 0.1) draws with bowed edges matching the rendered matte (screenshot shared with the user).
  - size: M

- [x] M435.P1.T3 — Pen and key events through the chain
  - files: `Gui/ViewerTab20.cpp` (pen and key handlers), `Engine/EffectInstance.cpp` (`onOverlayDrawListPen*` pixel-scale input), `Engine/RotoCurveInteract.cpp`, `TrackerNodeInteract.cpp`, `SplineWarpInteract.cpp`, `Gui/HostOverlay.cpp` (wherever pixel scale for tolerance is read)
  - approach:
    - Inverse-map the pen position leg by leg (`OverlayMapChain::inverted()` through the P1.T4 prepared legs), seeded from the handle under the pen or the last pen preimage; never Newton through the forward chain (P0.T1: up to 0.5 s per event and 17–19% failures on STMap).
    - Compute the local Jacobian by finite difference over ±1 px and pass the per-axis canonical-per-pixel scale the interacts already take, in place of the global zoom scale.
    - When the pen is unmappable, hold the last mappable position.
  - verify: syntax-check; under Xvfb, dragging a Roto corner viewed through the LensDistortion keeps the point under the cursor (two screenshots, before and after the drag).
  - size: M

- [x] M435.P1.T5 — Re-run the overlay warp bench and record the budget
  - files: `PLAN/DESIGN/2026-11-14-overlay-warp-approaches.md` (plan worktree), this file's `## Decisions`
  - approach: after P1.T4 and P1.T2 land, re-run `tools/bench/overlay_warp_bench.sh` on a cloud GPU VM (and on the 4-core dev host if Docker is available) with a release AppImage, and confirm or revise the targets in the write-up's "Gate budget": GUI thread ≤ 2 ms/frame on mapping; cached redraw at 500 shapes within 10% of the matrix path; full threaded remap after a lens nudge at 500 shapes ≤ 50 ms lens/stmap, ≤ 250 ms spline/all; dragged-shape remap ≤ 16 ms; pen inverse ≤ 1 ms/event, 0 failures; curve error p99 ≤ 0.5 px, max ≤ 1 px. Record the agreed budget in `## Decisions`; that is the budget the gate holds.
  - verify: `## Decisions` has the measured numbers and the budget; any target missed is either fixed or the revision is put to the user.
  - size: M

- [x] M435.P1.T6 — Extend the overlay_draw GUI bench with the warp chains
  - files: `tools/bench/gui/run.sh` (overlay preset), the roto driver it uses, `tools/bench/gui/README.md`
  - approach: add to M434's `overlay_draw` / `overlay_draw_all` cases the P0.T1 chains (LensDistortion, SplineWarp, STMap, all three) between the Roto and the viewed node, at 30, 100 and 500 shapes, recording GUI-thread time per frame spent on overlay mapping and the cached-redraw frame time, plus an all-matrix baseline; run it from a release AppImage on a cloud GPU VM (as P1.T5) and record the numbers against the budget in `## Decisions`.
  - verify: `## Decisions` records GUI-thread mapping time per frame (budget ≤ 2 ms) and cached redraw at 500 shapes within 10% of the matrix path, and the all-matrix path within 10% of M434's numbers.
  - size: M

## Phase 435.2: OFX fallback

- [x] M435.P2.T1 — Texture-warp fallback for OFX overlays
  - files: `Gui/ViewerTab20.cpp`, `Gui/ViewerGL*.cpp` (an FBO render of the OFX overlay and a warped-grid draw), `Engine/OfxOverlayInteract.cpp` (read-only unless the viewport hook needs it)
  - approach:
    - When an OFX overlay's chain is non-linear, bind an FBO the size of the viewport and draw the overlay with the matrix part of the chain. Then draw the FBO texture on a 32×32 grid (refined where `mapPolyline` would subdivide) whose vertices are forward-mapped.
    - Pen events inverse-map as in P1.T3.
    - Add a one-time viewer note that this overlay is approximated.
  - verify: under Xvfb, an OFX overlay node from the bundled plug-ins (any OFX plug-in with a handle overlay, found in `Tests`' bundled list) behind a LensDistortion draws its handle within 2 px of where the render moves the handle's point (screenshot shared with the user).
  - size: L

## Phase 435.3: Tests

- [x] M435.P3.T1 — GUI test: overlays through warps
  - files: `Tests/gui/m435_overlays_through_warps.py`
  - approach:
    - Read → Roto (one square Bezier) → LensDistortion (k1 = 0.1) → viewer, Roto panel open.
    - Assert the drawn Roto edge midpoint sits where the render's edge does: render the Roto matte through the LensDistortion and compare edge positions within 1 px.
    - Drag a corner by a viewer offset and assert the Roto knob moved by the inverse-mapped amount.
    - Repeat with SplineWarp and with an STMap (a generated shift map), waiting for the pending cue to clear.
    - Repeat with an OFX overlay per P2.T1.
    - Share screenshots of each with the user.
  - verify: passes under `build/m63-gui/run-gl-tests.sh` or the remote `--gui` gate.
  - size: M

- [x] M435.P3.T2 — Docs
  - files: the viewer overlay docs page edited in M432.P3.T2
  - approach: describe overlays bending through warps, the pending cue, and the OFX approximation note. No Nuke mentions.
  - verify: the docs build.
  - size: S

**Verification gate:** M434's `overlay_draw` bench, extended with the P0.T1 chains, holds the budget recorded in `## Decisions` from P0.T1. With an all-matrix path it stays within 10% of M434's numbers. `OverlayPath_Test`, `OverlayPointMap_Test` and `m435_overlays_through_warps.py` pass on a remote release build with `--gui`. The GUI bench shows no regression, and the result is recorded in `## Decisions`. Screenshots go to the user for approval. The UAT happens at F25 - Overlay Flow's landing.

## Decisions

- 2026-11-14 — Native interacts deform per vertex through the draw list, and OFX overlays fall back to a warped texture (user, grill: "Both"): crisp, exactly hit-tested handles where we own the code, and coverage for third-party overlays.
- 2026-11-14 — The warp approach is benchmarked before it is built (CPU per-vertex, composed displacement grid, GPU vertex shader, multithreaded CPU), and chosen on measured cost across the hardware range (user).
- 2026-12-03 — **Bench runs from a release AppImage on a cloud VM (user):** Docker was unreachable from the PM session, and the gtest bench (1c40716b53) only runs in the dev image, so it is ported to an entry point a release AppImage exposes and run on a 30-vCPU RTX VM for real GPU and many-core numbers. The 4-core figure comes from the dev host when Docker is back, or is dropped.
- 2026-12-03 — **P0.T1 result: keep the CPU per-vertex pipeline (PM, from the bench; matches the plan).** Cloud VM (21 threads, RTX 5060 Ti, real GL), `.local/vast/runs/cloud-gpu-20261203T121951Z`; write-up `PLAN/DESIGN/2026-11-14-overlay-warp-approaches.md`. Per-point setup inside `mapOverlayPoint` dominates (1.6 ms per SplineWarp point; 66 s single-threaded for 500 shapes through all three warps). The grid (b) and GPU (c) need a 1.8–2.3 s rebuild per chain change and (c) is least accurate (11.6 px max), so both are out. Chosen: threaded per-vertex mapping off the GUI thread with a per-primitive cache, exact anchors, leg-wise pen inverse (exact, 0 failures, ≤ 155 µs) instead of forward-chain Newton. New prerequisite M435.P1.T4 (prepared per-leg maps) and M435.P1.T5 (re-run to fix the gate budget). The 4-core figure is missing (Docker unavailable on the dev host); the write-up extrapolates it.
- 2026-12-03 — **OFX fallback has no bundled GUI subject (PM):** P2.T1 (ef77de64b0) applies to OFX effects with a plugin overlay and no draw list. The bundled `net.sf.openfx.CornerPinPlugin` is shipped in the Misc bundle but not registered (the native CornerPin supersedes it), and no other bundled OFX plug-in found draws a handle overlay, so `m435_overlays_through_warps.py` exercises the native CornerPin instead and the texture path is covered by the `OverlayTextureGrid` unit tests only. A third-party overlay plug-in (or un-hiding the bundled OFX CornerPin in a test) is needed to see it end to end; flagged for the UAT at F25 - Overlay Flow's landing. First GUI run (release, 47165758200): ctest 1176/1176, GUI 69/86, all script faults (generator not driven with `yield from`, O is the Roto select tool, grey counted as overlay, warp too weak at frame centre); fixed in 904686f5dd.
- 2026-12-03 — GUI test green: `m435_overlays_through_warps.py` 102/102 (GUI-only run on release build 47187080663, script e4d02737e7); ctest 1176/1176. Drags land under the pen through lens, SplineWarp and STMap; CornerPin handle 0.63 px from the rendered corner. Screenshots sent to the user; P1.T2, P1.T3, P2.T1, P3.T1 wait on their OK. Remaining: P1.T5 (re-bench on a cloud VM, queued), P3.T2 docs committed (15881c85fb).
- 2026-12-03 — **P1.T5 re-bench (cloud VM, 904686f5dd, `.local/vast/runs/cloud-gpu-20261203T210206Z`):** prepared legs cut every exact-path metric 6x–1700x (500 shapes through all three warps: (a) 66 s → 218 ms, (d) 4.1 s → 14 ms; pen leg-wise ≤ 0.56 µs, 0 failures, ≤ 1.1e-4 px); curve error unchanged (≤ 0.21 px max). Budget: met for lens remap (2.3 ms ≤ 50), pen, curve error and dragged-shape (proxy ≤ 1 ms); GUI-thread and cached-vs-matrix lines need M434's overlay_draw bench; missed: (d) remap after a lens nudge on `all` at 500 shapes 284 ms vs ≤ 250, flat in shape count (267 ms at 1 shape vs (a) 35 ms), so a fixed per-change prepare cost in the threaded path is being fixed before the budget is recorded; spline/stmap nudge legs being added.
- 2026-12-03 — **P1.T5 budget recorded (final re-bench, 55ba9401f2, `.local/vast/runs/cloud-gpu-20261203T232042Z`, 19 threads, RTX 5060 Ti).** The 284 ms miss was a bench artefact (the threaded bench path re-prepared on every worker; the viewer's jobs already prepare once); with prepare-once, (d) remap after a nudge at 500 shapes: lens 2.0 ms, stmap 13.8, spline 64, all 53 (lens nudge) / 56 (spline) / 51 (stmap). **Gate budget (all met):** threaded remap after a warp change at 500 shapes ≤ 50 ms for lens and STMap chains, ≤ 250 ms for SplineWarp and the three-warp chain; dragged-shape remap ≤ 16 ms (1-shape remap ≤ 1.2 ms); pen leg-wise inverse ≤ 1 ms/event, 0 failures, ≤ 0.01 px (0.57 µs, 0, 1.1e-4 px); curve error on (a)/(d) p99 ≤ 0.5 px, max ≤ 1 px (0.18 / 0.21). GUI-thread mapping ≤ 2 ms/frame and cached redraw within 10% of the matrix path go to M435.P1.T6 (overlay_draw GUI bench). The run's one FAIL line was the rejected GPU-grid approach (c)'s vertex-error bound (p99 2.6 px vs 2): an approach-quality figure, not a broken run; demote it to a metric with the other quality bounds.
- 2026-12-03 — **P1.T6 first GUI run (RTX 4060 Ti, b6a4aa9288, `.local/vast/runs/cloud-gpu-20261204T010756Z`) found three viewer defects the engine bench cannot see:** (A) a remap after any warp knob change never lands (60 s timeout, every chain and size); (B) the lens → SplineWarp → STMap chain never lands its first mapping (and SplineWarp alone failed once at 100 shapes); (C) GUI-thread mapping at 500 shapes is 5.7–9.8 ms/frame vs the 2 ms budget (≈1.1 ms at 100), because the mapped copy is reassembled every pass. First-mapping landing otherwise 100–275 ms. Being fixed; the GUI bench reruns after. Earlier GUI-run issue: the staged VM checkout lacked Tests/gui, so the driver failed silently; the driver now reports driver errors.
- 2026-12-03 — GUI-run triage: (A) "remap never lands" is most likely the bench (its landing check only counted passes inside its own repaint calls; the probe log shows complete passes ~44/s after the nudge) — bench fixed; mapper now always signals a redraw when it drops a stale result. (C) steady-state GUI-thread mapping is now constant-time (reuses the assembled copy when nothing changed). (B) **open, serious:** with lens → SplineWarp → STMap the overlay is never drawn through a mapper and viewer paints grow from 0.35 s to 2–25 s over 40 min — violates "never stall the viewer"; per-pass probe diagnostics added for the next run. Also fixed: results mapped through an unsettled leg were cached as final; now drawn as pending and remapped once when the leg settles.
- 2026-12-04 — **P1.T6 GUI run without the teardown crash (0c980be663, `.local/vast/runs/cloud-gpu-20261204T165312Z`, RTX 5060 Ti).** The crash was a GPU region render reading a destroyed node's effect; regions now hold their effects. Every chain lands at 30, 100 and 500 shapes (B is fixed). Steady GUI-thread mapping ≤ 0.4 ms/frame at 500 (budget met). Misses: GUI-thread mapping while a remap is in flight 15–33 ms/pass at 500 (budget 2); remap after a nudge at 500: lens 220 ms, SplineWarp 664, STMap 523, all three 4.1 s (job map sum 31.8 s vs ~55 ms in the engine bench); cached warped redraw at 500 is 1.2–2.2x the no-warp path (budget +10%). Being fixed.
- 2026-12-04 — **P1.T6 GUI run after curve simplification and shared SplineWarp tiles (134437d0bb, `.local/vast/runs/cloud-gpu-20261204T203640Z`).** Remap compute fell 10–60x (all three warps at 500 shapes: job map sum 31.8 s → 0.5 s); GUI-thread mapping during a remap 15–33 → 2–9 ms/pass at 500 (budget 2); cached warped redraw at 500 is 84–124 ms vs 95 no-warp (lens within budget; SplineWarp, STMap and all three +12–30%). Landing latency regressed: 0.8–5.5 s at 500 and 7 s for all three at 30 shapes, far above compute, most likely from deferring landed results across ~100 ms passes. Being fixed.
- 2026-12-04 — **P1.T6 GUI run 3 (cb3767e0b1, `.local/vast/runs/cloud-gpu-20261204T225908Z`).** Landing is now close to compute: at 500 shapes lens 151 ms, STMap 386, SplineWarp 676, all three 742 (the mapper adds ≤ 170 ms after the last job). Cached warped redraw at 500 is 98–106 ms vs 124 no-warp (budget met). Steady GUI-thread mapping ≤ 0.3 ms (met). Still over: GUI-thread mapping during a remap 2–18 ms/pass at 500 (budget 2), SplineWarp jobs end ~550 ms after a nudge even at 30 shapes, lens landing 151 vs 50. The all-three 30-shape case waits ~3.8 s for a viewer render to abort (filed in the inbox, not this milestone's mapper).
- 2026-12-04 — **P1.T6 final GUI run and budget (user accepted the measured numbers).** 05b2bdc57d, `.local/vast/runs/cloud-gpu-20261205T021616Z`, 15/15 sections. At 500 shapes: remap catch-up lens 126 ms, STMap 336, SplineWarp 375, all three 461 (from 0.8–5.5 s); warped cached redraw p95 78–89 ms vs 100 no-warp (budget met); steady GUI-thread mapping ≤ 0.32 ms; GUI-thread mapping during a remap 2–5 ms/pass (≤ 1 ms at 100 shapes). The recorded budget is these numbers. The floor under every catch-up is the plain 500-shape Roto overlay redraw (~100 ms, with stalls even without a warp); the user asked for a follow-up in F25: M766 - Roto Overlay Draw Speed.
- 2026-12-04 — **Screenshots approved (user)** from 05b2bdc57d (lens, SplineWarp, STMap before/after drag; OFX CornerPin through lens). All tasks done.
- 2026-12-05 — Done: PR #541 merged into F25 as 5cc20e6c3d. Review gate run 47475587420 green (1258/1258, GUI 102/102); PR CI 47489259671 green after a rerun of the debug Tests link OOM (M768).
