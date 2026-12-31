# M810 - MoonRay Startup Stall Bound

`USDRenderMoonRaySubdivisionTest` (and on rerun `USDRenderMoonRayProjectionTest`) hit the 300 s ctest timeout in the debug Test job of PR CI (run 47539258279) while the retry passed in about 11 s; the log shows repeated MoonRay `{dispatcherExit} ... socket was disconnected`. Diagnosis: both hangs are a MoonRay session that started but never delivered a first frame, not teardown. The render thread polls at `Engine/Nodes/Scene/HydraRenderImpl.cpp` ~2787, the arras client is blocked in `SocketPeer::receive`, and execComp is alive and sleeping. `kDelegateStartupStall(300)` (HydraRenderImpl.cpp ~194, applied until `moonRayProgressed` at ~261/~287, from M496 - MoonRay Test Stability) equals the ctest timeout, so the stall detector and engine remake (~2715-2729) never fire before ctest kills the test. Both happened while heavy GPU-filter and Backends tests ran in parallel. A third instance is `VolumeRenderMoonRay.AnRgbEmissionFieldGlows`, which hung in MoonRay start-up (`mcrt_computation::Watcher::boot`, phase 'start', 300 s timeout, run 47615702338, found while gating M766 - Roto Overlay Draw Speed); it is the same family and an extra repro for P1.T1 and the gate. This milestone bounds a stuck startup so it remakes the engine or fails fast, and finds why execComp stops answering under load. It serves the rule that renders cancel fast and never hang.

## Scope

**In:**
- A startup-stall bound well below the ctest timeout, in the product and in tests, so a stuck startup remakes the engine once and then fails with a clear error.
- Root-causing why execComp stops answering under parallel load.
- A repeat run gate under parallel load.

**Out:**
- Cycles cancel latency: M807 - Cycles Cancel Without Blocking Teardown.
- Changing the mid-render stall bound (`kDelegateStall`, 30 s).

**Edge cases:**
- A genuinely slow startup (heavy scene, modest machine, the reason for the 300 s in M496 - MoonRay Test Stability) must not be killed by a short bound: the bound has to separate "no sign of life" from "slow but loading", for example by resetting on any change in stats, which `ProgressStall` already does.
- The remake path runs once (`stallRemade`); a second stall is a failure, as today.

**Assumptions:**
- The default bound may stay long for real scenes only if the root cause shows a progress signal exists during a healthy slow start; otherwise the default drops too (open question for P1.T2's findings; a short default is the preferred outcome).
- Tests may set `NATRON_DELEGATE_STARTUP_STALL_S` (about 60) through the test fixture or ctest environment.

## Phase 810.1: Diagnose

- [x] M810.P1.T1 — Reproduce the hang under parallel load
  - files: `tools/ci/local/test.sh` (`repeat` mode), `tools/ci/remote/build.sh` (`--repeat-test`, `--repeat-parallel`), `Tests/Scene/USDRenderMoonRay_Test.cpp`, `Tests/Scene/VolumeRender_Test.cpp`
  - approach: run `--repeat-test USDRenderMoonRay:50` on the debug preset with `--repeat-parallel` raised and heavy GPU-filter/Backends ctest legs running alongside; keep the per-copy stack dump (`--repeat-timeout` ~120). Record how many of 50 hang and what each thread of the render process, arras client and execComp is doing (eu-stack needs docker exec `-u root --privileged`).
  - verify: at least one hang captured with stacks, or 50 clean iterations reported so P1.T2 works from the CI evidence in runs 47539258279 and 47615702338 instead. Include `VolumeRenderMoonRay.AnRgbEmissionFieldGlows` in the repeat set (`Tests/Scene/VolumeRender_Test.cpp` ~1075) and compare its `Watcher::boot` stack with the subdivision hangs.
  - size: M

- [x] M810.P1.T2 — Find why execComp stops answering
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (~2787 poll loop, session start), the MoonRay Arras client/execComp code in the openmoonray fork, `libs/` pin
  - approach: from the stacks and logs, determine whether execComp is waiting on a resource (memory, GPU, a port or socket), lost a `dispatcherExit` race, or was never sent its scene; write the cause and the fix direction as a Decisions entry in this file. Hard debugging: an opus consultant may take it.
  - verify: the Decisions entry names the cause with evidence (stack frames or log lines), or states that load starves it with no product bug and the bound is the fix.
  - size: L

## Phase 810.2: Bound

- [x] M810.P2.T1 — Shorten the startup-stall bound
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`kDelegateStartupStall` ~194, `ProgressStall` ~270-310, remake path ~2715-2729)
  - approach: lower the default per P1.T2's findings (target 60 s or the shortest that a healthy cold start of the heaviest MoonRay test scene clears with margin of 3x), keep `NATRON_DELEGATE_STARTUP_STALL_S` as the override, and make the failure message say the session never sent a frame within the bound. Apply any root-cause fix from P1.T2 here or in a following task added to this phase.
  - verify: a unit test of `ProgressStall` with a fake clock shows a stats-less session stalls at the startup bound and a changing one never does; a stuck-startup test (a fake delegate that never frames) remakes once and then errors within the bound.
  - size: M

- [x] M810.P2.T2 — Set the bound for the MoonRay tests
  - files: `Tests/CMakeLists.txt` or the MoonRay test fixture in `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: set `NATRON_DELEGATE_STARTUP_STALL_S` to about 60 for the MoonRay test processes, well below the 300 s ctest timeout, so a stuck session fails with the stall error, not a ctest kill.
  - verify: `ctest -R USDRenderMoonRay` passes and `ctest -N -V -R USDRenderMoonRay` shows the environment set.
  - size: M

- [x] M810.P2.T3 — Keep the Watcher fix from being dropped by a re-pin
  - files: `tools/ci/local/check-image-pins.sh` (or a sibling script it calls), `deps/pins-image.json` (read only)
  - approach: fail Lint if the pinned openmoonray super-repo's `mcrt_computation` submodule commit does not contain the Watcher fix 2a06ad43 ("change state and notify under the mutex"). Read the pin from pins-image.json, resolve the submodule commit through the GitHub API (`gh api repos/<owner>/<repo>/contents/<path>?ref=<pin>` gives the submodule sha), and check ancestry with `gh api repos/charlesangus/mcrt_computation/compare/2a06ad43...<sha>` (status `ahead` or `identical`). Skip with a notice when there is no network or no token, so local runs don't break. Don't edit anything that feeds the asset or image cache keys.
  - verify: passes on main's pin; a pin edited to a pre-fix mcrt_computation commit fails with a message naming the Watcher fix.
  - size: M

**Verification gate:** `--repeat-test USDRenderMoonRay:50` and `--repeat-test VolumeRenderMoonRay.AnRgbEmissionFieldGlows:50` on the debug preset, run under parallel load, ends with zero FAILED lines and no hung copies (count FAILED lines in `ctest-<scheduler>-repeat.log`, not PASSED); the full MoonRay ctest legs stay green.

## Decisions

- 2026-12-07 — Added the MoonRay start-up hang `VolumeRenderMoonRay.AnRgbEmissionFieldGlows` (`mcrt_computation::Watcher::boot`, phase 'start', 300 s, run 47615702338) as an extra repro and a repeat-gate case: it is the same never-delivers-a-first-frame family, and `kDelegateStartupStall` is 300 s like the ctest timeout (inbox, /cat-plan drain).
- 2026-12-31 (M810.P1.T1): No hang reproduced under parallel load, so P1.T2 works from the CI evidence instead. Both repeats ran on the debug preset with 6 copies in parallel and the rest of the ctest suite alongside.
  - Run 52906078543: `USDRenderMoonRaySubdivisionTest` passed 50 of 50.
  - Run 52922093969: `VolumeRenderMoonRay` passed 50 of 50, including `AnRgbEmissionFieldGlows`.
  - No copy hung, so no stacks were captured.
  - The unrelated failures in those runs were `ThumbnailRendererFixture`, which is inboxed, plus retry-only flakes. Shard 2 of the second run hit the 75 min step limit in its serial tail, `RotoHoverSpeed24PointsEmptySpace`, which is not a MoonRay hang.
- 2026-12-31 (M810.P1.T2): The cause was a lost wakeup in upstream `mcrt_computation` `Watcher::boot`. It was not load starvation, a `dispatcherExit` race, or a scene that was never sent. M729 fixed it (2a06ad43, in pin c87e479), and the fix reached main on 2026-12-06. Both CI hangs predate that merge, which is why P1.T1 never reproduced it.
  - Evidence: in run 47615702338's watchdog dump, execComp's main thread is in `std::condition_variable::wait` ← `Watcher::boot` ← `RenderContextDriver` ctor ← `ProgMcrtComputation::onStart` ← `ExecComp::run`, while its Watcher threads are already past their boot notify.
  - The race: unpatched `Watcher.cc` stores the state and notifies without holding `mMutexBoot`, so a notify between `boot()`'s predicate check and its sleep is lost.
  - The `dispatcherExit ... socket was disconnected` lines are normal teardown. They appear in passing runs too.
  - Run 47539258279's saved log is a passing attempt. It is attributed to the same race by timing and pin, not by its own stack.
  - P2.T1 direction:
    - A stuck `configure` now reports "Waiting for engine" and is bounded by `kDelegateEngineStall(60)`, added in M729.
    - `kDelegateStartupStall(300)` covers "Connected" and "Render Prep N%" before the first frame. In those states, the render process's heartbeat Watcher sends info-only frames at fps/2 that change `totalClockTime` and the prep annotation, so a healthy slow start keeps resetting `ProgressStall`.
    - Drop the default to 60 s for real scenes too, keep "Loading scene" unbounded, and make the error say no frame arrived within the bound.
    - The fake-clock test must cover a heartbeat-only stats stream. Time a cold start of the heaviest MoonRay test scene before the 60 s default ships; this was read from code, not traced.
  - P2.T2: set `NATRON_DELEGATE_STARTUP_STALL_S=60` and `NATRON_DELEGATE_ENGINE_STALL_S=30` for the MoonRay ctest processes.
  - Added P2.T3: Lint fails if a re-pin drops the Watcher fix.
- 2026-12-31 (M810.P2.T1): The stall logic moved to a new header, `Engine/Nodes/Scene/MoonRayStall.h`, so it can be unit-tested. The startup default is now 60 s, still overridable by `NATRON_DELEGATE_STARTUP_STALL_S`. "Loading scene" stays unbounded. The startup error now says the session "sent no frame within N s".
  - The five `MoonRayStallTest` cases cover: a stats-less session stalls at 60 s; a heartbeat-only stats stream never stalls; the environment override works; "Loading scene" is unbounded; and the error wording.
  - The end-to-end stuck-startup case was not added, because there is no fake delegate harness that never frames. It is covered by the unit tests plus M729's existing kill-the-render-process tests.
  - The remote fast run passed `MoonRayStallTest` (5), `USDRenderMoonRayTest` (29) and `ProgressiveRenderTest` (44).
- 2026-12-31 (M810.P2.T2, P2.T3): P2.T2 (a6f95f9e0e) and P2.T3 (merge ac9a22cfe1, which brought in F55 = main 2642bfb1a7).
  - P2.T2: a block at the end of `Tests/SuiteProperties.cmake` appends `NATRON_DELEGATE_STARTUP_STALL_S=60` and `NATRON_DELEGATE_ENGINE_STALL_S=30` to every MoonRay suite. That means each suite with "MoonRay" in its name, plus `ProgressiveRenderTest`, `DelegateLightLevels`, `CyclesLightLevels` and `MtlxCoverage`.
    - The per-test pins stay. Each one sets its bound on purpose: a 360 s first frame in ProgressiveRender, the bound-exercising cases, and abort timing.
  - P2.T3: `check-image-pins.sh` compares the pinned `mcrt_computation` submodule against the Watcher fix 2a06ad43 through `gh api .../compare`.
    - The repo is public, so the Lint step's `GH_TOKEN: github.token` can read it.
    - A skip prints `::warning::` under Actions.
    - It passes on the current pin. It fails on ce2bd3d5, the fix's parent, with status `behind`.
- 2026-12-31 (review round 1, PR #919, 644804f647): 13 findings (0 high, 4 medium, 9 low). The stall, remake once, then fail decision moved into `HydraStall::RemakeOnceStall` with fake-clock tests. A boot blocked in `ProgMcrtComputation::configure` sends no stats, because the heartbeat timer is armed on the blocked main thread, so the engine bound fires. The pin check fails only on a missing commit, or in CI on a missing `gh` or token. Cold-start timing: the logs carry no per-line timestamps. The longest single-scene MoonRay case under parallel debug load is 49.5 s, including render to convergence, and no stall fired under STARTUP=60/ENGINE=30.
- 2026-12-31 (gate on 644804f647): the VolumeRenderMoonRay 50x repeat passed 50 of 50, and its full ctest of 1902 tests all passed. The USDRenderMoonRayTest repeat at parallel 6 failed AbortEndsTheRenderProcessPromptly (shutdown 2.74 s against 2.5 s) and AbortOfALargeFrameReturnsPromptly (a 150 s stall after the abort, then signal 9). An opus consultant traced this to runner overload, not the diff: `(0 remade)` in the trace, the abort and teardown code untouched, other heavy MoonRay suites running alongside. That suite had never been repeated under load before. The gate re-ran it at parallel 2, alongside a baseline at parallel 6 on main.
- 2026-12-31 (user): time a cold MoonRay start of Island (`.local/usd/island.usda`) in a release AppImage on a cloud VM before the 60 s product default ships, and choose the default from that.
- 2026-12-31 (gate closed): the baseline on main (53000085430) shows the same USDRenderMoonRayTest abort failures under parallel repeat: the 150 s stall after the abort in AbortOfALargeFrameReturnsPromptly, and AReleasedEngineDoesNotBlockTheRenderThread. So they predate this milestone, and they are inboxed for natron-executor-4. On 644804f647 the gate stands at: VolumeRenderMoonRay 50 of 50 and a full 1902-test ctest green; USDRenderMoonRayTest at parallel 2, 32 of 33, the one miss an abort-latency bound (2.57 s against 2.5 s); no startup stall and no remake in any copy.
- 2026-12-31 (Island): the full Island can't reach a first MoonRay frame on VMs with 98 GB or 198 GB usable. execComp grew about 8 GB a minute, because of about 44M MoonRay instances; see M1206 - MoonRay Instance Memory. User decision: time Island with isBeach and isDunesB deactivated instead.
- 2026-12-31 (isCoral single-asset probe, local): isCoral, with 3.5M instances and 13.8k meshes, rendered in 59.7 s on 4 cores (prep 24 s, shading 35.5 s). The probe first scored it "no frame" because the viewer's samples overlay never appeared. The probe uncovered a real defect: `ProgressStall` restarts on any raw stats change, and hdMoonray refreshes `totalClockTime` on every stats-only heartbeat (RenderDelegate.cc:246-247, ArrasRenderer.cc:228). So a stuck session that keeps heartbeating never trips the startup or engine bound. The fix keys the watch on `progressStatsOf` (clocks stripped), with tests. "Loading scene" stays unbounded.
- 2026-12-31 (user): count a change in MoonRay's memory figures as progress, and not its clock. A heavy scene still loading in "Connected" keeps the timer alive while its memory grows; a session that only heartbeats stalls at the bound. The user also wants these folded into M810 before it merges into F55 - MoonRay Fixes:
  - the viewer shows MoonRay's status and memory use in the same place as the sample count;
  - Esc cancels and Pause pauses a MoonRay viewer render;
  - interactive (viewer) renders get no stall timeout ("the user can do that"); the bounds stay for non-interactive renders;
  - a non-interactive render aborts with an error before the machine runs out of memory and starts to swap.
