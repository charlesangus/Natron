# M846 - USDRender Refine Stale Owner Fix

`USDRenderRefineTest` failed once on main and passed on the automatic repeat (seen in M627 - Native Geometry Viewer Cook Fixes' PR CI, run 47927876975 attempt 1, debug Test job, head af5f0eb28d). The failure: `MoonRayRefinesUpToTheSettingsSamples` reported `engineLost == true` on request 0 (`Tests/Scene/USDRenderRefine_Test.cpp:229`). `engineLost` is computed in `Engine/Nodes/Scene/HydraRenderImpl.cpp` (~3386) from `RenderThread::_refining`, a map from owner pointer to the refine key last left partial. Nothing erases an owner's entry when it is released (`release(owner)` → `RenderThread::releaseEngine`, `releaseAllCpuEngines` → `releaseAllEngines`), so an entry outlives its owner. Every test passes its fixture `this` as owner and refine key 1; when a new fixture lands at a freed one's address, the first request of a fresh engine sees the stale entry and reports a lost engine. That depends on allocator reuse, hence the flake. The same applies in the app: a node deleted mid-refine and a new one allocated at its address would get a false "engine lost" report. Follow-up from M748 - USDRender Progressive Viewer's area; E14 - Architecture.

## Scope

**In:**
- Clearing the owner's `_refining` entry wherever its engine is released, and clearing the map when all engines are released.
- A deterministic test that reproduces the address reuse directly, without relying on the allocator.

**Out:**
- Any change to how `engineLost` is reported or shown, or to the refine flow itself.
- The 5 s the failing request took: it is the MoonRay engine start the lost-engine path waits on, not a separate bug, unless P1.T1 shows otherwise.

**Assumptions:**
- `_refining` is touched only on the CPU render thread, as the other `RenderThread` state; the erase runs in the posted release job, so no new lock is needed. P1.T1 confirms this before editing.

## Phase 846.1: Fix and test

- [x] M846.P1.T1 — Forget an owner's refine key when its engine is released
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`_refining` ~2390, its use ~3386-3393, `RenderThread::releaseEngine`, `RenderThread::releaseAllEngines`, the free `release` ~5134 and `releaseAllCpuEngines` ~5328)
  - approach: in `RenderThread::releaseEngine(owner)` erase `_refining`'s entry for `owner`; in `releaseAllEngines()` clear `_refining`. Check that every other path dropping an owner's engine for good (eviction at ~1997/~2102 is not one: the owner still exists and a later request should still see a lost engine there) is covered, and that `_refining` is only read and written on the render thread. Keep the existing lost-engine report for a live owner whose engine was evicted or remade.
  - verify: syntax-check the TU; the existing `USDRenderRefineTest` and lost-engine cases (`CyclesLostEngineIsReportedOnce`) still pass in the batch build.
  - size: M

- [x] M846.P1.T2 — Test that a released owner's address starts clean
  - files: `Tests/Scene/USDRenderRefine_Test.cpp`
  - approach: add a Cycles case (it skips like the others when Cycles is absent) that uses one fixed owner address explicitly: refine with key 1 until a partial result, call `HydraRender::release(owner)` and `HydraRender::releaseAllCpuEngines()` as `TearDown` does, then request again with the same owner and key 1 and expect `engineLost == false` and `trace.freshEngine == true`. This reproduces the stale-entry path every run instead of by allocator chance. Use the old gtest API only (no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`).
  - verify: the new case fails without P1.T1's change and passes with it (check by reverting locally in the batch build or by reasoning the stale path is hit, stated in the report); `USDRenderRefineTest` passes 20 repeats (`--gtest_repeat=20`), with the result read from FAILED lines, not PASSED.
  - size: M

**Verification gate:** `USDRenderRefineTest` passes in one batch build with the new case and 20 repeats with no FAILED line; PR CI green.

## Decisions

- **Owner-gone API (2026-12-16, PM).** T1 as written, which erases in `releaseEngine` or `release(owner)`, would break three behaviours.
  - LRU eviction and renderer switches both go through `releaseEngine` while the owner is still alive.
  - `release(owner)` is also called on live owners (`USDRender::purgeCaches`, the component thumbnail), and `CyclesLostEngineIsReportedOnce` relies on that report.
  - Clearing in `releaseAllEngines` would silence Clear Caches.

  Instead, a new `HydraRender::forget(owner)` releases the engine and erases the owner's `_refining` entry on the render thread. It is called where an owner is destroyed (`~USDRender`) and from the test fixture's `TearDown`. `release`, eviction and Clear Caches keep reporting a lost engine. The new test calls `forget` on a fixed owner address.
- **Gate (2026-12-16):** remote gate 49702536132 at 3388fe0a1c passed ctest 1405/1405. `USDRenderRefineTest` ran 20 repeats with 0 FAILED lines; the new case passed in all 20. Gate 1, 49696395763, died when the runner ran out of memory linking `Tests` (ld signal 9). `forget` is called in `~USDRender` and in the destructors of the refine, CyclesMotion, Handoff and Volume test helpers. `purgeCaches`, the component thumbnail and stack-local test owners keep `release`.
- **Shipped (2026-12-16):** PR #678 squash-merged to main as e4365416b5. PR CI 49709451208 is green. Its merge ref predates M714 - Packed Bezier USD Export (0cdb556c93), which touches disjoint files (USD geometry export).
