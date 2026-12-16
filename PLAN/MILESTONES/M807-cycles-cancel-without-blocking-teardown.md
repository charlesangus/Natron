# M807 - Cycles Cancel Without Blocking Teardown

Cancelling a render on a fresh Cycles engine at a large frame takes about 1.2 s to return, for refine and non-refine renders alike. The cancel itself is prompt: the refine loop polls every 10 ms and Hydra `Render()` returns at once. The time is `discardEngine` (`Engine/Nodes/Scene/HydraRenderImpl.cpp`, ~1459) destroying the engine on the render thread: `~HdCyclesRenderPass` calls `session->cancel(true)`, then `~Session` joins a session thread still in setup steps that do not check for cancel and frees the 2048² buffers. Existing cancel tests only use 64² frames, so none saw it. This milestone hands cancelled path-tracer engines to a reaper thread so an aborted render returns within the established bound whatever the frame size and engine age. Found in M748 - USDRender Progressive Viewer.

## Scope

**In:**
- A reaper that destroys cancelled and failed Cycles (and other non-GL path-tracer) engines off the render thread, with a cap on how many reaped engines can pile up.
- A new engine for the same request never waits on the reaper.
- Memory (RAM and VRAM) held by engines in the reaper counts toward the budget decisions that make a new engine.
- A cancel-latency test at 2048² on Cycles, and on MoonRay where available.

**Out:**
- Making Cycles' session setup steps check for cancel (a Cycles fork change); the reaper hides the cost instead.
- Storm engines: they must stay on the existing retire-in-GL-section path (`mustRetireEngines`, `destroyRetiredEngines`).

**Edge cases:**
- Reaper full: the oldest wait is on the reaper thread, never the render thread; when the cap is hit the render thread may block only if no other choice exists, and the choice is documented in the task. Prefer destroying inline over unbounded growth.
- Process or node teardown with engines still in the reaper: they are joined before the library unloads.
- A reaped engine and a new engine both hold the same GPU device or the same files: the new one must still start.
- MoonRay engines end their render process as they go; the reaper must not leave an arras session alive past app exit.

**Assumptions:**
- Cycles engine destruction is safe off the render thread (no thread-affine state); task P1.T1 verifies this first and stops for a decision if not.
- The established bound is the 1 s that `USDRenderCyclesTest.AbortStopsTheRenderPromptly` already uses.

## Phase 807.1: Find where the time goes

- [x] M807.P1.T1 — Measure the teardown and confirm thread safety
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`discardEngine` ~1459, the cancelled path ~2810-2830, `EngineEntry`), `Tests/Scene/USDRenderCycles_Test.cpp` (`AbortStopsTheRenderPromptly` ~955), the Cycles delegate sources in `libs/`
  - approach: time `entry.engine.reset()` on a fresh 2048² Cycles engine cancelled 300 ms in, and confirm from the Cycles/hdCycles sources that `~HdCyclesRenderPass`, `~Session` and their buffers have no thread affinity. Record the finding in a code-free note in the task's PR description; if the destructor is thread-affine, stop and report.
  - verify: a throwaway timing test prints the teardown time and it is within 30% of the 1.2 s seen in M748 - USDRender Progressive Viewer; it is deleted before the milestone ends.
  - size: M

## Phase 807.2: Reaper

- [x] M807.P2.T1 — Add an engine reaper
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (a small class beside `RetiredEngine`/`discardEngine`), possibly a new `Engine/Nodes/Scene/EngineReaper.h/.cpp` and `Engine/CMakeLists.txt`
  - approach: one background thread with a bounded queue (cap a small fixed count, for example 2) taking `std::unique_ptr` engines moved out of the entry; `discardEngine` pushes cancelled Cycles/MoonRay engines to it and returns at once. Storm and GL-bound engines keep the existing path. At cap, destroy inline rather than grow. The thread joins at process exit and when the owning node's engine cache is cleared.
  - verify: a unit test pushes engines whose destructors sleep 500 ms, shows `discardEngine` returns in under 50 ms, that the queue never exceeds the cap, and that destruction ran on another thread; test names avoid `slots`, `signals`, `emit`.
  - size: L

- [x] M807.P2.T2 — (dropped, see Decisions) Count reaped engines in the memory accounting
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (where engines are made and sized, the engine cache budget), the reaper from M807.P2.T1
  - approach: find how the cache decides to make or keep engines under RAM and VRAM pressure; report each queued engine's retained bytes (frame buffers at width x height x channels, plus what the existing accounting already uses) so a new engine's admission check includes them, without ever waiting on the reaper.
  - verify: a unit test with a fake budget shows a new engine is admitted immediately while a large engine sits in the reaper, and is refused or shrunk exactly as if the big engine were still cached.
  - size: M

## Phase 807.3: Tests

- [x] M807.P3.T1 — Cancel-latency test at 2048²
  - files: `Tests/Scene/USDRenderCycles_Test.cpp`, `Tests/Scene/USDRenderMoonRay_Test.cpp`
  - approach: a Cycles case modelled on `AbortStopsTheRenderPromptly`: a fresh engine, 2048² frame, abort 300 ms into the first pass, require `render()` to return within 1 s, for both refining and non-refining requests; the same on MoonRay under the existing `moonRayOrSkip`-style guard (return early, no `GTEST_SKIP`). Also assert the next render of the same request makes a working engine and finishes.
  - verify: the new tests fail without the reaper (build with `discardEngine` inline) and pass with it; run under `ctest -R 'USDRenderCycles|USDRenderMoonRay'`.
  - size: M

**Verification gate:** on a remote gate with `--tests`, the new 2048² cancel-latency tests pass on Cycles (and MoonRay where available), all existing `USDRenderCycles*`, `USDRenderMoonRay*` and `USDRender` tests stay green, and `--repeat-test USDRenderCycles:20` shows no FAILED lines.

## Decisions
- **Cancellable wait instead of "never waits" (user, 2026-12-16).**
  - *What the code reading found (P1.T1):* engine destruction is thread-safe. But it runs under the process-wide `EngineLifecycle::Section`, which every engine build also takes, and holds it for about 1.2 s. So "a new engine never waits on the reaper" is impossible without a Cycles fork change.
  - *Decision:* the user chose option B. An aborted render returns at once, and the reaper tears the engine down in the background. Before building a Cycles or MoonRay engine, `makeEngine` polls until the reaper is idle, checking `cancel->requested()` and `yieldToBarrier()`, so both renders cancel promptly.
  - *Consequences:* only one big engine is ever alive, so RAM and VRAM never double. P2.T2 (counting reaped engines in the memory accounting) is dropped: there is no CPU-engine budget to hook into, and B makes it unnecessary.
  - *Scope:* the "In" lines "never waits" and "reaped memory counts toward the budget" are superseded by this decision.
- **Inline destroys that remain (2026-12-16, PM):** these still destroy inline, because each keeps the entry's stage, and reaping needs the stage handed over and emptied:
  - the running owner's engine in `followCyclesThreads`;
  - the `entry.engine.reset()` at the start of `makeEngine`;
  - the mid-render `remakeEngine`;
  - the progressive worker's own `dropEngine()`.

  These block only the render or worker thread, never the GUI. Every other owner's Cycles engine in `dropCyclesEnginesUnlessMadeFor` is reaped. The progressive worker's engine build also waits on the reaper cancellably, stopping on `quit`, park, a GPU release or a generation change.
- **Gate (2026-12-16):**
  - Gate 1 (49835992430, ae5aeb1ac1) failed on two test bugs: it checked AOVs that were never requested, and it counted processes before the render thread had released them. Fixed in 1de2f06ce1.
  - Gate 2 (49856527934) passed ctest 1412/1412, and `^USDRenderCyclesTest$` passed ×20 with 0 FAILED.
  - Measured abort latency at 2048²: Cycles 0.002–0.004 s, against about 1.2 s before; MoonRay 0.54 s.
  - The render after a MoonRay abort completes (22.6 s, 1972 passes, one engine), so it was slow, not stalled.
  - GUI: m748 passed; m364 fails as it does on main (filed).
- **Review round 1 (2026-12-16, PR #687):**
  - **Every engine build now waits cancellably for the reaper to go idle,** not only Cycles and MoonRay:
    - CPU `makeEngine`;
    - Storm, in `renderEngine` before it takes the lifecycle Section;
    - the progressive worker.
  - **`forgetOwner` reaps instead of waiting.** It hands a gone owner's Cycles or MoonRay engines to the reaper.
  - **Reaper cap raised from 2 to 8.** Every reaped engine was already alive, and no build runs while the reaper holds one, so the cap keeps bursts off the render thread without bounding memory. Past 8, the engine is still destroyed inline, which is the documented last resort.
  - **The stage still goes to the reaper with the engine (declined).** `UsdImagingDelegate` stays subscribed to the stage's notices until it is destroyed, and `UsdImagingGLEngine` has no detach. The cost is one USD composition of the payload after each reaped cancel, which is cheaper than the Hydra refill it already does.
- **Shipped (2026-12-16):** PR #687 was squash-merged as f0f9b544e1.
