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

- [x] M702.P1.T1 — Make the CPU draw path check for a stop at a fine enough grain
  - files: `Tests/Scene/NatronUtilityCancel_Test.cpp` (~480–560, the many-meshes test and how "while drawing" is timed), the Utility renderer's CPU path (`grep -rln "kUtilityStatStopLatencyMs" Engine` and the CPU backend it reaches), its stop/abort checks
  - approach: Trace what the CPU backend does between "drawing started" and the frame returning for the many-meshes scene, find every loop or build whose single iteration/step can exceed tens of ms with no stop check, and add checks there (per mesh, per tile row, per BVH node batch, or a cancellable parallel-for). A stop must also interrupt any wait on worker threads promptly. Explain the chosen grain in the milestone Decisions.
  - verify: `ctest -R 'NatronUtilityCancel' --repeat until-fail:30 -j4` passes, and the "stop while drawing" NOTE for many meshes on Cpu stays under ~100 ms across the repeats in the gate log.
  - size: M

## Decisions
- 2026-12-02 (PM, from the implementer's trace) — The CPU frame fills its AOV host buffers (pixels, sample sums, weights) before its first tile, in parallel bands of 65,536 pixels (about 2.4 MB) with a stop check per band, so a stop is seen within a few ms of writes even when a freshly reallocated 4096² buffer is taking its page faults; the check costs one relaxed atomic load per band. Before, the first tile's `ensureHostLocked()` wrote ~800 MB on one thread under `_deviceMutex` with no stop check.
- 2026-12-02 (PM, from the fixer's trace) — The CPU tracer gives Embree each mesh in chunks of 65,536 triangles, each its own geometry sharing the mesh's vertex buffer, because Embree's build progress callback (its only stop point) first fires once a subtree is down to 1,024 primitives, so a single 4.5M-triangle mesh ran ~0.6 s under load before a stop could land. Meshes at or under one chunk build as before. The range check and point copy before the build also check for a stop, and a mesh stopped while being set up is dropped and rebuilt next frame. Motion-blurred meshes are chunked the same way, each chunk carrying every time step.
- 2026-12-02 (PM, review round 1) — Chunks follow the mesh's triangle order, not space. Real assets store neighbouring triangles together, so chunk bounds stay tight; a mesh stored in scrambled order would trace slower, which is accepted rather than paying for a spatial sort on every build.
- 2026-12-02 (PM) — Merged as PR #481 (a2b4748711) after two green PR CI attempts on run 46888278030 (attempt 2 lost to a GitHub 504 at submodule clone). Gate: worst stop 59 ms over 150 samples per case (was 513–593 ms).
