# M908 - MoonRay First Pass Blocks Cancel

A MoonRay render aborted during its first render pass returns only when that pass ends. M857 - MoonRay Deep Abort Timing Flake measured where the time goes (gate run 49961979438, `HydraRender::getStartupTiming()`):
- the reaper wait was 0 s;
- `newEngine` took at most 0.015 s;
- the first pass took 0.65-2.23 s on CI, and up to 3.7 s under repeat load.

The first pass is the first `renderGuarded()` call, which wraps `UsdImagingGLEngine::Render()`, in the path-tracer loop of `RenderThread::renderEngine`'s render (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~3763-3775 on main 963373c198, where `gStartupFirstPassSeconds` is recorded). `RenderCancel::request()` (~1018) can only call `StopRenderer()`, and hdMoonray does not support it, so a cancel does nothing to a MoonRay pass already running. `render()` still waits in `RenderThread::runAndWait` (~1997-2030) until the job returns.

Two other things depend on the same wait. M678 - MoonRay Hang And SceneWorker Threads added a no-progress watchdog to `runAndWait`: `ProgressWatch::fireIfStalled` cancels the render, then the wait goes on until the job returns. A pass that ignores cancel therefore still blocks the caller (PR #714 review, finding 0). The two abort tests `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` fail on this whenever runners are loaded, on branches that touch no render code (see Evidence). Project rule: every renderer cancels quickly on abort.

The user asked for the immediate-abort options at their source to be investigated before anyone chooses to abandon the pass or shorten it (2026-12-18). Phase 908.1 does that investigation and ends with the user's pick. Phases 908.2-908.3 are written for the expected pick, a patch to our MoonRay forks. Phase 908.4 contains the Natron-side abandon. Part of it is needed whatever the pick, because the watchdog's stuck case is a pass that ignores every stop. The rest of it applies only if the user picks it.

## Where the first pass blocks

This section was scouted from the pinned sources on 2026-12-18. The pin is `tools/ci/local/deps/pins-image.json` on main, entry `openmoonray` a0327b80ce35, with hdMoonray at 81e0333027 and arras4_core at 9d549db579. The hdMoonray source was read in the local fork clones (`.local/forks/hdMoonray-*`). The arras4_core source was read from `charlesangus/arras4_core` at the pinned commit through the GitHub API, because no local clone exists.

- **hdMoonray's `hd_moonray` plugin renders out of process.** `ArrasRenderer` runs an Arras session in local mode (`"arras:local"`, `plugin/hd_moonray/ArrasSettings.cc` ~175). The session spawns MoonRay's `execComp` process, which runs `mcrt_computation`. The scene build, the BVH, shader setup and the bucket loops all run in that process, after it receives the scene. The fine-grained cancel checks in MoonRay's render driver (`RenderContext::stopFrame`, the bucket and tile loops) therefore cannot block Natron's wait. After an abort, MoonRay's own work ends when the reaper destroys the engine and Arras stops `execComp`.
- **What the client-side `Render()` does is the blocking part.** It runs in Natron's process, on the render thread:
  1. UsdImaging populates the stage, and Hydra syncs every prim. hdMoonray's `Mesh`, `BasisCurves`, `Points`, `Volume`, `Material` and the other prims convert USD data into rdl2 scene objects. This grows with scene size.
  2. `RenderPass::_Execute` (`lib/hydramoonray/RenderPass.cc` ~56-197) calls `ArrasRenderer::endUpdate` (`plugin/hd_moonray/ArrasRenderer.cc` ~607). On the first pass, `connect()` (~98) calls `SDK::createSession`. That reaches `LocalSession::start` (`arras4_client/lib/client/local/LocalSession.cc` ~518-567), which spawns `execComp`. It then blocks on `mConnectCondition` until the child process has loaded MoonRay's libraries and connected back, with a timeout of 20 s (`CONNECT_TIMEOUT_MS`). All of this runs under `ArrasRenderer::mMutex`. The spawn and the library loading are CPU-bound and disk-bound, so they slow down under runner load, which fits the load-dependent failures listed under Evidence.
  3. If the engine is not ready yet, `endUpdate` returns with "Waiting for engine". The full scene is serialised (`scene_rdl2::rdl2::BinaryWriter::toBytes`) and sent in the first later pass that finds the engine ready. That call also grows with scene size, and it blocks its own pass in the same way.
- **Nothing can interrupt any of these steps today.**
  - hdMoonray's `RenderDelegate` implements `Pause`/`Resume` only. It has no `IsStopSupported`/`Stop`/`Restart`. Natron's comment at ~3979 already records "nor has MoonRay" a stop.
  - `ArrasRenderer::pause()` only sends a pause to the computation. The connect wait does not check it.
  - The Arras SDK has no way to cancel a `createSession` call in flight.
  - Our arras4_core fork already polls an `mConnectCancelled` flag every 100 ms (`CONNECT_POLL_MS`) in `LocalSession::connectProc`, added for the failed-start cleanup in 3b3e189d9 and 9d549db57. Only `start()`'s own failure path sets it. It is the natural hook for an external cancel.
- **Not yet measured:** how the first pass divides between sync (1), session start (2) and the send (3). The reading above suggests session start dominates on the small test scenes, and sync and the send dominate on heavy ones. Phase 908.1 measures the split.

## Options

Ranked 2026-12-24 (P1.T2, opus consultant) from the measured Findings. **Recommended: (i-b) + (iii) for the watchdog**, with (i-a) optional and (i-c) dropped. The cancel lands about 0.31 s into pass 1. Loaded, the sync left after the cancel is a median 0.25 s, max 0.47 s on the small scene, and at most 0.15 s on the heavy one. Idle, the cancel always lands in connect, after sync has ended.

| option | idle abort | loaded small / heavy | forks |
|---|---|---|---|
| today | 0.35 s | 1.84 / 1.94 s (max 3.25) | - |
| (i-a) | ~0.02 s (one poll) | ≤0.47 / ≤0.15 s; ≤0.47 s more if the cancel lands mid-send | hdMoonray |
| (i-b) | ≤0.15 s | ≤0.47 / ≤0.15 s; ≤0.47 s more if the cancel lands mid-send | arras4_core, hdMoonray |
| (i-c) adds | - | sync/send rest → ~0.05 s | + new scene_rdl2 fork |
| (iii) on cancel | ~0.02 s | ~0.02 s, any delegate | none |

**(i-b) Cancellable session creation + `Stop` (recommended).**
- How: `Stop` sets a stopped flag. If a connect is in flight it calls a new `SDK::cancelCreateSession()`, which sets `LocalSession::mConnectCancelled`; `connectProc` already polls it every 100 ms. When it exits with no peer, `start()` throws into its existing catch, which calls `abandon()` then `stop()` (`mProcess->terminate(false)`, no wait). `endUpdate` skips the connect and the send while stopped.
- Latency: a cancel during sync (19/20 loaded runs) waits only the rest of sync, because `endUpdate` then never connects. A cancel during connect (10/10 idle) waits ≤0.1 s plus the join. Worst measured case about 0.5 s loaded.
- Files: arras4_core `arras4_client/lib/client/local/LocalSession.{h,cc}`, `LocalSessions.{h,cc}`, `arras4_client/lib/client/api/Client.{h,cc}`, `arras4_client/lib/sdk/sdk.{h,cc}`, `sdk_impl.h`; hdMoonray `lib/hydramoonray/RenderDelegate.{h,cc}`, `lib/hydramoonray/Renderer.h`, `lib/hydramoonray/NullRenderer.h`, `plugin/hd_moonray/ArrasRenderer.{h,cc}` (`plugin/hd_moonray_debug/RndrRenderer.{h,cc}` only if the new methods are pure virtual; give them defaults instead). All checked to exist at the pins (hdMoonray 81e0333027, arras4_core 9d549db579).
- Pros: Natron's existing `RenderCancel` path (`IsStopRendererSupported() && StopRenderer()`, `HydraRenderImpl.cpp` ~1100) starts working for MoonRay; no Natron threading change; teardown kills `execComp` at once.
- Cons: two forks change, in order; `Stop` runs on another thread while `connect()` holds `mMutex`, so it may use only atomics (`mPaused` is a plain bool, `ArrasRenderer.h` ~94, so the stopped flag must be atomic); a cancelled connect has nothing to restart, so Natron discards that engine (908.3).

**(i-a) Asynchronous connect (optional).**
- Latency: the same bound as (i-b), or one poll when the cancel lands in connect.
- Files: hdMoonray `plugin/hd_moonray/ArrasRenderer.{h,cc}` (`connect` ~98, `endUpdate` ~607, `restartRenderer` ~83, destructor ~88), plus Natron's `ProgressStall` "Connecting" status.
- Pro: started at engine creation, the connect overlaps sync, so every first render starts ~0.22 s sooner idle and ~0.56 s loaded.
- Cons: without (i-b) the destructor must join a connect it cannot cancel (0.43-2.88 s, up to the 20 s timeout) and every abort leaves an `execComp` spawning; after 8 such joins the reaper is full and destroys inline. Size L; `mFailedConnects` and reconnect need rework. Worth it for start-up speed, not for abort.

**(i-c) Interruptible sync and send: dropped.**
- Files: hdMoonray `lib/hydramoonray/{GeometryMixin,Mesh,BasisCurves,Points,Volume,Material,Instancer}.cc`, the `toBytes` call in `ArrasRenderer.cc` ~634, scene_rdl2 `BinaryWriter.{h,cc}` (a new fork).
- Why dropped: the measured sync rest (≤0.47 s) and send (0.21-0.47 s) both fit in 1 s, and the heavy scene's sync (0.35 s) was no larger than the small one's. Cost: every prim type, dirty-bit risk, a new fork. Revisit only if a gate with a real scene misses the bound.

**(ii) An existing in-process API: none usable (confirmed at the pins).**
- hdMoonray `RenderDelegate.h` ~79-85 has only `IsPauseSupported`/`Pause`/`Resume`, no `Stop`/`IsStopSupported`/`Restart`; `Renderer.h` has `pause`/`resume`/`restartRenderer` only.
- `UsdImagingGLEngine` (v25.08 `engine.h` ~561-589) offers only Pause/Stop/Restart, forwarded to the delegate; nothing interrupts sync.
- `SDK::createSession` (`sdk.h` ~111) has no cancel or timeout parameter; the 20 s `CONNECT_TIMEOUT_MS` (`LocalSession.cc` ~39) is internal. `waitForEngineReady(maxSeconds)` is not on the connect path; `endUpdate` calls only `isEngineReady()`. `SDK::pause` → `Client::pause` → `pauseSession` does not touch the connect wait.
- Partial refutation: `endUpdate` returns early when `mPaused` is set (`ArrasRenderer.cc` ~610), so a `PauseRenderer()` landing during sync skips the connect today. Not usable: `mPaused` is non-atomic and set cross-thread, it misses the connect phase (the idle case), and it leaves a paused engine with no session. (i-b) is the proper form of the same idea.
- `hd_moonray_debug` (`RndrRenderer::stopFrame` ~307) runs MoonRay in Natron's process, so a crash takes Natron down; out of scope.

**(iii) Abandon in Natron.**
- Latency: about one 20 ms poll, any delegate.
- Costs: with no fork change the abandoned MoonRay pass still runs the whole connect (0.9-2.9 s loaded) and spawns `execComp` before being discarded; the next render on that thread queues behind it; heap job state across `render`/`renderWindow`/`recordDeviceWindow` is size L; a scene write still waits for the pass.
- **Required in any case:** abandon on a watchdog stall (908.4.T1-T3), the only cure for a pass that ignores every stop (PR #714 finding 0). Abandon on a user cancel (908.4.T4) only if the (i-b) gate prints a MoonRay abort over 1 s.

**Bound to verify at the gate (1 s, not widened):** with (i-b), idle ≤0.2 s and loaded ≤0.6 s, small and heavy scenes. When that holds, the RUN_SERIAL interim (PR #782) is dropped.

A shorter first pass stays off the list: the samples render in `execComp`, not in the call that blocks. Caveat: the bounds come from the test's fixed cancel time (~0.31 s in); a cancel at the very start of a much larger sync waits the whole sync (largest measured 0.77 s) — the only case where (i-c) or user-cancel abandon would matter.

## Scope

**In:**
- Phase 908.1:
  - a measured split of the blocking `Render()` calls (sync, session start, send), idle and under load, on the two abort tests' scenes and one heavy scene;
  - the ranked options updated with the numbers;
  - the user's pick.
- On the expected pick (i):
  - an arras4_core fork change, so a session creation in flight can be cancelled;
  - an hdMoonray fork change: asynchronous connect, plus `Stop`/`Restart`;
  - interruptible sync and send, if 908.1 shows they matter;
  - the pin bump (fork branches, openmoonray gitlinks, `pins-image.json`, mirror snapshot, dev image);
  - the Natron side: `ProgressStall`'s statuses, and keep or discard for a stopped engine.
- Always: abandonable `RenderThread` jobs triggered by M678's no-progress watchdog, so a stall returns at once even when the task ignores cancel. This is tested with a test-only task that ignores cancel, alone and under the watchdog.
- On a user cancel, abandon only if the user picks (iii), or if (i) misses the 1 s bound under repeat load.
- The two MoonRay abort tests pass under repeat load with their 1 s bounds unchanged.
- A diagnosis of the 40.8 s / "3451 passes" next render seen after a reaped session's teardown.

**Out:**
- A shorter first pass: the samples render out of process, so it cannot shorten the wait (see Options).
- MoonRay's in-process render driver cancel checks (bucket and tile loops, `RenderContext::stopFrame`). They run in `execComp` and do not block Natron.
- Switching Natron to the `hd_moonray_debug` in-process plugin.
- Widening either 1 s bound, or calibrating it against runner load (suggested in the inbox for M571/M579's gates). Rejected because renders must cancel fast.
- The Storm thread and `withRender`/`withContext`: Storm stops between its passes, and its jobs hold the GL context.
- `ProgressiveRender`'s own worker thread, which already detaches on reset.
- The MoonRay deep tolerance flakes (`OpacityOnly*`, `VolumeCompressionResMergesFogSamples`, `FogBehindAPresenceCard*`) and `NatronUtilityRasterPart4` (M835 - Gate Flakes And Weak Checks).

**Edge cases:**
- **A stop arrives while `execComp` is starting:** the connect is cancelled, the spawned process is stopped, and the engine is discarded. Nothing is left that could restart.
- **A stop arrives after the scene was sent:** the computation is paused or the session ends as the engine goes. Today that already ends `execComp`'s work.
- **The asynchronous connect fails or times out (20 s):** `mFailedConnects` and the reconnect retries behave as they do today, and the status reports "Disconnected".
- **The engine is destroyed while a connect is in flight:** the destructor cancels and joins the connect thread. The reaper absorbs that wait; when its capacity is full (8), the engine is destroyed inline, as in M857.
- **A cancel arrives while an abandonable job is still queued:** the job never runs, and the caller returns at once.
- **Several jobs are abandoned back to back:** each runs in turn, or is skipped if it was cancelled before it started. The thread never runs two jobs at once.
- **An abandoned job ends with a result, or throws:** the result or exception is dropped. The engine follows the cancelled-pass path (`discardEngine` ~2123).
- **The request's `aborted` callback:** it is polled only on the calling thread, so the heap copy of the request carries no callback.
- **The watchdog fires on a pass that later ends normally:** the result is dropped, and the stall failure stands.
- **Process exit and `releaseAllCpuEnginesAndWait`:** these drain the queue and wait for an abandoned pass. That is acceptable at exit.

**Assumptions:**
- Natron uses the `hd_moonray` (Arras) plugin in local mode, so every render runs in an `execComp` child process (`kMoonRayRendererId` "HdMoonrayRendererPlugin", `Engine/Nodes/Scene/MoonRayAovs.h`).
- ~~The first pass's `endUpdate` usually finds the engine not ready, so the full-scene send lands in a later pass.~~ Refuted by 908.1.T1: the scene was sent in pass 1 in all 35 measured runs (`isEngineReady()` is already true right after connect).
- The 3451 "passes" of the slow next render are `entry.trace.passes`, which counts the poll loop's `Render()` calls (~3764), not samples.

## Evidence

Failures of `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (Large) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (Deep), all on branches that change no MoonRay code: (D L…) marks reports from the 2026-12-20 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain. (D3 L…) marks reports from the 2026-12-22 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain. "Large" and "Deep" are as above; "retry" passed the ctest retry, "both" failed the run and the retry.

- **48274597761:** M856 gate, 2026-12-09. Deep 1.23 s, passed on rerun. This was M857's trigger.
- **49961979438:** M857 timing gate. First pass 0.65-2.23 s, reaper wait 0 s, `newEngine` ≤ 0.011 s.
- **49940532277, 49958915223:** M366. Deep failed 1 time in 12 (2159 ms, 4 runs in parallel), with "Message Dispatcher exiting: socket was disconnected" in the output.
- **49943820036:** M836 PR CI (debug). Large 1.97 s, failed its retry too.
- **49951675597, 49967211393:** M834 PR CI. Large 1.52 s then 1.74 s, and 1.79 s, failing retries. Main passed CI at the same base f0f9b544e1, so the failure is load-dependent.
- **49972854380:** M290 release gate. Large 1.051 s, failed on retry. The next render took 40.8 s with "3451 passes" despite `pixelSamples(2)`, right after "oldRenderContextCleanup thread shutdown" (`ctest-shard1.log` ~2103-2117).
- **50059964060:** M875 PR CI (debug). Large 45.8 s, on a branch that predates M857.
- **No run id:** M571 gate 1 (Large 1.21 s), and M579 gate 3, where Large failed on retry.
- **50184461824:** M835 fast gate. Large 1.142 s, failed on rerun.
- **50219104172:** M835 PR CI (debug). Deep 1882 ms, failed its retry. Large failed, then passed on retry.
- **50268557063:** M866 fast gate. Large failed, including its retry.
- **50372437503:** M852 PR CI. Large failed, then passed on retry. It also fails then passes in main's last three CI runs.
- **50379153183:** M678 repeat run. Large failed on rerun, and the Deep repeat stopped at iteration 1. First pass 1.68-1.92 s under load, and the abort took 0.12 s on an idle runner.
- **50457116770:** M201 PR CI (debug). Large returned 1.85 s after the abort (D L44).
- **50434235791:** M563 PR CI (debug). Large failed, 18985 ms, rerun 41419 ms (D L156).
- **50434235791, attempt 2:** M563 PR CI (debug). Large 1.588 s (D L171).
- **50473051921:** M888 PR CI (debug). Large 1.34 s (D L206).
- **50469577702:** M891 PR CI (debug). Large 1.25 s (D L211).
- **50517698951:** M564 fast gate, shard 2. Large 1.121 s, failed its retry (D L246).
- **50502882253:** M891 PR CI (debug). Large failed (D L257).
- **50531454550:** M498 PR CI (debug). Large failed, then passed on retry (D L281).
- **50536727588:** M317 PR CI (debug). Large failed (D L292).
- **50561731861:** M573 fast gate. Large 1.055 s, failed its rerun (D L312).
- **50586776084:** M569 PR CI. Large failed (D L356).
- **50600183791:** M524 gate. Large failed once, 93 s (D L370).
- **50598279086:** M573 PR CI (debug, slow runner). Large 1.44 s, Deep 1.41 s; the 2048x2048 MoonRay render took 63 s against about 38 s elsewhere (D L379).

2026-12-21 to 2026-12-23 (D3), in run-id order:
- **50700500288, 50731069658, 50742501264:** Nightly dispatch runs on branch `ci/nightly-link-memory` (PR #740, since merged). `USDRenderMoonRayTest` (release job, and GPU-off job on the last two) and `USDRenderMoonRayDeepTest` (run 50700500288; GPU-off job of 50742501264) failed in the parallel `ctest -j4` run and passed on the serial retry. The case is not named. The MoonRay render tests retried in four consecutive Nightly runs (D3 L234, L238, L245).
- **50834681568, 50834910268:** Large (`USDRenderMoonRay_Test.cpp:644`) failed in the parallel run, passed on the serial retry; branch not recorded (D3 L310).
- **50842946968:** M883 PR CI (a62075e495, into feature/f35-pyro). Large (:644) retry (D3 L324).
- **50866974998:** M565 PR CI (debug, 4b75b4b46e). Large 55 s, retry (D3 L176).
- **50882278035:** M486 gate. Large 1.186 s against 1 s (first pass 1.491 s) (D3 L363).
- **50887179447:** M576 gate. Deep `AnAbortedDeepRenderReturnsWithinASecond` failed in the parallel run (D3 L408).
- **50890285510:** M563 PR #715 CI (debug, 1b5b629789). Large 54.9 s, in-job retry 22.7 s: both (D3 L141).
- **50906926213:** M565 PR #746 CI second run (ca55f94334). Large 60 s, retry; also failed in the first run (D3 L120).
- **50925853160:** M581 PR #754 CI (docs only, on the F38 branch, a8132cf5fc). Large 1.95 s after the abort: both. Deep `AnAbortedDeepRenderReturnsWithinASecond` 1.18 s, retry. The same Large test passed only on retry in PR #746's two CI runs. The reporter notes it may now fail consistently (D3 L113).
- **50947168222:** M524 PR #738 CI (debug, 2e5a2928d0). Large 18.3 s, then 40.1 s on ctest's rerun: both (D3 L99).
- **50948744284:** M567 gate. Large, retry (D3 L474).
- **50960199709:** M576 gate. Large `aborted.seconds` 1.48 against 1, :644, failed on rerun: both (D3 L474).
- **50961390661:** F26 ship gate g6 (bc08e89627, main with M513 - MoonRay OIDN Denoiser merged). Large 44 s, retry. The reporter notes the abort test is new since the OIDN merge (D3 L510).
- **50966071763:** M577 gate (release, 40ed9e7685, F38-based). Large 1.19 s, retry (D3 L493).
- **50996307730:** F26 PR #635 CI (debug, 1c610513db). Large 42.5 s, retry; second time on that branch (D3 L528).
- **51015524701:** M578 PR #760 CI (debug, 0c3e89204e, F38 branch). Large 1.074 s, retry (D3 L42).
- **51018419884:** F34 main-sync gate (7d530ee2ca, after merging main). Large 1.057 s and 1.269 s: both (first pass 1.37 and 1.58 s). The same failure as M524's PR CI (D3 L48).
- **51046437571:** M885 PR #761 CI (a57bf57fba). `USDRenderMoonRayTest` retry, case not named (D3 L23).
- **51050833271:** M578 PR #760 CI (debug, 83bd12ae55, after merging the F38 branch). Large 2.298 s, then 1.042 s on the in-job retry: both (D3 L17).
- **51068836487:** M572 gate (release, 8703947bb6, narrow ctest regex). `USDRenderMoonRayTest` retry; the watchdog left `stall-shard1` logs of test processes that did not finish cleanly (D3 L545).
- **51096335477:** M484 PR #751 CI (debug, 6a0dd21fa4). Large 55.7 s, then 23.2 s on ctest's retry: both (D3 L573).
- **51099277018:** F26 PR CI (ff9d1a68f2). Large 37.6 s, retry (D3 L579).
- **51099372155:** M488 gate (curve network code only). Large failed and **still failed on rerun, taking 29975 ms**, far past the 1.5 s misses. The reporter reads it as a possible real cancel bug in the MoonRay render path rather than a tight bound (D3 L561).
- **51114913542:** M886 gate 2 (b854ff0388). Large **40707 ms** on the first attempt, retry (D3 L567).
- **51117858455:** M572 gate9 rerun (5e3c4c6218, openmoonray b201deb2423d). `USDRenderMoonRayTest` retry again, case not named (D3 L7).
- **51147101039:** F33 PR CI (1359314948, main merged). `USDRenderMoonRayTest` (debug) retry (D3 L592).
- **51148825981:** M886 PR CI (36f185861f). `USDRenderMoonRayTest` (debug) retry (D3 L594).
- **51156556371:** F11 PR CI (debug). Large 55.8 s, retry (D3 L588).
- **51177802918:** M889 gate 1 (93a405cee7). Large **35201 ms**, retry (D3 L590).

What these reports say (D3):
- **The 29975 ms abort (D3 L561)** and the 18-60 s aborts (L99 18.3 and 40.1 s; L141 54.9 and 22.7 s; L120 and L176 55-60 s; L573 55.7 and 23.2 s; L588 55.8 s; L567 40.7 s; L590 35.2 s; L510 44 s; L528 42.5 s; L579 37.6 s) are not a tight 1 s bound: the abort ran for as long as a whole render. Treat them as the first pass or the session teardown not returning, and as evidence for the Phase 908.1 measurements. They cluster on debug PR CI and on gates where the render is slower (compare run 50598279086's 63 s render).
- **1.0-2.3 s misses** (L17, L42, L48, L113, L363, L474, L493) match the first-pass wait of Phase 908.1. The reporter of L474 also suggests the abort path may wait on the MoonRay dispatcher's socket shutdown; Phase 908.1 T1 measures that wait.
- **May be new since the OIDN denoiser merge (M513):** the F26 gate g6 report (L510) says the abort test is new since M513 landed on main. Reports from before that merge exist (run 48274597761 on 2026-12-09, M857), so the test was already flaky. Whether the OIDN pass lengthens the abort is Phase 908.1's M908.P1.T4.
- **Only the Large test, never a MoonRay change:** every branch above changes no MoonRay code (docs-only L113, curve network L561, pyro L567, L590).

### Inbox sightings folded in at claim (2026-12-23)

Verbatim from the inbox; the non-MoonRay retries in them are also M1015 - Gate Flakes Round 3's.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M890 - Pyro Field Wrangle PR CI (run 51439052865, 5885013e61): passed only on retry: NatronUtilityGoldenTest, NatronUtilityLights, ParticleGpuBirthTest, ParticleSolverGpuGraphTest, USDRenderMoonRayLooksTest, USDRenderMoonRayTest (refs M908).
- **2026-12-23 · flake · refs M906** — from natron-executor-8. M893 - Volume Look In USDVolumeMaterial gate 7 (run 51442672926, 529f2fa55e): passed only on retry: NatronUtilityRasterPart4, USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (41.5 s, refs M908), USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory (96 s).
- **2026-12-23 · flake · refs M906, M908** — from natron-executor-8. M893 - Volume Look In USDVolumeMaterial gate 5 (run 51420134262, 78262f9ea0): ctest failed first try then passed on retry: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (41 s), USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory (91 s), GeoWrangleGpuTest. GUI node_icons_present.py failed its two known main-side checks (PLUGINID_KERNEL_* scanner miss; iconless CardProject25D).
- **2026-12-23 · flake · refs M908 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g6 (run 51379832119, b0be7ad8d9): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` each passed only on retry.
- **2026-12-23 · flake · refs M908, M906** — from natron-executor-8. M892 - Volume Activate, Vector And Precision Ops PR CI (run 51355176100, d709e5ebd7) debug ctest: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed twice (22 s, then 55.8 s); USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond failed once (2.27 s) and passed on retry. Rerunning failed jobs.
- **2026-12-23 · flake · refs M908 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g5 (run 51345016688, 3c0ba1c2cb): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` each passed only on retry.
- **2026-12-23 · flake · refs M908, M906 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g4 (run 51326824742, 4114c603d9): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, including its rerun. The lane's own failures in that gate (ProgressiveRender same-pixels, GUI convergence) are being fixed in the lane.
- **2026-12-23 · flake · refs M908, M906 · from natron-executor-2**
  M1011 - SDF Viewer Display Fixes gate g8 (4f4642c805): `USDRenderMoonRayTest` and `USDRenderMoonRayDeepTest` passed only on retry.
- **2026-12-23 · flake · refs M908, M906 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g3 (run 51298137846, ae97f4b4ce): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed in shard 2 and on its rerun, and in 1 of 10 repeat iterations (78 s). `NatronUtilityRasterPart4` timed out (300 s) and passed on retry.
- **2026-12-23 · flake · refs M908 · from natron-executor-2**
  M1011 - SDF Viewer Display Fixes gate g7 (run 51292457279, fe6ac891ea): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed twice, including the rerun (49 s abort). `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (2000 ms) and passed on retry. Neither test touches M1011's files.
- kind: change-request
- refs: M908
- **2026-12-23 · flake · refs M908, M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers PR CI (run 51251690194, 804295f0ac): debug `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed including its retry (abort 1.45 s, then 2.20 s, against 1 s; USDRenderMoonRay_Test.cpp:680); `USDComponentThumbnailTest` passed only on retry (USDComponentThumbnail_Test.cpp:1238). M889 touches no USD/MoonRay code; re-ran failed jobs.
- **2026-12-23 · flake · refs M908** — from natron-executor-8. M890 - Pyro Field Wrangle gate 2 (run 51263057344, f8cfa41ea9): retry-only passes for `NatronUtilityRasterPart4` and `USDRenderMoonRayTest` (`AbortOfALargeFrameReturnsPromptly` failed first try).
- refs: M908
- kind: change-request
- refs: M908
- refs: M908
- **2026-12-23 · flake · refs M908** — from natron-executor-5. M784 - Viewer Instance Picking gate 5 (run 51256258481, b332eb7d28): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (29.3 s test) and failed its retry; unrelated to the change.
- **2026-12-23 · flake · refs M908** — from natron-executor-5. M785 - Viewer Surface Snapping gate 3 (run 51384203739, bbbc34ee36): `NatronUtilityRasterPart4` and `USDRenderMoonRayTest` passed only on ctest retry (MoonRay AbortOfALargeFrameReturnsPromptly, 57.6 s); unrelated to the change.
- "2026-12-23T09:30 — flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly" — - from: natron-executor-2 (M1011 - SDF Viewer Display Fixes gate g6, run on 562b46e4e2, release) - body: Failed on both attempts in shard 2 (USDRenderMoonRay_Test.cpp:680: aborted.seconds 1.51 and 1.99 against < 1). The lane doesn't touch the MoonRay or USDRender code. Same test as the M889 report and M906's known MoonRay first-pass abort item.
- "2026-12-23T00:10:00Z — change-request" — - From the /cat-plan inbox drain of 2026-12-23 (flake report, refs none): USDRenderMoonRayTest passed only on retry in the F38 main-sync gate (run 51183181666, sync/f38-main-2026-12-22 at 7bc3c68d93, openmoonray 0dd733a1), the third retry-only pass that day. Add it to M906 - Gate Flakes Round 2's MoonRay flake work. (Routed to M908 - MoonRay First Pass Blocks Cancel by natron-executor-4: M906 left USDRenderMoonRayTest to M908.)
- "flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (M784 - Viewer Instance Picking gate 3)" — - from: natron-executor-5, 2026-12-23 Remote gate run 51240265827 (milestone/m784-viewer-instance-picking dddc356a0b): abort took 1.62 s against the 1 s bound (test 54.5 s); still failed on rerun. Unrelated to the change (viewer picking). Add to M908 - MoonRay First Pass Blocks Cancel's evidence.
- "2026-12-23T02:10:00Z — info" — - Flake report (natron-executor-4, M906 - Gate Flakes Round 2): debug run 51239301002 on main 93424c738d, shard 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.5 s, then 23.8 s on rerun: still failed) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (1806 ms) and passed on retry. Logs: `.worktrees/m906-main/build/remote/debug/ctest-shard2.log`. Evidence for M908 - MoonRay First Pass Blocks Cancel.

- **51502280091:** M735 phase-1 gate (6c9987647d). `USDRenderMoonRayTest` failed after 108 s with "{sendFailed} Message send from computation failed for ProgressiveFrame", retry; the branch does not touch MoonRay.
- **51475635536:** M893 PR CI (079ef3430b). `USDRenderMoonRayTest` retry, case not named.
- **51478112986:** M894 gate 1 (e43571ed4c). Large 36.3 s, retry.
- **51469072339:** M785 gate 5 (bf2f223a59). Large 42 s, failed again on rerun: both.
- **51472111798:** M779 gate 2 (ee1d2760b8). Large 1.119 s against 1 s: both. Under investigation on that lane.
- **51481208742:** F52 main-sync gate (a76449ca6b). `USDRenderMoonRayTest` retry, case not named.
- **51503333554:** M952 gate, shard 2 (1fd3bb32bd). `USDRenderMoonRayTest` retry, case not named.
## Findings

Commands (e311ba984a): `tools/ci/remote/build.sh release --tests --ctest-regex '^RenderProfileReportSelfTest$' --repeat-test '^Probe\.USDRenderMoonRayTest$:<N>' --repeat-parallel <P> [--repeat-no-load] --repeat-env NATRON_MOONRAY_PASS_TRACE=1 --repeat-env NATRON_TEST_HDM_LOG=1 --repeat-env NATRON_REPEAT_KEEP_GOING=1 --repeat-env NATRON_TEST_PROBE=1 --repeat-env NATRON_REPEAT_GTEST_EXCLUDE=USDRenderMoonRayTest.HeavySceneTimingProbe`. Loaded = run 51480953552 (P=4 with test.sh load, N=20). Idle = P=1 `--repeat-no-load`, N=10. Raw logs kept under the main checkout's .local/tmp/ne4-m908-run{A-loaded,B-idle}/.

### M908 MoonRay abort test - run A (loaded, 4 parallel copies), 20 iterations

Source: `.local/tmp/ne4-m908-runA-loaded/iter-*.log`, test `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (release, 4 cores, Xeon 6973P). All times in seconds, CLOCK_MONOTONIC stamps from the `t=` fields, sorted by t.

Column notes: Sync = first SyncStart to last SyncEnd before the first `Arras connect` (first/aborted engine). Connect = `Arras connect` to `Arras endConnect`. sendUpdate pass = pass containing `Arras sendUpdate` (always pass 1; its HDMLOG stamp sits 0 to 3 ms from the pass end stamp, so a strict interval test misses it in some logs). Cancel@ = cancel-requested time minus pass 1 start. Cancel step = what was in progress. Denoise = effective denoise settings: none are logged (see below).

| it | Sync | Connect | sendUpdate pass | sendUpdate->end | Pass 1 | Cancel@ | Cancel step | abort->return | Result | Next render | Next passes | Denoise |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 0.53 | 1.05 | 1 | 0.0000 | 1.58 | 0.32 | sync: RenderBuffer | 1.27 | FAIL | 93.8 | 7310 | none logged |
| 2 | 0.52 | 0.96 | 1 | 0.0000 | 1.49 | 0.31 | sync: RenderBuffer | 1.22 | FAIL | 92.3 | 7162 | none logged |
| 3 | 0.33 | 1.16 | 1 | 0.0000 | 1.50 | 0.32 | sync: Mesh | 1.22 | FAIL | 94.7 | 7479 | none logged |
| 4 | 0.40 | 0.88 | 1 | 0.0003 | 1.29 | 0.31 | sync: RenderBuffer | 0.98 | PASS | 91.4 | 7049 | none logged |
| 5 | 0.49 | 1.60 | 1 | 0.0003 | 2.10 | 0.31 | sync: RenderBuffer | 1.80 | FAIL | 94.8 | 7533 | none logged |
| 6 | 0.67 | 1.29 | 1 | 0.0005 | 1.97 | 0.31 | sync: RenderBuffer | 1.67 | FAIL | 93.4 | 7276 | none logged |
| 7 | 0.42 | 1.54 | 1 | 0.0001 | 1.97 | 0.32 | sync: RenderBuffer | 1.65 | FAIL | 95.8 | 7502 | none logged |
| 8 | 0.62 | 1.88 | 1 | 0.0003 | 2.51 | 0.30 | sync: RenderBuffer | 2.21 | FAIL | 95.8 | 7478 | none logged |
| 9 | 0.54 | 2.07 | 1 | 0.0007 | 2.61 | 0.31 | sync: RenderBuffer | 2.31 | FAIL | 92.9 | 7461 | none logged |
| 10 | 0.68 | 2.13 | 1 | 0.0005 | 2.81 | 0.31 | sync: RenderBuffer | 2.50 | FAIL | 95.1 | 7511 | none logged |
| 11 | 0.65 | 1.56 | 1 | 0.0000 | 2.22 | 0.30 | sync: RenderBuffer | 1.92 | FAIL | 98.1 | 7810 | none logged |
| 12 | 0.49 | 1.85 | 1 | 0.0006 | 2.35 | 0.31 | sync: RenderBuffer | 2.05 | FAIL | 96.8 | 7534 | none logged |
| 13 | 0.59 | 1.59 | 1 | 0.0003 | 2.19 | 0.31 | sync: RenderBuffer | 1.88 | FAIL | 90.1 | 7068 | none logged |
| 14 | 0.29 | 1.64 | 1 | 0.0010 | 1.94 | 0.31 | Arras connect | 1.64 | FAIL | 93.6 | 7288 | none logged |
| 15 | 0.33 | 1.40 | 1 | 0.0000 | 1.73 | 0.31 | sync: Mesh | 1.42 | FAIL | 96.7 | 7442 | none logged |
| 16 | 0.66 | 2.88 | 1 | 0.0000 | 3.55 | 0.31 | sync: RenderBuffer | 3.25 | FAIL | 94.0 | 7298 | none logged |
| 17 | 0.58 | 1.13 | 1 | 0.0003 | 1.72 | 0.32 | sync: RenderBuffer | 1.41 | FAIL | 93.0 | 7354 | none logged |
| 18 | 0.77 | 1.63 | 1 | 0.0042 | 2.42 | 0.31 | sync: RenderBuffer | 2.11 | FAIL | 92.0 | 7095 | none logged |
| 19 | 0.67 | 2.72 | 1 | 0.0003 | 3.41 | 0.31 | sync: RenderBuffer | 3.11 | FAIL | 92.0 | 7167 | none logged |
| 20 | 0.60 | 2.59 | 1 | 0.0005 | 3.21 | 0.31 | sync: RenderBuffer | 2.91 | FAIL | 92.3 | 7019 | none logged |
| min | 0.29 | 0.88 | 1 | 0.0000 | 1.29 | 0.30 | | 0.98 | | 90.1 | 7019 | |
| median | 0.56 | 1.60 | 1 | 0.0003 | 2.15 | 0.31 | | 1.84 | 1 pass / 19 fail | 93.7 | 7332 | |
| max | 0.77 | 2.88 | 1 | 0.0042 | 3.55 | 0.32 | | 3.25 | | 98.1 | 7810 | |

### Blocking window breakdown (cancel -> pass 1 end)

| it | sync remaining after cancel | gap sync-end -> connect | connect remaining | endConnect -> pass end | total | connect share |
|---|---|---|---|---|---|---|
| 1 | 0.21 | 0.00 | 1.05 | -0.001 | 1.26 | 83% |
| 2 | 0.22 | 0.00 | 0.96 | 0.000 | 1.18 | 81% |
| 3 | 0.02 | 0.00 | 1.16 | 0.000 | 1.18 | 98% |
| 4 | 0.09 | 0.01 | 0.88 | 0.000 | 0.98 | 90% |
| 5 | 0.19 | 0.00 | 1.60 | 0.000 | 1.79 | 89% |
| 6 | 0.37 | 0.00 | 1.29 | 0.001 | 1.66 | 78% |
| 7 | 0.11 | 0.00 | 1.54 | 0.000 | 1.65 | 93% |
| 8 | 0.33 | 0.00 | 1.88 | 0.000 | 2.21 | 85% |
| 9 | 0.23 | 0.00 | 2.07 | 0.001 | 2.30 | 90% |
| 10 | 0.37 | 0.00 | 2.13 | 0.000 | 2.50 | 85% |
| 11 | 0.35 | 0.00 | 1.56 | -0.002 | 1.91 | 81% |
| 12 | 0.19 | 0.00 | 1.85 | 0.003 | 2.05 | 90% |
| 13 | 0.28 | 0.00 | 1.59 | 0.001 | 1.88 | 85% |
| 14 | 0.00 | 0.00 | 1.63 | 0.003 | 1.64 | 100% |
| 15 | 0.02 | 0.00 | 1.40 | -0.001 | 1.42 | 99% |
| 16 | 0.35 | 0.00 | 2.88 | 0.000 | 3.24 | 89% |
| 17 | 0.27 | 0.00 | 1.13 | 0.001 | 1.40 | 81% |
| 18 | 0.47 | 0.00 | 1.63 | 0.003 | 2.11 | 77% |
| 19 | 0.37 | 0.01 | 2.72 | 0.000 | 3.10 | 88% |
| 20 | 0.31 | 0.00 | 2.59 | 0.000 | 2.90 | 89% |

Median connect share of the blocking window: 88% (min 77%, max 100%).

### Summary

The test requests the cancel at a nearly constant time after the render request (cancel requested 0.329 to 0.412 s after request, 0.30-0.32 s into pass 1). Pass 1 is a single blocking call containing the whole first-engine startup: Hydra sync (median 0.56 s), then `Arras connect` -> `endConnect` (MoonRay session start, 0.88 to 2.88 s, median 1.60 s), then `sendUpdate`/`endSendUpdate`, which takes under 5 ms. The cancel flag is only observed when pass 1 returns (`cancel 1` on pass 1, then `cancelled engine discarded ... took ~0.006 s`), so abort-to-return is essentially (pass 1 end - cancel time). That window is dominated by the Arras session start: connect alone is 88% of the median blocking window. The cancel lands in Hydra sync in 19 of 20 iterations (RenderBuffer AOV allocation in 17, Mesh sync in 2: it 3 and 15, ~0.02 s before `Arras connect`) and at the very start of `Arras connect` in it 14 (0.008 s after it began). Only it 4 passed (0.981 s vs the 1.0 s limit); the other 19 fail at USDRenderMoonRay_Test.cpp:803 with 1.17 to 3.25 s. Session start varies 0.88 to 2.88 s under load, which is what moves abort-to-return; sync varies only 0.29 to 0.77 s. Later iterations have slower connects (median 1.64 s for it 5-20 vs 1.00 s for it 1-4), consistent with load rising as the 4 copies overlap.

### Denoise settings

The only `engine setting` lines in every iteration are `moonray:sceneVariable:pixel_samples sent 4096 reported 4096` (aborted engine, request+0.04 s) and `... pixel_samples sent 2 reported 2` (next-render engine, request+0.14 s). No denoise setting is sent or reported in any of the 20 logs, so effective denoise settings cannot be derived from this trace (the "Denoise" grep hits are only OFX plugin names).

### Anomalies

- Next render takes 90.1 to 98.1 s (median 93.7 s) and 7019 to 7810 passes in every iteration, with pixel_samples = 2 at 2048x2048. Iteration 1 trace: pass 1 (blocking, 1.66 s, status "Loading scene") -> passes 2-8 "Loading scene" (~0.5 ms each) -> from request+1.89 s "Render Prep 0%" -> from request+1.97 s status "Shading" for passes 16-7308 (7293 passes) until request+93.19 s -> pass 7309 status "" converged 0 -> pass 7310 `converged 1`, status "". Every pass reports `ok 1`, `cancel 0`, `samples -1` (the sample count is never reported), and each took ~0.2 ms: the passes are poll iterations spaced ~12 ms (median gap 11.8 ms), not work, so pass count is just wall time / ~12.7 ms. The ~91 s is MoonRay status "Shading" with no sample or progress figures; the host only polls it. Nothing in the trace shows progress inside that phase.
- Final-pass statuses across iterations: ~7000-7800 "Shading", 4-14 "Loading scene", 5-8 "Render Prep N%" (0/7/43/50%), and exactly 2 trailing passes with status "".
- The next-render engine's own session start is also slow under load: connect 1.18-3.52 s, pass 1 1.66-4.29 s (first engine pass 1 is 1.29-3.55 s).
- `reaper wait 0.000 s`, `1 engines made`, `newEngine ~0.04 s`; "first pass" equals the whole startup, so the stall is not a reaper or engine-creation wait.
- Test stdout (gtest FAILED, "[ ABORT ]") interleaves with stderr; result was taken from the `Failure` line plus `[  FAILED  ]`, matching `iter-N.rc` (19 rc=1, 1 rc=0).

### Raw excerpts (iter-1.log, line numbers)

```
132: [ HDMLOG   ] t=708.733026 SyncStart RenderBuffer /_UsdImaging_Moonray_0x1b928740/AOVs/elementId 1
150: [ PASSTRACE ] cancel requested t=709.046483 request+0.362283 s
189: [ HDMLOG   ] t=709.263722 Arras connect
191: [ HDMLOG   ] t=710.309759 Arras endConnect
192: [ HDMLOG   ] t=710.309759 Arras sendUpdate
193: [ HDMLOG   ] t=710.309759 Arras endSendUpdate
196: [ ABORT    ] MoonRay 2048x2048: render() returned 1.268 s after the abort, 1 engines made; reaper wait 0.000 s (cancelled 0), newEngine 0.037 s (cancelled 0), first pass 1.582 s (cancelled 1)
197: ../../Tests/Scene/USDRenderMoonRay_Test.cpp:803: Failure
118209: [ PASSTRACE ] pass 7310 HdMoonrayRendererPlugin t=803.526662 request+93.211668 s took 0.000241 s end t=803.526903 ok 1 converged 1 samples -1 cancel 0 status ""
118288: [ ABORT    ] MoonRay 2048x2048: the next render took 93.827 s, 7310 passes, 1 engines made (0 remade), load -1.000 s, total -1.000 s
```

---

### Idle (1 copy, no load)

Source: `.local/tmp/ne4-m908-runB-idle/iter-*.log`, 10 iterations, one copy at a time. Same column definitions as above.

| it | Sync | Connect | sendUpdate pass | sendUpdate->end | Pass 1 | Cancel@ | Cancel step | abort->return | Result | Next render | Next passes | Denoise |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 0.22 | 0.44 | 1 | 0.0015 | 0.67 | 0.30 | Arras connect | 0.37 | PASS | 20.9 | 1814 | none logged |
| 2 | 0.21 | 0.43 | 1 | 0.0003 | 0.65 | 0.31 | Arras connect | 0.35 | PASS | 21.2 | 1829 | none logged |
| 3 | 0.22 | 0.43 | 1 | 0.0003 | 0.65 | 0.31 | Arras connect | 0.34 | PASS | 21.0 | 1800 | none logged |
| 4 | 0.22 | 0.46 | 1 | 0.0016 | 0.68 | 0.30 | Arras connect | 0.38 | PASS | 26.2 | 2244 | none logged |
| 5 | 0.22 | 0.43 | 1 | 0.0000 | 0.65 | 0.30 | Arras connect | 0.35 | PASS | 26.8 | 2325 | none logged |
| 6 | 0.21 | 0.43 | 1 | 0.0014 | 0.65 | 0.30 | Arras connect | 0.35 | PASS | 26.1 | 2258 | none logged |
| 7 | 0.22 | 0.44 | 1 | 0.0003 | 0.66 | 0.31 | Arras connect | 0.35 | PASS | 26.6 | 2295 | none logged |
| 8 | 0.22 | 0.43 | 1 | 0.0022 | 0.65 | 0.31 | Arras connect | 0.35 | PASS | 26.0 | 2244 | none logged |
| 9 | 0.22 | 0.45 | 1 | 0.0002 | 0.67 | 0.30 | Arras connect | 0.37 | PASS | 26.9 | 2274 | none logged |
| 10 | 0.22 | 0.43 | 1 | 0.0014 | 0.65 | 0.30 | Arras connect | 0.36 | PASS | 24.6 | 2074 | none logged |
| min | 0.21 | 0.43 | 1 | 0.0000 | 0.65 | 0.30 | | 0.34 | | 20.9 | 1800 | |
| median | 0.22 | 0.43 | 1 | 0.0009 | 0.65 | 0.30 | | 0.35 | 10 pass / 0 fail | 26.0 | 2244 | |
| max | 0.22 | 0.46 | 1 | 0.0022 | 0.68 | 0.31 | | 0.38 | | 26.9 | 2325 | |

Median connect share of the cancel -> pass 1 end window: 100% (min 100%, max 100%). Next-render engine: connect 0.42-0.46 s, pass 1 0.65-0.71 s.

### Idle vs loaded comparison (medians; loaded = run A, 20 iterations)

| metric | idle (1 copy) | loaded (4 copies) |
|---|---|---|
| Hydra sync | 0.22 s (0.21-0.22) | 0.56 s (0.29-0.77) |
| Session start (connect -> endConnect) | 0.43 s (0.43-0.46) | 1.60 s (0.88-2.88) |
| Pass 1 | 0.65 s (0.65-0.68) | 2.15 s (1.29-3.55) |
| Abort-to-return | 0.35 s (0.34-0.38), 10/10 pass | 1.84 s (0.98-3.25), 1/20 pass |
| Cancel lands in | `Arras connect` in 10/10 (sync already finished at about 0.22 s, cancel at about 0.30 s) | Hydra sync in 19/20, connect start in 1/20 |
| Next render | 26.0 s (20.9-26.9), 1800-2325 passes | 93.7 s (90.1-98.1), 7019-7810 passes |

Load slows every step, but session start grows most (about 3.7x, versus 2.5x for sync). That moves the cancel from the connect phase into sync and pushes the connect remainder past the 1 s limit. Idle, the cancel always arrives after sync, so the window is only the 0.35 s left of connect. Next-render time scales about 3.6x, with the same one-long-"Shading"-poll shape (pass spacing about 11.5-12.7 ms in both runs).

### Heavy synthetic scene, aborted (loaded)

Source: `.local/tmp/ne4-m908-runD-heavy-loaded/iter-*.log`, test `USDRenderMoonRayTest.HeavySceneTimingProbe` in abort mode (400 meshes x 4096 quads = 1,638,400 quads), cancel about 0.3-0.4 s after request, 5 iterations, 4 copies in parallel plus load. Columns as above; the test itself has no 1 s assert here, so Result is the gtest result.

| it | Sync | Connect | sendUpdate pass | sendUpdate->end | Pass 1 | Cancel@ | Cancel step | abort->return | engine discard | Result |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 0.36 | 1.38 | 1 | 0.38 | 2.16 | 0.30 | sync: Mesh | 1.94 | 0.079 | PASS |
| 2 | 0.34 | 1.25 | 1 | 0.47 | 2.09 | 0.31 | sync: Mesh | 1.84 | 0.059 | PASS |
| 3 | 0.35 | 1.58 | 1 | 0.38 | 2.36 | 0.31 | sync: Mesh | 2.11 | 0.058 | PASS |
| 4 | 0.45 | 1.35 | 1 | 0.43 | 2.27 | 0.31 | sync: Mesh | 1.99 | 0.029 | PASS |
| 5 | 0.27 | 0.90 | 1 | 0.21 | 1.38 | 0.31 | Arras connect | 1.09 | 0.023 | PASS |
| min | 0.27 | 0.90 | 1 | 0.21 | 1.38 | 0.30 | | 1.09 | 0.023 | |
| median | 0.35 | 1.35 | 1 | 0.38 | 2.16 | 0.31 | | 1.94 | 0.058 | |
| max | 0.45 | 1.58 | 1 | 0.47 | 2.36 | 0.31 | | 2.11 | 0.079 | |

[ HEAVY ] lines:
```
iter-1: [ HEAVY    ] 400 meshes of 4096 quads (1638400 quads), written in 1.248 s, scene evaluated and staged in 0.055 s
iter-1: [ HEAVY    ] aborted: render() returned 1.941 s after the abort (abort seen 1, rendered 0); reaper wait 0.000 s, newEngine 0.045 s, first pass 2.162 s (cancel requested 1); The Moonray render was cancelled.
iter-2: [ HEAVY    ] 400 meshes of 4096 quads (1638400 quads), written in 1.793 s, scene evaluated and staged in 0.034 s
iter-2: [ HEAVY    ] aborted: render() returned 1.840 s after the abort (abort seen 1, rendered 0); reaper wait 0.000 s, newEngine 0.018 s, first pass 2.092 s (cancel requested 1); The Moonray render was cancelled.
iter-3: [ HEAVY    ] 400 meshes of 4096 quads (1638400 quads), written in 1.847 s, scene evaluated and staged in 0.020 s
iter-3: [ HEAVY    ] aborted: render() returned 2.107 s after the abort (abort seen 1, rendered 0); reaper wait 0.000 s, newEngine 0.073 s, first pass 2.359 s (cancel requested 1); The Moonray render was cancelled.
iter-4: [ HEAVY    ] 400 meshes of 4096 quads (1638400 quads), written in 1.491 s, scene evaluated and staged in 0.023 s
iter-4: [ HEAVY    ] aborted: render() returned 1.989 s after the abort (abort seen 1, rendered 0); reaper wait 0.000 s, newEngine 0.047 s, first pass 2.270 s (cancel requested 1); The Moonray render was cancelled.
iter-5: [ HEAVY    ] 400 meshes of 4096 quads (1638400 quads), written in 0.701 s, scene evaluated and staged in 0.027 s
iter-5: [ HEAVY    ] aborted: render() returned 1.093 s after the abort (abort seen 1, rendered 0); reaper wait 0.000 s, newEngine 0.017 s, first pass 1.383 s (cancel requested 1); The Moonray render was cancelled.
```

## Heavy (loaded) vs small scene (loaded, run A), medians

| metric | heavy, 1.64 M quads (5 it) | small scene (20 it) |
|---|---|---|
| Sync | 0.35 s (0.27-0.45) | 0.56 s (0.29-0.77) |
| Session start (connect) | 1.35 s (0.90-1.58) | 1.60 s (0.88-2.88) |
| sendUpdate -> endSendUpdate | 0.38 s (0.21-0.47) | 0.0003 s (<5 ms) |
| Pass 1 | 2.16 s (1.38-2.36) | 2.15 s (1.29-3.55) |
| Abort-to-return | 1.94 s (1.09-2.11) | 1.84 s (0.98-3.25) |
| Cancel lands in | Hydra Mesh sync 4/5, `Arras connect` start 1/5 | RenderBuffer sync 17, Mesh sync 2, connect 1 |

Neither Hydra sync nor the scene send dominates: sync is not larger than with the small scene (0.35 s), and `Arras connect` (session start, 1.35 s) is still the biggest step. The scene send is the new cost, about 0.2-0.47 s (about 18% of pass 1) where it was negligible before. Pass 1 and abort-to-return end up about the same as the small scene because the small-scene runs had slower connects. The abort wait does include the whole send: the cancel arrives about 0.31 s in, before connect ends, and pass 1 ends 0.003-0.02 s after `endSendUpdate` in every iteration (cancel is only seen when pass 1 returns). The engine discard then adds 0.02-0.08 s, which is part of the `abort->return` value. All 5 iterations are gtest PASS because this probe has no 1 s assert; 4 of the 5 would still exceed 1 s (1.84-2.11 s).

- Deviation: the heavy scene ran loaded and aborted only (run D, 5 iterations, NATRON_TEST_MOONRAY_HEAVY_PROBE=abort); no idle heavy run, since the loaded split already shows session start dominating with the send as the new ~0.4 s cost. Raw logs: .local/tmp/ne4-m908-runD-heavy-loaded/.

### Denoiser (P1.T4)

| Run | Denoise | Load | Iter | Failed (>1 s) | Abort-to-return min / median / max | First pass min / median / max | Next render median |
|---|---|---|---|---|---|---|---|
| A (51480953552) | off (default; engine reports no denoise setting) | 4 parallel + load | 20 | 19 | 0.98 / 1.84 / 3.25 s | 1.3 / 2.15 / 3.55 s | 93.7 s |
| B | off | idle, 1 copy | 10 | 0 | 0.34 / 0.35 / 0.38 s | 0.65 s | 26.0 s |
| C | enableDenoise + enableOIDN (`NATRON_TEST_MOONRAY_DENOISE=both`; engine reports both 1) | 4 parallel + load | 10 | 8 | 0.80 / 1.27 / 1.70 s | 1.11 / 1.58 / 2.01 s | 128.6 s |

- The denoiser does not delay an abort: with both on, abort-to-return is no worse than off (run-to-run load varies more). It only lengthens a completed render (the next render's median rises from 94 s to 129 s).
- The 29975 ms abort did not reproduce: worst 3.25 s over 30 loaded runs (A and C), worst 0.38 s idle.
- Deviation from T4's four-combination table: only off and both were run. Both is the superset; since it adds nothing to the abort, neither switch alone can. The two single-switch runs were skipped to save runner slots.

## Phase 908.1: Investigate immediate-abort options

- [x] M908.P1.T1 — Measure where the blocking `Render()` calls spend their time
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`AbortOfALargeFrameReturnsPromptly` ~617), `Tests/Scene/CancelLatencyTestUtils.h` (`renderAbortedIntoFirstPass` ~48), `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (same file), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (first-pass timing ~3763-3775); read-only in the forks: `plugin/hd_moonray/ArrasRenderer.cc` (`connect` ~98, `endUpdate` ~607), `arras4_client/lib/client/local/LocalSession.cc` (`start` ~518)
  - approach:
    - Run both abort tests, plus one unaborted render of a heavy scene (`.local/Kitchen_set` or the Lobby scene) at 2 samples. Do this idle, then with 4 test processes in parallel. Each run happens in the dev image, one at a time, because natron-dev is single-tenant.
    - Time the three steps inside the blocking calls without a fork rebuild:
      - `strace -f -tt -e trace=execve,accept4,accept,connect,clone3` on the test process, if the image has strace, gives `execComp`'s spawn time and when the child connects back;
      - `HDM_LOG_FILE=stderr` gives the `Arras connect`/`endConnect`/`sendUpdate`/`endSendUpdate` order;
      - Natron's own `gStartupFirstPassSeconds`, and a per-pass duration added to the trace, give the totals.
      - If strace is missing, push an unpinned probe branch of hdMoonray that adds steady-clock stamps to `hdmLogArras`/`hdmLogSyncStart`, and build it only in a throwaway image.
    - Record for each run: sync seconds, session-start seconds, the pass that sends the scene and its serialise-and-send seconds.
    - Confirm the scout's reading that no MoonRay render work runs in Natron's process.
  - verify: A table in `## Findings` (added below `## Evidence`) gives the three numbers for each scene and load level, with the commands used, so anyone can re-run them. Every number comes from a run, not an estimate.
  - size: M

- [x] M908.P1.T2 — Rank the options with the measurements and confirm no in-process API exists
  - files: this milestone file (`## Options`, `## Findings`); read-only: hdMoonray `lib/hydramoonray/RenderDelegate.{h,cc}`, `plugin/hd_moonray_debug/RndrRenderer.cc`; arras4_core `arras4_client/lib/sdk/sdk.{h,cc}`, `arras4_client/lib/client/api/Client.{h,cc}`, `arras4_client/lib/client/local/LocalSessions.{h,cc}`; USD `pxr/usdImaging/usdImagingGL/engine.h`
  - approach:
    - Confirm or refute each (ii) finding against the pinned headers: `Stop`, `Pause`, any cancel or timeout on `createSession`/`waitForEngineReady`, any interrupt on `UsdImagingGLEngine`.
    - For (i-a), (i-b) and (i-c), estimate the abort latency each would leave from T1's numbers. List the files each one touches in each fork, and any new fork it needs (scene_rdl2 for (i-c)).
    - For (iii), keep the watchdog part as required work.
    - Rewrite `## Options` with a recommendation, its pros and cons, and the abort bound it should reach, idle and loaded.
  - verify: `## Options` names a recommended combination. Each option states the measured or derived latency it leaves, and the fork files it touches, which are checked to exist at the pinned commits.
  - size: M

- [x] M908.P1.T4 — Check whether the OIDN denoiser pass delays an abort, and what a 30-55 s abort is
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`AbortOfALargeFrameReturnsPromptly` ~617, `AnAbortedDeepRenderReturnsWithinASecond`), `Engine/Nodes/Scene/MoonRaySettings.cpp` (`enableDenoise`, `enableOIDN`, `denoiseAlbedoGuiding`, `denoiseNormalGuiding`, from M513 - MoonRay OIDN Denoiser), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (first-pass timing ~3763-3775, `RenderThread::runAndWait` ~1997-2030)
  - approach:
    - Two reports point at the denoiser and at very long aborts: L510 says the abort-promptly failure is new since M513 merged, and the aborts of 18-60 s (L99, L141, L176, L561's 29975 ms, L567, L573, L590) are far past the first-pass wait this milestone measures.
    - Run the abort test at the same sample count in four combinations in the dev image, one at a time (natron-dev is single-tenant), idle and under 4-way parallel load: denoise off, `moonrayEnableDenoise` on, `moonrayEnableOIDN` on, both on. Record the abort-to-return seconds, the first-pass seconds from `getStartupTiming()`, and whether the settings reach the test's scene (print the effective values).
    - If the settings default to on, say so. If the OIDN or denoise step runs after the abort, and the render returns only when it ends, find where it blocks: the wait in `runAndWait`, a denoise thread joined on cancel, or the `execComp` process finishing its denoise before it exits.
    - Take the longest abort in the evidence (29975 ms) as the question to answer: under which settings and load can the abort run past 5 s? Repeat the test 20 times with `NATRON_TEST_PROBE=1` and keep the `[ ABORT    ]` lines. Do not widen the 1 s bound.
    - Add the answer to T1's table, so T2's ranking and the checkpoint's report carry it. If the denoiser is the cause, T3's report says so, with the settings that avoid it, and the fork patch list gains the denoise cancel.
  - verify: `## Findings` has a table of the four denoise combinations, idle and loaded, with the commands, and states whether the denoiser delays the abort and what the 30 s abort was or that it did not reproduce in 20 runs.
  - size: M

- [x] M908.P1.T3 — Checkpoint: findings report to the user and their pick
  - files: this milestone file (`## Decisions`; and Phases 908.2-908.4, which are trimmed to the pick)
  - approach:
    - PM step: send the user the T1 table, T4's denoiser finding and the T2 ranking, with the trade-offs of each option, and ask which to build. The choices are: (i-a), (i-b) and/or (i-c); (iii) on a user cancel too; or a combination.
    - Record the answer as a dated user decision.
    - Drop the conditional tasks the pick excludes, and drop the "if picked" wording from the rest.
    - No implementation starts before this task is done.
  - verify: `## Decisions` has the user's dated pick. Every task left in Phases 908.2-908.4 is either required by that pick or unconditional (the watchdog work).
  - size: S

## Phase 908.2: Fork patch (expected route; trimmed at the checkpoint)

- [ ] M908.P2.T1 — arras4_core: cancel a session creation in flight
  - files: fork `charlesangus/arras4_core`, new branch from 9d549db57 (e.g. `natron/m908-cancel-connect`): `arras4_client/lib/client/local/LocalSession.{h,cc}` (`start` ~518, `connectProc`, `mConnectCancelled`), `arras4_client/lib/client/local/LocalSessions.{h,cc}`, `arras4_client/lib/client/api/Client.{h,cc}`, `arras4_client/lib/sdk/sdk.{h,cc}`, `arras4_client/lib/sdk/sdk_impl.h`
  - approach:
    - Add `SDK::cancelCreateSession()`, which goes through `Client` to the `LocalSession` being started. It sets `mConnectCancelled` and wakes `start()`, whose wait loop also checks the flag.
    - `start()` throws `SessionError("session creation cancelled")` through its existing catch, which abandons the session and stops the spawned process.
    - `connectProc` already exits within `CONNECT_POLL_MS` (100 ms).
    - `createSession` returns an empty id, or rethrows, as it does on a failed connect.
    - Keep the change additive. Without a cancel, behaviour is unchanged.
  - verify:
    - The fork builds in the image (the 908.2.T4 pin build).
    - A Natron-side gtest in T3's test file, which calls the SDK through hdMoonray's `Stop`, shows a stop during `execComp`'s start returns within 0.2 s, and that no `execComp` is left running afterwards (check `/proc` for the child pid).
    - Use the bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M

- [ ] M908.P2.T2 — hdMoonray: asynchronous connect, `Stop` and `Restart`
  - files: fork `charlesangus/hdMoonray`, new branch from 81e0333027: `plugin/hd_moonray/ArrasRenderer.{h,cc}` (`connect` ~98, `endUpdate` ~607, `restartRenderer`, destructor), `lib/hydramoonray/Renderer.h` (stop/restart interface), `lib/hydramoonray/RenderDelegate.{h,cc}` (`IsStopSupported`, `Stop`, `IsStopped`, `Restart` beside `Pause` ~242), `lib/hydramoonray/NullRenderer.h`, `plugin/hd_moonray_debug/RndrRenderer.{h,cc}` (implements the new interface with `stopFrame`)
  - approach:
    - The asynchronous connect is (i-a), if picked.
      - When `endUpdate` finds no session, it starts `connect()` on a member `std::thread`, sets the status to "Connecting", and returns.
      - Later `endUpdate` calls see the connect finish, then follow today's "Waiting for engine" and send path.
      - `mMutex` is held only around state changes, never across the connect wait.
    - `Stop` and `Restart` are (i-b), if picked.
      - `Stop(blocking)` sets a stopped flag, calls T1's `cancelCreateSession()` if a connect is in flight, and pauses a running computation. It returns true.
      - While stopped, `endUpdate` sends nothing.
      - `Restart` clears the flag and resumes the computation. If the connect was cancelled, it reconnects on the next `endUpdate`.
    - The destructor cancels and joins the connect thread before `mFbReceiver` is reset.
  - verify:
    - The image builds at T4's pin.
    - `HDM_LOG_FILE=stderr` on `AbortOfALargeFrameReturnsPromptly` shows `Arras connect` after the first `Render()` returned.
    - The first-pass time printed by the test falls to the sync time measured in 908.1.T1.
    - `ctest -R 'MoonRay'` passes.
  - size: L

- [ ] M908.P2.T3 — (only if picked at the checkpoint) Interruptible sync and full-scene send
  - files: hdMoonray `lib/hydramoonray/GeometryMixin.cc`, `Mesh.cc`, `BasisCurves.cc`, `Points.cc`, `Volume.cc`, `Material.cc`, `Instancer.cc`, `RenderDelegate.{h,cc}`; `plugin/hd_moonray/ArrasRenderer.cc` (the `BinaryWriter::toBytes` call in `endUpdate`); scene_rdl2 `lib/scene/rdl2/BinaryWriter.{h,cc}`, which needs a new `charlesangus/scene_rdl2` fork with `.gitmodules` repointed
  - approach:
    - Each prim's `Sync` checks the delegate's stopped flag on entry and between its expensive steps. When stopped, it returns with `*dirtyBits` left as they are, so the render index keeps the prim dirty.
    - `BinaryWriter` takes an abort callback that it checks between objects. A cut-short serialise sends nothing and leaves `mFirstMessageSent` false.
  - verify: In the heavy-scene run from 908.1.T1, with an abort 200 ms into the sync and another 200 ms into the send, the blocking call returns within 0.3 s in both cases. An unaborted render afterwards gives the same image as before the change (existing MoonRay goldens pass).
  - size: L

- [ ] M908.P2.T4 — Pin bump: fork branches, super-repo gitlinks, mirror snapshot, dev image
  - files: forks `charlesangus/arras4_core`, `charlesangus/hdMoonray` (and `charlesangus/scene_rdl2` if T3 is picked), `charlesangus/openmoonray` (`natron/v2026.29.1` line: gitlinks and `.gitmodules`), `tools/ci/local/deps/pins-image.json` (`openmoonray`: `commit`, `submodule_commits`, `version`, `asset`, `sha256`), `tools/ci/local/README.md` ("MoonRay layer" fork list)
  - approach:
    - PM step, following "To move the pin" in `tools/ci/local/README.md`:
      1. Push the submodule forks first.
      2. Bump openmoonray's gitlinks and push. Check the PLAN.md note on the diverged `natron/v2026.29.1` and `-m496` branches, and merge with no force-push.
      3. Update `pins-image.json`. Run `python3 -I tools/ci/local/deps/mirror.py --snapshot-only openmoonray <empty dir>` for the sha256, then `mirror.py upload openmoonray`.
      4. Dispatch `dev-image.yml` and recreate natron-dev from the new ghcr tag.
    - Update the README's fork list with what the forks now carry.
  - verify:
    - `dev-image.yml` succeeds.
    - The image's `/opt/moonray/SOURCE` lists the new commits.
    - The pinned commits are on published fork branches: `git ls-remote` shows each one on a `natron/` branch.
  - size: S

## Phase 908.3: Natron consumes the fork's stop

- [ ] M908.P3.T1 — Natron's MoonRay engine handling with a delegate that can stop
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`RenderCancel::stopEngine` ~1097, `entry.stopped` and `discardEngine` after a cancelled pass ~3950-3990, `RestartRenderer` ~3669, `ProgressStall::stalled` ~333-350, the `kMoonRayWaitingForEngine` and `kMoonRayLoadingScene` constants ~213-220), new `Tests/Scene/USDRenderMoonRayCancel_Test.cpp` or a case in `Tests/Scene/USDRenderMoonRay_Test.cpp`, `Tests/CMakeLists.txt`
  - approach:
    - Add a "Connecting" annotation, which `ProgressStall` bounds with `kDelegateStartupStall`.
    - Keep or discard after a stopped MoonRay pass:
      - If the session was connected and the scene sent, keep the stopped engine and restart it at the next render. Remove the "nor has MoonRay" wording at ~3979.
      - If the connect was cancelled, discard the engine.
      - If 908.1 or this task shows that keeping the engine gives a wrong first frame (old pixels), discard it always, and record why in `## Decisions`.
    - Update the comment at ~3975-3981 that says MoonRay has no stop.
  - verify: New old-gtest cases (no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`):
    - an abort 50 ms into the first `Render()` returns within 0.3 s, and `HydraRender::getStartupTiming()` shows the cancel bit for "after newEngine" set;
    - an abort after the first frame returns within 0.3 s, and the next render at `pixelSamples(2)` succeeds without a new `execComp` when the engine was kept;
    - `ctest -R 'USDRender|HydraRender|MoonRay'` passes.
  - size: M

## Phase 908.4: Abandonable render jobs (watchdog always; user cancel only if picked)

- [ ] M908.P4.T1 — Heap-held jobs that a caller can abandon on `RenderThread`
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`class RenderThread` ~1923, `post` ~1960, `runAndWait` ~1997, `run`; `class RenderCancel` ~1018), `Engine/Nodes/Scene/HydraRenderImpl.h` (test hook declaration), new `Tests/Scene/HydraRenderAbandon_Test.cpp`, `Tests/CMakeLists.txt`
  - approach:
    - Add a shared job state, held by a `std::shared_ptr`. It holds:
      - the run function;
      - an `abandoned` atomic;
      - the done promise and the failure string;
      - a `std::shared_ptr<RenderCancel>`.
    - Add a `runAbandonable(state, error, whileWaiting, abandonOnCancel)` alongside `runAndWait`. The posted lambda captures only the `shared_ptr`, and skips `run` if `abandoned` is already set when the job starts.
    - The caller polls every 20 ms.
      - On a watchdog stall it always sets `abandoned` and returns.
      - On `cancel->requested()` it does so only when `abandonOnCancel` is set. That is false unless the checkpoint picked (iii).
      - A job that finished in the same poll is still taken as finished.
    - Keep `runAndWait` for the Storm and context jobs.
    - `RenderCancel` must outlive both sides, so callers make it with `std::make_shared`. `Attachment` keeps its raw-pointer contract within the job.
    - Add a test-only hook, e.g. `HydraRender::runOnCpuThreadForTests(std::function<void(const std::function<bool()>& cancelled)> task, const std::function<bool()>& aborted, bool abandonOnCancel, std::string* error)`. It runs `task` as an abandonable job on the CPU render thread, and returns how long the caller waited.
  - verify: New gtests in `HydraRenderAbandon_Test.cpp`. Use the bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
    - With `abandonOnCancel`, a task that sleeps 3 s and ignores cancel, aborted at 100 ms: the hook returns within 0.2 s of the abort with "cancelled".
    - Without it, the same task returns only once the task has ended. This keeps today's behaviour when (iii) is not picked.
    - A second task posted straight after starts only once the first has ended, and an abort while it is queued returns within 0.2 s.
    - A task cancelled while queued never runs (a flag it would set stays unset).
    - A task that finishes before any abort returns its result as before.
  - size: L

- [ ] M908.P4.T2 — CPU-thread render paths copy in and out of the job state
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`render` ~5240-5275, `renderWindow` ~5351-5400, `recordDeviceWindow` ~5521-5700, `pollAborted` ~5202)
  - approach:
    - For requests routed to a non-GL `RenderThread`, build the job state with copies of everything the job reads:
      - the `Request` with `aborted` cleared;
      - the plane window;
      - the thread budget.
    - The job writes its outputs (`Result`, pixels, prim paths, device resources, error) into the state. The caller copies them out only when the job finished and was not abandoned.
    - `pollAborted` drives the shared `RenderCancel`.
    - The job's `ExportAbortScope` and `renderEngine(..., cancel.get(), ...)` take the heap cancel.
    - Requests routed to the Storm thread keep `runAndWait` unchanged.
    - Leave the cancelled-pass handling (`discardEngine`, reaper) as it is.
  - verify:
    - `ctest -R 'USDRender|HydraRender|NatronUtility|Cycles|MoonRay'` passes.
    - Review confirms that no job lambda on these paths captures a caller-stack variable by reference.
  - size: L

- [ ] M908.P4.T3 — The no-progress watchdog returns at once on a job that ignores cancel
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`ProgressWatch`, `fireIfStalled` ~1265-1305 on M678's branch, its use in `runAndWait` ~2215-2260), `Tests/Scene/HydraRenderWatchdog_Test.cpp` (from M678)
  - approach:
    - Move the `ProgressWatch` into the abandonable job state, so the render thread's `_watch` pointer refers to heap memory that outlives the caller.
    - When `fireIfStalled` returns a failure, `runAbandonable` marks the job abandoned and returns the stall failure at once, whatever `abandonOnCancel` is set to.
    - Keep the "made no progress for N s and was stopped" text and the log paths.
  - verify: A new case in `HydraRenderWatchdog_Test.cpp`, using old gtest only:
    - `setNoProgressLimit(200 ms)`, then a task under `watchedForTests` (or T1's hook armed as a MoonRay render) that sleeps 5 s, ignores cancel and reports no progress.
    - The call returns the stall failure within 0.5 s.
    - A following job runs once the task has ended.
    - M678's existing watchdog cases still pass.
  - size: M

- [ ] M908.P4.T4 — (only if (iii) is picked, or (i) misses the bound under load) Abandon on a user cancel
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (the `render`, `renderWindow` and `recordDeviceWindow` call sites of `runAbandonable`), `Tests/Scene/USDRenderMoonRay_Test.cpp` (near `AReleasedEngineDoesNotBlockTheRenderThread` ~703)
  - approach:
    - Pass `abandonOnCancel = true` for non-Storm delegates.
    - Add a `USDRenderMoonRayTest` test. Abort a large-frame render of owner A into its first pass. Straight away, render owner B and abort it at 100 ms while it waits behind A's abandoned pass. Expect both aborts to return within 1 s.
    - A third, unaborted render at `pixelSamples(2)` then succeeds.
    - Old gtest only.
  - verify: `ctest -R USDRenderMoonRay` passes. The new test prints both abort latencies.
  - size: M

## Phase 908.5: Abort tests and the slow next render

- [ ] M908.P5.T1 — The abort tests report what ended the wait
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`AbortOfALargeFrameReturnsPromptly` ~617), the Deep abort test in the same file, `Tests/Scene/CancelLatencyTestUtils.h`, `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`getStartupTiming` ~6088)
  - approach:
    - Add to the `[ ABORT    ]` lines how the wait ended: the delegate stopped (fork route), the job was abandoned (Phase 908.4), or the pass ended on its own. Also add the first-pass seconds. Expose these through `HydraRender::getStartupTiming()`.
    - Keep both 1 s bounds. Old gtest only.
  - verify: `ctest -R USDRenderMoonRay` passes and prints the new fields.
  - size: M

- [ ] M908.P5.T2 — Diagnose the 40.8 s next render after a reaped session's teardown
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`AbortOfALargeFrameReturnsPromptly`, the "render after abort" phase ~645-665), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`targetSamplesOf`, MoonRay settings handling in `makeEngine` ~2484 and ~3249-3260, ~3368-3390)
  - approach:
    - Extend the "next render" `[ ABORT    ]` line:
      - `result.trace.samples`;
      - the new engine's target samples;
      - the time to the first pass;
      - whether the reaper was still destroying the old session (`EngineReaper::isIdle()`) when the render began;
      - whether the engine was kept and restarted (Phase 908.3).
    - Rename "passes" to "polls" in that line. `trace.passes` counts `Render()` calls.
    - If the new engine is shown keeping the aborted render's 4096 samples, fix how MoonRay settings reach a new engine. If the time is CPU contention with the old session's teardown, record that in `## Decisions`. Then add a bound: the next render at 2 samples finishes within 10 s.
  - verify:
    - The gate repeat below prints the new fields.
    - In every iteration the next render's target samples are 2 and it finishes within the bound. Otherwise the cause is recorded in `## Decisions` and a fix lands in this task.
  - size: M

**Verification gate:**
- The dev image built from the new `pins-image.json` entry is the one the gates use (fork route).
- A remote gate passes: `tools/ci/remote/build.sh release --tests --repeat-test '^USDRenderMoonRayTest$:20'`.
- A follow-up run passes `--repeat-test '^USDRenderMoonRayDeepTest$:20'`. `build.sh` takes one `--repeat-test`.
- No iteration has a FAILED line (grep FAILED; don't count PASSED).
- Every printed abort latency is under 1 s, and the printed reason is the one the pick predicts.
- PR CI (debug) is green.
- `HydraRenderAbandon_Test`, `HydraRenderWatchdog_Test` and the Phase 908.3 cancel tests pass in the full ctest.

## Decisions

- 2026-12-17 — Release fix only in M857 (user). The first-pass wait goes to this follow-up. The options put to the user were: abandon the pass, a shorter first pass, both, or M857's fix alone. The two abort tests stay known flakes until this lands.
- 2026-12-18 — M678's review finding 0 is deferred here (user): a render that ignores cancel still blocks `runAndWait` after the watchdog fires. This milestone covers that case, with a test using a task that ignores cancel (908.4.T1, 908.4.T3).
- 2026-12-18 — (user) Investigate other solutions before choosing abandon/shorten, e.g. patching our fork to allow immediate aborts.
- 2026-12-18 — Replanned (planner) after scouting the pinned forks. The blocking call is hdMoonray's client side: Hydra sync, the Arras session start (`LocalSession::start` waiting for `execComp` to connect back) and the full-scene send. MoonRay's own render loops run in `execComp`, so a shorter first pass is dropped from the options. The fork patch is the expected route. Natron-side abandon stays as the fallback, and is built regardless for the watchdog's stuck case. The checkpoint at 908.1.T3 gets the user's pick before any implementation.
- 2026-12-22 — Evidence (natron-executor-4, via M906 - Gate Flakes Round 2): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed once (53664 ms) and passed on ctest retry in release run 51227265996 (main 93424c738d, shard 2, under a WarpChain repeat load).
- 2026-12-23 — Claimed by natron-executor-4. No local Docker this session, so Phase 908.1 measures on remote runners: e311ba984a on milestone/m908-moonray-first-pass-blocks-cancel adds env-gated probes (NATRON_MOONRAY_PASS_TRACE per-pass trace in HydraRenderImpl; NATRON_TEST_HDM_LOG steady-clock-stamped hdMoonray log; NATRON_TEST_MOONRAY_DENOISE combos; disabled-by-default `Probe.USDRenderMoonRay*` ctest entries; synthetic heavy stage HeavySceneTimingProbe, since Kitchen_set/Lobby are not on CI). strace is not in the image, so the spawn vs connect-back split inside connect→endConnect is not measured. Run A: loaded (4 parallel + load), 20 iterations.
- 2026-12-24 — (user, P1.T3 checkpoint) "I feel like that's a lot of engineering for what is basically a test artifact. Let's widen the gate for now to say 5s and file a blocked follow-up to consider these options if this becomes an issue in actual use and not just abstract tests." So this milestone ships only the two abort tests' bound raised from 1 s to 5 s (worst measured loaded abort 3.25 s), on PR #782 in place of the earlier RUN_SERIAL interim. Phases 908.2-908.5, including the watchdog abandon (908.4.T1-T3), move to the blocked follow-up M1054 - MoonRay Immediate Abort; this overrides the Scope's 'Widening either 1 s bound ... rejected' line. The probe commit e311ba984a stays unmerged on milestone/m908-moonray-first-pass-blocks-cancel for M1054.
- 2026-12-24 — Shipped as PR #782 (merged 5da97e7658): both MoonRay abort tests assert < 5 s (kMoonRayAbortBoundSeconds). Round 1 (RUN_SERIAL version): 1 nit declined; round 2: 3 findings (test name, comment wording) declined. PR CI 51524305044 green. Phases 908.2-908.5 left unchecked: moved to M1054 - MoonRay Immediate Abort.
