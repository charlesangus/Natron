# M678 - MoonRay Hang And SceneWorker Threads

Two intermittent failures in the MoonRay subdivision suite (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~1521), both seen in PR CI and both passing on retry:

1. **Hang** (PR #423, run 46433068192): `ForcePolygonGatesTheScheme` timed out at 300 s with the test thread waiting forever in `RenderThread::runAndWait` ← `HydraRender::render` ← `USDRender::render`: the hdMoonray/Arras render never signalled completion. Likely the same class as the arras orphaned-process / "Waiting for engine" issues fixed earlier (openmoonray d169038).
2. **Segfault** (PR #395, run 46433071321): `MeshResolutionPrimvarOverridesOneMesh` crashed in `_dl_allocate_tls_init` ← `std::thread::thread` ← `SceneWorker::post` ← `USDRender::postSettingsRead` ← `getSettingsSummary` ← `outputFormat` ← `getPreferredMetadataAt` ← `refreshAllInputRelatedData`. SceneWorker keeps one thread per worker and already coalesces posts (`SceneNodeAuthoring.cpp` ~599); the unguarded `std::thread` creation (~637) can fail, and exhaustion comes from many live scene nodes each holding a worker thread (and possibly render threads parked by hang 1).

Two more render-phase hangs of the same family join the first one as extra repros of failure 1: `USDRenderMoonRaySubdivisionTest.ADicingCameraThatMissesTheMeshCoarsensIt` (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~1805; the render thread never finished, watchdog dump after 150 s in phase 'render', run 47572316574 iteration 4 of 10, and an earlier gate hit a 300 s ctest timeout on the same test), and `USDRenderMoonRayDeepTest.DeepMaxSamplesCapsEveryPixel` (on the F24 - Deep Rendering branch, `Tests/Scene/USDRenderMoonRay_Test.cpp` ~3090; stalled 150 s in 'render deep' with the execComp process idle, state S, render threads sleeping and no DeepBuffer frames, in M769 - MoonRay Volume Deep Depth Fix's debug PR CI run 47661688877; its in-job rerun passed).

Code: `RenderThread` (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~1065, `runAndWait` ~1139, callers ~3348 on); `SceneWorker` (`Engine/Nodes/Scene/SceneNodeKnobs.h` ~173, `post` in `SceneNodeAuthoring.cpp` ~599); `USDRender::postSettingsRead` (`Engine/Nodes/Scene/USDRender.cpp` ~625).

## Scope

**In:**
- A render that stops making progress fails with a clear error instead of hanging, and stays cancellable.
- The root cause of the MoonRay non-completion, fixed if it is in our code or our openmoonray fork.
- Guarded worker thread creation, a shared bounded pool for scene workers, and no leaked threads after the suite.

**Out:**
- A total render-time limit: long renders must never be killed for taking long.

**Edge cases:**
- A slow but progressing render (e.g. a heavy MoonRay frame) is not failed by the watchdog.
- Cancelling during the wait returns promptly, as today.

## Phase 678.1: Never hang

- [x] M678.P1.T1 — No-progress watchdog in RenderThread::runAndWait
  - files: Engine/Nodes/Scene/HydraRenderImpl.cpp, Tests/Scene/HydraRenderWatchdog_Test.cpp (new)
  - approach: Replace the unbounded wait with a loop over a timed condition wait that also checks abort. Track progress as any change in the delegate's reported convergence/sample count or render-buffer update; if none for the no-progress limit (default 120 s, an Engine setting tests can lower), stop the render, fail it with an error naming the delegate and the stall time, and log the delegate's own log paths (for MoonRay, the mcrt/arras logs) so CI captures them.
  - verify: gtest with a test render task that never completes and reports no progress: render fails within limit + 2 s with the named error; a task that keeps reporting progress for longer than the limit is not failed; abort during the wait returns within 1 s.
  - size: M
- [x] M678.P1.T2 — Find and fix why the MoonRay render sometimes never completes
  - files: Engine/Nodes/Scene/HydraRenderImpl.cpp, the hdMoonray / arras code in the openmoonray fork (pin as needed), Tests/Scene/USDRenderMoonRay_Test.cpp
  - approach: Loop the subdivision suite (e.g. 200 iterations) in natron-dev with P1.T1's log capture until it stalls, and loop `ADicingCameraThatMissesTheMeshCoarsensIt` and `USDRenderMoonRayDeepTest.DeepMaxSamplesCapsEveryPixel` on their own (the latter once the F24 branch is on main) to see whether they share the stall; read the mcrt/arras logs and stacks of all threads (eu-stack) at the stall. Compare with the earlier "Waiting for engine" fix (openmoonray d169038). Fix the cause; if it is outside reach, record the evidence in `## Decisions` and leave P1.T1's error as the behaviour.
  - verify: 200 consecutive iterations of the subdivision suite, and 50 of each named extra repro, in the debug build with no stall, or the recorded evidence of an out-of-reach cause.
  - size: L

## Phase 678.2: Worker threads

- [x] M678.P2.T1 — Guard SceneWorker thread creation
  - files: Engine/Nodes/Scene/SceneNodeAuthoring.cpp, Engine/Nodes/Scene/SceneNodeKnobs.h, Tests/Scene/SceneWorker_Test.cpp (new)
  - approach: Catch `std::system_error` from the thread creation (~637); on failure run the posted job inline on the caller and log once. Make the thread factory injectable for tests.
  - verify: gtest with a factory that throws: `post` runs the job inline, the result matches, no crash.
  - size: M
- [x] M678.P2.T2 — A shared bounded pool for scene workers
  - files: Engine/Nodes/Scene/SceneNodeAuthoring.cpp, Engine/Nodes/Scene/SceneNodeKnobs.h, Engine/Nodes/Scene/USDRender.cpp, Tests/Scene/SceneWorker_Test.cpp
  - approach: Replace the thread per SceneWorker with one process-wide pool (size from the hardware thread count, capped), keeping each worker's jobs serial and in order (a strand per worker) and the existing coalescing. Coalesce repeated `USDRender::postSettingsRead` calls while one is pending.
  - verify: gtest: 500 SceneWorkers posting jobs create no more threads than the pool size; each worker's jobs run in post order; `/proc/self/task` thread count after the MoonRay subdivision suite equals the count before it (±the pool, created once).
  - size: L

**Verification gate:** the new gtests pass; the MoonRay subdivision suite passes 50 consecutive runs in the debug build in natron-dev with no hang or crash and no thread growth across runs, and `--repeat-test` of `ADicingCameraThatMissesTheMeshCoarsensIt` and of `DeepMaxSamplesCapsEveryPixel` (the latter once the Deep suite is on main) each ends with zero FAILED lines and no hung copies; PR CI green.

## Decisions

- 2026-11-30 — Filed from the inbox: the MoonRay hang (seen in M460's PR CI) and the SceneWorker thread segfault (seen in F28's PR #395) are fixed together, as the second entry asked.

- 2026-12-01 (bosley-executor-2) — Hang seen again in a different MoonRay suite: `USDRenderMoonRayLiveTextureTest.TheFilterHoldsTwoFilesPerTextureAndLetsGoOfRemovedOnes` stalled 150 s in `renderOffMainThread`, render thread in `arras4::network::SocketPeer::receive` (M629 gate, run 46781839823); passed on ctest's rerun. Main had M696 (no MoonRay pause) at the time.
- 2026-12-07 — Added two render-phase hangs as extra repros of failure 1 and to the repeat gate: `USDRenderMoonRaySubdivisionTest.ADicingCameraThatMissesTheMeshCoarsensIt` (run 47572316574) and `USDRenderMoonRayDeepTest.DeepMaxSamplesCapsEveryPixel` (run 47661688877, 150 s stall in 'render deep', execComp idle): both are a MoonRay render that never completes, the class this milestone's watchdog bounds (inbox, /cat-plan drain).
- 2026-12-18 — P1.T2 evidence (repeat run 50379153183): the failing aborts (`AbortOfALargeFrameReturnsPromptly`, `AnAbortedDeepRenderReturnsWithinASecond`) are MoonRay's uncancellable first pass (1.68-1.92 s under load, reaper wait 0 s, newEngine ≤0.014 s; 0.12 s abort on an idle runner), the same cause M857 measured before this branch; the abort path never touches the scene-worker pool and the watchdog leaves the 20 ms abort poll unchanged. Fixing it is the deferred "MoonRay First Pass Blocks Cancel" choice already in the inbox (abandon the pass / shorter first pass / both), outside this milestone. `OpacityOnlyDrawsNoLight...` returns the identical worstDeep 0.0807 seen on other branches (M835's tolerance family). The stall dump was a slow-but-passing Looks golden (228 s), not a hang. The repeat gate therefore filters these known first-pass abort tests out and checks the never-completes repros.
- 2026-12-18 — Review finding 0 (a render that ignores cancel still blocks runAndWait after the watchdog fires) deferred (user): ship M678 as is; the uncancellable case goes to the pending MoonRay First Pass Blocks Cancel milestone. The DeepMaxSamplesCapsEveryPixel repeat is dropped from the gate: the repeat tool repeats whole suites and stops at the first failure, and the Deep suite's known first-pass abort flake ends it at iteration 1; the test passed in every gate.
- 2026-12-19 — Merged without re-running PR CI after main gained M308 - Knob Label Cleanup: PR CI was green on the previous main (run 50449034680) and M308 shares no file with this branch; three earlier CI cycles had already been re-run after overlapping main merges.
