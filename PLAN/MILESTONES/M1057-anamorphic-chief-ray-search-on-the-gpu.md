# M1057 - Faster Anamorphic Lens Tables

Shorten the wait in ZDefocus after each change of focus, f-stop, focal length or film back with an anamorphic lens. Profiling for this plan showed that the chief-ray search is slow because of its algorithm, not because it runs on the CPU. Nearly all of its time goes to field positions outside the lens's image circle, which end up failing after up to 248,000 rays each. A CPU path-following search finds the same rays about 30 times faster. Once it is in, the search is under 2% of a bake and moving it to the GPU gains nothing a user would notice. This plan therefore fixes the search on the CPU, removes repeated work after it, measures on a real GPU, and then moves the largest CPU stage left, aiming rays at the stop, to the GPU. The last phase waits for the user's answer to the first question under "For the user".

## Measurements (2026-12-25)

Two threads of a shared N100, release flags, F13 - ZDefocus Rework at b710144983, colour off, 5 m focus, CPU-seconds. Load from other work moves a figure by up to about 20% between runs. "Circle" is a field radius equal to the lens's image circle; "36 mm" is ZDefocus's default film back at 16:9 (20.65 mm radius), which reaches past the circle of most Super 35 lenses.

| Bake, unchanged code | Total | Chief search | Grid | Fit, outline | Mesh aiming, incl. rims | Agreement, extend, reach |
| --- | --- | --- | --- | --- | --- | --- |
| 2x fixture, Draft | 30.7 | 0.6 | 9.7 | 2.6 | 2.1 | 15.7 |
| 2x fixture, High | 43.5 | 0.5 | 7.8 | 2.0 | 3.4 | 29.8 |
| Nanomorph-style 35mm, circle, Draft | 110.4 | 59.3 | 26.1 | 10.8 | 8.2 | 5.9 |
| Nanomorph-style 35mm, circle, High | 109.5 | 50.7 | 21.8 | 9.0 | 15.4 | 12.6 |
| Nanomorph-style 35mm, 36 mm, High | 310.8 | 270.5 | 12.3 | about 5 | about 10 | about 14 |
| Orion 50mm, circle, Draft | 44.8 | 0.5 | 20.6 | 8.7 | 6.5 | 8.5 |
| Orion 50mm, circle, High | 61.8 | 0.5 | 20.2 | 8.5 | 14.4 | 18.1 |
| Orion 50mm, 36 mm, High | 62.1 | 16.5 | 18.1 | about 5 | about 10 | about 13 |

- Search only, all 38 bundled anamorphic lenses, circle, off-axis points: 160.6 in total, of which 135.0 went to 921 failing points out of 48,640. 28 of the 38 lenses spend about 1 or less. That is about 9% of the 1816 M478 measured for the whole set.
- Prototype path-following search, same set: 5.1 (31 times faster). It agrees with the old search on 47,605 found points and all 921 failures, to 1.1e-6 mm at the image and 2.2e-5 mm at the front vertex plane. It gives up on 114 points the old one found, all outside the image circle (1.008 to 1.414 of its radius); neither fails any point inside it.
- Prototypes of the stages after the mesh: `extendMesh` 17.4 to 1.3 on the fixture at High, and `extendMesh` plus `meshEnergyReach` a further threefold by not repeating green's work for red and blue. Meshes and reach are bit-identical.
- All prototypes together at High: Nanomorph-style 35mm at 36 mm 310.8 to 26.4, and in its circle 109.5 to 46.9; Orion 50mm at 36 mm 62.1 to 32.1, and in its circle 61.8 to 44.2; the fixture 43.5 to 15.8 (this one and Orion at 36 mm without the on-axis part).

What those imply for a GPU bake. These are inferred by subtracting the grid from CPU runs; no GPU bake was timed:

| CPU work left in a GPU bake, High | Today | Search moved, nothing else | Search and all aiming moved, nothing else | Phase 1 of this plan | Phases 1 and 3 |
| --- | --- | --- | --- | --- | --- |
| Nanomorph-style 35mm, 36 mm | about 298 | about 28 (10x) | about 15 (20x) | about 17 (18x) | about 6 (47x) |
| Orion 50mm, 36 mm | about 44 | about 28 (1.6x) | about 14 (3.1x) | about 18 (2.4x) | about 7 (6x) |
| Orion 50mm, circle | about 41.6 | about 41 (1.01x) | about 19 (2.2x) | about 24 (1.7x) | about 5 (8x) |

The GPU's own time is left out of every column, so these are upper limits.

## Scope

**In:**
- A path-following chief-ray search on the CPU for every field position of an anamorphic lens, on and off its axes, replacing the nested one.
- Removing repeated work in `extendMesh`, `meshEnergyReach` and the red and blue copies of a colour-off table.
- A focus-drag bench with anamorphic lenses, run before and after on a rented NVIDIA machine.
- Moving `aimAtStop` for the rim outline and the mesh's first pass to the GPU (Phase 3, on the user's word).
- Running the `LensTableGpu` tests on real AMD hardware, carried over from M478 - Cinema And Vintage Lens Prescriptions.

**Out:**
- Keeping tables on disk: the user chose against it.
- The search as a GPU kernel, ruled out by the user on 2026-12-26.
- Fewer field positions, u rows or mesh vertices: that changes the picture.
- Neighbour sweeps and rim-crossing aims on the GPU: 3 to 6% of a bake, and the sweeps read results from the same sweep.
- Showing a Draft table while High bakes: a separate behaviour change, not needed if the target is met.

**Edge cases:**
- Film back larger than the image circle, including every node off the axes failing.
- Decentring pupil terms, which make on-axis positions asymmetric; round lenses with a field grid.
- `fieldCoverage` above 1 with overscan; colour on; a front filter's footprints; phase slopes; lobes, which bake three tables.
- Object points close to the lens (u = -4) and far from it (u = 0.97), where rays start over 100 m away.
- An abort during any stage; device loss or no `shaderFloat64`, which use the CPU.

**Assumptions:**
- (Disproved 2026-12-26) that kernels only read field nodes within one cell of the covered disc. See Decisions.
- Aim counts on a GPU bake equal the CPU's, since both take the same grid.

## Phase 1057.1: Stop wasting work on the CPU

All four tasks edit `LensTable.cpp`: run them one after another, in one build.

- [x] M1057.P1.T1 — Replace the anamorphic chief-ray search with a path-following one
  - files: `Engine/Nodes/Filter/LensTable.cpp` (the `_sampler` lambda in `LensTable::buildTable`), `Tests/Native/LensTable_Test.cpp`
  - approach: Solve for object point and pupil-plane crossing together (four unknowns: X, Y, P, Q) so that the ray meets the stop centre and lands at `t * hTarget`. Start on the axis at t = 0 and carry t to 1. Predict each step from the last Jacobian; correct with Newton using forward differences of 1e-6 of the object-to-pupil distance (backward if the forward ray misses). Require the residual to halve each iteration, the 4x4 determinant to keep its sign, and at most 12 iterations. Halve the step on failure, double it on success, and give up below 1/1024. Accept at 1e-7 mm on the stop and `kImageHeightToleranceMm` at the image: the present 1e-9 mm is below the rounding error of rays from far object points and lost points in the prototype. Use it when `!symmetric || aniso`; set Y, image y and front y to exactly 0 for a symmetric position. Delete `chief2At`, `chief2` and the nested Newton. Keep the secant search for round lenses. A working prototype is `.local/tmp/m1057/LensTableS.cpp` in the main checkout.
  - verify: New `LensTable` tests on the 2x fixture and on Nanomorph-style 35mm, stopping the build after the search with a tracer that returns false and with meshes off: every point inside the image circle is found; an independent trace of each found ray lands within 2e-6 mm; no task takes more than 2,000 rays (counted through a test hook); field radius scaled by 1 + 1e-12 changes no found flag inside the circle. Existing `LensTable*` tests and `OpticsPatentLensBake` pass.
  - size: L → opus
- [x] M1057.P1.T2 — Hand on-axis rays of an anamorphic lens to the GPU as solved
  - files: `Engine/Nodes/Filter/LensTable.cpp`, `Engine/Nodes/Filter/LensTable.h` (`LensGridJob::Task`), `Engine/Gpu/GpuLensTable.cpp`, `Engine/Gpu/Kernels/lenstable.slang`, `Tests/Native/LensTableGpu_Test.cpp`
  - approach: Add a `given` flag to the task and its words. The solver pool solves every task of an anamorphic lens and marks it given; `lenstable_chief` copies a given ray whether or not it is symmetric. Otherwise the kernel's secant still spends 8,192 rays on each on-axis failure and the CPU repeats it. A point the pool failed is not searched again. `TheChiefRaySearchReachesTheImageCirclesEdgeAlongX` now checks given rays on the anamorphic lens; point its kernel-search half at a round lens.
  - verify: `LensTableGpu` tests pass on lavapipe with no point missed or retried for the anamorphic fixture; the kernel passes `spirv-val`.
  - size: M → sonnet
- [x] M1057.P1.T3 — Remove repeated and unread work after the mesh
  - files: `Engine/Nodes/Filter/LensTable.cpp` (`extendMesh`, `meshEnergyReach`, `buildTable`), `Tests/Native/LensTable_Test.cpp`
  - approach: (a) In `extendMesh`, record once per vertex whether any neighbour's outline holds it, instead of testing 25 vertices against 27 outlines for each. (b) In `meshEnergyReach`, test a landing's distance before the outline, skip a lens character whose farthest cell cannot raise the reach, and use `inner()` before `edge()` when counting light. (c) With colour off, extend and measure green only, then copy the results to red and blue. (d) Dropped: skipping field-grid nodes past the covered radius; three readers use them (see Decisions).
  - verify: (a) to (c): a test compares meshes, reach and kernels bit for bit with colour on and off, against values from the straightforward loops kept in the test. Fixture bake time before and after goes in the pull request.
  - size: M → sonnet
- [x] M1057.P1.T4 — Poll for an abort in every stage after the entries
  - files: `Engine/Nodes/Filter/LensTable.cpp`, `Tests/Native/LensTable_Test.cpp`
  - approach: The extend and reach pools run to the end after an abort. Check the same stop flag per entry, and return the cancelled result.
  - verify: A test cancels at the first extend entry and gets the cancelled error without the pool visiting the rest, counted through the callback; no wall-clock limit.
  - size: M → sonnet

## Phase 1057.2: Measure on a real GPU

- [x] M1057.P2.T1 — Teach the focus-rack bench anamorphic lenses
  - files: `tools/bench/zdefocus_focus_rack.py`, `tools/bench/anamorphic_lens_gpu_host.sh` (new)
  - approach: Add `--lens`, `--focal-length`, `--f-stop` and `--film-back`, keeping today's defaults. Have the bake log carry stage times (search, tracer, fit and outline, mesh, later stages) from `LensTableCache.cpp`'s existing `NATRON_LENS_TABLE_LOG` line, and the summary report the median bake, stages, and `device=1` count. The shell script takes one or more AppImages and an optional `LensTableGpu` test binary. It runs the binary, then for each AppImage 6 focus steps at High with colour off and the 36 mm film back on `Venus Laowa/nanomorph-35mm-t2.4` (35 mm, f/2.18), `Atlas/orion-50mm-t2` (50 mm, f/1.82) and `Classic Designs/dgauss50`, and writes one log. If a bake exceeds 60 s it stops after two steps.
  - verify: The script finishes in the container with one step at Draft and reports every field. No timing threshold.
  - size: M → sonnet
  - done: 81cffcc736 and 5ad48fdcb9. One Draft step ran in the published image on the "before" AppImage with every field filled, at `BENCH_FORMAT=PC_Video` because a 2K frame is too slow on the CPU. The AppImage needs `libxcb-dri2-0` on a bare host.
- [x] M1057.P2.T2 — Checkpoint: before and after on one rented NVIDIA machine
  - files: `.plan` results only
  - approach: Gate AppImages for F13 - ZDefocus Rework before this milestone and after Phase 1, stage times added to both. One sitting on one VM with the cloud-gpu skill, `V=~/.claude/skills/cloud-gpu/vast.sh`, queued behind any other VM: `$V run --stage <dir with both AppImages, script and test binary> -- 'apt-get install -y libopengl0 && bash anamorphic_lens_gpu_host.sh before.AppImage after.AppImage'`. Keep it under 30 minutes. Also record the grid kernel's rays per second, which sets what Phase 3 can gain: at High, aiming takes 0.7 to 0.8 rays for each grid ray.
  - verify: Results for all three lenses and both builds in the milestone, every bake `device=1`. Then decide Phase 3: go if the median High bake after Phase 1 misses the user's target and aiming is at least 40% of what is left; otherwise close the milestone without it, as a dated decision.
  - size: M → sonnet

### Checkpoint results (2026-12-26)

Rented VM: RTX 5070 (driver 580.95.05), Ryzen 9 5950X with 14 threads, 24 GB. High, colour off, 36 mm film back, HD_720, 4 focus steps, both builds in one sitting. Wall ms: the median over the steps (upper of the middle two), 0.8 m focus included.

| Build | Lens | Bake | search | tracer | fit | mesh | extend | reach | other |
|---|---|---|---|---|---|---|---|---|---|
| before | Nanomorph-style 35mm | 34232 | 12378 | 19757 | 850 | 507 | 275 | 474 | 37 |
| before | Orion 50mm | 4374 | 772 | 2116 | 263 | 458 | 127 | 438 | 21 |
| before | dgauss50 (round) | 439 | 0 | 141 | 34 | 64 | 10 | 175 | 3 |
| after | Nanomorph-style 35mm | 1421 | 19 | 468 | 262 | 488 | 12 | 155 | 24 |
| after | Orion 50mm | 1710 | 12 | 573 | 276 | 482 | 8 | 154 | 18 |
| after | dgauss50 (round) | 317 | 0 | 120 | 34 | 64 | 3 | 80 | 2 |

- All bakes succeeded. The first bake of an AppImage either ran on the CPU (`device=0`, three of the six racks) or paid about 1.2 s more in the tracer, as did the first device bake after one of those; settled steps are about 1.3 to 1.4 s (Nanomorph-style) and 1.4 to 1.6 s (Orion).
- Fit and mesh, which hold the aiming, are 44 to 53% of what is left, so the 40% rule says go. The grid trace is another 0.42 to 0.57 s by itself, so it has to shrink as well.
- Rendering the bench frame takes 5 to 97 s on top of the bake, on both builds. Outside this milestone; reported to the user.
- Not measured: colour on, the kernel's rays per second, Draft, other GPUs.
- Raw logs: `.local/tmp/m1057/vm3-results` (before only, 2K) and `vm4-results`.

## Phase 1057.3: Aim rays at the stop on the GPU

The checkpoint says go and the user agreed on 2026-12-26. Being re-planned: aiming alone no longer gets below 0.5 s (see the checkpoint results).

- [ ] M1057.P3.T1 — Gather outline and mesh aims into batches on the CPU
  - files: `Engine/Nodes/Filter/LensTable.cpp`, `Engine/Nodes/Filter/LensTable.h`, `Tests/Native/LensTable_Test.cpp`
  - approach: Introduce an aim request (ray origin and channel, stop target, starting front point, starting Jacobian or none, finite-difference steps) and result (front point, landing, front footprint, blocked mask, status), and an optional `LensAimTracer` beside `LensGridTracer`. Turn `traceOutline` into rounds over all entries and directions (centre, march, bisections), and the mesh's first pass into one round; the sweeps and rim crossings stay per entry afterwards. Without a tracer, run each request through today's `aimAtStop`. Work through groups of entries so memory stays bounded, with an abort check for each round and group.
  - verify: The batched CPU path gives bit-identical tables to the previous commit for the 2x fixture, a triplet and a colour-on table; no slower than 5% on the fixture, reported rather than asserted.
  - size: L → opus
- [ ] M1057.P3.T2 — Add the aiming kernel and its dispatch
  - files: `Engine/Gpu/Kernels/lensaim.slang` (new), `Engine/Gpu/Kernels/lenstable.cmake`, `Engine/Gpu/GpuLensTable.h`, `Engine/Gpu/GpuLensTable.cpp`, `Engine/Nodes/Filter/LensTableCache.cpp`, `Tests/Native/LensTableGpu_Test.cpp`
  - approach: One thread per aim, doubles throughout, mirroring `aimAtStop` line for line: 1e-6 tolerance, 1e-3 near acceptance, 12 iterations, 8 halvings, and progress judged against the step taken. Write it as one loop over states with the trace inlined once, no early return inside a helper, no push-constant loop bound around variable-index array writes. Its own module and pipeline, so its compile does not add to `lenstable_chief`'s first fence wait. An aim costs about 2 rays and at most about 160; start at 65,536 aims a submit (about 0.13M rays typical, 10M at worst, against 1.6M for today's grid batch) and set the size from M1057.P2.T2's ray rate, aiming for submits under 50 ms. `setAbortCheck` and a check between batches. On any failure, or without `shaderFloat64`, the group runs on the CPU.
  - verify: `spirv-val` passes; a smoke test in `LensTableGpu_Test.cpp` aims 64 rays on lavapipe in the published image, with compile and first submit well inside the 30 s wait.
  - size: L → opus
- [ ] M1057.P3.T3 — Test the kernel cheaply and against rounding ties
  - files: `Tests/Native/LensTableGpu_Test.cpp`, `Tests/Native/LensTable_Test.cpp`
  - approach: Capture aim requests from a stopped bake of the fixture and Nanomorph-style 35mm (about 2,000 each, including rims, unreachable targets and no starting Jacobian), and aim them on both sides. No full bakes. Require equal status except within 1e-5 of the 1e-3 near limit, landings within 1e-5 stop radii, and a count of points the GPU solved itself equal to the count sent. A CPU-only twin nudges starts by 1e-12 and requires the same outcome, which catches a rounding tie without a GPU. Do not add per-lens GPU bakes to CI; `anamorphic_lens_gpu_host.sh` runs all 38 lenses' captured requests on real hardware behind an environment variable.
  - verify: New tests take under 60 s in debug CI on lavapipe; `LensTableGpu` stays under its 2,400 s limit.
  - size: M → sonnet
- [ ] M1057.P3.T4 — Measure again and record
  - files: `.plan` results only
  - approach: Repeat M1057.P2.T2 with three AppImages: before, after Phase 1, after Phase 3. Then ask for the user's Radeon run below.
  - verify: Median High bake meets the target or the shortfall is broken down by stage; the 38-lens parity run passes on NVIDIA.
  - size: M → sonnet

**Verification gate:** Release build and full ctest pass, and PR CI is green in debug. At ZDefocus defaults, before and after bake times on the rented NVIDIA machine are recorded for all three bench lenses, with every bake on the device. Every bundled anamorphic lens finds all chief rays inside its image circle, and its GPU table matches the CPU's within the existing parity limits with no point missed. With `NATRON_GPU=off` or no double-precision device, tables equal the CPU's and are never slower than before. The `LensTableGpu` tests pass on the user's Radeon. UAT AppImage with steps: drag focus, f-stop and film back on Nanomorph-style 35mm; the viewer stays responsive and a new drag cancels the old bake at once.

The one command for the user's Radeon AI PRO R9700, once, at the end:

    bash tools/bench/anamorphic_lens_gpu_host.sh --tests <test binary> <AppImage> 2>&1 | tee .local/m1057-gpu.log

It covers the five carried-over tests, the parity run and the focus timing in one go.

## Decisions

- 2026-12-26 — **Answers (user):** (1) the chief-ray search stays on the CPU. (2) 0.5 s median after a change at High is the ceiling, not the goal: "0.5s is long, if we can get that down at all". Get it as low as is practical. (3) Ray aiming may move to the GPU (Phase 1057.3). (4) Renamed from "Anamorphic Chief Ray Search On The GPU"; the filename and branch keep the old slug.
- 2026-12-26 — **Checkpoint rule after that answer (PM):** meeting 0.5 s no longer ends the milestone by itself. Phase 1057.3 goes ahead when aiming is at least 40% of what is left, whether or not 0.5 s is met. If another stage dominates, cut that one first.

- 2026-12-26 — **P1.T3 and P1.T4 built (217a271c8d); T3 (d) dropped:** the nodes past the covered radius are read by `extendMesh` for their neighbours' outlines, by the front filter's shading in LensStages.cpp over the whole square, and by the table's maxima, which set the halo caps. Bit-identical to the code before in 11 configurations. High, colour off, CPU-seconds before and after these two tasks: fixture about 49 to 23.5, Nanomorph-style 35mm at 36 mm 48.6 to 36, Orion 50mm at 36 mm 51 to 44. Colour on gains little.

- 2026-12-26 — **P1.T2 built (7a96a71a50), not yet verified:** the kernel compiles with slangc; `spirv-val`, `LensTableGpu` and the test file's compile wait for the phase's gate. The kernel's own edge search is now tested on the round `fisheye10`.

- 2026-12-26 — **P1.T1 built (7812a865d5), two departures accepted (PM):** the pupil finite difference is 1e-5 of the stop radius (the planned step lost 14 on-axis points at the circle's edge), and rays start just before the lens rather than at the object point (rounding from a 1 km start lost 809 points). Against the old search at the image circle: 85.8M to 3.0M rays, 48,720 off-axis points found by both, 19 lost, all Kowa 40mm at 1.179 of its circle. At 1 km focus 3,149 gained and 3 lost, those 3 not located. Verified in a standalone release build; the full gate runs at the end of the phase.

- 2026-12-24 — **Order (user):** natron-executor-networked-1 picks this up as soon as M478 - Cinema And Vintage Lens Prescriptions is finished.
- 2026-12-26 — **Feature (PM):** member of F13 - ZDefocus Rework, whose branch holds the code it changes. Proposed to the user on 2026-12-24 and again on 2026-12-25 with no objection.
- 2026-12-26 — **Phase 1057.1 starts before the user answers (PM):** the new search is needed whichever way they decide, since the CPU search is the fallback and a GPU port would use the same algorithm. Phases 1057.2's target and 1057.3 wait for the answers.
- 2026-12-25 — **Search algorithm before hardware (proposed, needs the user):** 84% of the off-axis search's time across the bundled lenses, and nearly all of it on the slowest at the default film back, goes to points that fail. The nested search re-walks from the axis at every halving; following one path to the edge costs about 100 rays instead of 130,000.
- 2026-12-25 — **A walk per point, no outward passes:** each point walks from the axis by itself, in about 30 rays when it succeeds. Passes that start from a neighbour would order the work, and spread one failure to the next, to save about 0.1 CPU-seconds.
- 2026-12-25 — **Failing points are bounded by step size, not a ray cap:** the walk ends below 1/1024 of the field height. At 1/256 it lost 129 points, at 1/1024 114, at 1/8192 107 for twice the time on failures. All were outside the image circle, where the table already holds the nearest inner kernel.
- 2026-12-25 — **Doubles throughout:** the image tolerance is 7e-8 of a 15 mm field, about a float's resolution, and far rays start over 100 m away, where a float resolves about 0.01 mm. A float search with a double finish saves nothing: a good start already needs only about 2 rays an aim.
- 2026-12-25 — **Convergence away from ties:** the stop tolerance rises from 1e-9 to 1e-7 mm, above rounding error and below the 1e-6 stop radii aims use. The image tolerance stays 1e-6 mm on both sides. Found or failed at the very edge can still turn on rounding, so only one side decides it: the CPU, for both.
- 2026-12-25 — **Move aims, not whole stages:** the GPU gets a plain list of aims, and the CPU keeps the outline and mesh logic. One small kernel mirrors one function, and sweeps that read their own results stay serial.
- 2026-12-25 — **No GPU bakes added to CI:** `LensTableGpu` already takes 926 to over 1,200 s in debug. CI compares captured aims; all lenses run on real hardware by script.

**Carried over from M478 - Cinema And Vintage Lens Prescriptions:** the five `LensTableGpu` tests have not passed on real AMD hardware. Two failed on a Radeon AI PRO R9700 at 0aab21746b (log `.local/m478-gpu.log`); e59385b9f0 fixes the likely cause (a rounding tie in the CPU's `aimAtStop`), not re-run there at the user's choice. Run them on RADV with this milestone's own parity check.
- **2026-12-26:** Phase 1 gate (run 51898358900, 81cffcc736, release) passed 1760 of 1762. The two failures were the round-lens edge test's inputs (fixed in eb37e5ad14) and `GoldenAnamorphicLens`, off by at most 1.2e-07, to be re-recorded. The bench uses that run's AppImage: later commits touch only tests and the bench script.
