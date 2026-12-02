# M696 - Cycles Engine Construction Race

Debug ctest segfaults now and then while a Cycles engine is being built. `ProgressiveRenderTest.ThePrimsSettingsAreTheEnginesAndTheCapAppliesOverThem` and `CyclesLightLevels.MatchedLevelsAgreeWithStormAndMoonRay` crash inside `UsdImagingGLEngine::_CreateSceneIndexChainAndRenderer` (libusd_usdImagingGL +0x2d198), reached from `newEngine` in `Engine/Nodes/Scene/HydraRenderImpl.cpp` (~841–879), inside the task arena of `CyclesAovs::withSubdivision`/`withThreadBudget`. The same tree sometimes passes. It started after M650 - Delegate Preview Surface Refraction moved `NATRON_CYCLES_COMMIT` (e3ee3dca → f8b0523f, new dev image). It was seen on PR CI for M362 - Geometry Operators II and M413 - Geometry Modeling Ops, neither of which touches Hydra. `USDRenderStormTest` also crashed during a Hydra render in F21 member gates and may share the cause.

The leading suspect is Natron's scene-index plugin registrations racing engine construction. They run lazily, each under its own `std::call_once`:
- `CyclesAovs.cpp:609`
- `MoonRayAovs.cpp:149`
- `LiveTextureSceneIndex.cpp:472`
- `SceneDrawFilter.cpp:359`
- `StormTextureBudget.cpp:808`
- `StormPtexBindingFilter.cpp:356`
- `StormAddedPrimDedupe.cpp:133`
- `SceneDrawFilter::registerForAllRenderers()` (HydraRenderImpl.cpp:852)

Any of these can run while another thread builds an engine that reads the unlocked `HdSceneIndexPluginRegistry`.

## Scope

**In:**
- The two crashing tests above.
- `USDRenderStormTest`'s crash, if it shares the cause.
- The product fix for the shared cause.

**Out:**
- `VolumeRenderCycles.TheStageRateScalesTheVelocity`, which lives on F1's branch and belongs to it.
- Raising timeouts.
- Retries.

**Edge cases:**
- **The cause is inside hdCycles or USD, not Natron:** patch it in the dev image's recipe if the fix is small. Otherwise stop and report.
- **The Engine TLS race (`makeInheritedTLSData`, an open question on the board) shows up in the stacks:** stop and report it. That fix gets its own milestone.

## Phase 696.1: Diagnose

- [x] M696.P1.T1 — Symbolise the crash and reproduce it under load
  - files: read-only: `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `CyclesAovs.cpp` and the registration sites above, `Tests/Scene/ProgressiveRender_Test.cpp`, `Tests/Scene/CyclesLightLevels_Test.cpp`, the USDRenderStorm test; notes go to `build/m696/repro.md`
  - approach:
    - Run addr2line on +0x2d198 against the published dev image's `libusd_usdImagingGL`, which has symbols in the conan package.
    - Run the two tests and `USDRenderStormTest` with `ctest --repeat until-fail:30 --schedule-random -j8` under CPU load, on a remote repeat run, with ptrace enabled for stacks.
    - Find which shared state the crashing frame reads, and which thread writes it at the same time.
  - verify: repro.md names the crashing frame, the racing writer (or the actual cause if it isn't a race), a failure rate per test, and whether USDRenderStormTest shares the cause
  - size: L

## Phase 696.2: Fix

- [x] M696.P2.T1 — Fix the engine-construction race in the product
  - files: per T1; likely `Engine/Nodes/Scene/HydraRenderImpl.cpp`, the registration sites above, and a process-start init (`Engine/AppManager.cpp` or the Hydra init)
  - approach:
    - Per T1. If the registrations are the race, hoist every scene-index registration into one init that runs once, before any engine can be built.
    - Add a regression test that builds engines on several threads at the same time on a fresh process.
  - verify: T1's repeat command passes 30 of 30 under load, and the new test passes
  - size: L
- [x] M696.P2.T2 — Fix USDRenderStormTest if its cause differs
  - files: per T1
  - approach: if T1 found a separate cause, fix it in the product with a test. Otherwise check the T1 repeat run after P2.T1 and record the result.
  - verify: `ctest -R USDRenderStorm --repeat until-fail:30 -j8` passes under load
  - size: M

**Verification gate:**
- Full build and ctest green.
- The T1 load-repeat run passes 30 of 30.
- Two consecutive PR CI runs of this branch pass with no retries of these tests.

## Decisions

- 2026-12-01 (PM) — P1.T1 diagnosis (opus consultant, static):
  - **Cause:** +0x2d198 symbolises to a string compare in `_CreateSceneIndexChainAndRenderer`. The compare walks USD's static, unlocked per-engine instance tracker (`_AppSceneIndices` → `HdUtils::RenderInstanceTracker`, engine.cpp:117-136).
    - Every `UsdImagingGLEngine` registers in that tracker when built and unregisters when destroyed.
    - Natron builds and destroys engines on several threads at once: `HydraRender::release()`/`releaseAllCpuEngines()` post destruction to the storm and cpu RenderThreads without waiting, while the ProgressiveRender worker builds its own engines.
    - So the tracker can be mutated mid-read.
  - The scene-index registry race is real but latent. The hypothesis that it caused these crashes is rejected.
  - **Fix:** one process-wide engine-lifecycle mutex around every `UsdImagingGLEngine` construction and destruction: the `newEngine` factory, `EngineDeleter`, and the Gui SceneViewport selection engine. All scene-index registrations also move into one `registerAllSceneIndices()` at process start, under the same mutex.
  - **Regression test:** many threads build and destroy CPU engines at once, and a hook asserts at most one thread is ever inside the lifecycle section.
  - **Still open:** why the crash only started at M650. The race is older; the new Cycles commit probably makes construction slower, which widens the window.
  - P2.T1 runs on this design, in parallel with the CyclesLightLevels repeat run on main, which should confirm the crash.
- 2026-12-01 (PM) — Baseline repeat on main (run 46671331258, debug): CyclesLightLevels passed 40/40 under load, so the crash did not reproduce with one suite per process. It needs other suites' async engine releases in the same process, as in full PR CI. The full debug ctest hit the 75-min step limit at 1126/1130 with no failures. The decision rests on the new EngineLifecycle test plus the two-PR-CI gate.
- 2026-12-01 (user) — Review round 1, finding 2:
  - **Remaining hold:** a Cycles or MoonRay render delegate's destructor, which ends its session, has to stay under the engine-lifecycle lock. USD's engine destructor deletes the renderer and unregisters from the tracker in one private step, and it also changes HfPluginRegistry's unlocked plug-in reference counts. So the viewport's engine build can wait behind another thread's Cycles teardown.
  - **User decision:** ship M696 as is, and file a follow-up so the viewer never blocks paint on an engine build.
  - Round-1 fixes are in b5f9924a22.
- 2026-12-01 (PM) — Merged as #454 (972ca14681) after two consecutive green PR CI runs (46732457582 attempts 1 and 2). Round 1: section-count test, isolate in run(), guimain hook, many-thread Cycles test (b5f9924a22); pause/stop before delete removed again because MoonRay's SIGSTOP blocked SIGTERM, plus a KnobGuiChoice null guard (4cee3bb2a2).
