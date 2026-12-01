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

- [ ] M696.P1.T1 — Symbolise the crash and reproduce it under load
  - files: read-only: `Engine/Nodes/Scene/HydraRenderImpl.cpp`, `CyclesAovs.cpp` and the registration sites above, `Tests/Scene/ProgressiveRender_Test.cpp`, `Tests/Scene/CyclesLightLevels_Test.cpp`, the USDRenderStorm test; notes go to `build/m696/repro.md`
  - approach:
    - Run addr2line on +0x2d198 against the published dev image's `libusd_usdImagingGL`, which has symbols in the conan package.
    - Run the two tests and `USDRenderStormTest` with `ctest --repeat until-fail:30 --schedule-random -j8` under CPU load, on a remote repeat run, with ptrace enabled for stacks.
    - Find which shared state the crashing frame reads, and which thread writes it at the same time.
  - verify: repro.md names the crashing frame, the racing writer (or the actual cause if it isn't a race), a failure rate per test, and whether USDRenderStormTest shares the cause
  - size: L

## Phase 696.2: Fix

- [ ] M696.P2.T1 — Fix the engine-construction race in the product
  - files: per T1; likely `Engine/Nodes/Scene/HydraRenderImpl.cpp`, the registration sites above, and a process-start init (`Engine/AppManager.cpp` or the Hydra init)
  - approach:
    - Per T1. If the registrations are the race, hoist every scene-index registration into one init that runs once, before any engine can be built.
    - Add a regression test that builds engines on several threads at the same time on a fresh process.
  - verify: T1's repeat command passes 30 of 30 under load, and the new test passes
  - size: L
- [ ] M696.P2.T2 — Fix USDRenderStormTest if its cause differs
  - files: per T1
  - approach: if T1 found a separate cause, fix it in the product with a test. Otherwise check the T1 repeat run after P2.T1 and record the result.
  - verify: `ctest -R USDRenderStorm --repeat until-fail:30 -j8` passes under load
  - size: M

**Verification gate:**
- Full build and ctest green.
- The T1 load-repeat run passes 30 of 30.
- Two consecutive PR CI runs of this branch pass with no retries of these tests.
