# M667 - Stable Cycles Thread Count

Found during M652 - Cycles Shutter Dirtying Without Emulation. Node renders set `request.threads = appPTR->getNCPUsAvailableForEffect()` (`Engine/Nodes/Scene/USDRender.cpp` ~1685). That is the pool's *currently free* thread count, or the scheduler's per-render budget (`AppTLS::currentThreadBudget()`, `Engine/AppManager.cpp` ~3699). Any change in it makes `followCyclesThreads` (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~1328) ask `CyclesThreads` (~681) for a new count. `dropCyclesEnginesUnlessMadeFor` (~1312) then drops every live Cycles engine of the process. So an unchanged scene can rebuild its Cycles session, with a full re-sync and re-render, just because the pool was busier, which hurts viewer interactivity. The same field rebuilds a MoonRay engine through `budgetChanged` (~2131). The viewer already avoids this: `refineThreads()` (`Gui/SceneViewport.cpp` ~620) takes the budget with the pool idle, `computeNCPUsAvailable(poolMax, 0, 0, perEffect) - 1`, from the thread preferences. This milestone gives node renders the same stable count, derived from preferences and hardware.

## Scope

**In:**
- One AppManager helper for the stable per-effect thread count from the preferences and hardware (no pool load, no scheduler budget). The viewer's `refineThreads()` and USDRender's Cycles and MoonRay requests use it.
- A test that an unchanged scene keeps its Cycles engine across renders while the pool's load changes.

**Out:**
- The Natron Utility device path (`USDRender.cpp` ~2004, `recordDeviceWindow`). It holds no engine keyed on the count, so following the momentary load there is harmless.
- Changing `CyclesThreads`' one-count-per-process rule or its holder protocol.
- Every other `getNCPUsAvailableForEffect()` caller (native kernels' parallel loops). They have no session to rebuild.

**Edge cases:**
- **Preference change** (`noRenderThreads`, threads per effect): this is the one legitimate reason to change the count. The engines rebuild once, at the next boundary.
- **`nThreadsToRender == -1`** (rendering off the pool): the count is 1, as today.
- **Viewer and USDRender holding Cycles engines at once:** each asks once for its own stable count. The last asker wins and the other holder's engines are remade once, with no ping-pong. That is the existing holder protocol.
- **Many renders in parallel** (a wide graph): a Cycles render no longer shrinks to the scheduler's share. Cycles' TaskScheduler is process-wide anyway, and its threads run at the delegate's priority.

**Assumptions:**
- Node renders asking for the full preference budget, instead of the scheduler's share, does not starve other nodes rendering in parallel enough to matter. This is a design call for the user; the default is a stable full budget. The alternative is a coarse step count: follow the scheduler budget only upward, or in powers of two.
- Keeping the viewer's "less one core" while USDRender asks for the full budget is fine, because the holder protocol settles after one remake. Unifying the two counts is the user's call (see the design question); the default is to keep them distinct.

## Phase 667.1: Stable count

- [x] M667.P1.T1 — Add AppManager's stable per-effect thread count, and use it in the viewer's refineThreads
  - files: `Engine/AppManager.{h,cpp}` (next to `getNCPUsAvailableForEffect` ~3699 and `computeNCPUsAvailable`), `Gui/SceneViewport.cpp` (`refineThreads` ~620), `Tests/PoolSharing_Test.cpp`
  - approach: Add `AppManager::getStableNCPUsForEffect()`. It applies `getNThreadsSettings` (returning 1 when rendering is off the pool), takes `perEffect` from the preference or `min(getMaxThreadCount(), getHardwareIdealThreadCount())`, and returns `computeNCPUsAvailable(poolMax, 0, 0, perEffect)`. It ignores `AppTLS::currentThreadBudget()` and the pool's active count. Rewrite `refineThreads()` as `max(1, getStableNCPUsForEffect() - 1)`, with no behaviour change.
  - verify: A new PoolSharing test checks that the stable count doesn't move while the pool is busy (tasks parked on the pool), or inside a task with a small budget, and that it follows a `noRenderThreads` preference change. ctest PoolSharing passes.
  - size: M
- [x] M667.P1.T2 — Request the stable count for USDRender's Cycles and MoonRay renders
  - files: `Engine/Nodes/Scene/USDRender.cpp` (~1685), `Engine/Nodes/Scene/HydraRenderImpl.{h,cpp}` (a fresh-engine counter, if the branch's `HydraRender::Result` has no render trace), `Tests/Scene/USDRenderCycles_Test.cpp` or a new `Tests/Scene/CyclesStableThreads_Test.cpp`
  - approach: Set `request.threads = appPTR->getStableNCPUsForEffect()` for the Hydra delegate renders. Leave the Utility device path (~2004) as it is. For observability, use `HydraRender::Result`'s trace (`freshEngine`) where it exists: F1 - VDB Volumes adds it (`Engine/Nodes/Scene/HydraRenderImpl.h` ~275 on `feature/f1-vdb-volumes`). Otherwise add a process-wide count of Cycles engines made, readable from tests. The test renders an unchanged Cycles scene through USDRender three times. Between the renders it parks a varying number of tasks on the global pool, and runs one render inside a small `AppTLS` thread budget. It expects no fresh engine after the first render, and a sample count that keeps rising. A second case changes the thread preference and expects exactly one remake.
  - verify: The new test passes, and so do USDRenderCycles, USDRenderMoonRay and ProgressiveRender.
  - size: M

**Verification gate:** ctest PoolSharing, the new stable-threads test, USDRenderCycles, USDRenderMoonRay, ProgressiveRender and CyclesDelegate pass; GUI script `Tests/gui/m254_progressive_viewer.py` passes under Xvfb.

## Decisions

- 2026-11-29 — Node renders give Cycles the full stable budget from preferences and the hardware, not the scheduler's momentary share; the viewer keeps its separate all-cores-minus-one count (user).
- 2026-12-02 (PM) — T2's test observes engine reuse through `HydraRender::getEngineBuildCount()`/`getEngineRenderCount()`/`getCyclesThreads()` instead of a rising sample count: a node render doesn't expose its trace, and fixed sampling stops each render at the same count. The output-plane copy loop keeps the momentary pool count (`copyThreads`); only the Hydra request uses the stable count.
- 2026-12-02 (PM, review round 1) — MoonRay also takes the stable count, so several MoonRay node renders running at once can oversubscribe the cores (each leaves `hardware - threads` free). Accepted: a load-following count rebuilt the MoonRay engine through `budgetChanged` whenever the pool's load moved, which costs far more than shared cores.
- 2026-12-02 (PM) — Merged as PR #483 (c3af095fde) after two green PR CI attempts on run 46898540636.
