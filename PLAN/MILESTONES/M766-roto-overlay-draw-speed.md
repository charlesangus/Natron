# M766 - Roto Overlay Draw Speed

Make the viewer's Roto overlay draw fast with many shapes. M435 - Overlays Deform Through Warps ran a GUI bench (cloud VM, RTX 5060 Ti, release AppImage, `.local/vast/runs/cloud-gpu-20261205T021616Z`). With no warp at all, the plain Roto overlay took about 100 ms per redraw (p95) with 500 shapes and 21 ms with 100. Each 100- and 500-shape section had 50–82 viewer stalls, the longest about 0.5 s. Every overlay change waits for a redraw, so this cost is also the floor under M435's warp catch-up times: lens 126 ms, SplineWarp 375 ms and all three warps 461 ms at 500 shapes. The user accepted those times on 2026-12-04 and asked for this follow-up in F25 - Overlay Flow.

The bench case is `overlay_warp` with chain `none`: one Roto node with **every shape and every point selected** (`tools/bench/gui/README.md`, "Overlays through warps"). M434's cache gives each selected shape its own draw list (`RotoCurveInteract::drawCurvesOverlay`), so this case draws about 500 lists per redraw. M766 is a member of F25 - Overlay Flow: it branches off and merges into `feature/f25-overlay-flow` after M435 has merged there. Until then, read the code from `origin/milestone/m435-overlays-deform-through-warps`; the line numbers below are from that branch.

## Scope

**In:**
- Profile the 500-shape Roto overlay redraw (GUI thread and GL) and remove the dominant costs. The suspects:
  - per-list GL state queries and setup: `NodeOverlayRenderer::draw` (`Gui/NodeOverlayRenderer.cpp` ~236) runs `glGetDoublev(GL_PROJECTION_MATRIX)` (~254) and `glPushAttrib`/`glPushClientAttrib` (~259) once per draw list, on both the plain path and the mapped path (`ViewerGL::drawOverlayDrawList` ~4582);
  - per-list draw calls and buffer binds;
  - the per-redraw signature walk over every shape (`RotoCurveInteract::drawCurvesOverlay` ~3821, `appendCurveItemSignature` ~3281), even when no list is rebuilt.
- Bring the 500-shape plain redraw well under 50 ms p95 on the bench VM, and remove the viewer stalls it causes, without changing what is drawn. The numeric targets are in Decisions.
- Re-run M435's `overlay_warp` GUI bench sections and M434's `overlay_draw` bench before and after, in one sitting.

**Out:**
- The warp mapping itself (M435 - Overlays Deform Through Warps).
- The ~6 s render abort through a CPU warp chain (M765 - Warp Chain Abort Latency).
- Selecting a Roto shape remapping every shape (noted by M435's last fixer: selection changes downstream hashes). It is in scope only if the profile shows it on the redraw path; otherwise P1.T2 files it.
- Merging several shapes' lists into one draw that would change the shadow/colour order between shapes (see Decisions).

**Edge cases:**
- Shapes with feathers, open curves, selected shapes (control points, tangents, feather bars) and a hovered feather bar draw exactly as before: the GUI script compares pixels before and after.
- Shapes whose points follow a track or an expression still redraw when the track or the expression's source moves, with no Roto knob change.
- Other overlays drawn in the same pass (a Transform handle, a Tracker, OFX interacts with raw GL) are unaffected by any GL state the Roto lists now share.
- HiDPI (`getScreenPixelRatio()` > 1: point and line widths) and the 1920x1080 minimum layout.
- The warped path: the cached warped redraw at 500 shapes must not get slower.

**Assumptions:**
- Unconfirmed: the cost is in the overlay draw path (state queries, per-list GL work and the per-shape signature walk), not in Roto's polygon generation. P1.T2's profile settles it, and the P2 tasks follow what it finds.

## Decisions

- 2026-12-04 — **Created from M435's budget review (user).** M435 closes on its measured numbers; this milestone takes the base overlay draw cost.
- 2026-12-04 — **Targets (planner, from the stub's "well under 50 ms"):** on the cloud bench VM with a release AppImage, `overlay_warp` chain `none`:
  - `overlay_warp_cached_overlay_p95_ms` ≤ 30 ms at 500 shapes (was 100.5) and ≤ 8 ms at 100 (was 20.8);
  - zero stalls (> 50 ms main-thread gaps) attributed to the none/100 and none/500 sections (were 50 and 82);
  - the warped cached redraw at 500 no worse than its last measurement (78–89 ms p95);
  - M434's `overlay_draw` within 10% of its baseline, with its no-upload-on-steady-redraw check still holding.

  If the profile shows 30 ms is out of reach without changing what is drawn, the planner puts the revised number to the user.
- 2026-12-04 — **Per-list shadow-then-colour order is kept (planner).** Today each list draws its 1-px shadow, then its colour. Drawing all shadows first would stop a later shape's shadow from covering an earlier shape's lines, which is a visible change. Sharing GL state across lists is allowed; reordering their passes is not.
- 2026-12-05 — **P1.T2 breakdown (500 shapes, all selected, warp none, cloud RTX 4060 Ti, release AppImage of 16b11ca04f, gate run 47518652530; bench `.local/vast/runs/cloud-gpu-20261205T135935Z`).** Per cached pass, median (p95): overlay 137.5 ms (144.1), 501 lists, 0 uploads.
  - (a) signature walk in `drawCurvesOverlay`: 36.7 ms, 27%;
  - (b) per-list GL setup: 2.8 ms, 2%;
  - (c) draw calls (renderer minus setup): 10.9 ms, 8%; closing `glFinish` 6.6 ms, 5%;
  - (d) everything else: 77.7 ms, 57%. Code reading (opus consultant) puts almost all of it in `RotoCurveInteract::drawOverlay`'s per-pass `computeSelectedCpsBBOX()` (`RotoCurveInteract.cpp` ~3889, ~2106), which re-reads every selected point's position, both tangents and feather plus the shape and layer transforms on every redraw; the host transform interact and ViewerTab per-node work are fixed and small. P2.T4 adds probe fields to confirm the split in the P3 bench rather than paying a separate gate and VM run now.
  - The earlier P1 bench on a81c150064 (`cloud-gpu-20261205T112618Z`, before the walk/setup/finish split) had overlay p50 109 ms, renderer 9.4 ms.
  - Profiled on the cloud VM with the bench's probe fields, not `profile_ops.sh` in natron-dev: llvmpipe would have distorted the GL share the split is about, and Docker was down after a host reboot. `RotoOverlayDrawSpeed_Test` passed in the gate (20.4 s) but remote ctest keeps only failing tests' output, so its printed medians were not captured; P2.T2 records before/after from local runs.
- 2026-12-05 — **Selection on the no-warp path:** it never remaps (mapping exists only for a non-empty chain). On the pass where the selection changes it rebuilds and re-uploads every run after the first changed shape, because run caches match by position (`OverlayDrawListPen.h` ~242) and selection splits runs. Unchanged redraws rebuild nothing. Filed to the inbox as follow-up rather than fixed here.
- 2026-12-05 — **Phase 2 replanned from the breakdown:** P2.T1 struck (2%); P2.T2 kept (27%); P2.T4 (probe fields for the rest of the pass) and P2.T5 (cache the selected-points box) added for (d).
- 2026-12-05 — **P2.T4 landed unbuilt (22d68e23f7, milestone/m766-roto-overlay-draw-speed).** Docker is down after a host reboot, so phase 2 is verified by one remote gate after P2.T5; the new fields are read in the P3 bench.
- 2026-12-05 — **P2.T2 landed unbuilt (ce8a52e88a).** `RotoDrawableItem::getOverlayTransformAtTime` memoises a shape's transform on the main thread, keyed on time, the shape's knob-change counter and each parent layer's new knob-change counter; it evaluates fully whenever a transform knob has an expression, link or driver, or the context composes transforms its own way (SplineWarp). It returns a matrix id that P2.T5 keys on. `getCurvesByRenderOrder()`'s copy and the per-shape lock/active checks were left (well under 1 ms together). Files beyond the task list: `RotoContextPrivate.h`, `RotoDrawableItem.{h,cpp}`, `RotoLayer.{h,cpp}`, `RotoCurveContext.h`, `SplineWarpContext.h`. Implementer's estimate is a 10–20 ms saving, possibly short of the walk's 36.7 ms share; the P3 bench measures it.
- 2026-12-05 — **P2.T5 landed (866ea78db6); phase 2 gated as one run (m766-p2gate1, with m434/m435 GUI scripts).** The box key is compared exactly: walk time, a held copy of `selectedCps`, each selected shape's held `BezierOverlayPolygons` pointer and its transform id. Unkeyable passes (a selected point with no curve or an unwalked shape) always recompute; shapes with expression-, link- or driver-driven transforms and SplineWarp shapes get a fresh transform id each pass, so they gain nothing. A gate failure reopens the P2 task it points at.
- 2026-12-05 — **Phase 2 verified.** Gate run 47546656783 (e3ef63dee0): 1259/1259 ctest, `m434_overlay_cache.py` and `m435_overlays_through_warps.py` green. `RotoOverlayDrawSpeed_Test` on the CI runner: first redraw 72.8 ms, unchanged redraw median 1.80 ms (was 2.34 ms after P2.T4 alone); P2.T3's bound is 8 ms (3× the 2.34 ms CI median — the dev host could not build today, so the runner's median stands in for it). `m766_roto_overlay_draw.py` (41e4d7fbf2) run from the M766 build (GUI run on 47546656783) and the F25-tip base build (47546393369, `base/m766-f25-tip` at 5cc20e6c3d): 0 differing pixels in all four states at scale 1; screenshots sent to the user. Scale 2 is not run: remote GUI jobs have no per-script `QT_SCALE_FACTOR`. The script grabs with 32f viewer textures because the 8-bit viewer path dithers with a per-run `rand()` seed (`ViewerInstance.cpp` ~5793), and waits for the stale cue before each grab. Its shapes are built before the Roto panel opens: with the panel open the dope sheet rebuilds every shape's rows per added shape (inboxed as a follow-up).
- 2026-12-05 — **P3 bench, one sitting (cloud RTX-class VM, `.local/vast/runs/cloud-gpu-20261205T205038Z`; base = F25 tip 5cc20e6c3d run 47546393369, M766 = run 47546656783; bench 955bd96eff→c1fc4d7179, every shape and point selected: 501 lists at 500).** `overlay_warp_cached_overlay` p95 ms, base → M766 (M766 p50 split: walk / renderer / closing glFinish):
  | case | base | M766 | split (M766 p50) | stalls base → M766 |
  |---|---|---|---|---|
  | none/100 | 27.4 | 10.6 | 0.95 / 1.66 / 6.55 | 52 → 12 |
  | none/500 | 88.0 | 45.8 | 12.6 / 8.8 / 20.9 | 84 → 57 |
  | lens/500 | 69.6 | 19.7 | 10.7 / 3.3 / 1.3 | 95 → 51 |
  | all/500 | 62.7 | 16.9 | 10.8 / 1.5 / 0.8 | 74 → 31 |
  | `overlay_draw` (100) | 0.042 | 0.040 | — | 0 → 1 |
  Box recompute is 0 ms on unchanged redraws; uploads stay 0. Targets: none/500 ≤ 30 ms **missed** (45.8); none/100 ≤ 8 ms **missed** (10.6); zero stalls **missed**; warped 500 no worse than 78–89 ms **met**; `overlay_draw` within 10% with no uploads **met**. The closing glFinish runs only under the probe: it times the GPU work the pass queued, so the main-thread cost of none/500 is about 22 ms p50; in `none` mode it is 20.9 ms against about 1 ms under lens/all at the same 501 lists, so it is likely not overlay geometry alone.
- 2026-12-05 — The bench's 500-shape setup took 66 min with the Roto panel open (dope sheet rebuilds per shape); it now builds with the panel closed (12dabbef48), picks the select-all tool directly (Q cycles tools) and checks the selection (481863ac17, c1fc4d7179).
- 2026-12-05 — **Targets missed: add a phase 4 (user).** The user chose another phase to attribute the 20.9 ms of GPU work in `none` mode, cut the walk (12.6 ms) and renderer (8.8 ms) at 500, and attribute the stalls, then bench again; the original targets stand. The user approved the four draw-check screenshots (0 differing pixels from base).
- 2026-12-05 — **Phase 4 planned (opus consultant).** Probe logs: the none-mode closing glFinish is about 43 µs of GPU per shape on the plain (matrix) path only, whatever the list count (warped path 0.1–1.3 ms), so it is not per-list overhead or the viewer image; the cause is still to be named (T1/T2). Bench stalls at none/500 are 230–266 ms main-thread gaps around hover moves: `RotoCurveInteract::onOverlayPenMotion` hit-tests every selected shape with full transform evaluations, not drawing. **PM call:** hover hit-testing (P4.T6) is in scope, because the zero-stalls target the user kept cannot be met without it. The GUI walk (~12 ms at 500) is ~7× the headless redraw (1.8 ms on CI); T1 splits it before T3 tunes it.
- 2026-12-06 — **P4.T2 attribution sitting** (`.local/vast/runs/cloud-gpu-20261206T011134Z/out/{full,noshadow,nosmooth,nodash}`, RTX 5060 Ti, P4.T1 AppImage ca5a36f8f7, 500 shapes, p50 per pass unless marked).

  | run | overlay p95 | closing finish | GPU lists | renderer CPU | walk | vertices | draw calls | stalls (count / max) | pen p50 / p95 |
  |---|---|---|---|---|---|---|---|---|---|
  | none | 45.3 | 20.0 | 33.5 | 8.5 | 12.8 | 3,770,116 | 48,518 | 55 / 266.8 | 160.8 / 198.2 |
  | lens | 20.3 | 1.3 | 0.84 | 3.3 | 12.5 | 46,935 | 17,746 | 52 / 249.2 | 191.0 / 203.0 |
  | none, noshadow | 47.1 | 19.6 | 33.5 | 9.2 | 13.2 | 3,770,116 | 48,518 | 55 / 277.5 | 158.9 / 196.9 |
  | none, nosmooth | 26.0 | 1.6 | 14.4 | 8.7 | 11.8 | 3,770,116 | 48,518 | 39 / 239.5 | 160.2 / 197.5 |
  | none, nodash | 56.5 | 31.1 | 44.4 | 8.4 | 12.5 | 4,860,092 | 48,518 | 76 / 301.6 | 165.7 / 208.1 |

  - **GPU cause named: vertex load on the plain path, made expensive by smooth lines.** The plain (matrix) path sends 3.77 M vertices per pass (~7,500 per small square) against 47 K on the warped path for the same shapes, an 80× gap; GPU list time is 33.5 ms against 0.84 ms. Turning smoothing off cuts GPU time to 14.4 ms and the closing finish to 1.6 ms, but leaves the vertex count, so smoothing multiplies a vertex count that is wrong to begin with. The shadow costs nothing measurable (noshadow is unchanged). Drawing dashes solid adds vertices (4.86 M), so the dash pattern is not the source. T5 takes the raster/vertex branch: find why the plain path's lists carry ~80× the warped path's vertices for the same curves and draw what the warped path draws, pixel-identical.
  - **Walk:** 12.8 ms = select 2.8 + signature 6.6 + key 1.5 + dispatch 0.35 + rest; 28% of the overlay p95. **T3 stays.**
  - **Renderer CPU:** 8.5 ms with 48.5 K draw calls, unchanged when smoothing (the GPU backlog) is off, so it is CPU, not backlog; 19% of the overlay p95, setup 1.4 ms of it. **T4 stays.**
  - **Hover:** pen motion p50 161 ms, p95 198 ms, almost all in Roto hover handling (`roto_hover_ms`); every stall over 200 ms overlaps one. **T6 stays** (committed 2b6246fb6a, gating).
  - `samples` read 4294967295 on every pass: the GL_SAMPLES_PASSED read fails on this driver. Not needed for the cause above; left as is.

- 2026-12-06 — **P4.T5 cause and the pixel-identical cut.** The plain path tessellates every cubic at a fixed 100 points (`ROTO_BEZIER_EVAL_ITERATIVE`) and drew lines as GL_LINES pairs: 7,540 vertices per 24-point bench shape (curve 4,752, dashed feather 2,572, selected points 216). The warped path is not a pixel-equal reference: `mapPolyline` simplifies to 1/16 of the map tolerance. The shadow pass draws nothing for Roto (no pen turns it on). Fix 1be7e3942c: joined segments go out as GL_LINE_STRIP runs in one `glMultiDrawArrays` per batch, ~3,953 vertices per shape (~1.98 M at 500), same segments, pixel-identical by the GL rasterization rules. **User (2026-12-06):** bench the strips first (P4.T7); only if GPU time still misses the targets, come back with adaptive tessellation (about one point per 4 screen pixels; slightly different anti-aliased curves, new references for approval).
- 2026-12-06 — **Phase 4 code gated** (run 47594436558, 4cc80e1c65): full suite 1260/1260, m766/m434/m435 GUI scripts green, the four m766 screenshots byte-identical to the base references. T6 2b6246fb6a: hover median 5.8 ms over 1,891 positions at 500 selected shapes (exact path 18.3 ms, max 50.4 vs 70.8), results identical to the exact path. T3 6b2af9e7d6: unchanged headless redraw median 1.19 ms (was 1.8 ms on CI after P2). T4 4cc80e1c65: one renderer state setup per Roto pass. T5 1be7e3942c: line strips. P4.T7 sitting queued (job m766-p7bench1, base = P3 base AppImage).
- 2026-12-06 — **P4.T7 sitting** (`.local/vast/runs/cloud-gpu-20261206T052704Z/out/{base,m766}`, RTX 5060 Ti; base = P3 base AppImage, m766 = run 47594436558 at 4cc80e1c65). p95 / p50 redraw ms, stalls (count / max ms), pen p50 ms:

  | case | base p95 | M766 p95 | M766 walk / renderer / finish / GPU lists | vertices | stalls base → M766 | pen |
  |---|---|---|---|---|---|---|
  | none/100 | 20.7 | 10.3 | 0.58 / 0.63 / 8.2 / 8.1 | 386,502 | 10 / 72 → 2 / 88 | 4.2 |
  | none/500 | 63.4 | 46.9 | 6.1 / 3.3 / 35.9 / 39.6 | 1,931,702 | 81 / 255 → 45 / 130 | 22.4 |
  | lens/500 | 60.0 | 22.2 | 6.6 / 1.3 / 11.0 / 10.2 | 42,198 | 92 / 251 → 14 / 85 | 23.6 |
  | all/500 | 52.4 | 15.6 | 6.6 / 0.59 / 6.3 / 5.3 | 17,056 | 64 / 298 → 14 / 111 | 2.9 |
  | overlay_draw (5 cases, p95) | 2.4 / 14.7 / 13.4 / 11.3 / 0.82 | 2.3 / 16.7 / 10.0 / 9.3 / 0.84 | | | 3 → 1 | |

  Targets: none/500 ≤ 30 **missed** (46.9); none/100 ≤ 8 **missed** (10.3); zero stalls **missed** (45 at none/500). CPU is now small; the remainder is GPU time on smoothed line segments: the strips halved vertices (3.77 M → 1.93 M) but GPU list time did not fall (33.5 → 39.6 ms), so the cost is per smoothed segment. **User (2026-12-06): adaptive curves** — the Roto overlay tessellates adaptively (about one point per 4 screen pixels, close to what the warped path draws); new reference screenshots go to the user for approval; then re-bench (P4.T8, P4.T9).
- 2026-12-06 — **P4.T8 adaptive curves** (5691f61d7b; gate run 47614746474 green apart from an unrelated `VolumeRenderCycles.TheStageRateScalesTheVelocity` failure that passed on rerun and on the previous gate). Overlay polygons use points = clamp(control-polygon screen length / (4 × pixel size), 4, 100) per segment, through the existing `-1` adaptive mode with a `BezierSegmentDensity`; pixel size quantised to powers of √2 and keyed into the polygon cache. Headless: unchanged redraw median 1.22 ms, hover median 4.4 ms. About 19K pixels per view differ from the base references, at most 12.5% per channel, along curve edges. **User approved the adaptive screenshots as the new references (2026-12-06).** Known gap: zoom from a downstream linear transform (drawn through the GL modelview) is not counted in the point density, so under a 2× downstream scale-up curves get about one point per 8 screen pixels (filed to the inbox).
- 2026-12-06 — **P4.T9 re-bench** (`.local/vast/runs/cloud-gpu-20261206T120106Z/out/m766`, RTX 5060 Ti, 5691f61d7b; base numbers from P4.T7):

  | case | base p95 | P4.T7 p95 | now p95 | walk / renderer / finish / GPU lists | vertices | stalls (count / max) | pen p50 |
  |---|---|---|---|---|---|---|---|
  | none/100 | 20.7 | 10.3 | **3.8** | 0.83 / 0.77 / 1.0 / 0.58 | 32,229 | 0 | 5.4 |
  | none/500 | 63.4 | 46.9 | **16.8** | 7.9 / 4.0 / 2.0 / 6.6 | 159,829 | 22 / 79 | 29.1 |
  | lens/500 | 60.0 | 22.2 | **13.7** | 9.2 / 1.6 / 1.3 / 0.83 | 42,008 | 26 / 94 | 31.9 |
  | all/500 | 52.4 | 15.6 | **13.1** | 8.5 / 0.71 / 0.83 / 0.37 | 17,053 | 15 / 125 | 3.8 (p95 32.4) |
  | overlay_draw (5 cases, p95) | 2.4 / 14.7 / 13.4 / 11.3 / 0.82 | | 0.65 / 1.6 / 5.8 / 7.1 / 0.68 | | | 3 | |

  Targets: none/500 ≤ 30 **met** (16.8); none/100 ≤ 8 **met** (3.8); zero stalls **missed**: every remaining stall at 500 shapes (50–125 ms) overlaps a pen motion whose Roto hover handling takes ~29–32 ms in the GUI, against a 4.4 ms headless median (`RotoHoverHitTest`). Being diagnosed before it goes to the user.
- 2026-12-06 — **Hover diagnosis (opus consultant).** The ~30 ms is the selected-tangent loop in `onOverlayPenMotion`, which tests `isNearbyTangent` on all 12,000 selected points (500 × 24) every move, about 2.4 µs each; P4.T6's box filter skipped curves, points and feather bars but not tangents. The headless test used 4-point squares (2,000 points), so it read 4.4 ms. Adaptive tessellation did not regress hover: the P4.T9 VM's CPU was ~30% slower on every move (Ryzen 9 3900X vs EPYC 7K62). **PM call:** P4.T10 box-filters the tangent loop per shape and makes the headless test match the bench; then P4.T11 re-benches.
- 2026-12-06 — **P4.T10 + P4.T11.** d498382044 (gate run 47649581960: 1261/1261, GUI scripts green, screenshots identical to the approved adaptive set; headless hover over 500 selected 24-point shapes median 3.1 ms). Re-bench `.local/vast/runs/cloud-gpu-20261206T135436Z/out/m766` (EPYC 7K62, same CPU as P4.T9): none/100 p95 4.5, stalls 0, pen p50 2.2; none/500 p95 17.0, stalls 18 (max 98), pen p50 15.0 / p95 20.9; lens/500 p95 14.9, stalls 8 (max 82), pen 16.4; all/500 p95 14.9, stalls 6 (max 124), pen 6.0. Redraw targets stay met; **zero stalls still missed**: remaining stalls are 55–124 ms, most overlapping a 15–21 ms pen motion, some overlapping none, and GUI hover (15 ms) is still ~5× the headless 3.1 ms. **PM call:** the user's standing rule (no viewer stalls as a known limitation) means attributing every remaining stall before putting it to the user (P4.T12).
- 2026-12-06 — **P4.T12 attribution (opus consultant, from `stalls.jsonl`/`overlay-draw.jsonl` of 20261206T140645Z).** none/500's 18 stalls: **A (14)** two hover cycles (pen + paint, ~30 ms each) with no stall-monitor beat between them; no single cycle runs past ~41 ms; the pen is ~15 ms because each empty-space hover does ~2,000 per-shape box lookups, each re-evaluating the overlay transform and `Bezier::hasTrackLinks()` (~192 mutex locks per shape). **B (3, plus 3 lens, 3 all)** and **C (no-pen: 2 lens, 2 all)**: `roto_bench.py:1524`/`:1533` re-parse the whole 2.2 MB `overlay-draw.jsonl` on the GUI thread inside the op window, a bench artifact. **D (1)** the first hover fills all 500 lazy handle boxes (44.8 ms pen). **PM call — P4.T13:** O(1) `hasTrackLinks`, one box lookup per shape per hover shared by the four hit stages, handle boxes filled with the polygons, and the bench parses its log after the events instead of inside the timed window (a measurement fix, not a pacing change); pen and lookup counters for the next sitting. Expected none/500 stalls 18 → 0 with ~10 ms margin.
- 2026-12-06 — **P4.T13 re-bench** (c76853117b; `.local/vast/runs/cloud-gpu-20261206T205358Z/out/m766`, EPYC 7K62 as P4.T9/T11). none/500 stalls 18 → 0, pen p50 15.0 → 1.6 ms (p95 1.7), box lookups 500 per hover; lens/500 8 → 0 (pen 1.9); all/500 6 → 0 (pen 1.1). Across all presets 33 → 2 stalls: all/100 one 64 ms with pen 0.4 ms (not hover), overlay/100 one 53 ms overlapping a single 15 ms roto hover (p95 0.45). The previous sitting had a similar lone ~53 ms stall in overlay/30 instead, so these move between presets. P4.T13 verify (none/500 stalls 0) met.
- 2026-12-06 — **Remaining two lone stalls (user):** merge PR #596 into F25 once CI is green; the two lone 53–64 ms stalls go to a follow-up milestone outside F25 as a possible flake (filed to the inbox).

## Phase 766.1: Measure

- [x] M766.P1.T1 — Split the overlay pass timing and add a headless 500-shape redraw test
  - files: `Engine/OverlayDrawProbe.{h,cpp}`, `Gui/ViewerGL.cpp`, `Gui/NodeOverlayRenderer.{h,cpp}`, `tools/bench/gui/roto_bench.py`, `tools/bench/gui/README.md`, new `Tests/RotoOverlayDrawSpeed_Test.cpp`, `Tests/CMakeLists.txt`
  - approach:
    - **Probe fields.** Add three fields to each probe pass line: `lists` (`drawOverlayDrawList` calls in the pass), `renderer_ms` (wall time inside `NodeOverlayRenderer::draw`, uploads included) and `uploads` (uploads in the pass). Gather them in `ViewerGL::drawOverlayDrawList` (~4582) only when `OverlayDrawProbe::instance()` is set, so an unprobed run pays nothing. `roto_bench.py` spreads them like `overlay_warp_cached_overlay` (~1354), as `overlay_warp_cached_lists` / `_renderer_ms` / `_uploads`, and the README documents them.
    - **Headless test.** `Tests/RotoOverlayDrawSpeed_Test.cpp` copies the `RecordingViewport` and fixture of `Tests/RotoCurvesOverlayCache_Test.cpp`. It makes 500 squares with feather (`RotoContext::makeSquare`), selects every shape and every control point as the bench does, and times `RotoCurveInteract::drawCurvesOverlay`:
      - the first (building) redraw, once;
      - the unchanged redraw, as the median of 20.

      It prints both with `std::cout` and asserts `curvesOverlayRebuildCount()` does not change on unchanged redraws. The first bound is generous (unchanged redraw median ≤ 200 ms) and catches only pathologies; P2.T3 tightens it.
  - verify: `RotoOverlayDrawSpeed_Test` passes, and its printed medians go into `## Decisions`. `RotoCurvesOverlayCache_Test` and `NodeOverlayRenderer_Test` still pass. A short local `tools/bench/gui/run.sh --xvfb --preset overlay-warp --overlay-warp none --overlay-warp-shapes 500` writes the new fields to its jsonl.
  - size: M

- [x] M766.P1.T2 — Profile the 500-shape redraw and record the breakdown
  - files: `PLAN/MILESTONES/M766-roto-overlay-draw-speed.md` (`## Decisions`) in the plan worktree; no code
  - approach:
    - Run `tools/bench/gui/profile_ops.sh --ops overlay_warp` in natron-dev against a local release build. Use `ROTO_BENCH_OVERLAY_WARP=none ROTO_BENCH_OVERLAY_WARP_SHAPES=500`, and `--host` with `eu-stack` if the container sampler cannot attach (`-u root --privileged`). llvmpipe inflates GL time, so read the GL share from P1.T1's `renderer_ms` and `lists` fields rather than wall clock.
    - Record the split of one 500-shape redraw between:
      - (a) the signature walk in `drawCurvesOverlay`/`appendCurveItemSignature`, including `Bezier::getOverlayPolygons` (`Engine/Bezier.cpp` ~3760) validation, knob reads and `getCurvesByRenderOrder()`;
      - (b) per-list GL setup in `NodeOverlayRenderer::draw`;
      - (c) draw calls;
      - (d) anything else in `ViewerTab::drawOverlays` (`Gui/ViewerTab20.cpp` ~94) or `ViewerGL::drawOverlay` (~763).
    - Say whether selecting a shape remaps or rebuilds every shape on the plain redraw path. If it does not, add an inbox item for it rather than fixing it here.
    - Mark which of P2.T1 and P2.T2 apply. A task whose share is under 10% of the redraw is struck with the reason.
  - verify: `## Decisions` has a dated entry with the a–d breakdown in ms and %, the profile output path, the selection-remap finding, and the P2 tasks kept.
  - size: M

## Phase 766.2: Faster redraw

- [x] ~~M766.P2.T1 — One GL state setup per run of draw lists~~ — struck 2026-12-05: GL setup is 2.8 ms of a 137.5 ms redraw (2%), under the 10% rule
  - files: `Engine/OverlaySupport.h`, `Gui/ViewerGL.{h,cpp}`, `Gui/ViewerGLPrivate.h`, `Gui/NodeOverlayRenderer.{h,cpp}`, `Engine/RotoCurveInteract.cpp`, `Tests/NodeOverlayRenderer_Test.cpp`
  - approach:
    - **Batch API.** Add `OverlaySupport::beginDrawListBatch()` / `endDrawListBatch()` (virtual, no-op by default). They promise that between the two calls the caller issues only `drawOverlayDrawList` calls, with no raw GL. `RotoCurveInteract::drawCurvesOverlay` (~3821) brackets its run loop and the extras list with them.
    - **ViewerGL.** `ViewerGL` implements the batch: at begin it queries the projection, viewport size, pixel scale and screen pixel ratio once and pushes the attribute and client-attribute state and the common enables. At end it pops them.
    - **NodeOverlayRenderer.** It gets a `draw(list, state, viewport, const PassState* pass)` overload. With a pass, it skips its own `glGetDoublev` (~254), `glPushAttrib`/`glPushClientAttrib` (~259) and the common enables, and uses the pass's values. Each list still draws its shadow pass then its colour pass, and per-batch point and line widths and smoothing are still set per batch. Without a pass (other overlays, OFX, HostOverlay), behaviour is unchanged.
    - **Mapped path.** The mapped path in `ViewerGL::drawOverlayDrawList` keeps its per-list `glPushMatrix`/`glLoadMatrixd` of the mapping modelview inside the batch. `setOverlayMapping`'s queries (~4652–4656) are once per node already.
    - **Probe.** Expose a test counter of renderer state setups.
  - verify: new `NodeOverlayRendererTest` cases (offscreen context, as the fixture does) check that:
    - 500 lists drawn inside one batch make exactly 1 state setup, and 500 without a batch make 500;
    - three overlapping lists with shadows, drawn into an FBO with and without a batch, read back identical RGBA bytes.

    `RotoCurvesOverlayCache_Test` and `m434_overlay_cache.py` stay green.
  - size: L

- [x] M766.P2.T2 — Cheaper per-redraw walk over unchanged shapes
  - files: `Engine/RotoCurveInteract.{h,cpp}`, `Engine/Bezier.{h,cpp}` (only if `getOverlayPolygons` validation dominates), `Tests/RotoCurvesOverlayCache_Test.cpp`, `Tests/RotoOverlayDrawSpeed_Test.cpp`
  - approach:
    - Remove the top CPU items P1.T2 names in the signature walk, keeping the per-run signature semantics that `RotoCurvesOverlayCache_Test` pins.
    - Candidates seen in the code:
      - `getCurvesByRenderOrder()` copying a `std::list` every redraw;
      - per-shape `dynamic_cast`s;
      - knob reads that are constant for the redraw (`isFeatherVisible`, `selectedTool`, pixel-scale terms) being repeated per shape;
      - `Bezier::getOverlayPolygons` recomputing `getTransformAtTime` and the track-link hash just to validate its cache (~3768–3779);
      - `isLockedRecursive` / `isGloballyActivated` walking parent layers per shape.
    - Any cache must stay correct for points that move without a Roto knob change: track links, expressions and time changes. Never key a skip on "no Roto knob changed".
  - verify:
    - A new `RotoCurvesOverlayCacheTest.TrackLinkedPointMoveRebuildsItsList` checks that moving the linked track redraws the shape's list with the new point position.
    - The existing cache tests pass.
    - `RotoOverlayDrawSpeed_Test`'s unchanged-redraw median drops by at least the share P1.T2 attributed to (a), within 20%. Record before and after.
  - size: L

- [x] M766.P2.T4 — Probe the selected-points box, the tools overlay and the host overlay
  - files: `Engine/OverlayDrawProbe.{h,cpp}`, `Engine/RotoCurveInteract.cpp`, `Engine/EffectInstance.cpp`, `tools/bench/gui/roto_bench.py`, `tools/bench/gui/README.md`
  - approach:
    - Add three probe pass fields, gathered only when `OverlayDrawProbe::instance()` is set, following `noteWalk` (`RotoCurveInteract.cpp` ~3868): `bbox_ms` around the `computeSelectedCpsBBOX()` call in `RotoCurveInteract::drawOverlay` (~3890); `tools_ms` for the rest of `RotoCurveInteract::drawOverlay` (~3883–3909) minus the renderer time spent inside it; `host_ms` around the host overlay draw in `EffectInstance.cpp` (~5088–5090).
    - `roto_bench.py` spreads them as `overlay_warp_cached_bbox_ms` / `_tools_ms` / `_host_ms` like the other split fields (~1184), and `other` subtracts them too, so `other` should fall near zero. The README documents them.
  - verify: `RotoOverlayDrawSpeed_Test` and `RotoCurvesOverlayCache_Test` pass; `python3 -m py_compile tools/bench/gui/roto_bench.py`; a short local `tools/bench/gui/run.sh --xvfb --preset overlay-warp --overlay-warp none --overlay-warp-shapes 100` writes the three fields to its jsonl.
  - size: M

- [x] M766.P2.T5 — Cache the selected-points box across unchanged redraws
  - files: `Engine/RotoCurveInteract.{h,cpp}`, `Tests/RotoCurvesOverlayCache_Test.cpp`, `Tests/RotoOverlayDrawSpeed_Test.cpp`
  - approach:
    - In `drawCurvesOverlay`, hash the time, the identity or generation of `selectedCps`, and, for each shape owning a selected point, its `BezierOverlayPolygons` pointer, which the walk already holds (`hold.polygons`, ~3814). Pointer identity already stands for time, geometry and GUI-edit generations, track-link hash and transform (`Bezier.cpp` ~3779), as the curve-list cache relies on.
    - `RotoCurveInteract::drawOverlay` calls `computeSelectedCpsBBOX()` only when that hash changed. Event-handler callers keep calling it directly.
    - If P2.T2 adds a context-wide transform generation, key on it too.
    - The box values are unchanged, so the overlay stays pixel-identical.
  - verify: new `RotoCurvesOverlayCacheTest` cases: moving the shape's transform knob, moving a selected point, moving a linked track and changing time each update the box; an unchanged redraw does not recompute it (test counter). Existing cache tests pass. `RotoOverlayDrawSpeed_Test`'s unchanged-redraw median drops; record before and after in `## Decisions`.
  - size: L

- [x] M766.P2.T3 — Tighten the headless bound and add the GUI draw check
  - files: `Tests/RotoOverlayDrawSpeed_Test.cpp`, new `Tests/gui/m766_roto_overlay_draw.py`
  - approach:
    - **Headless bound.** Set the unchanged-redraw bound to 3× the post-P2 dev-host median, rounded up to whole ms. Generous for CI runners, but it catches a return of the per-shape costs.
    - **GUI script.** Follow `Tests/gui/m434_overlay_cache.py`. Read → Roto with:
      - a closed shape with feather,
      - an open curve,
      - a selected shape with its control points and tangents showing,
      - a shape whose feather bar is hovered, by synthesised mouse move,
      - 500 extra small squares for load.

      The script checks the steady-redraw `natronOverlayUploads` counter as m434 does.
    - **Screenshots and comparison.** It grabs the viewer at 1920x1080. When `M766_REFERENCE_DIR` is set, it compares each grab with the same-named PNG there (QImage, PySide6) and fails on any differing pixel. A second run with `QT_SCALE_FACTOR=2` covers HiDPI.
    - **Reference run.** Record references by running the script on the F25 tip before M766 (`M766_REFERENCE_DIR` unset; it writes the PNGs to `NATRON_GUI_TEST_OUT`).
  - verify: under Xvfb, the script on the base build writes the references. On the M766 build with `M766_REFERENCE_DIR` set, it passes at scale 1 and 2 with 0 differing pixels. The screenshots are sent to the user.
  - size: M

## Phase 766.3: Bench

- [x] M766.P3.T1 — Before/after GUI bench in one sitting
  - files: `PLAN/MILESTONES/M766-roto-overlay-draw-speed.md` (`## Decisions`); results under `.local/vast/runs/`
  - approach:
    - **AppImages.** Get two release AppImages: the base (F25 tip without M766, from its last gate run with `--appimage`) and M766's gate AppImage.
    - **Runs.** On one cloud GPU VM (cloud-gpu skill, one VM at a time), run in one command:
      - `tools/bench/gui/run.sh --host --preset overlay-warp --overlay-warp none,lens,all --overlay-warp-shapes 100,500`;
      - `tools/bench/gui/run.sh --host --preset overlay`.

      Run both for each AppImage, back to back. Wait on each run's `.done` marker. Keep the whole sitting within about 30 minutes by trimming reps or chains, never by dropping the none/500 case.
    - **Results.** Compare with `tools/bench/gui/compare.py`. Record against the Decisions targets:
      - p95 cached redraw, stalls, `lists`, `renderer_ms` and `uploads` per section;
      - the warped catch-up times at 500 shapes.

      Any target missed goes to the user with the numbers.
  - verify: `## Decisions` has a dated entry with both runs' paths, a before/after table for none/100, none/500, lens/500, all/500 and `overlay_draw`, and each target marked met or missed.
  - size: M

## Phase 766.4: Remaining redraw and hover cost

- [x] M766.P4.T1 — Probe GPU time, raster and vertex load, the walk's parts and hover handling
  - files: `Engine/OverlayDrawProbe.{h,cpp}`, `Gui/ViewerGL.cpp`, `Gui/NodeOverlayRenderer.{h,cpp}`, `Engine/RotoCurveInteract.cpp`, `Gui/ViewerTab20.cpp`, `Tests/NodeOverlayRenderer_Test.cpp`, `tools/bench/gui/roto_bench.py`, `tools/bench/gui/README.md`
  - approach: only when the probe is on. GL_TIMESTAMP queries (`glQueryCounter`) at pass start, around the Roto lists and at pass end, read after the closing glFinish (`ViewerGL.cpp` ~912), give `gpu_lists_ms` / `gpu_other_ms`; GL_SAMPLES_PASSED gives `samples`. The renderer counts drawn `vertices` and `draw_calls`. The walk splits into `walk_select_ms` (`getCurvesOverlaySelection`), `walk_sig_ms`, `walk_dispatch_ms` (in `drawOverlayDrawList` outside the renderer), `walk_key_ms` (`keySelectedCpsBox`) and `walk_extras_ms`. Each pen motion logs a `pen` record with `pen_ms` and `roto_hover_ms` (`notifyOverlaysPenMotion`, `ViewerTab20.cpp` ~661). An attribution switch `NATRON_OVERLAY_PROBE_GL=noshadow|nosmooth|nodash`, honoured only with the probe on. `roto_bench.py` spreads the fields and lists stalls beside pen records.
  - verify: a new `NodeOverlayRendererTest` case checks vertex and draw counts for a known list; `RotoOverlayDrawSpeed_Test` and `RotoCurvesOverlayCache_Test` pass; `py_compile roto_bench.py`; remote gate with `--gui` (m434/m435/m766 scripts green, 0 differing pixels with the probe off).
  - size: M

- [x] M766.P4.T2 — Attribution sitting on the cloud VM
  - files: `PLAN/MILESTONES/M766-roto-overlay-draw-speed.md` (`## Decisions`); results under `.local/vast/runs/`
  - approach: one VM, T1's AppImage. `run.sh --host --preset overlay-warp --overlay-warp none,lens --overlay-warp-shapes 500`, then none/500 again under each `NATRON_OVERLAY_PROBE_GL` value. Record GPU ms, samples and vertices for the plain vs warped paths, the walk sub-split, and pen_ms per stall. Name the GPU cause and pick T5's branch.
  - verify: dated Decisions entry with the numbers, the named GPU cause, the hover cost per move, and which of T3–T6 stay (10% rule).
  - size: M

- [x] M766.P4.T3 — One transform and selection evaluation per shape per pass
  - files: `Engine/RotoCurveInteract.{h,cpp}`, `Engine/Bezier.{h,cpp}`, `Engine/RotoDrawableItem.{h,cpp}`, `Tests/RotoCurvesOverlayCache_Test.cpp`, `Tests/RotoOverlayDrawSpeed_Test.cpp`
  - approach: keep `CurvesOverlaySelection` across passes, keyed on a selection/hover/drag generation bumped by every mutation of `selectedItems`, `selectedCps`, `featherBarBeingHovered/Dragged` and `tangentBeingDragged` (`RotoCurveInteract.cpp` ~3277). Evaluate `getOverlayTransformAtTime` once per shape in the walk and pass the matrix and id to a `getOverlayPolygons` overload (`Bezier.cpp` ~3767) and to `keySelectedCpsBox` (~3874); replace the `selectedCps` list compare (~3877) with the generation. Read active/locked/colour under one lock per shape; skip the per-point `isLinkedToTrack` loop when `hasTrackLinks()` is false. Track links, expressions and time still invalidate.
  - verify: new cache tests (select/deselect a point, hover and drag a feather bar, move a linked track each rebuild the right list); existing cache tests pass; `RotoOverlayDrawSpeed_Test` median before/after in Decisions.
  - size: L

- [x] M766.P4.T4 — One renderer state setup per Roto pass and no redundant per-batch state
  - files: `Engine/OverlaySupport.h`, `Gui/ViewerGL.{h,cpp}`, `Gui/ViewerGLPrivate.h`, `Gui/NodeOverlayRenderer.{h,cpp}`, `Engine/RotoCurveInteract.cpp`, `Tests/NodeOverlayRenderer_Test.cpp`
  - approach: struck P2.T1's batch API (begin/end around `drawCurvesOverlay`'s run loop; one projection query and attrib push per batch; per-list shadow-then-colour kept), plus a pass-wide shadow of smoothing, width and pointer state so unchanged `glEnable`/`glLineWidth`/`glPointSize` calls are skipped. Kept only if T2 shows plain-path renderer time is not just GPU backlog.
  - verify: setup-count and FBO pixel-identity cases in `NodeOverlayRendererTest`; `m434_overlay_cache.py` green.
  - size: L

- [x] M766.P4.T5 — Remove the plain path's GPU cost named in T2
  - files: per T2 (likely `Gui/NodeOverlayRenderer.cpp`, `Gui/ViewerGL.cpp`, `Engine/OverlayDrawList.cpp`)
  - approach: a state or sync difference from the warped path → make the plain path issue what the warped path issues. Raster/vertex load (dash expansion, smooth lines, shadow) → draw fewer vertices without changing pixels (e.g. merge consecutive dash segments into one GL_LINES batch per list). No pixel-identical cut → record the floor and put a revised target to the user.
  - verify: `m766_roto_overlay_draw.py` 0 differing pixels against base references; NodeOverlayRenderer FBO identity case; gate green.
  - size: L

- [x] M766.P4.T6 — Cheap hover hit-testing at 500 selected shapes
  - files: `Engine/RotoCurveInteract.{h,cpp}`, `Engine/RotoCurveContext.cpp`, `Engine/Bezier.{h,cpp}`, new `Tests/RotoHoverHitTest_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: in `onOverlayPenMotion` (~4650–4770), `isNearbyBezier` (`RotoCurveContext.cpp` ~690), `isPointOnCurve` (`Bezier.cpp` ~1746) and `isNearbyFeatherBar` (~2668), use the memoised overlay transform instead of `getTransformAtTime`, and reject shapes whose cached `BezierOverlayPolygons` curve/feather box plus tolerance (and feather-bar length) misses the cursor. Hit order and results unchanged.
  - verify: the new test checks the hover result over a grid of positions on 500 selected shapes matches the unfiltered result, and the pen-motion median is ≤ 10 ms on CI; cache tests pass.
  - size: L

- [x] M766.P4.T7 — Before/after GUI bench in one sitting
  - files: `PLAN/MILESTONES/M766-roto-overlay-draw-speed.md` (`## Decisions`); results under `.local/vast/runs/`
  - approach: as P3.T1. Base = F25 tip AppImage, M766 = phase 4 gate AppImage, both `--preset overlay-warp --overlay-warp none,lens,all --overlay-warp-shapes 100,500` and `--preset overlay` on one VM, back to back, about 30 min, never dropping none/500. Compare with `compare.py`.
  - verify: dated Decisions entry with both run paths; before/after table (none/100, none/500, lens/500, all/500, `overlay_draw`) with p95, walk/renderer/finish/gpu split, lists, uploads, stalls and pen_ms; each target marked met or missed; misses go to the user.
  - size: M

- [x] M766.P4.T8 — Adaptive curve tessellation for the Roto overlay
  - files: `Engine/Bezier.{h,cpp}` (`getOverlayPolygons`, `bezierSegmentEval`, `ROTO_BEZIER_EVAL_ITERATIVE`), `Engine/RotoCurveInteract.cpp`, `Tests/RotoCurvesOverlayCache_Test.cpp`, `Tests/RotoOverlayDrawSpeed_Test.cpp`, `Tests/gui/m766_roto_overlay_draw.py`
  - approach: overlay polygons use an adaptive point count per cubic segment from its screen-space length (about one point per 4 screen pixels, a small floor and cap), keyed into the polygon cache by the pixel scale so zooming rebuilds them; renders, masks and hit-testing keep their own evaluation. Dashed feather spacing stays the same on screen.
  - verify: cache tests pass (zoom rebuilds, unchanged redraw does not); a new case checks a segment's point count follows its screen length; gate green with `m766/m434/m435` GUI scripts; the new screenshots are sent to the user, approved, and become the references.
  - size: L

- [x] M766.P4.T9 — Re-bench after adaptive curves
  - files: `PLAN/MILESTONES/M766-roto-overlay-draw-speed.md` (`## Decisions`)
  - approach: as P4.T7, M766 only against the P4.T7 base numbers, same VM type.
  - verify: dated table and each target marked met or missed; misses go to the user.
  - size: M

- [x] M766.P4.T10 — Box-filter the selected-tangent hover loop
  - files: `Engine/Bezier.{h,cpp}`, `Engine/RotoCurveInteract.{h,cpp}`, `Tests/RotoHoverHitTest_Test.cpp`
  - approach: a handle box (every control and feather point with both handles, as `isNearbyTangent` reads them) cached in `BezierOverlayPolygons`; the tangent loop walks selected points per shape and skips shapes whose box misses the cursor by the tangent tolerance; exact path when no box.
  - verify: a 500 × 24-point all-selected fixture; an empty-space hover makes 0 `isNearbyTangent` calls; filtered and exact results (including the cursor) match over a grid including handles and just outside each box; gate green.
  - size: L

- [x] M766.P4.T11 — Re-bench after the tangent filter
  - files: `PLAN/MILESTONES/M766-roto-overlay-draw-speed.md` (`## Decisions`)
  - approach: as P4.T9; record the VM's CPU model.
  - verify: dated table; stalls target met or missed; a miss goes to the user.
  - size: M

- [x] M766.P4.T12 — Attribute the remaining stalls at 500 shapes
  - files: `PLAN/MILESTONES/M766-roto-overlay-draw-speed.md` (`## Decisions`); data under `.local/vast/runs/cloud-gpu-20261206T135436Z/out/m766`
  - approach: line up `stalls.jsonl`, the overlay pass records and the pen records in the none/500 op window; name what fills each stall beyond the pen and redraw time, and why GUI hover costs ~5× headless.
  - verify: a dated entry naming the cause of each stall class with numbers, and the fix or the question for the user.
  - size: M

- [x] M766.P4.T13 — Cheaper hover lookups, eager handle boxes, bench parse outside the window
  - files: `Engine/Bezier.{h,cpp}`, `Engine/BezierCP.{h,cpp}`, `Engine/RotoCurveInteract.{h,cpp}`, `Engine/RotoCurveContext.cpp`, `Tests/RotoHoverHitTest_Test.cpp`, `tools/bench/gui/roto_bench.py`, `tools/bench/gui/README.md`
  - approach: per P4.T12's entry.
  - verify: hover results identical (existing comparison tests); an empty-space hover median in the 24-point test; gate green; re-bench none/500 stalls 0.
  - size: L

**Verification gate:** a remote release build of the F25 lane is green, with these ctest tests passing: `RotoOverlayDrawSpeed_Test`, `RotoCurvesOverlayCache_Test` (including `TrackLinkedPointMoveRebuildsItsList`), `NodeOverlayRenderer_Test` (the batch setup-count and pixel-identity cases), `OverlayPointMap_Test` and `OverlayPath_Test`, plus the full suite. The remote gate with `--gui` runs `m766_roto_overlay_draw.py` (0 differing pixels against the base references, scale 1 and 2), `m434_overlay_cache.py` and `m435_overlays_through_warps.py` green. P3.T1's sitting shows that the Decisions targets are met (or the user accepts the revised numbers), and the user approves the screenshots.
