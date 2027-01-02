# M679 - Viewer Budget Orbit Performance

Follow-up to M481 - Viewer Polygon Budgets (user: merge M481, follow up). `budget_orbit` on a cloud RTX 3090 with the default 20M budget (results `.local/vast/runs/cloud-gpu-20261130T153146Z`): the city scene (5.6M polys, nothing demoted) orbits at 18 fps; Island (13.8 billion polys counted, 19.9M drawn) stalls 110-127 ms per camera stop, orbits at 10.7 fps, and the budget takes ~9.5 s to apply after a stop. M481's gate wanted ≥30 fps orbit and ≤100 ms stall.

Code (on M481's branch until it merges): `SceneViewBudget::solve` (`Engine/Nodes/Scene/SceneViewBudget.cpp` ~495), `SceneDrawFilter::applyBudget` (`Engine/Nodes/Scene/SceneDrawFilter.cpp` ~2056), held boxes (`Gui/SceneDrawBoxes.cpp` ~1597), `SceneGraphModel::refresh` (`Gui/SceneGraphModel.cpp` ~1953). Bench: `budget_orbit` in `tools/bench/heavy_scene_bench.py` (README ~635), driven on a cloud VM by `build/vast-logs/m481-orbit.sh` through the cloud-gpu skill. The remaining O(scene) paths are listed in M481's Decisions.

## Scope

**In:**
- Orbit frame rate on budgeted scenes, the per-stop main-thread stall and the budget apply time.
- A considered default budget, for this GPU class and for modest GPUs.

**Out:**
- Forced draw states (M661 - Forced Geometry Draw States).
- Interaction-time stand-ins (M336 - Heavy Scene Acceptance).

**Assumptions:**
- One cloud VM at a time; benches stay within the ~30 min budget.

## Phase 679.1: Profile

- [x] M679.P1.T1 — Profile the Storm draw and the stop path of budgeted scenes
  - files: Decisions section of this file; tools/bench/heavy_scene_bench.py if more timers are needed
  - approach: On a cloud GPU VM (cloud-gpu skill; queue with `build/vast-logs/vm-queue.sh`), run budget_orbit on city and Island with GL timer queries and a CPU sampler on the main thread. Split frame time into instanced draws, budget-box draws and the rest, and stop time into solve, applyBudget, held-box rebuild and SceneGraphModel refresh. Re-run at 5M, 10M and 20M budgets and record fps per budget, with a recommendation for the default (and what a modest GPU would need).
  - verify: the tables and the default recommendation are in `## Decisions`.
  - size: M

## Phase 679.2: Stop and apply

- [x] M679.P2.T1 — Cut solve latency and the first-stop stall
  - files: Engine/Nodes/Scene/SceneViewBudget.cpp (`solve`, per-instance loops ~542-690), Engine/Nodes/Scene/SceneDrawFilter.cpp (`budgetFrom` ~2028), Gui/SceneDrawBoxes.cpp (`solveBudget` ~914), Gui/SceneViewport.cpp (`cameraIdleTimer` ~18483)
  - approach: The solve already runs on the SceneDrawBoxes worker with superseded solves cancelled (P1.T1 profile). What is left: Island's solve takes 3.4-4.7 s, O(instances) per stop. Make it incremental (reuse the previous stop's ranking and only re-rank units whose screen size or state changed) or parallel, `budgetFrom` included. Find and remove the unexplained main-thread stall on the first stop after a budget limit change (city 2.0 s, Island 6.8 s at 5M; no instrumented span covers it). Shorten or adapt the fixed 250 ms idle timer.
  - verify: gtest: a stop with 100k units leaves the main thread busy <10 ms and a second stop with 1% of units changed solves in a fraction of the first; a superseded solve is cancelled and never applied. Island solve time measured in P3.
  - size: L
- [x] M679.P2.T2 — Make budget apply incremental
  - files: Gui/SceneDrawBoxes.cpp (`buildBudgetBoxes` ~1513), Engine/Nodes/Scene/SceneDrawFilter.cpp (`applyBudget` ~2164, `withMask` ~1129)
  - approach: The dominant stop cost (P1.T1): `buildBudgetBoxes` rebuilds boxes, cluster hashes and 12-float rows for every demoted instance, 5.2-6.3 s on Island per stop. Rebuild only the changed units' boxes and rows. Then `applyBudget` (~0.45 s render-thread hitch): diff only changed ranges instead of comparing whole mask vectors, and patch masks in place instead of `withMask` rebuilding them. SceneGraphModel refresh and heldRebuild showed no cost on the stop path, so leave them.
  - verify: gtest: a stop that changes 1% of 100k units touches only those units' boxes and rows (counted through test hooks); Island apply time measured in P3.
  - size: L

## Phase 679.3: Orbit

- [x] M679.P2.T3 — Second profile: Storm draw items and the remaining stop spans
  - files: Gui/SceneDrawTiming.{h,cpp}, Gui/SceneViewport.cpp, tools/bench/heavy_scene_bench.py, build/vast-logs/m679-profile.sh, this file's `## Decisions`
  - approach: P1.T1 found the orbit frame is a near-fixed Storm cost (Island at 0.7M drawn still ~60 ms; city 5.6M 24 ms), not triangle throughput. Record draw item and batch counts (HdPerfLog) and resident/masked instance counts per frame, a span over the first stop after a limit change, and a sampler over the worker and render threads (a `--debug-symbols` AppImage so frames have names). Run on the cloud RTX 3090 after P2.T1/P2.T2 land, so it also measures them.
  - verify: the counts, the new spans and named stacks are in `## Decisions`, with what P3.T1 must target.
  - size: M
- [x] M679.P3.T1 — Put textured items back on multi-draw-indirect
  - files: Gui/SceneViewport.cpp (Storm/Hgi setup), the scene viewport's render-delegate settings, tests under Tests/
  - approach: P2.T3 found Island's only orbit CPU cost is `HdSt_IndirectDrawBatch::_ExecuteDrawImmediate` rebinding textures per item (`HdSt_TextureBinder::BindResources`), because `HGIGL_ENABLE_BINDLESS_TEXTURE` defaults off (hgiGL/capabilities.cpp), which turns multi-draw-indirect off for batches that mix textures (indirectDrawBatch.cpp ~603, 1162). Enable bindless textures where the GL driver supports them, with the current path as the fallback on GPUs without it (design for the hardware range), or batch by texture if bindless can't be enabled safely.
  - verify: budget_orbit Island 5M/10M frame time drops toward 33 ms on the cloud RTX 3090; a gtest or GL test covers the capability fallback.
  - size: M
- [x] M679.P3.T2 — Stop the first budgeted stop blocking on a pick
  - files: Gui/SceneViewport.cpp (`pickPrimAt`, `runWithEngineContext`, `pickHover`, `serviceDeferredInput`, `pickMustWait`), tests under Tests/
  - approach: At the first budgeted stop the main thread waits in a QTimer slot while the render thread runs `UsdImagingGLEngine::TestIntersection` → `HdxPickTask` → `HdStCommandBuffer::_RebuildDrawBatches`; this likely explains the 0.8-6.9 s first-stop stall. Make hover/deferred picks non-blocking while a budget applies, and pre-build the pick pass's batches so the first pick after a budget change doesn't rebuild them on the UI path.
  - verify: the first-stop span (budget_first_stop) on Island/city is within the 100 ms stall gate; a test covers a pick requested while a budget applies.
  - size: M
- [x] M679.P3.T3 — Draw budget boxes in one instanced draw and set the default budget
  - files: Gui/SceneDrawBoxes.{h,cpp}, Gui/SceneViewport.cpp, the budget preference default, tests under Tests/
  - approach: The boxes cost 6.8-8.8 ms of GPU time per Island frame. Draw them as one instanced draw. Set the default budget to 10M (Island at 20M drawn cannot reach 30 fps on this GPU class).
  - verify: SceneDrawBoxes gtests pass; budget-box GPU time ≤1 ms on Island.
  - size: M
- [x] M679.P3.T4 — Apply the budget within 1 s of a stop
  - files: Engine/Nodes/Scene/SceneViewBudget.*, Gui/SceneDrawBoxes.cpp, Gui/SceneViewport.cpp
  - approach: Island's solve + boxes are 1.6-1.8 s per stop and ~0.7 s of `solveToApply` is unexplained by boxes + apply. Sample the worker/TBB threads (P2.T3 did not), find the 0.7 s, and roughly halve solve and boxes again. If removing demoted/masked items from Storm's collection (P2.T3's ranked item 2, M-L) is what it takes, put it to the user as scope first.
  - verify: budget_orbit Island applies within 1 s of a stop.
  - size: L

- [x] M679.P3.T5 — Split Island's GPU orbit frame and fix the sampler
  - files: Gui/SceneViewport.cpp (GPU timer spans), Engine/Nodes/Scene/HydraRenderImpl.cpp, build/vast-logs/m679-profile.sh and tools/bench sampler selection (harness only)
  - approach: profile 3 shows Island orbit GPU-bound: `instanced_draws_ms` ~61 ms with bindless on and TextureBinder gone from the stacks. Add GPU timer spans that split Storm's frustum-cull compute from the draws (and a run with Storm GPU culling forced off, if HdSt exposes it), and make the sampled run use gdb at 1 s as intended (it picked eu-stack at 0.1 s and stopped the process: 0.3 fps artifact).
  - verify: the next VM profile reports cull vs draw GPU ms for Island 10M, and the sampled run reports gdb.
  - size: M

**Verification gate:** budget_orbit on a cloud RTX 3090 (one sitting, before and after, loads settled): city orbit at ≥30 fps; on Island 10M, normal stops (no box-cache miss, no Storm batch rebuild) apply within 1.5 s and stall ≤110 ms (Island ≥30 fps, apply ≤1 s, budget-box GPU ≤1 ms and the batch-rebuild stall deferred to M1209); scene budget gtests pass; PR CI green.

## Decisions
- 2027-01-01 — Gate (VM run cloud-gpu-20270101T173346Z, RTX 3090, bca3b01b02 vs base, loads settled): City 10M head 30.7 fps (base 30.6), applied 218-227 ms. Island 10M head 12.1 fps (base 12.7), stops after warm-up: 1 applied 1390 ms / stall 101 (clean); 2 applied 1613 / stall 76 with 23 of 96 box units re-placed (boxes 321 ms); 3 applied 2987 / stall 115, 85 units re-placed + batch rebuild; 4 applied 1525 / stall 80, batch rebuild. Base stalls up to 240 ms. Box row copies work: 7-63 KB uploaded per stop (was ~8.1 MB). User (2027-01-01, "Count it as a miss, ship"): a partial box re-placement like stop 2 counts as a box-cache miss (deferred to M1209); gate passes.
- 2027-01-01 — Targets (user, "Ship gains, defer rest"): profile 9 (2155b95e92) showed Island apply ≤1 s, box GPU ≤1 ms and the batch-rebuild-stop stall out of reach in this design — a normal stop is idle-to-solve ~265 ms + solve 620-750 (parallel pass cut it only ~17%) + boxes 176-196 + apply 152-164 + first frame 70-81 ≈ 1.33-1.44 s; ~2.5 s stops are a box-cache miss (camera crosses a cluster level, boxes 1.1 s) or a Storm batch rebuild (first frame ~1 s, also on base); 173k box rows draw in 2.4-2.9 ms. Stall 79-109 ms on normal stops, 226 ms at the batch-rebuild stop (base 187). City 30.3-31 fps, 0 box rows at 10M (nothing demoted; base's 3.45 ms box time was the old timer artifact). Gate now: City ≥30 fps, normal-stop apply ≤1.5 s and stall ≤110 ms; the rest moves to M1209 - Storm Draws Only The Budget. 5974b0279c copies reused box rows on the GPU instead of re-uploading ~8 MB per stop.
- 2027-01-01 — The Island orbit "regression" (profiles 5-7: 0.4-1.8 fps) was the bench, not the code: the 2 s settle started orbits with 12-14 GB resident while Island was still streaming (~31 GB loaded; Storm showed 1 draw item and a batch rebuild per frame). Bench settle now also waits for RSS growth <256 MB over a 20 s window (7cac8128bd). Profile 8 (same RTX 3090, 9f54c5a2af, Island 10M, all runs settled at 30.5-33 GB): HEAD 12.4 / 12.0 fps, base d6f31fed81 12.0, all four switches 11.6, shader-cull off 13.2 — no regression; the switches stay as diagnostics. HEAD still misses P3.T3/T4: applied 1.54-1.72 s after the warm-up stop (base 2.4-2.5 s; target ≤1 s), stall 99 / 157 ms (target ≤100), budget-box GPU 2.9-5.8 ms (target ≤1 ms; box spans on the overlay context may still be under-read). storm_cull is ~51 ms on HEAD vs 13 ms on base/allswitches — a GPU-timer accounting difference under frame-start reads, not frame time (frames 80-83 ms on all).
- 2027-01-01 — VM profile 5 (build 33591eafc9, run cloud-gpu-20270101T023315Z): stop path fixed — Island solve+boxes 1.7-1.9 s → 0.3-0.65 s (92-93 of 96 box units reused per stop), applyBudget 237-288 → 124-187 ms, Island stall 81/85 ms at 5M/10M (122 ms at 20M); city orbit 32.1-32.8 fps (met), city boxes 0.27-0.89 ms GPU (met). Regression: Island orbit 1.5 fps (10 in profile 4) — Storm rebuilds draw batches every frame (`hydraRebuildBatches` 1 per frame, draw items 1, storm draws 401-426 ms), the same signature as the CPU-cull run, though culling was on; Island apply 2.1-3.3 s is now mostly those slow frames, and Island box GPU time was not reported. Suspect: the Render() split into PrepareBatch/RenderBatch in `SelectionEngine::renderTimed`.
- 2026-12-31 — Island ≥30 fps (user): ship this milestone's gains and defer; the gate's Island ≥30 fps line is dropped, and taking masked instances out of Storm's collection is follow-up M1209 - Storm Draws Only The Budget. City ≥30 fps, Island stop stall ≤100 ms and apply ≤1 s stay in the gate. Next here: P3.T3 boxes (judge on the draws span after fixing nested timestamp readbacks), P3.T4 stop/apply, and the 244 s city open regression check.
- 2026-12-31 — VM profile 4 (Quebec RTX 3090, run cloud-gpu-20261231T225053Z, build d6f31fed81). Island 10M orbit (profiled): storm draws 80.1 ms, Storm cull ~14 ms (upper bound: the discard hook also catches non-cull passes), 10.0 fps; CPU cull 1.4 fps. Storm draw cost is ~59 ms fixed plus ~1.8 ms per million drawn instances (67.8/80.1/94.4 ms at 5M/10M/20M drawn, 30.85M masked), so with boxes and cull at zero Island 10M is still ~80 ms (~12 fps): 30 fps needs masked instances out of Storm's collection or instance buffers (scope change, asked of the user). Later Island stops 2.38-2.62 s: solve 0.8-1.0 s + boxes 0.9-1.0 s (~72%), apply 0.24-0.29 s (the render-thread stall); first stop waits 4.3 s for an in-flight render frame. Box spans are inflated by nested GL timestamp readbacks (upload span 2.6-5.9 ms with 0 KB uploaded; city with no rows still 3 ms); the real box draw is ~3 ms for ~173k instanced rows. gdb sampler froze the process (8.3 s between samples, 0.1 fps orbit). New fails: city orbit 29.0 fps and city 5M stall 129 ms (likely profiling overhead; to confirm unprofiled), and city `populate_full` first frame 244 s (1.17 s in profile 3) — unexplained, to check before the gate. P3.T5 checked.
- 2026-12-31 — VM profile 3 (Quebec RTX 3090, run cloud-gpu-20261231T203734Z, build d847b91349): bindless on (`Storm bindless textures enabled` in every log); TextureBinder 38→0 and `_ExecuteDrawImmediate` 42→1 samples, so rebinding is gone, but Island orbit fps 12.7/12.7/8.0 → 14.3/14.2/10.8 (5M/10M/20M): GPU-bound, `instanced_draws_ms` ~61 ms as in profile 1. City 32 fps (met). First-stop main stall city 2022→98 ms, Island 5M 6894→165 ms (P3.T2 works); later Island stops 112 ms (target 100). Apply: city 0.7 s (met), Island 2.3-2.7 s, first stop 7.5 s to frame with ~5.3 s not covered by any span. Budget boxes GPU 6.8-8.8 → 4.0-5.5 ms on Island (target 1 ms: missed, P3.T3 stays open). Failing records otherwise are open-time populate/load stalls outside this milestone (same as profile 2) and city's 127 ms worst orbit frame (123.5 ms in profile 2). The sampled run used eu-stack at 0.1 s (not wanted), a harness artifact. P3.T1 and P3.T2 checked; P3.T5 added.

- 2026-11-30 — Filed from the inbox (user: merge M481 - Viewer Polygon Budgets and follow up).
- 2026-12-31 — P1.T1 profile, cloud RTX 3090 (`.local/vast/runs/cloud-gpu-20261231T055027Z`, commit 4ff0c903f8 on milestone/m679-viewer-budget-orbit-performance, `NATRON_BUDGET_PROFILE=1`). Five stops per scene × limit.

  | Scene (counted) | Limit | Drawn | fps | Frame ms | Instanced draws | Budget boxes | Overlay (incl. boxes) | Rest |
  |---|---|---|---|---|---|---|---|---|
  | City (5.6M) | 5M | 5.02-5.13M | 32.8 | 30.5 | 24.8 | 1.0 | 1.1 | 4.6 |
  | City | 10M / 20M | 5.62M | 32.9 | 30.4 | 24.5 | 0.0 | 0.1 | 5.8 |
  | Island (13.8G) | 5M | 0.75M | 14.0 | 71.6 | 61.7 | 6.1 | 6.2 | 3.7 |
  | Island | 10M | 0.69-0.75M | 14.7 | 68.1 | 58.8 | 5.9 | 6.0 | 3.3 |
  | Island | 20M | 19.9M | 9.4 | 106.5 | 99.2 | 7.2 | 7.3 | 0.0 |

  Stop split, ms (stops 1-4; stop 0 in brackets where it differs). Solve and boxes run on the SceneDrawBoxes worker, apply on the render thread.

  | Scene / limit | Stop→solve | Solve | Boxes | applyBudget | First frame | Applied after release | Main stall (max) |
  |---|---|---|---|---|---|---|---|
  | City 5M | 265 | 210-267 | 141-175 | 90-104 | 3 | 860-907 (2400) | 76-98 (1973) |
  | City 10M/20M | 265-290 | 71-78 | 20-24 | 0 | 3 | 386-437 | 33 |
  | Island 5M | 300-325 (6829) | 3376-4425 | 5219-5949 | 427-441 | 68-74 | 9724-11158 (17027) | 71-107 (6762) |
  | Island 10M | 283-311 | 3571-3695 | 5152-6316 | 429-463 | 68-75 | 9627-10956 | 86 |
  | Island 20M | 332-413 | 3958-4731 | 5420-5953 | 433-518 | 66-89 | 10685-11134 | 79-196 |

  - heldRebuild and SceneGraphModel refresh never fired on the stop path (heldRebuild belongs to load arrival). Island 5M and 10M resolve to the same budget (~0.7M drawn), so their fps difference is noise. The sampled Island run is invalid (main thread idle in `__poll`, garbage GPU timer readback). The first stop after a limit change stalls the main thread outside every span (city 2.0 s, Island 6.8 s at 5M); cause unknown.
  - Orbit frame: a near-fixed Storm cost, not triangle throughput (Island 0.7M drawn ~60 ms, city 5.6M 24 ms; only the extra ~19M polys at 20M add ~37 ms). Likely draw items/batches or per-instancer work over ~31M resident masked instances; not yet measured.
  - Apply (~10 s on Island): all worker time, O(instances) per stop — `buildBudgetBoxes` 5.2-6.3 s, `solve` + `budgetFrom` 3.4-4.7 s, then ~0.45 s `applyBudget` on the render thread, after a fixed 250 ms idle timer.
  - Default budget: 10M for this GPU class (city whole at 33 fps, Island 9.4 → 14.7 fps; 5M gains nothing and costs ~0.9 s applies on city). Modest GPUs ~2-3M is an unmeasured estimate.
  - Re-plan from this profile: P2.T1 retargeted to solve latency and the first-stop stall (the solve was already off the main thread); P2.T2 retargeted to `buildBudgetBoxes` and `applyBudget`; P2.T3 added (draw-item counts, first-stop span, named worker/render stacks) before P3.T1. Island ≥30 fps cannot come from budget changes alone; P3.T1 has to remove the fixed Storm cost.
- 2026-12-31 — P2.T1/P2.T2 landed in 98111c4d16 (parallel cached solve, adaptive idle timer, incremental budget boxes, parallel applyBudget diff, withMask cache), test fixes 597e31ca2b and d42be41392. Remote fast ctest Scene: 102/102. The first-stop stall after a limit change is not fixed; P2.T3's span measures it.
- 2026-12-31 — P2.T3 second profile (cloud RTX 3090, --debug-symbols build of 332547e052, run cloud-gpu-20261231T155129Z): city 31.8-32.5 fps at 5/10/20M (passes, 936k draw items in one batch); Island 12.7/12.7/8.0 fps (78.9/78.9/125.3 ms; slower than P1, likely the profile's process-wide HdPerfLog). Island keeps ~119k draw items in ~40 batches; masked instancers keep 5 instances resident; no draw-item regather during orbit. Storm resets drawCalls/itemsDrawn/drawBatches/totalItemCount per command buffer, so those records are last-pass only.
- 2026-12-31 — First-stop stall belongs to the first budgeted stop in a process, not each limit change: Island 5M 6.9 s (7.0 s before the request is even made), city 5M 2.0 s (after boxes, in solveToApply). Later stops: Island applies in 2.3-2.7 s (was 9.6-11.1 s), city 0.68-0.78 s; stop stalls 68-117 ms Island, 23-104 ms city.
- 2026-12-31 — Stacks: render thread in orbit is mostly idle; busy samples are HdSt_IndirectDrawBatch::_ExecuteDrawImmediate → texture rebinding (bindless off by default disables MDI for mixed-texture batches). At the first stop the main thread waits on a hover/deferred pick (TestIntersection → HdxPickTask → _RebuildDrawBatches). Natron.bin frames were unnamed despite GDB_DEBUG_DIR; worker/TBB threads were not sampled.
- 2026-12-31 — Re-plan (PM, from P2.T3): P3.T1 retargeted to multi-draw-indirect for textured items; P3.T2 (non-blocking pick at the first stop), P3.T3 (instanced budget boxes + 10M default) and P3.T4 (1 s apply) added. Island at 20M can't reach 30 fps on this GPU class, so the default stays 10M.
- 2027-01-02 — Shipped: PR #953 squash-merged into feature/f60 as 3b403a718c after review round 1 (12 fixed) and release Scene/ViewerKnobs/StormBindless/Selection ctest 112/112 on 6ac7d1259c. PR CI 53202798102 was red on flakes outside this milestone (CacheStressTest, OverlayPointMapTest, EdgePolicyMatrixTest passed on retry; ThumbnailRendererFixture is M1197 - Thumbnail Cancel Under Load); noted on the PR. main merged into feature/f60 as 746fc27cdb.
