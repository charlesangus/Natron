# M798 - Forest Scale Viewer Benchmark: report

The 3D viewer (USD/Hydra Storm) was benchmarked on a synthetic 10^12-triangle instanced forest and on Island. There is no pass bar. The results are below, and the findings become the follow-up milestones at the end.

**Headline:**
- **Forest:** BBox is the only valid draw, at 114-141 fps over three samples.
  - Full fails. On an RTX 3090, Storm presents an empty image: no trees and no terrain. Its GPU timer returns garbage, and Storm's later passes in the same session are spoiled. This happened in all four Full runs.
  - Budgeted is not a valid geometry draw either. The budget counts only proxy and default purposes, so under its "10M polygons" Storm submitted the render meshes of 186,488 trees, about 1.9×10^11 triangles. It reports 4-5 ms of GPU time for them, which is impossible.
- **Island:** every number stands. It orbits at 13.9 fps Budgeted (745k of 13.8 billion polygons drawn), 15.9 fps BBox and 0.23 fps Full.
- **Bottlenecks, in order:**
  1. Oversized Storm draws fail silently and take the session with them.
  2. The budget does not bound what Storm submits.
  3. Storm's fixed per-frame cost on loaded stages.
  4. Draw-mode switches of 16-33 s.
  5. Main-thread blocks of 2-11 s.

## Host and method

| Item | Value |
|---|---|
| VM | Vast.ai, NVIDIA GeForce RTX 3090 24 GB (driver 580.95.05), Intel Xeon E5-2673 v4 (19 vCPUs), 98 GB RAM, Ubuntu 22.04.5. Same spec for both runs |
| Display | Real Xorg on the GPU, 1920x1080, GLX direct rendering (`cloud-gpu` skill) |
| Build | Release AppImage from this worktree (`build/remote/release`, 2027-01-01 22:52), no debug symbols. Bench scripts at 0f7cc6a4af |
| Run 2 | `.local/vast/runs/m798-20270102T041908Z`: forest and Island, each as a timing pass (modes bbox, budgeted, full) and a sampled pass. Run 1 was discarded: Island never loaded its payloads, and vsync held forest frames at two refresh intervals |
| Run 3 | `.local/vast/runs/m798-20270102T052317Z`: forest only. `forest-nocull` has Storm's GPU frustum culling off (no `gpuStormCull` span in any of its modes), modes bbox, budgeted, full. `forest-opengeo` opens in Full, then runs full, budgeted, bbox |
| Stages | Forest: `make_forest.py` defaults. That is 1M instances of 10 prototypes. Each prototype has ~1M render-purpose triangles plus a 96-triangle proxy-purpose stand-in. The stage adds a 2M-triangle terrain and is a 222 MB .usdc. Island: `island.usda` with every payload loaded (`--load-payloads`) |

- **Camera:** the viewer's own camera, framed on the stage and tumbled 360 degrees in 90 Alt+drag moves of exact size. Each mode follows the same path. A stage camera was not used: it cannot be made the view from Python, and animating one re-syncs the stage.
- **Vsync off:** `NATRON_GL_SWAP_INTERVAL=0` and `__GL_SYNC_TO_VBLANK=0`. Every record reports `gl_swap_interval` 0.
- **Modes:** BBox is USDRead's Levels draw (1 level). Budgeted is Geometry with the default 10M polygon budget. Full is Geometry with the budget off. Island opens in Budgeted with payloads loading, so its BBox orbit runs on a loaded stage.
- **Settle rules:** before each orbit, the viewer must be quiet for `--settle-s` (forest 3 s, Island 20 s). Quiet means no loads, draw changes or budget work, a complete fill, and a paint after the quiet window opened. Island also waits until RSS grows by less than 256 MB per window (timeout 1800 s), and a record under 25 GB resident fails.
- **Timing vs profiling:** the unsampled timing passes give every number in the tables. The sampled passes took gdb stacks of all threads during one mode only: forest Full, and Island Full as its slowest mode. Each sample stops the process, so a sampled mode's frame times are skewed (Island Full 0.09 fps sampled vs 0.23 unsampled). The forest sampled pass's BBox was not sampled, so it is a valid third BBox sample.
- **Profile spans:** `NATRON_BUDGET_PROFILE`, `NATRON_DRAW_STATE_TIMING` and `NATRON_GPU_TIMER_EAGER` were on. The GPU split is GPU-timer milliseconds per presented frame. The overlay pass includes the budget-box draws.
- **Sampler limits:** gdb on a 30 GB process took a sample every 5.6 s (median), not every 1 s. That gave 125 samples on Island and 5 on the forest. Without symbols, Natron's own frames show as `??`, and only the library frames (pxr, Qt, NVIDIA GL, libc) are named.

### Validity of each record

A record is valid only if:
- it ran before any Full draw in the same Natron session, because a failed Full spoils every later Storm pass;
- its GPU timers and Hydra counters are sane;
- its GPU time is physically possible for what Storm submitted. On Island Full, this GPU sustained ~3.1×10^9 polygons/s.

The bench now enforces the first two. A mode record gets `result` "fail" with `failed_reason` "storm frame invalid" when:
- any GPU span reads over 1e6 ms for one frame, or
- `count_hydraItemsDrawn` is 2^32 or more per frame.

Records after Full carry `after_full`. Opening in Full is refused unless forced. The third condition is not automated. Replayed over these runs, the guard fails four records:
- the Full records of the forest sampled pass, `forest-nocull` and `forest-opengeo`;
- `forest-opengeo` BBox.

It misses run 2's timing Full, whose timer read a plausible 10.3 ms for an empty image.

| Scene / mode | Record | Verdict |
|---|---|---|
| Forest BBox | run 2 timing, run 2 sampled pass (unsampled mode), run 3 nocull | **valid**: ran first, sane counters (0 items drawn), boxes drawn |
| Forest Budgeted | run 2 timing, run 3 nocull | **not a valid geometry draw**. It ran before Full and its timers look sane. But Storm submitted ~1.9×10^11 render triangles and read 4.85 ms of GPU time (nocull: no Hydra timer read in 90 frames). Budget boxes cover the footprint, so the screenshot cannot show the terrain or trees. Frame times measure the overlay, not geometry |
| Forest Full | run 2 timing, run 2 sampled, run 3 nocull, run 3 opengeo | **fail**: empty image in every run; invalid timers (see below) |
| Forest, all modes | run 3 opengeo | **invalid**: opened in Full, so every pass ran on a spoiled session. Its BBox reads 2^32 items drawn |
| Island BBox, Budgeted, Full | run 2 timing | **valid** |

## Results

"Switch" runs from the mode change to the start of the quiet window. "Stall" is the main-thread block the settle accounting attributes to the switch. "Poll gap" is the longest the settle's 100 ms timer was held off, which means the main thread was blocked at least that long.

### Forest (10^12 instanced triangles)

| Mode (record) | fps | p50 / p99 ms | First step ms | Switch / stall / poll gap ms | RSS settled / peak MB | VRAM peak MB | GPU ms/frame: draws / cull / overlay (boxes) |
|---|---|---|---|---|---|---|---|
| Open, BBox (run 2) | first frame 1999 ms, settled 2000 ms | - | - | - | 1158 / 1158 | 306 | - |
| BBox (run 2) | 132.6 | 7.40 / 11.87 | 6.5 | 476 / 123 / 106 | 1158 / 1162 | 324 | 0.67 / - / 3.04 (2.90) |
| BBox (run 2 sampled pass) | 141.3 | 7.41 / 11.63 | 8.6 | 476 / 124 / 106 | 1065 / 1077 | 326 | 0.64 / - / 2.16 (2.04) |
| BBox (run 3 nocull) | 114.3 | 8.65 / 12.12 | 8.7 | 497 / 101 / 100 | 1064 / 1076 | 324 | 0.67 / - / 3.35 (3.22) |
| Budgeted (run 2), not a geometry draw | 91.2 | 9.34 / 25.97 | 19.8 | 6967 / 201 / 194 | 2014 / 2046 | 1077 | 4.85 / 3.05 / 9.00 (8.95) |
| Budgeted (run 3 nocull), not a geometry draw | 88.3 | 9.12 / 38.45 | 7.6 | 10,095 / 192 / 112 | 1960 / 1992 | 1077 | no read / off / 10.11 (10.06) |
| Full (all four runs) | **fail** | - | - | - | - | 1012-1146 | invalid |

- **BBox:** the three samples span 114-141 fps. The GPU cost is the two level boxes plus ~2-3 ms of overlay. The spread between samples is larger than any effect of culling, which BBox does not use.
- **Budgeted:**
  - Storm drew 3 items per resident instance: 559,465 = 3 × 186,488 + terrain. Those items are Branches, Leaves and Proxy.
  - At ~1M render triangles per tree, that is ~1.9×10^11 triangles. At Island's measured rate this would take about 60 s of GPU time per frame, not 4.85 ms.
  - With culling off, the Hydra GPU timer never returned in 90 frames.
  - The screenshots show only budget boxes over the whole terrain footprint, so whether anything was drawn under them cannot be seen. The ~90 fps is the overlay's cost: 9-10 ms of GPU for the budget boxes.
  - The switch (7.0 s and 10.1 s, +753 MB VRAM) is real upload work, but its 4.3 s GPU tail may include the lost draw, so it is not used as a first-Geometry number.
- **Full:**
  - All four runs present an empty viewport with only the grid and overlays (`forest-full.png`, `forest-nocull-full.png`, `forest-opengeo-full.png`). Storm submits 3,000,001 instance draws of 31 draw items per frame, the whole 10^12 triangles. That includes the 2M-triangle terrain, which also vanishes.
  - Sampled pass, nocull and opengeo: after a 187-206 ms first submit, frames take ~4 ms. `gpuHydraRender` reads about 1.66×10^13 ms in total, about 1.85×10^11 ms per frame: a timer query that never completed. In the sampled pass it returned once in 90 frames.
  - Run 2 timing: Full followed Budgeted and read a plausible 10.3 ms with a 33 ms first step and the same empty image. This is why the guard cannot be the only check. Budgeted's ~1.9×10^11-triangle draw before it may already have failed the same way.
  - The fps figures recorded for Full (59-129) are not results.
- **Spoiling:** in `forest-opengeo`, BBox ran after Full and read `count_hydraItemsDrawn` = 4,294,967,296 (2^32) per frame. BBox in the nocull and timing runs, which ran before Full, reads 0. Overlays (grid, level boxes, budget boxes) keep drawing after the failure, which fits Storm's hand-off state being lost while the widget's context survives.
- **Driver side unknown:** release builds drop `qDebug`, so `natron.log` and `xorg.log` show nothing, and dmesg was not captured. A GPU reset or watchdog kill (an NVIDIA Xid) and a draw Storm silently drops are not yet told apart. `run_forest_bench.sh --host` now writes `<result>.xid.txt` after each run.
- **Not the stage or the bench:** local llvmpipe runs of the same gate AppImage and `bench_viewer.py` draw the same layout correctly at smaller sizes. They draw 200 trees of 2k triangles, the full 2M-triangle terrain alone, and 100k instances at 2×10^7 triangles (`.local/tmp/m798-diag/`). Only the scale differs.
- **Threshold unmeasured:** where the failure starts is not known.
  - Nothing at forest scale has drawn correctly on NVIDIA yet.
  - The known points are 2×10^7 triangles fine on llvmpipe, about 1.9×10^11 implausible on NVIDIA (Budgeted) and 10^12 failing (Full).
  - Island Full draws 13.8×10^9 polygons correctly, but as 119,394 draw items. Each of the forest's items is ~10^5 instances × ~0.5M triangles, so the limit may be per draw command rather than per frame.
  - To measure it: a VM sweep of single-mode `--modes full` runs, one Natron process per point so no run spoils the next, each checked by screenshot, the guard and `<result>.xid.txt`. The points are `--instances` 1000, 10,000 and 100,000 at the default ~1M triangles per tree (10^9 to 10^11). Add `--instances 1000000 --tris-per-tree 10000` (10^10 in many small instances) and `--instances 10000 --tris-per-tree 1000000` to separate the instance count from the triangles per draw.

The budget counted **49,048,576** polygons for the forest: 1M proxies × 48 quads plus the terrain's 1024² quads. Budgeted's limit was reached at 186,488 resident trees: 186,488 × 48 + 1,048,576 = 10,000,000 exactly. The budget counts only default and proxy purposes. `notDrawn()` in `Gui/SceneDrawBoxes.cpp` skips render and guide, and the trees' Branches and Leaves are purpose render (`make_forest.py`). The viewer shows proxy, render and guide (`purposes` [true, true, true] on every step), and Storm submits the render meshes. This finding rests on the budget's counters, the Hydra item counts and the code, not on the screenshots.

### Island (13.8 billion polygons counted, all payloads loaded)

| Mode | fps | p50 / p99 ms | First step ms | Switch / stall / poll gap ms | RSS settled / peak MB | VRAM peak MB | GPU ms/frame: draws / cull / overlay (boxes) |
|---|---|---|---|---|---|---|---|
| Open (Budgeted, loading) | first frame 9311 ms, load settled 621,764 ms (10.4 min) | - | - | poll gap 11,296 | 30,862 / 31,198 | 13,877 | - |
| BBox | 15.9 | 61.81 / 105.37 | 127.7 | 32,841 / 158 / 3532 | 34,617 / 38,221 | 24,084 | 81.75 / 12.47 / 4.29 (4.16) |
| Budgeted | 13.9 | 69.98 / 123.00 | 136.5 | 32,344 / 57 / 2122 | 35,181 / 38,221 | 24,121 | 73.74 / 11.91 / 6.43 (6.31) |
| Full | 0.23 | 4359.9 / 4377.3 | 5135.0 | 15,664 / 62 / 3524 | 35,545 / 38,221 | 24,125 | 4426.30 / 125.33 / 9.23 (9.05) |

- **Budget at rest:** 745,316 of 10M polygons drawn, 31,245,313 instances demoted and 30,853,147 masked. Only 5 instances are resident in Storm's instancer buffers (`count_instancesResident`). The HUD notes that `/island/osOcean/geometry/ocean_geo` alone exceeds the limit.
- **Full:** 0.23 fps with VRAM at 24.1 of 24.5 GB (98%). Storm's draws take 4.43 s of GPU time per frame, and Storm's own cost per step is ~970 ms (median). That is ~3.1×10^9 polygons/s, in line with raw triangle throughput on this GPU. At 98% VRAM, paging cannot be ruled out.
- **Budgeted:** 13.9 fps. The GPU draws take 73.7 ms for 745k drawn polygons, because the 30.85M masked instances stay in Storm's collection. This matches M679's VM profile 4 (~59 ms fixed per frame plus ~1.8 ms per million drawn instances). That cost is the open milestone M1209 - Storm Draws Only The Budget.
- **BBox:** 15.9 fps, barely faster than Budgeted.
  - Its GPU draws take 81.7 ms and its Storm cost is 50 ms per step (median). VRAM reached 24.1 GB in this mode too.
  - Its Hydra counters read 1 draw item and 0 masked instances, so this is not M1209's masked-instance cost.
  - On the forest, BBox runs on an unloaded stage and its draws take 0.67 ms.
- **Switches:**
  - Into BBox: 32.8 s (draw-state queue 22.4 s, render 8.7 s).
  - Into Budgeted: 32.3 s (queue 7.6 s, render 16.2 s). The budget's request-to-solve took 9.3 s, solve-to-apply 14.8 s and its first frame 7.9 s.
  - Into Full: 15.7 s.
- **Main thread:** held off for 2.1-3.5 s in every switch and for 11.3 s during the open.
- **Consistency with M679:** the open load (622 s to 30.9 GB) matches M679's `load_all` (582 s to 31.3 GB).

## Comparison with Clarisse's published claim

The milestone states the claim as: Clarisse offered **interactive viewing of hundreds of billions of instanced polygons**. The repo does not record the claim's exact figures: no frame rate, hardware or scene. So the comparison is qualitative, and no Clarisse numbers are given here.

| | Instanced polygons in the scene | What the viewer drew | Orbit |
|---|---|---|---|
| Clarisse claim | hundreds of billions | (not recorded) | "interactive" |
| Natron, forest, Full | ~10^12 triangles | empty image, session spoiled | fail |
| Natron, forest, Budgeted | ~10^12 triangles (the budget counts 49M) | budget boxes; the ~1.9×10^11 render triangles submitted cannot have been drawn | no valid number |
| Natron, forest, BBox | ~10^12 triangles | two level boxes | 114-141 fps |
| Natron, Island, Budgeted | 13.8 × 10^9 polygons | 745k polygons plus boxes for 31M instances | 13.9 fps |
| Natron, Island, Full | 13.8 × 10^9 polygons | everything | 0.23 fps, 98% of VRAM |

- **Distance from the claim:** Natron does not yet reach it. Natron stays interactive on Island only by drawing about 0.005% of its polygons, and even then it is below 30 fps.
- **Full detail:** drawing all of Island's 13.8 billion polygons runs at 0.23 fps and takes 98% of a 24 GB card.
- **At the claim's scale:** the forest, at the claim's order of magnitude, gets no valid geometry frame. Full fails with an empty image. Budgeted submits far more than it means to.
- **What would close the gap:**
  - the viewer surviving, splitting or refusing oversized draws;
  - a budget that counts what Storm actually draws;
  - Storm drawing only the budget (M1209).

  After those, a forest Budgeted number would mean something.

## Ranked bottlenecks

Ranked by impact on interactive viewing of heavy instanced scenes. The sampled stacks come from a stripped build, so Natron frames show as `??`. The evidence is therefore mostly the records' profile spans, GPU timers, counters and screenshots, with the stacks used where they name library frames.

1. **Oversized Storm draws fail silently and spoil the session (correctness).**
   - Forest Full presents an empty image in all four runs: run 2 timing and sampled, run 3 nocull and opengeo. Even the 2M-triangle terrain is missing.
   - No error reaches the user or the records: `natronSceneError` is empty and no node status is set.
   - `gpuHydraRender` reads ~1.66×10^13 ms in total. Later passes read 2^32 items drawn (opengeo BBox). Overlays keep drawing.
   - Each draw item is ~10^5 instances × ~0.5M triangles, with no cap or split. Whether the GPU is reset is unknown until `<result>.xid.txt` is captured.
   - This breaks the rule that renders cancel fast and the UI never shows a stale or wrong frame without saying so.
2. **The budget does not bound what Storm submits (purposes).**
   - The budget counted 49,048,576 polygons (proxies and terrain). Storm submitted Branches, Leaves and Proxy for each resident instance (559,465 items for 186,488 trees).
   - So "10,000,000 / 10,000,000 polys" stood for ~1.9×10^11 submitted triangles. That put Budgeted into the same oversized range as Full, and it reads an impossible 4.85 ms.
   - Code: `notDrawn()` in `Gui/SceneDrawBoxes.cpp` treats render and guide as never drawn, while the viewer shows all three purposes.
3. **Storm's fixed cost from masked instances (Island Budgeted 13.9 fps).**
   - Draws take 73.7 ms of GPU time with 30,853,147 instances masked, 5 resident and 745k polygons drawn. Cull takes 11.9 ms.
   - This is M1209's cause, reconfirmed here.
4. **BBox mode does not shed loaded geometry's cost (Island BBox 15.9 fps, VRAM 24.1 GB).**
   - Draws take 81.7 ms and cull 12.5 ms per frame in a mode that should draw boxes. Forest BBox on an unloaded stage draws in 0.67 ms.
   - Hydra reports 1 draw item and no masked instances, so the cost does not show in the counters the budget reads. This mode was not profiled directly: the sampled pass covered Full.
5. **Draw-mode switches on a loaded Island take 16-33 s.**
   - Draw-state timings: the BBox switch spent 22.4 s in the queue and 8.7 s in render. The Budgeted switch spent 7.6 s in the queue and 16.2 s in render, with budget request-to-solve 9.3 s, solve-to-apply 14.8 s and first frame 7.9 s.
   - The Island render-thread stacks in the sampled switch and orbit name `UsdImagingDataSourcePointInstancerTopology::Get` (4 samples), `SyncAll` (5), `HdSt_IndirectDrawBatch::_CompileBatch` and `HdStResourceRegistry::RegisterGeometricShader`. These are scene-index re-pulls and batch rebuilds of the whole stage.
6. **The main thread blocks for seconds while Storm works.**
   - Settle poll gaps: 11.3 s during Island's open, 3.5 s (BBox switch), 2.1 s (Budgeted) and 3.5 s (Full).
   - Main-thread stacks in Island Full: 6 of 125 samples wait in `pthread_mutex_lock` inside `libnvidia-glcore` under `libGLX`/`QOpenGLContext` calls. That is the NVIDIA driver's lock, held while the render thread submits 4.4 s frames. The remaining 91% are idle in `poll`.
   - This breaks the rule that the UI stays responsive.
7. **Profile data is not trustworthy in places.**
   - GPU timer queries return garbage (~1.66×10^13 ms) or nothing. Forest nocull Budgeted has no Hydra timer read in 90 frames, and the sampled Full read one in 90.
   - The Hydra item counters wrap to 2^32 after a failed draw. On Island they contradict themselves: `hydraItemsDrawn` is 1-2 while draws take 4.4 s, and draw items are 1 in BBox vs 119,394 in Budgeted and Full.
   - The budget-box GPU span reads 2.0-9.0 ms with zero box rows drawn (forest BBox and Full, Island BBox and Full). Either the span takes in other GPU work, or the empty path is not empty.
8. **Island Full is bound by triangle throughput (0.23 fps).**
   - 4.43 s of GPU draws per frame for 13.8×10^9 polygons, at 98% VRAM.
   - This is the expected cost of drawing everything with no level of detail. No follow-up is proposed beyond items 2-4, which make Budgeted the usable mode.

The forest's first-Geometry cost (a 7.0-10.1 s switch with a 4.3 s GPU tail) is not ranked, because that first frame includes the oversized draw of item 2. Re-measure it once the budget bounds the draw.

## Proposed follow-ups

1. **Viewer Survives Oversized Storm Draws**
   - Goal: the viewer never presents an empty Storm image without saying so, and never hands the GPU a draw it cannot finish. Storm's draw items should be capped or split when instances × triangles per item exceed a per-draw limit found by measurement, so the renderer stays cancellable and the GPU is not hung or reset. When a frame still fails, the viewer reports it through `natronSceneError` and the node status. A frame fails when a timer query is unavailable or absurd, a counter wraps, there is a GL error or context reset, or an Xid. The viewer then recovers Storm's state, so later passes and modes draw again without a restart.
   - Measure the threshold first, with the single-mode Full sweep under "Threshold unmeasured" and the new `<result>.xid.txt`. Add a GL test that fails when a large instancer draws nothing, or when a later mode's counters are garbage.
   - Evidence: forest Full empty in all four runs (run 2 timing and sampled; run 3 nocull and opengeo, RTX 3090). `gpuHydraRender` ~1.66×10^13 ms in total. opengeo BBox after Full reads 2^32 items drawn. `natronSceneError` empty throughout. The same stage layout draws correctly at 2×10^7 triangles on llvmpipe.
   - Expected gain: no silent wrong frames. Full on heavy stages becomes slow-but-correct, or an explicit error, instead of an empty viewer at 100+ fps. The rest of the session keeps working after an oversized draw.
2. **Budget Counts Shown Purposes**
   - Goal: make the polygon budget count and mask what Storm actually draws for the viewer's purpose toggles. When a prim has a `proxyPrim` and both purposes are shown, either count the render geometry or draw only the proxy, following usual proxy semantics (a design point to settle). Then the budget's limit bounds the real draw.
   - Evidence: the budget counted 49,048,576 polygons on a 10^12-triangle stage, exactly proxies plus terrain. It reached its 10M limit at 186,488 resident trees (186,488 × 48 + 1024² = 10,000,000). Purposes shown were [true, true, true]. Storm drew 3 items per resident instance (559,465). `notDrawn()` in `Gui/SceneDrawBoxes.cpp` skips render and guide. The resulting ~1.9×10^11-triangle draw reads an impossible 4.85 ms of GPU time (run 2) and no timer at all with culling off (run 3).
   - Expected gain: forest Budgeted becomes a real ~10M-polygon draw, far below the failing range, and gives the first valid forest Geometry number. The same applies to any asset with render and proxy purposes.
3. **BBox Mode Sheds Loaded Geometry**
   - Goal: when USDRead draws bounding boxes on a stage whose payloads are loaded, Storm should neither draw nor cull the loaded geometry, and its GPU cost and VRAM should drop to a boxes-only level. Profile the mode first, with a `--debug-symbols` AppImage. At claim, check whether M1209's collection change already covers it. Hydra reports 1 draw item and no masked instances here, so it may not.
   - Evidence: Island BBox draws take 81.7 ms, cull 12.5 ms, 15.9 fps and 24.1 GB VRAM. Forest BBox (unloaded) takes 0.64-0.67 ms at 114-141 fps.
   - Expected gain: Island BBox orbit from 15.9 fps to well over 60 fps, and VRAM freed for the modes that draw.
4. **Fast Draw Mode Switch On Heavy Stages**
   - Goal: switching BBox, Budgeted and Full on a loaded heavy stage should apply incrementally, without re-pulling every PointInstancer's topology or rebuilding every Storm batch. The budget should solve and apply without multi-second queueing. Target: an Island switch in 2 s or less.
   - Evidence: Island switches take 32.8 s (queue 22.4 s plus render 8.7 s), 32.3 s (budget request-to-solve 9.3 s, solve-to-apply 14.8 s, first frame 7.9 s) and 15.7 s. Stacks name `UsdImagingDataSourcePointInstancerTopology::Get`, `SyncAll` and `_CompileBatch`.
   - Expected gain: mode switches about 10-15× faster on Island.
5. **Main Thread Never Waits On Storm GL**
   - Goal: keep the main thread off the GL driver lock while the render thread draws or uploads. Defer or move its GL calls (context makeCurrent, readbacks) so that no settle poll gap exceeds ~100 ms during loads, switches or slow frames.
   - Evidence: poll gaps of 11.3 s (Island open) and 2.1-3.5 s (every Island switch). Main-thread stacks wait in `pthread_mutex_lock` inside `libnvidia-glcore` under `QOpenGLContext`/`libGLX` while the render thread submits 4.4 s frames.
   - Expected gain: the UI stays responsive during heavy loads and frames, with no more freezes of several seconds.
6. **Trustworthy Viewer Profile Counters**
   - Goal: profile spans and counters that a bench can trust without cross-checking screenshots.
     - The GPU span readback checks query availability and results. It reports a missing or absurd read as such, not as a huge or skipped sample.
     - Storm's per-frame item counters are consistent and never wrap.
     - The budget-box span reads ~0 when no rows are drawn.
     - The viewer exposes one per-frame "Storm frame valid" flag that the bench records.
   - Evidence: `gpuHydraRender` ~1.66×10^13 ms (three forest Full runs). No Hydra timer read in 90 frames in forest nocull Budgeted, and one in 90 in the sampled Full. `count_hydraItemsDrawn` of 2^32 after a failed draw. On Island, `hydraItemsDrawn` is 1-2 while draws take 4.4 s. The budget-box span reads 2.0-9.0 ms with zero rows. The bench's guard had to be added because a recorded 108 fps Full was an empty image, and it still cannot catch run 2's plausible-looking 10.3 ms failure.
   - Expected gain: every bench record's validity is decided by the viewer's own signals. The next profile should also use a `--debug-symbols` AppImage, so that Natron frames are named (this run's were not, and gdb sampled every 5.6 s).

Existing milestone, not re-proposed: **M1209 - Storm Draws Only The Budget**. This run reconfirms its cause: Island Budgeted draws take 73.7 ms with 30.85M instances masked and 5 resident, at 13.9 fps.

Dropped from the earlier draft:
- **Forest Geometry Draws In Storm:** its premise, that Geometry modes draw nothing at any size, was disproved. The stage draws at smaller sizes, and the failure is the oversized draw, covered by follow-up 1.
- **Faster First Geometry Upload:** its forest evidence includes the oversized first draw.
