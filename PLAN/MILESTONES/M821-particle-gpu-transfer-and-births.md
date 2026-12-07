# M821 - Particle GPU Transfer And Births

Make the particle GPU path keep its speed advantage end to end. Today `ParticleLoopEnd::solveFrameElsewhere` (`Engine/Nodes/Particles/ParticleLoopEnd.cpp`) does four costly things:

- It uploads the whole state every frame from the previous frame's cached result (~511) and reads it all back at the end (~685).
- It `submitAndWait`s every substep (~540, ~671), plus once more before each emitter (~575-583) and before each side-input form (~635-643).
- Each emitter copies the whole host source into a builder (~590). The births go through `ParticleGpuState::append`, which calls `syncCounts` (`Engine/Geo/ParticleGpuState.cpp` ~651, ~805). When capacity grows, a chunk makes a host round trip (~708-746).
- Births are always sampled on the CPU.

This milestone first measures where the time goes. It then implements four options, in order of expected value:

- (a) Keep the state resident across frames, and read back asynchronously during a multi-frame walk.
- (b) Overlap CPU births with GPU work, and keep counts on the GPU.
- (c) Birth all of a frame's substeps in one batch.
- (d) Sample births on the GPU from tables uploaded once per source change.

Each option is benched before and after on a cloud GPU VM. Each is kept unless its numbers show no gain.

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b), and ships with it. Epic: E22 - Simulation And Solvers.

## Scope

**In:**
- An always-compiled per-frame solve profile (transfers, waits, births, submits, resident hits), written as JSON lines when `NATRON_PARTICLE_PROFILE` names a file, and readable by tests.
- A bench sweep over particle counts (100k, 1M, 5M when the VM's VRAM holds it), substeps (1, 4, 8), birth rates (0, 5k/s, 1M/s) and emission types (points, surface, volume). It has a two-AppImage interleaved driver and a markdown table tool.
- (a) A resident `ParticleGpuState` carried across frames of an uninterrupted forward solve. Async cache readback overlapped with the next frame inside a multi-frame walk.
- (b) Births-only emitter output (no copy of the live particles), GPU-side append without `syncCounts`, device-side capacity growth, and timeline-chained substeps with births sampled on a worker thread.
- (c) Per-frame birth batches with each substep's own source time, context, random stream and carry.
- (d) GPU birth kernels for Points, Surface, Curves and Volume emission. Their tables are uploaded once per source change, with exact element picks and tolerance parity against the CPU.
- A PM-run before/after bench per option, and a final bench against the Phase 821.1 baseline.

**Out:**
- GPU sampling for ParticleEmitImage. Image births stay on the CPU and still gain from (b) and (c).
- Removing the submit before side-input forms (`gpuReadsSideInputs`: Collide, Attract, Wrangle). It is kept, and filed for F19 if a bench shows it matters.
- GPU timestamp queries. Kernel time is reported as the CPU-observed wait.
- Any change to the CPU solve path except the fixed-point CDF pick that (d) needs for exact parity.
- Backward compatibility: CPU birth positions may change with the fixed-point CDF, and expected values are re-recorded.
- Benches on the dev host.

**Edge cases:**
- **Cancel promptness:** every wait keeps the `stopped` check (timeline waits poll it as `submitAndWait` does). Worker-thread births check `aborted` too. An abort or failure drops the resident state, because a state after an aborted step is undefined (`ParticleGpuState.h` `step()`), and cancels any pending readback.
- **UI responsiveness:** solves stay on render threads and nothing blocks the main thread. Async readback buffers belong to the solve, not to a global lock.
- **Scrubbing back or jumping:** the resident state is reused only when `solve.previous` is the very detail this node produced last, for the same view, hash and frame − 1. Anything else (an earlier frame, a frame read back from a disk spill, a gap) uploads as today.
- **Multi-frame walk** (`GeoSolverEnd.cpp` ~1084-1100): every frame still goes into the sim cache in order. Only the requested last frame needs a synchronous readback. A cancel keeps the frames already delivered.
- **Reset Simulation:** `onSimulationReset()` drops the resident state.
- **Upstream edits:** a context-free hash change drops the state, and so does an `ensure` column set that differs from the resident one. Births bringing new attributes (`eParticleGpuAppendColumns`) take today's read-back-and-upload path.
- **Cache Simulation off:** `retainOnly` keeps the last frame, so reuse still applies.
- **Several solvers on one device:** each node holds at most one resident state per view. Idle states are marked cached in `GpuBufferPool` (`markCached`, `onEvict` drops the state), so allocation pressure evicts them before anything else. A solve takes its state out (`clearEvictable`) and returns it afterwards.
- **VRAM budget:** an `acquire` refused over budget falls back: first to uploading per frame, then to CPU births, then to the CPU solve, as today. No cap on particle counts or table sizes.
- **Device loss or runtime teardown:** the state is dropped on `isLost()` and before the runtime shuts down. It never outlives `holdRuntime`.
- **Emission parity:** every emission type keeps CPU/GPU parity. Points, Surface, Curves and Volume (SDF, inactive tiles, fog, affine transforms) have exact counts, ids and element picks, and positions and attributes within 1e-5 relative. Planar (2D) births flatten z.
- **Animated sources:** for (c) and (d), each substep samples at its own substep time, as `particleEmitInterpolate` does. In (d) the two endpoint tables upload once per frame, and topology changes take the nearer endpoint as on the CPU.
- **Unsupported GPU births:** inherited attributes that are not 32-bit non-array point attributes, no `shaderInt64`, or tables refused by the budget all fall back to CPU births for that emitter.
- **Lavapipe CI:**
  - The new kernels are small and one per emission type, so they compile inside the first submit's 30 s wait.
  - Parameters go in a storage buffer, and no kernel loops over push constants. Lavapipe crashes on Mesa 25.2+ otherwise.
  - Kernels do no variable-index local array fills.

**Assumptions:**
- An emitter's births do not depend on the device particle state, only on the source, the knobs and the host detail attributes (`nextId`, carry). This is why (b) and (c) can sample them ahead. Verify it in M821.P3.T1.
- `GpuRecordContext::submit(waits, signal, stop)` and `GpuRuntime::download(..., TimelineValue&)` / `wait()` (`Engine/Gpu/GpuRecord.h:320`, `GpuRuntime.h:151-153`) are enough to chain substeps and overlap readback. No dispatch-indirect is needed, because kernels already run over `bound` and read the live count from `meta` (`ParticleGpuState.h` `ParticleGpuChunk`).
- NVIDIA and lavapipe both expose `shaderInt64`. `GpuDevice` does not query it today.
- Single-frame playback (one `app.render` per frame) needs the frame's result at once. There, (a) saves the upload and the readback stays synchronous.

## Phase 821.1: Profile and baseline

- [x] M821.P1.T1 — Per-frame particle solve profile
  - files: `Engine/Geo/ParticleGpuProfile.h` (new), `Engine/Geo/ParticleGpuState.{h,cpp}`, `Engine/Nodes/Particles/ParticleLoopEnd.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Add a POD `ParticleSolveProfile` with these fields:
      - frame, view, path (gpu/cpu), live particles, births, substeps
      - upload bytes/ms, readback bytes/ms, syncCounts calls/ms
      - submits, wait ms (time blocked in submitAndWait or timeline waits)
      - CPU birth ms (`gpuEmit`), record ms, total ms, resident hit (bool, always false until Phase 821.2)
    - `ParticleGpuState` accumulates its own transfer counters, read through `profile()`.
    - `ParticleLoopEnd` times with `std::chrono::steady_clock` around the existing calls, and keeps the last profile for tests (`lastSolveProfile()`).
    - When `NATRON_PARTICLE_PROFILE` (read once) names a file, append one JSON line per solved frame under a mutex. The CPU path fills total and births only.
    - Always compiled in, and no I/O when the variable is unset.
  - verify: `ParticleLoopGpu_Test`: `ProfileCountsAFramesTransfers`. A 2-frame GPU graph solve with an emitter and 2 substeps gives upload and readback bytes > 0, submits ≥ 2, births equal to the CPU solve's and path gpu. `ProfileWritesJsonLines` sets the variable through the test hook and parses one line per frame. Existing `ParticleLoopGpu_Test` cases pass.
  - size: M
- [x] M821.P1.T2 — Bench graph sweeps emission types, birth rates and substeps
  - files: `tools/bench/particle_gpu_bench.py`, `tools/bench/particle_gpu_bench.sh`
  - approach:
    - Add `BENCH_EMISSION` (points | surface | volume) and `BENCH_BIRTH_RATE` (particles/s; default keeps today's ramp).
    - Points use a GeoScatter source. Surface uses today's grid. Volume uses a GeoPrimitive sphere converted to an SDF with VDBConvert (read its script names from `Engine/Nodes/Geometry/VDBConvert.cpp`).
    - With rate 0, seed `BENCH_PARTICLES` points of infinite life through the Begin's Initial Particles (GeoScatter) and set the emitter's birthRate to 0. Otherwise set life = `BENCH_PARTICLES` / rate, so the live count settles at `BENCH_PARTICLES`.
    - The `.sh` sets `NATRON_PARTICLE_PROFILE` per run. The `.py` folds the profile lines into mean fields in its RESULT (upload_ms, readback_ms, wait_ms, birth_cpu_ms, submits, resident_hits).
    - Skip the warm-up frames (the ramp) from the means and record how many were skipped.
  - verify: with a PM-built AppImage in natron-dev, `NATRON_GPU=off` and `auto` (lavapipe), `BENCH_PARTICLES=10000 BENCH_FRAMES=6`: each emission type × rates 0 and 5000 prints a RESULT with the breakdown fields, and a GPU run shows non-zero upload_ms.
  - size: M
- [x] M821.P1.T3 — Interleaved two-AppImage sweep driver and table
  - files: `tools/bench/particle_gpu_sweep.sh` (new), `tools/bench/particle_gpu_table.py` (new), `tools/bench/README.md`
  - approach:
    - `particle_gpu_sweep.sh <preset> <out> <before.AppImage> [<after.AppImage>]` runs each config as before then after, interleaved, with `BENCH_REPS` (default 3).
    - Presets:
      - `quick`: one config, for probing.
      - `baseline`: surface at 1M × substeps {1,4,8} × rates {0, 5k, 1M}; the three emission types at 1M, 4 substeps, 1M/s; counts {100k, 1M, 5M} at 4 substeps, 1M/s; a CPU leg only for 100k and 1M at 4 substeps, 1M/s.
      - `option-a`, `option-b`, `option-c`, `option-d`: the configs each option targets.
    - 5M runs only when `nvidia-smi` reports ≥ 12 GB free. Otherwise the run is noted as skipped, never capped.
    - `--list` prints the configs and an estimated time from `BENCH_FRAMES`.
    - `particle_gpu_table.py out/*.jsonl` prints a markdown table: config, before and after frame mean, median and p95, Δ%, and the breakdown columns, with spread across reps.
    - README: a "Particle GPU sweep" section with the vast.sh command.
  - verify: `--list` for `baseline` and for each option preset estimates ≤ 40 min with the default frames and reps. `particle_gpu_table.py` on a hand-made 2-config jsonl fixture under `build/` prints the expected rows.
  - size: M
- [x] M821.P1.T4 — PM: baseline bench on a cloud VM
  - files: none (`.local/vast/runs/<label>/`)
  - approach:
    - The PM builds the Phase 821.1 AppImage (`--appimage` gate) and queues one VM (vm-queue.sh).
    - `vast.sh run --upload tools/bench=tools/bench --upload <p1>.AppImage=before.AppImage -- 'mkdir -p out && bash tools/bench/particle_gpu_sweep.sh quick out before.AppImage'` as a probe, then `baseline` on the same VM (`run --on`).
    - Kept under ~45 min. Never run by an implementer.
  - verify: the `particle_gpu_table.py` baseline table, with host.txt GPU, driver and CPU, is recorded in this file's Decisions. The table shows where frame time goes per config (upload, readback, waits, CPU births).
  - size: S

## Phase 821.2: (a) Resident state across frames

- [x] M821.P2.T1 — GeoSolverEnd: multi-frame solve hook with in-order delivery
  - files: `Engine/Nodes/Loop/GeoSolverEnd.{h,cpp}`, `Tests/Native/GeoSolver_Test.cpp`
  - approach:
    - Add a protected virtual `solveFramesElsewhere(const FrameSolve& first, int lastFrame, const std::function<bool(int frame, const GeoDetailConstPtr&)>& deliver)` that returns the `FrameSolveEnum` of the first undelivered frame.
    - The default calls `solveFrameElsewhere` frame by frame and falls back per frame on Declined, exactly as today.
    - `renderGeometry`'s walk (~1084-1100) moves to it. `deliver` does the cache insert, `retainOnly`, `recordOutput` and `progress.solved`, and returns false on cancel.
    - `FrameSolve` for frame h+1 takes the detail delivered for h.
  - verify: `GeoSolver_Test` passes unchanged. New `ADeliveringSolverFillsTheCacheInOrder` (a test subclass delivers frames 2..6, and `getKeptFrames` lists them all). `ACancelMidWalkKeepsTheDeliveredFrames`.
  - size: L
- [x] M821.P2.T2 — ParticleGpuState can continue from what it read back
  - files: `Engine/Geo/ParticleGpuState.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Add `bool rebase(const GeoDetail& output, std::string* error)`. After a final `readback()` and the host end-step (`geoSdfCollideEndStep`, which drops `__collideshift`), it makes `output` the new `source()`.
    - It rewrites the origin column to identity on the device with a fill/iota dispatch (no upload), and zeroes or drops columns the end-step removed.
    - The state must then equal `upload(output, ensure)`.
    - Add `deviceBytes()` and `markIdle(std::function<void()> onEvict)` / `takeFromIdle()` wrapping `GpuBufferPool::markCached`/`clearEvictable` for every buffer of the state.
  - verify: `ParticleLoopGpu_Test`: `RebasedStateMatchesAFreshUpload` (step with emitter births, collide and deaths; readback; rebase; step again) gives a readback bit-identical to upload-then-step of the same output. `AnIdleStateIsEvictedUnderPressure` uses the pool test hooks.
  - size: L
- [x] M821.P2.T3 — ParticleLoopEnd reuses the resident state on a forward solve
  - files: `Engine/Nodes/Particles/ParticleLoopEnd.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Keep `_resident` per view: the state, the result detail pointer it produced, the hash, the frame and the runtime generation.
    - At ~511, take the state when `solve.previous.get()` equals the stored result, the hash and view match, the frame is stored + 1, the `ensure` columns match and the runtime is not lost. Otherwise drop it and upload.
    - After the final readback, rebase (P2.T2), store the state and mark it idle.
    - Drop it on any Stopped or refuse, on `onSimulationReset()`, on hash change and in the destructor.
    - Set the profile's resident hit.
  - verify: `ParticleLoopGpu_Test` graph cases:
    - `AForwardSolveUploadsOnce`: frames 2..10 show resident hit and upload bytes equal to births only.
    - `ResidentFramesMatchTheCpu`: 10 frames with emitter, force and collide.
    - `ScrubbingBackUploadsAgain`.
    - `ResetSimulationDropsTheResidentState`.
    - `AnUpstreamEditDropsTheResidentState`.
    - `AnAbortDropsTheResidentState`.
    - `TwoSolversShareTheDevice`: both solve correctly, interleaved.
    - Existing `AnAbortDropsTheFrame` passes.
  - size: L
- [x] ~~M821.P2.T4 — Async readback overlapped with the next frame in a walk~~ (dropped, see Decisions)
  - files: `Engine/Nodes/Particles/ParticleLoopEnd.{h,cpp}`, `Engine/Geo/ParticleGpuState.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Override `solveFramesElsewhere`. At the end of frame h, record a device copy of the live columns and counts into a snapshot buffer and start `download(..., done)`.
    - Submit frame h+1's first substep, then `wait(done)`, build h's detail (end-step, rebase source) and `deliver` it.
    - The requested last frame reads back synchronously.
    - A snapshot refused by the budget falls back to a synchronous readback.
    - Abort cancels the pending download and drops the state.
  - verify: `ParticleLoopGpu_Test`: `AWalkMatchesFrameByFrameSolves` (a walk of 1..12 equals 12 single-frame renders, bit-identical). `AWalkOverlapsReadback` (the profile shows readback waits issued after the next frame's submit for every frame but the last). `ACancelledWalkKeepsDeliveredFrames`.
  - size: L
- [x] M821.P2.T6 — Split the readback profile and build the output straight from the device columns
  - files: `Engine/Geo/ParticleGpuProfile.h`, `Engine/Geo/ParticleGpuState.{h,cpp}`, `Engine/Nodes/Particles/ParticleLoopEnd.cpp`, `tools/bench/particle_gpu_bench.py`, `tools/bench/particle_gpu_table.py`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach: Add `readback_sync_ms`, `readback_dma_ms` and `readback_build_ms` to the profile, the JSON lines, the bench RESULT and the table. Rebuild `readback()`'s host side to build the output directly from the dense downloaded columns: copy only the surviving source rows (via the origin column) and scatter de-interleaved per attribute, skipping the full `GeoDetail(source)` copy, `deletePoints` and `defragment`. Output must stay bit-identical.
  - verify: `ParticleLoopGpu_Test`: `RebasedStateMatchesAFreshUpload`, `ResidentFramesMatchTheCpu`, `SourceAndGravityMatchTheCpuIn3D`/`In2D` pass; new `ReadbackProfileSplitsItsTime` (the three parts are > 0 and sum to within 10% of readback ms).
  - size: L
- [x] M821.P2.T5 — PM: option (a) bench, Phase 821.1 build against Phase 821.2 build
  - files: none
  - approach: one VM, `particle_gpu_sweep.sh option-a out before.AppImage after.AppImage`, ≤ 45 min. Drop rule below.
  - verify: table recorded in Decisions with the Δ% per config.
  - size: S

## Phase 821.3: (b) Overlapped births and on-GPU counts

- [x] M821.P3.T1 — Emitters give births only, not a copy of the live particles
  - files: `Engine/Nodes/Particles/ParticleGpuForm.h`, `Engine/Nodes/Particles/ParticleEmit.cpp`, `Engine/Nodes/Particles/ParticleEmitImage.cpp`, `Engine/Geo/ParticleGpuState.{h,cpp}`, `Engine/Nodes/Particles/ParticleLoopEnd.cpp`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - `ParticleGpuEmitter::gpuEmit` gets a births builder seeded by `ParticleGpuState::birthSchema()`: zero points, the state's point attributes and groups, and the detail attributes (next id, carry).
    - `ParticleGpuState::appendBirths(GeoDetail births)` appends the births' host-side rows to `source()` and their resident columns to the device. It still uses `syncCounts` here.
    - The host keeps `kGeoParticleDetailNextId` in the schema, which removes the nextId readback (~595-604).
    - Confirm the Assumption that births never read device state.
  - verify: `SourceAndGravityMatchTheCpuIn3D`/`In2D`, ParticleEmitImage graph parity and `AFailingEmitterKeepsTheSolveOnTheCpuUntilItsInputsChange` pass. New `BirthsDoNotReadTheParticlesBack` (profile readback bytes = final readback only, over 4 substeps with deaths).
  - size: L
- [x] M821.P3.T2 — GPU-side append and device-side growth, no syncCounts
  - files: `Engine/Gpu/Kernels/particleappend.{slang,cmake}` (new), `Engine/Geo/ParticleGpuState.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Births go into a staging buffer. One `particleappend` dispatch per append reads `meta[0]`, writes rows in order at that offset and bumps `meta[0]`. The host keeps `bound += births` as the upper bound.
    - Growth when `bound + births > capacity`: acquire a larger chunk and `copyBuffer` each column on the device (replacing the host round trip at ~708-746).
    - Counts sync only inside `readback()`.
    - Parameters go in a buffer, with no push-constant loops.
  - verify: `ParticleLoopGpu_Test`: `AppendKeepsOrderWithoutSyncingCounts` (the profile reports 0 syncCounts calls between substeps). `GrowthCopiesOnTheDevice` (appends past capacity across chunks match the CPU, readback bytes final only). `ChunksKeepTheOrderOfRemoveDead` and `DeathsKeepOrderAndIds` pass on lavapipe.
  - size: L
- [x] M821.P3.T3 — Timeline-chained substeps with births sampled ahead
  - files: `Engine/Nodes/Particles/ParticleLoopEnd.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Replace per-substep `submitAndWait` and the pre-emitter submit with `submit(waits, signal, stopped)` on a timeline.
    - Sample the emitters' births for substep k+1 on a worker thread (the global thread pool, `aborted` wired) while substep k runs, then append in recording order.
    - Wait only before the final readback, side-input forms, the `eParticleGpuAppendColumns` fallback and P2.T4's snapshot.
    - Births whose context depends on the substep are computed under that substep's `ActionContextScope`.
  - verify: `ParticleLoopGpu_Test`: `TheEmitterPathWaitsOncePerFrame` (4 substeps, emitter, force and drag give 1 wait in the profile). `OverlappedBirthsMatchTheCpu`. `AnAbortDuringOverlappedBirthsStopsPromptly` (abort set from another thread, solve returns Stopped within 200 ms on lavapipe). `AnAbortDoesNotWaitForAWrangleCompile` passes.
  - size: L
- [x] M821.P3.T4 — PM: option (b) bench, Phase 821.2 build against Phase 821.3 build
  - files: none
  - approach: `option-b` preset, one VM, one sitting, ≤ 45 min.
  - verify: table in Decisions.
  - size: S

## Phase 821.4: (c) Batched births per frame

- [x] M821.P4.T1 — Birth a frame's substeps in one batch
  - files: `Engine/Nodes/Particles/ParticleLoopEnd.{h,cpp}`, `Engine/Nodes/Particles/ParticleGpuForm.h`, `Engine/Nodes/Particles/ParticleEmit.cpp`, `Engine/Nodes/Particles/ParticleEmitImage.cpp`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - When `planBody` gives the same emitters in the same order for every substep, compute the counts, carries and id ranges sequentially first (cheap). Then sample every substep's rows in parallel, each at its own `substepTime`, context and `GeoParticleRandom` substep.
    - Upload once per frame into staging. Each substep's `particleappend` takes its slice.
    - A plan that changes mid-frame takes the per-substep path from P3.T3.
  - verify: `ParticleLoopGpu_Test`: `BatchedBirthsMatchPerSubstepBirths` (bit-identical, 8 substeps). `AnAnimatedSourceBatchesAtEachSubstepTime` (moving source, parity with the CPU). `APlanChangingMidFrameBirthsPerSubstep`. The profile shows 1 birth upload per frame.
  - size: L
- [x] M821.P4.T2 — PM: option (c) bench, Phase 821.3 build against Phase 821.4 build
  - files: none
  - approach: `option-c` preset (substeps 4 and 8, rates 5k and 1M), one VM, ≤ 45 min.
  - verify: table in Decisions.
  - size: S

## Phase 821.5: (d) GPU birth sampling

- [x] M821.P5.T1 — Query and enable shaderInt64
  - files: `Engine/Gpu/GpuDevice.{h,cpp}`, `Tests/Gpu/GpuDevice_Test.cpp`
  - approach: Read `VkPhysicalDeviceFeatures::shaderInt64` at selection, enable it when present, and expose `supportsInt64()`. Missing support is not an error.
  - verify: `GpuDevice_Test`: `ReportsInt64` (true on lavapipe CI), and a tiny uint64 kernel compiles and runs when supported.
  - size: M
- [x] M821.P5.T2 — Fixed-point CDF shared by CPU and GPU picks
  - files: `Engine/Geo/GeoParticleCdf.h` (new), `Engine/Nodes/Particles/ParticleEmit.cpp`, `Engine/Geo/GeoParticleVolume.{h,cpp}`, `Tests/Native/ParticleEmit_Test.cpp`, `Tests/Native/GeoParticleVolume_Test.cpp`
  - approach:
    - Build cumulative weights as uint64 fixed point. Pick with the high bits of `GeoParticleRandom`'s 64-bit hash, so a GPU search reproduces the element exactly with no float64.
    - Use it for the point (density), surface (area × density), curve (length × density), volume-grid split (~561-583) and per-grid box CDFs.
    - Changes CPU results (no backward compat), so re-record the expected values.
  - verify: `ParticleEmit_Test` and `GeoParticleVolume_Test` distribution tests pass within their tolerances. New `FixedPointCdfMatchesWeights` (counts follow the weights within 1% at 1M picks, zero-weight elements never picked).
  - size: M
- [x] M821.P5.T3 — Birth tables uploaded once per source change
  - files: `Engine/Nodes/Particles/ParticleGpuBirthTables.{h,cpp}` (new), `Engine/Nodes/Particles/ParticleEmit.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Per emitter, cache device tables keyed by the source content hash and the table-shaping params (emission, group, density attribute, volume mode, grid, density scale, inherited attributes).
    - A table holds the fixed-point CDF, the element data (points, triangles, curve segments, or volume boxes with the index-to-world transform) and the inherited 32-bit columns, including v for inheritVelocity.
    - An animated source keeps both endpoint tables for the frame.
    - Tables are marked cached in the pool. An `acquire` refusal reports "CPU births".
  - verify: `ParticleLoopGpu_Test`: `BirthTablesUploadOncePerSourceChange` (still source: 1 upload over 10 frames, an edit gives 1 more). `AnAnimatedSourceUploadsItsEndpointsPerFrame`.
  - size: L
- [x] M821.P5.T4 — Birth kernels for points, surface, curves and volume
  - files: `Engine/Gpu/Kernels/particlebirth.{slang,cmake}` (new), `Engine/Nodes/Particles/ParticleGpuBirthTables.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - One small entry point per emission type. Each takes the slice's first index, the count, the first id, the seed, frame, substep and emitter, and endpoint t.
    - Each reproduces `GeoParticleRandom` with uint64 and does the binary search on the fixed-point CDF.
    - In float, each computes the barycentric, segment or box jitter, life with variance, velocity with variance and inheritance, pscale or pixel pscale, and the planar z = 0.
    - Writes go straight into the resident columns at the append offset.
    - Params come from a buffer, with no push-constant loops and no variable-index local array fills.
  - verify: `ParticleLoopGpu_Test`, each with exact counts, ids and element picks, and P, v, life, pscale and Cd within 1e-5 relative, on lavapipe with the first submit inside 30 s:
    - `GpuBirthsMatchTheCpuPoints`
    - `GpuBirthsMatchTheCpuSurface`
    - `GpuBirthsMatchTheCpuCurves`
    - `GpuBirthsMatchTheCpuVolumeSdf` (incl. inactive tiles)
    - `GpuBirthsMatchTheCpuVolumeFog`
    - `GpuBirthsMatchTheCpuAffineVolume`
    - `GpuBirthsMatchTheCpuIn2D`
  - size: L
- [x] M821.P5.T5 — Solve with GPU births, falling back per emitter
  - files: `Engine/Nodes/Particles/ParticleGpuForm.h`, `Engine/Nodes/Particles/ParticleEmit.cpp`, `Engine/Nodes/Particles/ParticleLoopEnd.cpp`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Add `ParticleGpuEmitter::recordGpuBirths(state, context, args, counts) → Done/Unsupported`. The host computes counts, carry and next id, and records the birth dispatch in place of the CPU rows. Unsupported takes the P4.T1/P3.T3 CPU path.
    - Unsupported cases: ParticleEmitImage, no int64, unsupported inherited attributes, tables refused, impulse-only sources with no table.
    - The emitter's info and warning messages match the CPU's.
  - verify: graph parity with GPU births forced for each emission type over 10 frames × 4 substeps. `AnUnsupportedInheritedAttributeBirthsOnTheCpu`. `NoInt64BirthsOnTheCpu` (test hook). `SourceAndGravityMatchTheCpuIn3D`/`In2D` pass.
  - size: L
- [x] M821.P5.T6 — PM: option (d) bench, Phase 821.4 build against Phase 821.5 build
  - files: none
  - approach: `option-d` preset (all three emission types, rates 5k and 1M, 1M and 5M particles), one VM, ≤ 45 min.
  - verify: table in Decisions.
  - size: S

## Phase 821.6: Final bench and docs

- [x] M821.P6.T1 — Document the profile, residency and GPU births
  - files: `Engine/Nodes/Particles/docs/ParticleLoopEnd.md`, `Engine/Nodes/Particles/docs/ParticleEmit.md`, `tools/bench/README.md`
  - approach:
    - Describe what runs on the GPU, when births fall back to the CPU, and that Reset Simulation and upstream edits release device memory.
    - Document `NATRON_PARTICLE_PROFILE` and the sweep presets in the README.
    - Use knob labels equal to readable script names.
  - verify: the docs render in the node help; `rg` finds no stale mention of per-frame uploads.
  - size: M
- [x] M821.P6.T2 — PM: final bench against the baseline
  - files: none
  - approach: one VM, `particle_gpu_sweep.sh baseline out before.AppImage after.AppImage`, with the Phase 821.1 AppImage as before and the final AppImage as after, ≤ 45 min.
  - verify: the final table is recorded in Decisions.
  - size: S

How a phase is dropped: an option counts as a gain when its target configs' mean frame time improves by ≥ 5% beyond the spread across reps, or when it removes a transfer or wait the profile shows mattered. If the bench shows no gain on any target config, the PM records a decision with the table ("dropped (x): <numbers>"), reverts that phase's commits on the milestone branch, and benches the next phase against the last kept build. All four options are pursued by default (user, 2026-12-06).

**Verification gate:** Full ctest passes, including `ParticleLoopGpu_Test`, `ParticleLoop_Test`, `ParticleLoop2D_Test`, `ParticleEmit_Test`, `ParticleEmitImage_Test`, `GeoParticleVolume_Test`, `GeoSolver_Test` and `Tests/Gpu/GpuDevice_Test` on lavapipe. The GUI scripts `Tests/gui/m405_particles.py`, `m405_user_path.py`, `m406_particle_forces.py`, `m407_particle_collide.py`, `m412_image_particles.py` and `m820_particle_loop_defaults.py` pass. The final cloud-VM bench table (M821.P6.T2) against the Phase 821.1 baseline is recorded in Decisions, along with each kept or dropped option's own table.

## Decisions

- 2026-12-06 — Measure the real benefit of each option (a)–(d) and pursue any and all of them: the default is to implement unless a measurement shows no gain (user).
- 2026-12-06 — M821 ships in F19 - Particles (user).
- 2026-12-07 — Elaborated at claim (opus consultant). The baseline bench is Phase 821.1, the options are ordered (a), (b), (c), (d), and each option phase is benched against the previous kept build on one VM in one sitting.
- 2026-12-07 — Elaborated at claim (opus consultant): the async readback overlaps only inside a multi-frame walk, through a new `GeoSolverEnd::solveFramesElsewhere` with in-order delivery. Single-frame playback needs its result at once, so there (a) saves the upload only.
- 2026-12-07 — Elaborated at claim (opus consultant): idle resident states and birth tables are marked cached in `GpuBufferPool`, so memory pressure evicts them first. Nothing caps user data.
- 2026-12-07 — Elaborated at claim (opus consultant): (d) uses a uint64 fixed-point CDF on both CPU and GPU, needing shaderInt64 but not float64, for exact element picks. The CPU birth results change (no backward compat).
- 2026-12-07 — Volume bench source uses VDBFromPolygons (VDBConvert does not convert polygons to SDF); sweep defaults to 48 frames; baseline preset runs with one AppImage (~24 min), a before/after baseline is ~48 min (implementer, PM accepted).
- 2026-12-07 — M821.P2.T4 (async readback overlapped with the next frame) runs after M821.P3.T3: frame h+1's contexts, knob reads and emitter births are built from h's output, so the overlap needs births sampled ahead (PM, on the implementer's finding).
- 2026-12-07 — P2 deviations (implementer): `rebase(output, ensure, aborted, error)` refuses unless read back since the last step; frame 2 always uploads (frame 1 is the start frame), resident hits from frame 3; `isGeoSolverEnd` also accepts subclasses.
- 2026-12-07 — **Baseline (Phase 821.1 build fee06ce857; cloud VM: RTX 3060 12 GB, driver 580.95.05, Xeon E5-2699 v4 ×21, 49 GB; 48 frames × 3 reps; run cloud-gpu-20261207T062226Z).** The GPU path is slower than the CPU today; whole-state transfers dominate:

  | config | GPU frame ms | CPU frame ms | upload ms | readback ms | sync ms | wait ms | CPU births ms | solve ms |
  |---|---|---|---|---|---|---|---|---|
  | surface 1M, s1, 0/s | 449 | — | 196 | 158 | 8 | 14 | 1 | 376 |
  | surface 1M, s1, 1M/s | 719 | — | 215 | 217 | 20 | 20 | 24 | 610 |
  | surface 1M, s4, 0/s | 443 | — | 181 | 145 | 8 | 39 | 1 | 373 |
  | surface 1M, s4, 1M/s | 778 | 300 | 212 | 221 | 50 | 66 | 35 | 703 |
  | surface 1M, s8, 0/s | 490 | — | 187 | 150 | 8 | 66 | 1 | 414 |
  | surface 1M, s8, 1M/s | 866 | — | 214 | 213 | 88 | 109 | 40 | 790 |
  | points 1M, s4, 1M/s | 798 | — | 216 | 220 | 50 | 66 | 48 | 723 |
  | volume 1M, s4, 1M/s | 770 | — | 208 | 216 | 50 | 63 | 39 | 693 |
  | surface 100k, s4, 1M/s | 121 | 68 | 22 | 27 | 12 | 11 | 25 | 103 |

  The 5k/s configs never reached the GPU (life 200 s keeps the live count at ~7.4k, below the GPU threshold), and 5M was skipped (12 GB card). Option (a) targets the ~350–430 ms of upload+readback; (b) the sync and wait columns, which grow with substeps.
- 2026-12-07 — P3 (implementer): births never read device state (emitters read only the schema, carry and `__nextid` detail attributes, inputs and knobs; seeds come from the birth index); births are sampled on the solve thread while the previous substep runs on the device (not a worker thread); ParticleCollide still waits each substep (`gpuReadsSideInputs`).
- 2026-12-07 — **P2.T4 dropped as written (opus consultant, PM):** the async download hides only the DMA (~10–20 ms at 1M, est.); host detail building likely dominates `readback_ms` and stays serial on the render thread. A token-identity overlap is sound (the hidden variable is a one-use feedback lookup key; the GPU path never cooks GeoSolverBegin) but is XL for ≤ ~100 ms in walks only and nothing in single-frame playback. Replaced by M821.P2.T6 (split readback profile + direct host build, which helps every frame). Reopen P2.T4 with the token design if the split shows DMA > ~50 ms.
- 2026-12-07 — P4 (implementer): ParticleEmitImage is not batched (its fetch and count depend on each other) but its births join the frame's single upload; batched frames post emitter messages after the whole frame is sampled.
- 2026-12-07 — P5.T2 (implementer, PM accepted): the fixed-point pick keeps the existing stratified uniform `floor((i·2^64 + hash)/count)` instead of raw high hash bits, and a nested `rest` value keeps within-grid stratification; a GPU reproduces both with 64-by-32 divisions.
- 2026-12-07 — P5.T3–T5 (implementer): GPU births fall back to the CPU for weighted surface/curves (the CPU rejection step compares doubles), births that would add a new column, inherited attributes other than f32/f64 scalars and vectors, non-linear VDB transforms and devices without int64; GPU births match the CPU within 1e-4 (float placement), so the bit-exact batch tests force CPU births. Needs a CMake reconfigure (new .cpp under the Nodes glob).
- 2026-12-07 — **Option (a) kept: −42% to −53% frame time** (Phase 821.1 build fee06ce857 vs Phase 821.2 build d81d5e7e4d, same VM in one sitting: RTX 5060 Ti 16 GB, driver 580.95.05, EPYC 7K62 ×11, 49 GB; run cloud-gpu-20261207T080337Z; 48 frames × 3 reps). Not comparable with the baseline VM.

  | config | before ms | after ms | Δ | upload ms before → after | readback ms before → after |
  |---|---|---|---|---|---|
  | surface 1M, s1, 0/s | 271.5 | 156.0 | −42.5% | 122 → 5 | 78 → 83 |
  | surface 1M, s4, 0/s | 275.3 | 159.5 | −42.0% | 123 → 5 | 74 → 81 |
  | surface 1M, s1, 1M/s | 419.0 | 207.8 | −50.4% | 113 → 2 | 127 → 121 |
  | surface 1M, s4, 1M/s | 437.9 | 207.9 | −52.5% | 121 → 7 | 127 → 116 |
  | surface 5M, s4, 0/s | — | — | solve 1259 → 627 ms | 659 → 32 | 536 → 536 |

  Readback is now the dominant cost (P2.T6 targets its host build).
- 2026-12-07 — Frame 2 of a solve births on the CPU by design: the start frame's particles lack `life` and `pscale`, which the first births add (`eParticleGpuAppendColumns` path); tests pin frame 2 to 0 GPU births and check batching/GPU births from frame 3 (opus fixer).
- 2026-12-07 — **Disabled-node pass-through fixed here (PM):** a disabled node passed through any input labelled "Source" (`Node::getPreferredInput`), so a disabled ParticleEmit output its emitter geometry instead of the particles; F19 - Particles must not ship with it. Native nodes now declare their pass-through input; audited across native nodes.
- 2026-12-07 — Options (b), (c) and (d) landed in one gated build, so they are benched together: Phase 821.2 build vs final (option-d preset) on the same VM as the final baseline comparison (Phase 821.1 build vs final); the profile's per-cause columns attribute the gain (PM).
- 2026-12-07 — **Final bench: all options kept** (Phase 821.1 build fee06ce857 and Phase 821.2 build d81d5e7e4d vs final build 400b4c8212, one sitting; cloud VM RTX 3060 12 GB, Xeon E5-2673 v4 ×19; run cloud-gpu-20261207T125416Z; 48 frames × 3 reps). The GPU path went from 2.4× slower than the CPU to 1.5× faster at 1M particles, 4 substeps, 1M births/s.

  | config | Phase 821.1 ms | final ms | Δ |
  |---|---|---|---|
  | surface 1M, s1, 0/s | 395.7 | 160.4 | −59.5% |
  | surface 1M, s4, 0/s | 416.3 | 204.1 | −51.0% |
  | surface 1M, s8, 0/s | 423.8 | 198.0 | −53.3% |
  | surface 1M, s1, 1M/s | 592.2 | 190.2 | −67.9% |
  | surface 1M, s4, 1M/s | 701.1 | 194.0 | −72.3% |
  | surface 1M, s8, 1M/s | 831.7 | 165.2 | −80.1% |
  | points 1M, s4, 1M/s | 715.8 | 189.2 | −73.6% |
  | volume 1M, s4, 1M/s | 712.4 | 201.1 | −71.8% |
  | surface 100k, s4, 1M/s | 91.1 | 48.5 | −46.7% |
  | CPU path 1M, s4, 1M/s (reference) | 294.6 | 292.8 | −0.6% |

  Attribution (surface 1M, s4, 1M/s; Phase 821.2 build → final): upload 166 → 0.2 ms (a); count syncs 5 → 1 and waits 90 → 22 ms (b, c); CPU births 33 → 1.5 ms (c, d); readback 190 → 53 ms (P2.T6), of which sync 4.7, DMA 10.1, build 38.0 ms — DMA well under 50 ms, so P2.T4 stays dropped. On this VM the Phase 821.2 build did not reuse its resident state (upload 166 ms/frame, unlike the earlier VM's 6.7 ms), consistent with the stale-eviction-callback defect found in review round 1 and fixed in 9dfc78f7da; the final build reuses it. The 5k/s configs stay on the CPU path in both builds (live count ~7.4k).
- 2026-12-07 — Review round 1 (Claude, Codex out of quota): 14 findings, all fixed in 9dfc78f7da (gate run 47828859933 green).
