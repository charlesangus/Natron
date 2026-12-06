# M409 - Particle GPU Path

Run particle simulation on the GPU for millions of particles. Integration, ageing, emission placement, the M406 - Particle Forces And Wrangle forces, `PopWrangle` (through M408 - Kernel Language GPU Backend) and M407 - Particle Collisions' SDF lookups (through NanoVDB) run as Slang kernels on particles that stay resident on the device across substeps. Read back once per frame. The CPU path from M405 - Particle Solver Core stays and is chosen by the weight-based placement or on any node in the body without a GPU form (user, 2026-11-12: CPU path kept for GPU-less hosts and farms).

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

## Scope

**In:**
- A resident particle buffer for the solver block and a per-substep kernel sequence: body nodes with GPU forms, then integrate/age/kill.
- GPU forms for `PopForce`, `PopWind`, `PopDrag`, `PopSpeedLimit`, `PopCurlNoise`, `PopAttract`, `PopAxisForce`, `PopInteract` (GPU hash grid), `PopKill`, `PopCollide` (NanoVDB SDF), and `PopWrangle` via M408.
- Emission: births computed on the CPU (counts, ids, sampled positions) and appended to the device buffer.
- Whole-block fallback to the CPU when any body node has no GPU form, with an info message naming it.

**Out:**
- GPU forms of arbitrary `Geo*` nodes inside the body (they force CPU fallback).
- Multi-GPU (none).

**Edge cases:**
- CPU and GPU sims diverge by ulps over many frames (chaotic): parity tests compare a few substeps with a tolerance; long-run looks are judged by eye at UAT.
- Device memory exhausted: the solver falls back to the CPU from the current frame, with a warning.
- Deaths on the GPU: stream compaction per substep keeps the buffer dense; ids stay stable.
- Cancel: abort checked between substeps; the partial frame is dropped.
- 2D Space on the GPU: force.z ignored, P.z/v.z flattened after integrate, including in the collide prediction.
- 64-bit point precision: CPU fallback.
- Loop-driven and animated knobs: evaluated per substep on the CPU.
- A branching or merging body: CPU fallback.
- Side inputs (PopSource Source, PopSourceImage image, PopAttract Targets, PopCollide Collision Geometry, PopWrangle Second) are evaluated on the CPU each substep and uploaded.
- Named attributes a node reads (group patterns, scale attributes, wrangle bindings) are resident; compaction preserves point order for CPU parity.
- 1M particles with many columns may exceed the storage-buffer limit: chunked as `geoKernelRunGpu` does.

**Assumptions:**
- NanoVDB is not in the image's OpenVDB install; it is vendored (13.0.0, Apache-2.0) in T7.

## Phase 409.1: Resident solver

- [x] M409.P1.T1 — Resident particle state and the substep step kernels
  - files: `Engine/Gpu/ParticleGpuState.{h,cpp}`, `Engine/Gpu/Kernels/particles.{slang,cmake}`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: Device columns in M408's word-column layout (`Engine/Geo/GeoKernelGpuRunner.cpp`) for P, v, force, mass, age, life, dead and id, plus any named point attribute, so a wrangle program can bind them directly. Upload from a `GeoDetail`, read back into one; chunk to the storage-buffer limit as `geoKernelRunGpu` does. Kernels mirror `GeoParticles::step`: integrate (all three integrators), planar flatten (force.z ignored, P.z/v.z zeroed), age, mark dead, order-preserving compaction, clear force. A 64-bit-P detail is refused (CPU). Kernels follow the `Engine/Gpu/Kernels/<name>.{slang,cmake}` convention (`slang_add_kernel(... REGISTRY NatronGpu)`); the test uses `Tests/Native/NativeGpuParity.h` like `ParticleRenderGpu_Test.cpp`.
  - verify: `ParticleSolverGpu_Test`: GPU step matches `GeoParticles::step` on a 10k-point detail for each integrator, in 3D and 2D, over 24 steps within 1e-4 relative; deaths keep the order and ids of `removeDead`; a 64-bit-P detail is refused.
  - size: L
- [x] M409.P1.T2 — GPU forms of PopForce, PopWind, PopDrag, PopAxisForce, PopSpeedLimit and PopKill
  - files: `Engine/Gpu/Kernels/popforces.{slang,cmake}`, `Engine/Nodes/Particles/PopForceCommon.{h,cpp}`, `PopForce.cpp`, `PopWind.cpp`, `PopDrag.cpp`, `PopAxisForce.cpp`, `PopSpeedLimit.cpp`, `PopKill.{h,cpp}`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: A GPU-form hook on `PopForceNode` and `PopKill` that takes the node's evaluated params struct and dispatches on T1's resident state. Group mask and scale attribute become uploaded columns. SpeedLimit blends by clamp(scale, 0, 1). Kill covers Group, Region and Attribute modes plus invert.
  - verify: `ParticleSolverGpu_Test`: each node's single-substep GPU result on resident state matches the CPU node within tolerance, including with a group, a scale attribute and massless particles.
  - size: L
- [x] M409.P1.T3 — GPU PopInteract
  - files: `Engine/Gpu/Kernels/popinteract.{slang,cmake}`, `Engine/Nodes/Particles/PopInteract.{h,cpp}`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: Counting-sort hash grid with cells as wide as the widest interaction; gather-only, summing in the same per-particle cell order as the CPU `GeoHashGrid` gather. Use Pscale and the scale attribute are honoured. Abort polled between dispatch batches.
  - verify: `ParticleSolverGpu_Test`: single substep matches the CPU within tolerance on a dense cluster; forces sum to about 0; two runs give identical results.
  - size: L
- [x] M409.P1.T4 — Solver runs resident on the GPU: body planner, emission, fallback, readback
  - files: `Engine/Nodes/Particles/ParticleSolverEnd.{h,cpp}`, `Engine/Nodes/Loop/GeoSolverEnd.{h,cpp}` (solveFrame hook), `Engine/Nodes/Particles/PopSource.cpp`, `Engine/Nodes/Particles/PopSourceImage.cpp`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: Walk input 0 of the body back to `ParticleSolverBegin`; only a linear chain of GPU-form nodes runs resident, anything else (a `Geo*` node, a branch or merge) falls back for the whole block with an info message naming the node. Node params, including loop-driven knobs, are evaluated per substep context on the CPU. Births come from `GeoParticleBirth` on the CPU (next id and carry kept in detail attributes) and are appended to the device state. Placement by `geoKernelGpuPlaced()`/`gpuWeightAccepts()` with the runtime from `GpuContext`. Read back once per frame into the sim cache. Allocation failure falls back to the CPU from that frame with a warning. Abort checked between substeps; the partial frame is dropped.
  - verify: `ParticleSolverGpu_Test`: a body with PopSource and PopForce gravity matches the CPU over 24 frames in 3D and 2D; a body containing a `GeoTransform` falls back with the message; an abort drops the frame.
  - size: L
- [x] M409.P1.T5 — GPU PopCurlNoise and PopAttract
  - files: `Engine/Gpu/Kernels/popnoise.{slang,cmake}`, `Engine/Nodes/Particles/PopCurlNoise.cpp`, `Engine/Nodes/Particles/PopAttract.cpp`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: Port `GeoAttribNoise` to Slang, bit-for-bit where possible. Upload PopAttract's Targets each substep and find the nearest target on the GPU (grid or brute force), matching `GeoPointTree`'s choice and tie-break.
  - verify: `ParticleSolverGpu_Test`: single-substep parity against the CPU for each mode of both nodes; nearest-target choice equals `GeoPointTree`'s.
  - size: L
- [x] M409.P1.T6 — PopWrangle on the resident buffer
  - files: `Engine/Geo/GeoKernelGpuRunner.{h,cpp}`, `Engine/Nodes/Geometry/GeoWrangle.{h,cpp}`, `Engine/Nodes/Particles/PopWrangle.cpp`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: A `geoKernelRunGpu` variant that binds resident columns in place (no gather or scatter) and uploads the Second input. A compiler rejection makes PopWrangle report no GPU form, so the block falls back.
  - verify: `ParticleSolverGpu_Test`: a `v@force += {0,-9.8,0}` wrangle equals T2's GPU PopForce gravity; a wrangle reading Second matches the CPU.
  - size: L
- [x] M409.P1.T7 — Vendor NanoVDB and upload collider grids
  - files: `libs/nanovdb/` (13.0.0, Apache-2.0), `libs/CMakeLists.txt`, `Engine/Gpu/NanoVdbUpload.{h,cpp}`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: Vendor NanoVDB 13.0.0 headers (the image's OpenVDB omits them; record the source and sha256). Convert `GeoSdfField`/`GeoSdfVelocity` grids (FloatGrid, Vec3SGrid) to NanoVDB, cached per collider hash, and sample them in Slang through PNanoVDB.
  - verify: `ParticleSolverGpu_Test`: GPU distance and velocity samples at random points equal `geoSdfFieldDistance` and the CPU velocity lookup within 1e-5.
  - size: L
- [x] M409.P1.T8 — GPU PopCollide
  - files: `Engine/Gpu/Kernels/popcollide.{slang,cmake}`, `Engine/Nodes/Particles/PopCollide.cpp`, `Engine/Nodes/Particles/ParticleSolverEnd.cpp`, `Tests/Native/ParticleSolverGpu_Test.cpp`
  - approach: Port `geoSdfCollide` (`Engine/Geo/GeoSdfCollide.{h,cpp}`): end-of-step prediction with the solver's integrator (flattened in 2D), the half-voxel swept march with bisection and its step cap, before/after blended fields and velocity grids, the open-mesh shell, the ground plane, Bounce/Slide/Stick/Kill with Coulomb friction, `stuck`/`stuckid`, the hit attributes, and the collide-shift column shared by chained PopCollides and cleared at end of step.
  - verify: `ParticleSolverGpu_Test`: single-substep parity for each response, including a deforming collider and an open mesh; no tunnelling through a 1-voxel wall; two chained PopCollides match the CPU.
  - size: L

**Verification gate:** full ctest green including `ParticleSolverGpu_Test` under lavapipe; on the GPU host, the same 1M-particle, 100-frame sim as M405 - Particle Solver Core's gate run CPU vs GPU, times recorded in `## Decisions` (report, no threshold).

## Decisions

- 2026-12-06 — **GPU-host timing moves to F19's ship (user):** M405 - Particle Solver Core never recorded its 1M-particle bench, so the bench script is written during M409 and run once on a cloud GPU when F19 - Particles ships; CPU vs GPU times are recorded there. M409 merges into the Feature branch on its ctest gate.
- 2026-12-06 — **Collision parity allows float drift at decision boundaries:** traced CPU vs GPU PopCollide mismatches (1–4 of ~10k particles) are float-vs-double precision at the bisection sign test and the surface-offset check, amplified by near-edge normals; no logic difference. Doubling the deciding values would need double positions and samples through the march, blowing the kernel's lavapipe compile time. The collision parity tests (only) allow ceil(n/1000) particles to drift within 1e-2 relative; integer attributes (hits, stuck) stay exact; all other parity tests stay strict (Scope: parity with a tolerance).
- 2026-12-06 — **lavapipe pitfalls fixed in kernels:** PopCollide was restructured to one distance- and one velocity-sampling site (first-submit compile >300 s → ~6 s; the old one timed out and silently fell back to the CPU); PopAttract's query fill is `[ForceUnroll]`ed to dodge a Mesa 25.2+ crash with push-constant-bounded buffer loops.
- 2026-12-05 — **GPU resource limits fall back, CPU-reportable errors stay errors:** when a GPU form fails on a resource limit (storage-buffer size for PopInteract's grid, allocation), the block falls back to the CPU from that frame with a warning, like device memory exhaustion; a param or attribute error the CPU would also report stays an error.
- 2026-12-05 — **Re-planned at claim (freshness check, opus consultant):** the three original tasks failed against the built M406/M407/M412 code. T1's verify needed T2's gravity, T2 and T3 each bundled several changes, tests belong in `Tests/Native` (Engine-level GPU parity) not `Tests/Gpu` (GPU-library only), and NanoVDB is not in the image. Replaced by eight tasks; the solver planner (T4) follows the first force forms so each task verifies against lower-numbered ones only. The GPU-host 1M-particle timing stays in the gate: it is this milestone's deliverable, a report with no threshold, unrelated to placement.
- 2026-11-12 — **CPU path kept (user, /cat-plan grill):** GPU is an acceleration chosen by placement; GPU-less hosts and farms still sim.
- 2026-11-12 — **Wrangles on the GPU via M408 - Kernel Language GPU Backend (user).**

Shared design: `PLAN/DECISIONS/2026-11-12-geometry-simulation-expansion.md`.
