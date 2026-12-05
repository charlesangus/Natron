# M765 - Warp Chain Abort Latency

With Roto, LensDistortion, SplineWarp and STMap in a chain into a Viewer at 30 Roto shapes, a LensDistortion k1 edit made while a viewer render was running waited about 6 seconds for that CPU render to abort before the edit took effect (`.local/vast/runs/cloud-gpu-20261204T203640Z`, all-30 section: knob change at probe pass 617, first remap job at pass 846). That breaks "renders cancel fast". Some stage in the chain does a long stretch of work without checking for abort. This milestone finds which, makes each polling, and adds a headless test that measures abort latency on that chain plus a bound for every node fixed. Origin: root inbox entry 2026-12-04 (natron-executor-5, from M435 - Overlays Deform Through Warps' GUI bench).

## Scope

**In:**
- A headless measurement of the abort latency of each stage in the chain (Roto raster with 30 shapes, LensDistortion, SplineWarp, STMap, and the chain as a whole): the time from the abort request to the render call returning.
- Abort polling in every inner loop found to run longer than the bound without a check. Known starting points from reading `origin/main`:
  - SplineWarp: `SplineWarp::renderOp` (`Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp` ~1844) builds the warp field (`computeField`, ~1555-1640, `SplineWarpField::build` in `SplineWarpField.cpp` ~200-290, TPS/mesh solves in `SplineWarpTps.cpp` and `SplineWarpMesh.cpp`) and the cookie mask (`computeCookieMask`) before its `RenderCancellation` is created (~1889 in the render body, ~2019 offset in the file); the per-band loop at ~2065 does poll every `PassExec::kAbortCheckLines` rows.
  - Roto: `RotoPaint.cpp` polls `self.aborted()` between mask fetches (~1123-1193), but each mask is rasterised by `renderMaskFromStroke` (`Engine/RotoDrawableItem.cpp`, `Engine/RotoFeatherRaster.cpp`) with no check inside; 30 shapes at a large resolution is one unpolled stretch per shape.
  - LensDistortion and STMap: their `renderOp` bodies (`LensDistortion.cpp` ~989-1142, `STMap.cpp` ~595-819) run through `runStagesCpu`, which checks every 16 rows (`Engine/Nodes/Image/StagePlan.cpp` ~1485), but the whole-source conversion loop (the `converted` buffer, ~1046 and ~714) and the model build run before it with no check.
- A test that measures abort latency on the chain headless, plus per-node bound checks for each node changed, in a new test file.

**Out:**
- Making the renders themselves faster (M299 - Roto Render Performance, M663 - Roto Still Frame And Edit Speed).
- GPU paths of the warps (`renderOpGpu`): the report is a CPU render.
- The overlay mapping the bench was measuring (M435 - Overlays Deform Through Warps).

**Edge cases:**
- A node that finishes before the abort lands returns normally; the test aborts from inside the node (on its first poll or first row) so that the abort always lands mid-work.
- An aborted render must not publish or cache a partial image: each fixed node keeps returning the abort status the node base class expects (`eStatusFailed` or the effect's aborted result as `NativeEffectBase.cpp` does) and nothing caches it.
- A poll inside a hot loop must not slow the render: poll per row or per fixed-size chunk (`PassExec::kAbortCheckLines` style), never per pixel; the unaborted render's cost stays within noise (measured in P2.T1).
- Threaded loops use `parallelForCancellable` with a `RenderCancellation` (`NativeEffectBase.h` ~82-111) so that every worker stops.

**Assumptions:**
- The slow stage is among the four named; P1.T1 measures rather than trusts this list and may find a fifth (for example the Viewer-side or a cache wait). If it does, P1.T2 covers it.
- Native nodes poll abort through `aborted()` (`EffectInstance.h` ~2207) or `RenderCancellation::check()`; the `isRenderAborted` helper some other nodes use is the same call.

## Phase 765.1: Find the slow stage

- [x] M765.P1.T1 — Headless chain test that measures each stage's abort latency
  - files: new `Tests/Native/WarpChainAbortLatency_Test.cpp` registered in `Tests/CMakeLists.txt`; follow `Tests/Native/NativeLoopBlock_Test.cpp` (`EditingTheBodyMidRenderAbortsTheLoopsRender` ~1599) for how a headless test aborts a render of a native node graph, and `Tests/Native/NativeSplineWarp_Test.cpp`, `NativeLensDistortion_Test.cpp`, `NativeSTMap_Test.cpp` for building those nodes
  - approach: build Roto (30 shapes, feathered, keyed shapes as the bench had) into LensDistortion into SplineWarp (a few pins) into STMap, at a resolution where one unaborted CPU render takes several seconds (2K or 4K). Add a helper that renders the chain (or a prefix of it, to isolate each node), requests abort a fixed short time into the render (wait on the render having entered the node, then abort), and records the time until the render returns. Print one line per stage: `[latency] <stage> <ms>`. This task asserts only that each aborted render returns and returns the abort status, with a generous 30 s guard so a hang fails; it records the numbers for P1.T2. The abort request goes through the same call the GUI uses on a knob edit (the `AbortableRenderInfo` abort the nearest existing tests use, `Tests/AbortableRenderInfo_Test.cpp`; find the exact call there); do not call a private shortcut.
  - verify: `ctest -R WarpChainAbortLatency` passes and its output shows the per-stage latencies; the slowest stage is named in the commit message. The bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: L

## Phase 765.2: Poll abort and bound it

- [x] M765.P2.T1 — Add abort polling to every stage over the bound and assert a bound per node
  - files: the files P1.T1 names (candidates above: `Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp`, `SplineWarpField.cpp`, `SplineWarpTps.cpp`, `SplineWarpMesh.cpp`, `Engine/RotoDrawableItem.cpp`, `Engine/RotoFeatherRaster.cpp`, `Engine/Nodes/Transform/LensDistortion.cpp`, `STMap.cpp`) and `Tests/Native/WarpChainAbortLatency_Test.cpp`
  - approach: for each stage whose measured latency exceeds 250 ms, thread a `RenderCancellation&` (or an `std::function<bool()>` abort probe, as `NeuralUpscale.cpp` ~795 does) into the long loop and check it per row or per chunk of at most a few milliseconds of work; return early and let the caller return the aborted status without caching. Keep the unaborted path byte-identical (the existing native tests for each node must still pass). Then change the P1.T1 test from recording to asserting: each fixed node's aborted render returns within 500 ms on the dev container (use 1 s if shared runners miss 500 ms, never a tighter bound) and the whole chain within 1 s. Add one assertion that an aborted render's output is not served from the cache by a following unaborted render of the same node (the next render completes and is correct).
  - verify: `ctest -R "WarpChainAbortLatency|NativeSplineWarp|NativeLensDistortion|NativeSTMap|SplineWarpField|RotoMaskCache|RotoStrokeBands"` passes; the abort test run with `--gtest_repeat=20` under `nproc` busy loops shows no `FAILED`; the pre-fix latencies from P1.T1 and the post-fix ones are both in the commit message, and an unaborted render of each node is not slower by more than 3% on three runs.
  - size: L

- [ ] ~~M765.P2.T2 — Re-run the bench scenario and confirm the edit lands fast~~ (cancelled 2026-12-05: moved to the F25 follow-up, see Decisions)
  - files: none changed unless the bench shows a remaining stall; the M435 bench script that produced `.local/vast/runs/cloud-gpu-20261204T203640Z` (find it with `ls .local/vast/runs/cloud-gpu-20261204T203640Z` and its command line), a result note in the task's commit message
  - approach: run the same all-30 scenario locally (or on the cloud GPU host through the `cloud-gpu` skill if it needs the GPU host; benches stay within the runtime budget) and read the gap between the knob change and the first remap job. The gap was about 229 probe passes (617 to 846, ~6 s); it must now be under 1 s. If a stall remains, return to P1.T1's harness with the stage the bench exposes (it may be outside the four nodes) and fix it in this task.
  - verify: the bench's all-30 section reports the knob-to-first-remap gap under 1 s on two runs.
  - size: M

**Verification gate:** build + `ctest -R "WarpChainAbortLatency|NativeSplineWarp|NativeLensDistortion|NativeSTMap|RotoMaskCache"` green; the abort test repeated 20 times under parallel load with no `FAILED`; unaborted render cost within 3% of origin/main on one machine (both binaries, serial, three runs); PR CI green.

## Decisions
- 2026-12-05 (natron-executor-1): cost re-measured after the per-band Roto change (73089739b1), on the same host, serial, 7 alternating runs each against origin/main+test. Median unaborted time: LensDistortion +0.8%, SplineWarp -1.1%, chain +1.8%, STMap -5.0%, Roto +4.3%. Roto's own run-to-run spread is about 25% (pre 463-761 ms, post 593-908 ms), so the Roto delta is within noise. The whole chain, which includes Roto, is +1.8%.
- 2026-12-05 (natron-executor-1): P2.T1 verified. Gate g3 (926a4b718d): 1256/1256, WarpChainAbortLatencyTest 20/20 under 4-parallel load. Abort latency median ms, pre-fix (origin/main + test) → post: LensDistortion 64→80, Roto 58→93, STMap 40→54, SplineWarp 62→70, chain 43→81 (both far under the 500 ms / 1 s bounds). Unaborted cost on one host, serial, 3 runs each, published image e0ea68e2398a4388: LensDistortion -4.3%, Roto -8.1%, STMap +1.2%, SplineWarp -5.4%, chain +2.7%, all within 3% or faster. The numbers are recorded here and in the PR body rather than in the code commit messages.
- 2026-12-05 (user, via natron-executor-1): the overlay remap/prepare jobs live only on F25 - Overlay Flow's branch (from M435), so the scheduling fix cannot be done here. It goes to a new F25 milestone, filed to the inbox, "Overlay Jobs Ahead Of Interactive Renders", whose gate carries the bench gap under 1 s. M765 narrows to the per-node abort polling: P2.T3 removed, P2.T2 cancelled, gate rewritten without the bench.

- 2026-12-05 (user, via natron-executor-1): re-scoped. P1.T1's headless test does not reproduce the stall: on origin/main it passes 20/20 with abort latencies of 40-64 ms median, 288 ms worst, and the branch's polling leaves them about the same (54-93 ms median). An opus diagnosis traced the bench's ~6 s gap to scheduling, not abort: overlay remap/prepare jobs sit at priority 0 in the global pool behind the new interactive chain render (priorities 2-3). P1.T1 is closed with that finding (no stage over the 250 ms bound). The per-node abort polling (P2.T1) stays as a bound per node. New task P2.T3 fixes the overlay job scheduling, and P2.T2's bench is the proof. P2.T1's ≤3% unaborted-cost check must be re-measured on one machine, both binaries back to back and serial: the runner comparison showed +29% on every node uniformly, likely runner variance. In Roto, prefer per-band checks over 16-row chunks that re-scan every quad.
