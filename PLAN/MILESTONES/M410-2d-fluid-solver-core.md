# M410 - 2D Fluid Solver Core

A grid-based 2D smoke solver in the image graph. One `Fluid2D` node takes Source, Velocity and Collision image inputs and outputs scene-linear data layers (density, temperature, velocity), simulated frame to frame through M190 - Cross-Frame Feedback's frame store. The solver is Pyro's core recipe in 2D: semi-Lagrangian advection (MacCormack/BFECC option), multigrid pressure projection, buoyancy, dissipation, vorticity confinement and turbulence. It runs as Slang GPU kernels with a multithreaded CPU path of the same kernels (user, 2026-11-12). Fire, richer sources, motion-vector-driven velocity and shading are M411 - 2D Fluid Fire And Controls.

Member of F20 - 2D Fluids: branches off and merges into `feature/f20-2d-fluids` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

## Scope

**In:**
- `Fluid2D` image node: inputs Source (density from alpha or a chosen channel, temperature from another), Velocity (a 2-channel layer added as a force or set), Collision (alpha mask, static in this milestone).
- Domain: a chosen format times a resolution-scale knob; boundary Open, Closed or Padded. The sim always runs at its own resolution, whatever the viewer proxy or RoI; output is resampled to the requested scale (user, 2026-11-12).
- Solver: advection (semi-Lagrangian, MacCormack or BFECC), multigrid pressure solve with a tolerance and max V-cycles, buoyancy from temperature and density, dissipation and cooling, vorticity confinement, turbulence (curl noise).
- Time: start frame, substeps, reset; frames stored through M190's cross-frame store and baked through `LoopFrameBake`'s path.
- Output layers: `density`, `temperature`, `vel.x/vel.y` (as a motion-vector-compatible layer), and an RGBA preview of density.
- GPU kernels with a CPU path; placement by weight.

**Out:**
- Fuel/flame combustion, motion-vector sources, moving colliders, `Fluid2DShade` (M411 - 2D Fluid Fire And Controls).
- 3D smoke (none; VDB work in M417 - VDB Volume Primitive is the base for later).
- Step nodes for custom solvers (user chose one node).

**Edge cases:**
- Viewer proxy and RoI: ignored by the sim; requests at any scale resample the full-res result, so proxy never changes the look.
- Scrubbing backward and edits: as M190 - Cross-Frame Feedback (cached frames replay; an edit resets frames after start).
- Very large domains (8K+): memory estimate shown in the node's info; no cap (memory: no hand-holding size caps).
- Source format differs from the domain: sources are resampled into the domain's pixel space.
- Pressure solver not converging within max cycles: uses the last iterate and sets a warning once.
- CPU vs GPU results: equal within tolerance on a few frames; never compared bit-exact.

**Assumptions:**
- Unconfirmed: the M190 store's keying (loop hash, context, view, mipmap, frame) fits a single-node sim without a Loop block; if not, P1.T2 adds a small adapter.
- MAC-staggered velocity grid, collocated for output (confirmed at claim, 2026-12-15).

## Phase 410.1: Solver

- [x] M410.P1.T1 — Fluid grid layout and advection on the CPU
  - files: `Engine/Nodes/Fluid/Fluid2DGrid.{h,cpp}`, `Engine/Nodes/Fluid/Fluid2DAdvect.{h,cpp}`, `Tests/Native/Fluid2DAdvect_Test.cpp`
  - approach: MAC grid (density, temperature at centres; u, v on faces) with Open/Closed/Padded boundaries and pack/unpack to one 4-channel float `Image` whose bounds are widened by one pixel to hold the faces. Semi-Lagrangian bilinear, MacCormack and BFECC with a min/max limiter, banded over the thread pool as `BlurKernels.cpp` does.
  - verify: a blob advected by a constant field moves by the expected offset under each scheme; limiter keeps values in the source range; pack/unpack round-trips exactly.
  - size: M
- [x] M410.P1.T2 — Forces on the CPU
  - files: `Engine/Nodes/Fluid/Fluid2DForces.{h,cpp}`, `Tests/Native/Fluid2DForces_Test.cpp`
  - approach: source injection (density, temperature), velocity input add or set, static collision mask (zero face velocity, no density inside), buoyancy from temperature and density, dissipation and cooling, vorticity confinement, turbulence from `particleNoiseField()`'s planar curl (`Engine/Nodes/Particles/ParticleNoiseField.h`). Depends on M410.P1.T1.
  - verify: buoyancy direction and magnitude on a uniform hot cell; dissipation/cooling decay matches the closed form; turbulence field is divergence-free within 1e-4; confinement is zero on a uniform field.
  - size: M
- [x] M410.P1.T3 — Multigrid pressure solve and projection on the CPU
  - files: `Engine/Nodes/Fluid/Fluid2DPressure.{h,cpp}`, `Tests/Native/Fluid2DPressure_Test.cpp`
  - approach: divergence, V-cycles of red-black Gauss-Seidel with full-weighting restriction and bilinear prolongation, Neumann at Closed walls and colliders, a tolerance and a max cycle count; returns the residual and whether it converged (last iterate kept otherwise); projection subtracts the gradient. Mirror the structure of `Engine/Nodes/Filter/EdgeAware/PoissonHeal.cpp`. Depends on M410.P1.T1.
  - verify: converges on a known Poisson problem; after projection max |div| < tolerance; a max of 1 cycle reports not converged.
  - size: L
- [x] M410.P1.T4 — CPU step driver
  - files: `Engine/Nodes/Fluid/Fluid2DSolver.{h,cpp}`, `Tests/Native/Fluid2DSolver_Test.cpp`
  - approach: `Fluid2DSolver::step(state, inputs, params, dt)` runs inject → forces → project → advect per substep, cancellable between kernels; parameters in one trivially copyable struct the GPU path reuses. Depends on M410.P1.T2, M410.P1.T3.
  - verify: a buoyant blob rises over 24 steps; Closed boundaries conserve density within dissipation; cancellation stops within one kernel.
  - size: M
- [x] M410.P1.T5 — GPU advection and force kernels
  - files: `Engine/Gpu/Kernels/fluid2d.slang`, `Engine/Gpu/Kernels/fluid2d.cmake`, `Engine/Nodes/Fluid/Fluid2DGpu.{h,cpp}`, `Tests/Gpu/Fluid2DKernelsGpu_Test.cpp`, `Tests/Gpu/CMakeLists.txt`
  - approach: one entry per T1/T2 kernel, registered with `slang_add_kernel` lines, `-fp-mode precise`; turbulence imports `noisecore.slang` as `particlenoise.slang` does. Lavapipe rules: no loops bounded by push constants over variable-index array fills (`[ForceUnroll]`), single exit in helpers, few sampling sites per kernel; no `fma(x,y,-z)` (`tools/ci/check_kernel_fma.sh`). Tests return early without a device (no GTEST_SKIP, no ASSERT_TRUE on smart pointers). Depends on M410.P1.T4.
  - verify: each kernel matches the CPU within 1e-4 relative under lavapipe; `check_kernel_fma.sh` passes.
  - size: L
- [x] M410.P1.T6 — GPU multigrid and projection kernels
  - files: `Engine/Gpu/Kernels/fluid2d_pressure.slang`, `Engine/Gpu/Kernels/fluid2d_pressure.cmake`, `Engine/Nodes/Fluid/Fluid2DGpu.{h,cpp}`, `Tests/Gpu/Fluid2DKernelsGpu_Test.cpp`
  - approach: mirror the CPU's multigrid-preconditioned CG: record max-cycles iterations, each one V-cycle plus the dot products and per-region mean removal as reduction kernels, with an on-device residual/converged flag; each kernel returns at its entry once converged, as `recordPoissonHeal`/`heal.slang` do; converged flag read back with the state. Depends on M410.P1.T5.
  - verify: matches the CPU solve within 1e-4 relative; max |div| < tolerance after projection; the not-converged flag matches the CPU on a 1-cycle cap.
  - size: L
- [x] M410.P1.T7 — GPU step driver
  - files: `Engine/Nodes/Fluid/Fluid2DGpu.{h,cpp}`, `Tests/Gpu/Fluid2DKernelsGpu_Test.cpp`
  - approach: `Fluid2DGpu::step()` uploads the packed state, records substeps on a `GpuRuntime::newRecordContext()` chain (as `SubstepChain`, `ParticleSolverEnd.cpp:483-530`), honours aborts, downloads the state and converged flag. Depends on M410.P1.T6.
  - verify: 5 steps on GPU equal `Fluid2DSolver::step` within 1e-3 relative; abort mid-chain returns cancelled.
  - size: M

## Phase 410.2: Node

- [x] M410.P2.T1 — `Fluid2D` node shell, knobs and domain
  - files: `Engine/Nodes/Fluid/Fluid2D.{h,cpp,reg.inc}`, `Tests/Native/Fluid2D_Test.cpp`
  - approach: `NativeEffectBase` with inputs Source, Velocity, Collision. Knobs, labels the readable script name: Domain `format`, `resolutionScale`, `boundary` (Open/Closed/Padded); Source `densityChannel` (Alpha default), `temperatureChannel`; Velocity `velocityMode` (Add/Set), `velocityScale`; Solver `advection` (Semi-Lagrangian/MacCormack/BFECC), `tolerance`, `maxVCycles`, `buoyancy`, `densityWeight`, `dissipation`, `cooling`, `vorticity`, `turbulence`, `turbulenceScale`, `turbulenceSeed`; Time `startFrame`, `substeps`, `reset`; a read-only `info` with the memory estimate. RoD = format × scale at any request scale; `addProducedPlanes` declares `density`, `temperature`, `vel` (x, y); inputs requested over the whole domain at full scale. Render outputs the empty start state.
  - verify: knob defaults and labels; RoD and produced planes at scales 1 and 1/2; RoI on inputs is the full domain at mipmap 0.
  - size: M
- [x] M410.P2.T2 — Frame stepping through the cross-frame store
  - files: `Engine/Nodes/Fluid/Fluid2D.{h,cpp}`, `Tests/Native/Fluid2D_Test.cpp`
  - approach: own a `LoopFrameCache` on `LoopFrameBudget::shared()`, series {node hash, 0, view, 0}; catch-up copied from `LoopEnd::crossFrameImageWith` (`LoopEnd.cpp:1640-1800`): per-series driving mutex, `nearestBefore`, step frame by frame with `Fluid2DSolver` (CPU), progress, abort. Inputs pulled at substep times through a nested render as `LoopEnd.cpp:1888-1900` does (not `fetchInputAt`) and resampled into the domain. Reset and edits purge other generations; not-converged warns once.
  - verify: a static buoyant source rises over 24 frames; scrubbing back to frame 10 runs no new steps (step counter); an edit restarts from Start Frame; two concurrent renders of frame 20 step once.
  - size: L
- [x] M410.P2.T3 — Output layers and resample to the request
  - files: `Engine/Nodes/Fluid/Fluid2D.{h,cpp}`, `Tests/Native/Fluid2D_Test.cpp`
  - approach: resample the stored full-res state to the requested scale and RoI; write `density`, `temperature`, `vel` (full-res pixels per frame, collocated), RGBA preview of density.
  - verify: proxy 1/2 equals a downscale of the full render; an RoI render equals the crop of a full one; VectorBlur reads `vel` as a motion layer.
  - size: M
- [x] M410.P2.T4 — GPU placement for the stepping
  - files: `Engine/Nodes/Fluid/Fluid2D.cpp`, `Tests/Gpu/Fluid2DGpu_Test.cpp`, `Tests/Gpu/CMakeLists.txt`
  - approach: per catch-up run, `gpuWeightAccepts` on domain pixels × substeps (Heavy), `holdRuntime()`, `Fluid2DGpu::step()`; decline, device loss or failure falls back to the CPU step. Count GPU-stepped frames for tests.
  - verify: forced GPU placement steps frames on lavapipe (count > 0) and equals the CPU run within tolerance over 5 frames; a lost runtime falls back to the CPU.
  - size: M
- [x] M410.P2.T5 — Bake and load, plus knob audit
  - files: `Engine/Nodes/Fluid/Fluid2D.{h,cpp}`, `Tests/Native/Fluid2D_Test.cpp`
  - approach: `cacheFile`, `bakeEnd`, `bake`, `loadFromCache`, `clearCache` as on LoopEnd (`LoopEnd.h:92-96`); bake via `LoopFrameBake::writeFrame` with the node hash; loading reads baked frames and steps on from the last one. Then audit every Scope control against the knobs (name, label = readable script name, default, tooltip) and fix gaps.
  - verify: bake 1–10 then load continues identically to an unbaked run; hash mismatch warns; audit table in the task report shows every Scope control.
  - size: M

## Phase 410.3: Proof

- [x] M410.P3.T1 — GUI check and docs
  - files: `Tests/gui/m410_fluid2d.py`, `Engine/Nodes/Fluid/docs/Fluid2D.md`
  - approach: A Radial source into `Fluid2D` at 2K, play 1–48 in the viewer, toggle proxy and check the look is stable; cancel mid-play and check the UI stays responsive. Docs written fresh.
  - verify: the script passes under Xvfb; frame-48 screenshots sent with SendUserFile for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green including `Fluid2DAdvect_Test`, `Fluid2DForces_Test`, `Fluid2DPressure_Test`, `Fluid2DSolver_Test`, `Fluid2D_Test`, and `Fluid2DKernelsGpu_Test` and `Fluid2DGpu_Test` (lavapipe); `tools/ci/check_kernel_fma.sh` passes; `Tests/gui/m410_fluid2d.py` passes under Xvfb (remote, `build.sh --gui`).

## Decisions

- 2026-11-12 — **One `Fluid2D` node (user, /cat-plan grill),** not step nodes in a loop.
- 2026-11-12 — **Stable fluids with multigrid pressure (user):** Pyro's recipe, GPU-friendly.
- 2026-11-12 — **Domain is format × scale; the sim ignores proxy and RoI (user):** output is resampled, so proxy never changes the look.
- 2026-11-12 — **CPU path alongside the GPU kernels (user).**
- 2026-11-12 — **Ships as F20 - 2D Fluids with M411 - 2D Fluid Fire And Controls (user).**

- 2026-12-15 — **Re-planned at claim (PM, opus consultant freshness check).** The kernels task split into seven (CPU grid/advection, forces, multigrid, step driver; GPU advection/forces, multigrid, step driver) and the node task into five (shell and knobs, frame stepping, output layers, GPU placement, bake and knob audit). Findings: M190's `LoopFrameCache` keying fits a single node with no Loop block, but LoopEnd's catch-up chain is private, so `Fluid2D` mirrors it (`LoopEnd.cpp:1640-1800`) and pulls inputs at earlier frames through a nested render, since `fetchInputAt` refuses unlisted times. There is no "frame-ordered" API for a non-writer node; the catch-up chain's per-series mutex orders the steps, so that line is dropped. GPU stepping follows ParticleSolverEnd's runtime pattern (`gpuWeightAccepts`, `holdRuntime`, substep chain) and the multigrid follows `recordPoissonHeal`'s cycles that return at entry once converged. Kernel and node registration are globbed, so `Engine/CMakeLists.txt` needs no edit. The GPU-host timing line is dropped from the gate (no GPU-host timing gates).
- 2026-12-15 — **Implementation defaults (PM; the user can override):** GPU state round-trips through the RAM frame store each frame (about 32 MB per 2K frame), with device residency later; the CPU/GPU backend stays out of the series hash, since the two agree within tolerance; `vel` channels are x/y in full-res pixels per frame (VectorBlur reads the first two channels of any layer); MAC grid stored in a frame image widened by one pixel so a restart is exact, which settles the Scope's unconfirmed assumption.
- 2026-12-15 — **CPU forces choices (PM, from P1.T2):** injection takes the larger of the grid value and the source, so a steady emitter holds its level; velocity input Add adds `velocityScale·dt·input`, Set replaces face velocity with `velocityScale·input`; turbulence frequency is 1/`turbulenceScale`. Face-sampled curl noise stays divergence-free within 1e-4 only at feature sizes of about 48 cells or more, so P2.T1's `turbulenceScale` default is 48 (projection removes the rest).
- 2026-12-15 — **Pressure solve is multigrid-preconditioned conjugate gradients (PM, from P1.T3).** Plain V-cycles diverged on a 256² Closed grid with a one-cell wall (coarse levels bridge walls the fine grid keeps apart); CG with one symmetric V-cycle as the preconditioner cannot diverge that way and is still the user's multigrid pressure, GPU-friendly. Regions with no fixed pressure level (the whole fluid when Closed, walled-in pockets) are labelled once per hierarchy and their mean removed from the right-hand side and each preconditioned residual. `maxVCycles` counts CG iterations (one V-cycle each); default 30, since thin-wall cases need 15–25 to reach 1e-4. Tolerance is absolute on the max residual, which equals the max divergence left after projection. For P1.T6 this means two global dot products plus per-region sums per iteration on the GPU. Solids use the forces' rule (`kFluid2DSolidThreshold`, value > 0.5).
- 2026-12-15 — **Node defaults and domain (PM, from P2.T1; check at the Feature's UAT).** Resolution Scale changes the sim's cell count only: the output RoD is always the chosen format's rect, inputs are requested over that whole rect and resampled into the grid. Node defaults that simulate out of the box: Density Channel and Temperature Channel Alpha, Buoyancy 1, Vorticity 0.2, Cooling 0.1 (exponential per frame; dt = 1 frame), Advection MacCormack (semi-Lagrangian loses density visibly at CFL ≈ 2), Turbulence 0, Dissipation 0, Substeps 1; the solver param structs keep their neutral defaults. The format knob keeps the host's script name (`kNatronParamFormatChoice`, label Format). `density`, `temperature` (one channel each, named after the layer) and `vel` (x, y) are built-in layers in `LayerRegistry`.

Shared design: `PLAN/DECISIONS/2026-11-12-geometry-simulation-expansion.md`.
- **Gate (2026-12-15):** remote gate 49612931227 at 19ae0803fc, ctest 1415/1416 with every Fluid2D suite green on lavapipe. The one failure, `USDRenderMoonRayDeepTest`, is unrelated and is filed to the inbox. GUI check `Tests/gui/m410_fluid2d.py` passed 137/137 in 49623460512 at a799f91ffb, run against that build: the plume's top rose 50 screen px from frame 12 to 48 at 28% zoom, and the proxy frame matches the full frame. Gate fixes:
  - The GPU pressure state is cleared before the right-hand side's mean removal. Its kernels stop on a stale or uninitialised stop flag, which left a closed domain unsolvable. This was a real bug, which `SolveMatchesTheCpu` caught.
  - The bake-and-load parity test now runs at a reachable tolerance of 1e-6 with a relative bound of 1e-4, because a loaded frame restarts the warm start.
  - The RotoPaint reference project lists the new `density`, `temperature` and `vel` layers.
- **Paused (user, 2026-12-16):** work on F20 - 2D Fluids is paused. At the pause:
  - PR #673 is a draft against `feature/f20-2d-fluids`.
  - The round-2 review fixes are pushed at 3afb9eb2fd. Gate 10 at that commit compiled and passed the GUI check; its ctest shards were cancelled at the pause.
  - To resume: rerun `--tests`, reply on the round-2 threads, mark the PR ready and push an empty commit, then PR CI and merge.
- 2026-12-26 — **Shelved (user):** F20 - 2D Fluids cancelled before landing; the user may want it later. The merged code stays on the remote branch `feature/f20-2d-fluids` (585452f0c4); PR #828 closed unmerged.
