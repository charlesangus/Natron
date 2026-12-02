# M702 - Utility Renderer Stop Latency

The Utility renderer sometimes takes more than 500 ms to stop on the CPU backend. `Backends/NatronUtilityCancelLatency.AStopCutsTheFrameOfManyMeshesShortWithinTheBound/0` (Cpu; `Tests/Scene/NatronUtilityCancel_Test.cpp:547`) measured the renderer's own stop latency (`kUtilityStatStopLatencyMs`, from M697 - Render Test Determinism) at 509 ms (M672 gate, run 46781067111) and 593 ms (M672 PR CI run 46801361309 attempt 4). Both times the stop came "while drawing" in the many-meshes scene; stops at 0/20/100/300 ms into the frame took 0–4 ms, and the GPU (llvmpipe) backends stopped in ~20 ms. The number already excludes scheduling delay, so some CPU draw stage really runs half a second without checking for a stop. Inbox 2026-12-02T01:30. The user's standing rule: every renderer cancels quickly on abort; never raise the bound.

## Scope

**In:**
- Find the CPU-backend stage active "while drawing" in the many-meshes scene that doesn't check for a stop often enough (a long per-mesh loop, a BVH/acceleration build, a tile pass, a join on worker threads), and make it check, so the stop lands well inside the 500 ms bound on a loaded runner.
- Keep the test's bound and assertions as they are; extend its NOTE output if that helps pin the stage.

**Out:**
- Raising `kCancelBound` or any timeout.
- GPU-backend latency (already ~20 ms).

## Phase 702.1: Fix

- [ ] M702.P1.T1 — Make the CPU draw path check for a stop at a fine enough grain
  - files: `Tests/Scene/NatronUtilityCancel_Test.cpp` (~480–560, the many-meshes test and how "while drawing" is timed), the Utility renderer's CPU path (`grep -rln "kUtilityStatStopLatencyMs" Engine` and the CPU backend it reaches), its stop/abort checks
  - approach: Trace what the CPU backend does between "drawing started" and the frame returning for the many-meshes scene, find every loop or build whose single iteration/step can exceed tens of ms with no stop check, and add checks there (per mesh, per tile row, per BVH node batch, or a cancellable parallel-for). A stop must also interrupt any wait on worker threads promptly. Explain the chosen grain in the milestone Decisions.
  - verify: `ctest -R 'NatronUtilityCancel' --repeat until-fail:30 -j4` passes, and the "stop while drawing" NOTE for many meshes on Cpu stays under ~100 ms across the repeats in the gate log.
  - size: M

## Decisions
