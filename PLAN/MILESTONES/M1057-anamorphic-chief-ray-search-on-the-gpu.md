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

### Microbenchmark (2026-12-26)

Rented RTX 5070 (driver 580.95.05) with 9 threads of a Xeon E5-2673 v4: a slower CPU than the bench machine's. High, colour off. Milliseconds, medians. Raw: `.local/tmp/m1057/vm6-results/out/bench.txt`.

| | Nanomorph-style 35mm | Orion 50mm | Master Anamorphic 50mm |
|---|---|---|---|
| Today's double grid stage, wall | 416 | 543 | 527 |
| of which kernels, coarse and fine | 140 | 199 | 203 |
| of which copy, memcpy and unpack | 266 | 336 | 316 |
| Single-precision coarse and fine kernels | 1.5 | 1.8 | 2.8 |
| Single, on the device: grid, bounds, fit, aims, cover | 5.8 | 6.7 | 16.2 |
| The same plus brute-force reach and all transfers, wall | 22 | 25 | 35 |

- The go rule (under 25 ms and under 60 ms) is met about tenfold.
- Landings are within 4.9e-5 mm of doubles. Pipeline creation from nothing: 3.2 s for the doubles, 1.4 s for the singles, `d_fit` alone 0.6 s.
- Eight-lane float tracer on that CPU: 25 to 47 ns a ray on 9 threads, against 0.2 to 0.4 ns on the card.
- Not in it: outline march, sweeps, rim crossings, extension, colour.

### Final checkpoint, first run (2026-12-26)

RTX 5070, Xeon W-2133 with 5 threads, High, colour off, 36 mm film back, HD_720, AppImage of f24e8f3c05 (gate 9) against the "before" build. Medians in ms, focus at 0.8, 7.9 and 15 m. Results: `.local/tmp/m1057/vm7-results`.

| Lens | Before (GPU) | After (GPU) | After, CPU only | First bake of a session (CPU) |
| --- | --- | --- | --- | --- |
| Nanomorph-style 35mm | 69,932 (two steps) | 267 | 871 | 1,059 |
| Orion 50mm | 8,502 | 318 | 876 | 973 |
| dgauss50 (round) | 976 | 108 | 202 | 251 |
| Master Anamorphic 50mm | 23,967 (two steps) | not run | not run | |

The 40-minute budget ran out on drawing the frames (34 to 111 s each), so Master Anamorphic after and the colour-on rack are missing. The GPU path is 1.9 to 3.3 times as fast as the CPU path. Its device stage takes 65 to 202 ms, against 22 to 25 for most of the same work in the microbenchmark; that gap is being diagnosed. At some focus distances a few entries fall back to the CPU, and extension and reach with them, which adds about 60 to 80 ms.

## Phase 1057.3: Bake lens tables on the GPU in single precision

Design, accuracy figures and tolerance: `.local/tmp/m1057/gpu-design.md`. Order: T5, T2, T6, T3, T7, T4, T8, T9, one after another because they share files. T2, T3 and T4 also serve machines with no usable GPU. Goldens are recorded once, after T8.

- [x] M1057.P3.T1 — Intersect circular cylinders in closed form
  - files: `Engine/Optics/Trace.cpp`, `Engine/Gpu/Kernels/opticsTrace.slang`, `Tests/Native/OpticsTrace_Test.cpp`, `Tests/Native/OpticsTraceGpu_Test.cpp`
  - approach: A `Biconic` surface with both conics zero and exactly one zero curvature takes a new `intersectCylinder`, in both tracers. Advance the ray to the vertex plane, then take the root nearest that plane: with a = dx² + dz², b = x0·dx − R·dz and q = −b ∓ √(b² − a·x0²) with the sign of b, t = x0²/q. Reject the far half of the cylinder. Do not reuse `intersectQuadric`: it picks the far wall of a concave front cylinder for steep rays, and Orion 50mm's failed entries rose from 160 to 400 in the prototype. Every other biconic stays on Newton.
  - verify: Over random rays through every bundled cylinder, every Newton hit is also a closed-form hit, within 1e-5 mm (worst seen 2.2e-6). A steep ray onto a concave front cylinder hits the near wall. CPU and GPU agree within the existing `OpticsTraceGpu` limits, and `spirv-val` passes. `LensTable*` tests pass.
  - size: M → sonnet
- [x] M1057.P3.T2 — Trace lens rays as float differences from the chief ray, eight at a time
  - files: `Engine/Optics/TraceDelta.h`, `Engine/Optics/TraceDelta.cpp` (new), `Engine/Nodes/Filter/LensTable.cpp`, `Tests/Native/OpticsTrace_Test.cpp`, `Tests/Native/LensTable_Test.cpp`
  - approach: Record each entry's chief ray in doubles, then trace differences in float lanes for both grids. Work from `.local/tmp/m1057/gpubench/src/proto/delta.h`, `src/base.h` and `src/trace8.h`. Virtual stop planes have negative transfers, so skip the behind-the-start test there. Keep the double tracer for the search and base rays, and as the fallback for surface kinds the lanes lack. Floor the rim step's t at 0.1. AVX2 or baseline at run time, FMA off.
  - verify: Over every bundled lens, random rays land within 1e-4 mm of doubles and fewer than 1 in 10,000 rim decisions differ. Tables meet the tolerance in section 1, colour and phase slopes included. AVX2 and baseline are bit-identical.
  - size: L → opus
- [x] M1057.P3.T3 — Aim outline and mesh rays in lanes, with pass-based sweeps
  - files: `Engine/Nodes/Filter/LensTable.cpp`, `Tests/Native/LensTable_Test.cpp`
  - approach: As the CPU plan's T3, over the float lanes. Replace the three serial sweeps with whole-mesh passes until nothing changes, at most 40, so CPU and GPU share one algorithm.
  - verify: Lit area within the tolerance of the serial version on the 2x fixture, Orion 50mm and Master Anamorphic 50mm; the same valid entries.
  - size: L → opus
- [x] M1057.P3.T4 — Make reach and agreement cheap
  - files: `Engine/Nodes/Filter/LensTable.cpp`, `Tests/Native/LensTable_Test.cpp`
  - approach: Unchanged from the CPU plan's T4: squared-radius bounds by pseudo-angle, squared distances first, one pool. The bounds table is also what the kernels read in place of `atan2`.
  - verify: Bit-identical to the plain versions kept in the test.
  - size: M → sonnet
- [x] M1057.P3.T5 — Fix rays the asphere solver drops
  - files: `Engine/Optics/Trace.cpp`, `Tests/Native/OpticsTrace_Test.cpp`
  - approach: When a Newton step goes behind the start, restart from the vertex-plane crossing or the base sphere's hit instead of giving up. Do this before T2 records references.
  - verify: EF-M11-22 rays that the float tracer finds are found, and each satisfies the surface equation to 1e-9 mm. Other bundled aspheres lose no rays.
  - size: M → opus
- [x] M1057.P3.T6 — Trace, fit and return kernels on the GPU in floats
  - files: `Engine/Gpu/Kernels/lensdelta.slang` (new), `Engine/Gpu/GpuLensTable.cpp`, `Engine/Gpu/GpuLensTable.h`, `Engine/Nodes/Filter/LensTable.cpp`, `Engine/Nodes/Filter/LensTableCache.cpp`, `cmake/SlangKernels.cmake`, `Tests/Native/LensTableGpu_Test.cpp`
  - approach: The microbenchmark met the rule. Change the hook from "trace these grids" to "make these entries". Port `d_coarse`, `d_bounds`, `d_fine` and `d_fit`; read back fits only, and keep rays on the device. Drop the `shaderFloat64` requirement. Compile in the background and bake on the CPU until ready.
  - verify: Fits match the CPU's within tolerance on lavapipe for three lenses; `spirv-val` passes; device loss falls back to the CPU.
  - size: L → opus
- [x] M1057.P3.T7 — Outline, mesh and agreement on the GPU
  - files: `Engine/Gpu/Kernels/lensdelta.slang`, `Engine/Gpu/GpuLensTable.cpp`, `Tests/Native/LensTableGpu_Test.cpp`
  - approach: March and bisect one thread a direction; aim one thread a vertex from the fitted map; sweep by passes with an early exit; rim crossings; cover mask. Avoid early returns in inlined helpers and variable-index array fills, which crash newer lavapipe.
  - verify: Outlines within two brackets and lit area within tolerance for captured entries of the 2x fixture, Orion 50mm and Master Anamorphic 50mm.
  - also: in `LensTableGpu_Test.cpp`, compare cumulative ring energy at every ring edge, for all rings, in place of the rule that 95% of single rings match. Mirror-tied rays cross a ring edge together, so single rings are the wrong measure.
  - size: L → opus
- [x] M1057.P3.T8 — Extension and reach on the GPU, one readback
  - files: `Engine/Gpu/Kernels/lensdelta.slang`, `Engine/Gpu/GpuLensTable.cpp`, `Engine/Nodes/Filter/LensTable.cpp`, `Tests/Native/LensTableGpu_Test.cpp`
  - approach: Upload hold-fill indices, extend by passes, find reach by histograms with cells skipped by bounds. Split work into submits short enough to cancel between. Delete the double grid kernels.
  - verify: Whole tables within tolerance for the fixture, a round lens and a colour-on table. A cancel stops before the next submit. Submits and bytes read back are counted, not timed.
  - size: L → opus
- [x] M1057.P3.T10 — Trim what surrounds the GPU work, and log it
  - files: `Engine/Nodes/Filter/LensTable.cpp`, `LensTableCache.cpp`, `LensStageLog.h`, `Engine/Gpu/GpuLensTable.*`, `Tests/Native/LensTable*_Test.cpp`, `tools/bench/*lens*`, `zdefocus_focus_rack.py`
  - approach: Trace the focus rays once and re-project. Start each chief ray from its neighbour at the previous defocus. Run the CPU's extension and reach only for entries it had to make and those that read them. Fewer waits and no single-threaded unpack. Log submits, waits, allocations, transfers, GPU times and fallback causes. A 320 x 180 bench format. Holding the device busy and keeping buffers between bakes wait for that log.
  - verify: Focus bit-identical; chief rays within 1e-6 mm with the same failures; tables within tolerance. One more rental times it with Master Anamorphic 50mm and a colour-on rack.
  - size: L → opus
- [x] M1057.P3.T9 — Checkpoint on the NVIDIA machine and the Radeon
  - files: `.plan` results only
  - approach: As the CPU plan's T5: Phase 1 AppImage, then the new one with and without the GPU, Master Anamorphic 50mm and one colour-on rack.
  - verify: Every stage recorded. If the GPU path is not at least twice as fast as the CPU path on the RTX 5070, ask the user whether to keep it.
  - size: M → sonnet

**Verification gate:** Release build and full ctest pass, and PR CI is green in debug. Goldens change only at rounding level and are re-recorded once. Every bundled anamorphic lens finds all chief rays inside its image circle and keeps its valid entries, failure counts and outlines from Phase 1 (at most one rim ray of difference an entry). Before and after bake times on the rented NVIDIA machine are recorded at ZDefocus defaults. GPU and CPU tables agree within the design's tolerance and the `LensTableGpu` tests pass on the user's Radeon. UAT AppImage with steps: drag focus, f-stop and film back on Nanomorph-style 35mm; the viewer stays responsive and a new drag cancels the old bake at once.

The one command for the user's Radeon AI PRO R9700, once, at the end. It covers the five carried-over tests and the focus timing:

    bash tools/bench/anamorphic_lens_gpu_host.sh --tests <test binary> <AppImage> 2>&1 | tee .local/m1057-gpu.log

## Decisions

- 2026-12-29 — **Radeon check waived (user):** merged without a run on AMD hardware. The NVIDIA half of the checkpoint passed. Nothing from this milestone has run on an AMD card; the packed test is `.local/tmp/m1057/radeon/lens-gpu-test.tar.gz`. Squash-merged to `feature/f13-zdefocus-rework` as ae9c1fc30c (#840).
- 2026-12-28 — **VM timings 10 and 11 (RTX 5070, Ryzen 9 5950X x14, final app, High), median GPU bake, no pause / 5 s pause:** Orion 50mm with colour 171 / 249 ms (far focus only: nearer frames take over 200 s to draw), against 12.5 s before; Orion without colour 81 / 122 ms; Master Anamorphic 50mm 126 / 171; dgauss50 50 / 38. All under the 0.5 s ceiling. The first GPU bake after a pause reached 395 ms with colour. **Accepted (PM), told to the user:** the first 2 to 4 changes of a session run on the CPU while the kernels compile, 0.63 to 0.87 s with colour, under 0.5 s without. P3.T10 is done.

- 2026-12-28 — **PR CI (52072116715, release and debug) and gate 12 (52072115054) green on 743f8e4105.** 406e54e7d9 after it changes one line of a bench script (shellcheck); the PR is a draft again so that this did not restart the full CI. Merging without another full run is accepted for that line.
- 2026-12-28 — **VM timing 9 (RTX 5070, final app, High, no pause):** Master Anamorphic 50mm 195 ms, Orion 50mm 68 ms median on the GPU. Orion with colour not reached again: one warm-up frame took 304 s to draw. Timing 10 uses a flat depth so that frames are quick.

- 2026-12-27 — **VM timing 8 (RTX 5070, Ryzen 9 5900XT x15, High, colour fringing off unless said, 040998193b), bake ms:** median with no pause / 5 s pause / CPU only / old build. Nanomorph-style 35mm 111 / 131 / 260 / not run here. Master Anamorphic 50mm 159 to 299 at three distances / 146 to 290 / 462 / 13,102. Orion 50mm 99 to 124 / 90 to 221 / 271 / not run here. Orion 50mm with colour: not reached on the GPU / not reached / 732 / 12,526. dgauss50: GPU not reached / not reached / 64 / not run here. First GPU bake of a session 109 to 372; CPU bakes before it 260 to 959. The CPU differs from timing 7's, so the two runs do not compare directly.
- 2026-12-27 — **No further GPU bake work (PM):** every GPU bake measured is under the user's 0.5 s ceiling. Turning the keep-alive off made no difference (93 and 122 ms on the Nanomorph-style lens, against 111 and 131), so holding the device busy from the start of a bake would save about 30 ms at best. Buffers are already reused (acquire under 0.3 ms). Over the ceiling: Orion with colour on the CPU, 732 ms, which a GPU machine also meets on the first change of a session (about 900 to 960). Its GPU time is still to be measured, on gate 12's build.

- 2026-12-27 — **Goldens re-recorded (378ee83640), from gate 11:** 15 traced-lens files of Defocus and ZDefocus. All move by at most 4.8e-07, except `ZDefocus_anamorphic_desqueezed_rgba_s1` (0.0229, accepted above). The other fixtures the recording rewrote were restored.

- 2026-12-26 — **Review round 2, on P3.T10 only, closed:** 0 high, 2 medium, 5 low; 6 fixed, 1 declined. The search's give-up rule lost places past the image circle on Cooke anamorphic/i 32mm at some film backs; it now gives up only when the walk ends more than 2% short at both the first and the farthest object plane, and loses none of 3.5 million places over all 38 anamorphic lenses. Declined: 55 of those places are found only by the warm start, and their rays are valid. Search CPU time is now 130 ms (Orion 50mm) and 190 ms (Nanomorph-style 35mm). Output inside the image circle is unchanged. Shared code touched: `GpuTransfer` now reports the pieces a failed staged transfer already submitted. Untested: device loss and timeout with the log on.

- 2026-12-26 — **P3.T10 built (040998193b), gate 11 and review round 2 running:** CPU time here: focus setup 30.7 to 0.9 ms (Orion 50mm) and 45.8 to 1.4 (Nanomorph-style 35mm), bit-identical on 170 lenses; chief-ray search 325 to 110 and 593 to 117 ms. The same places are found and failed at all 184,680 compared. **Accepted (PM):** front crossings differ by up to 2.25e-6 mm, over the task's 1e-6, which is far below anything a table keeps; landings stay within 9.8e-7. One test tolerance loosened for it: `shift`, from exact to 1e-6. The task stays open until the rental times it.

- 2026-12-26 — **P3.T10 added before T9 (PM):** the user wants the wait as short as practical, with 0.5 s a ceiling. The consultant estimates 165 to 215 ms for the Nanomorph-style 35mm and 215 to 265 for Orion 50mm from it, against 267 and 318 measured. The largest suspect, an idle card's low clocks or a shared queue (40 to 100 ms), needs a real card to settle. Estimates come from reading code and logs. Goldens recorded by gate 10 may be superseded, since chief rays can move by rounding.

- 2026-12-26 — **The anamorphic golden's 0.023 change is accepted and re-recorded (PM, on a consultant's diagnosis):** gate 9 showed 798 of 12288 values of `ZDefocus_anamorphic_desqueezed_rgba_s1` off by up to 0.0229, so the line "goldens change only at rounding level" does not hold for this one image. Cause: the inward rim aim (a2f4b1f1ef). The kernel changes by at most 0.00013 on a peak of 0.092, but two mirrored rim pixels then round to the next of 32 levels, and one kernel moves by a whole pixel. Two pixels change by more than 0.005 (1.086 to 1.109, 0.705 to 0.719); the rest by at most 0.002. The table itself is nearer densely traced rays than before (rms 0.00188 against 0.00202 mm at High); this one picture is very slightly further, by rounding luck. Orion 50mm and the Nanomorph-style 35mm never reach the rule; 7 of 405 Master Anamorphic meshes change, by nothing visible. The image sits on two rounding edges and may flip again.

- 2026-12-26 — **Review round 1 closed on PR #840 (fixes 9148e21e13, Feature branch merged 34dcde3e72):** two Claude reviewers, by reading only, since Codex's sandbox does not run on this host. 0 high, 2 medium (both in the bench script), 10 low; all fixed. One fix can change a table: a double-precision retrace that finds no ray now marks its entry failed, not dark; no known lens triggers it. Both test gaps noted under P3.T8 are closed. A real device loss in mid-bake and a stop in the middle of a pipeline compile stay untested, for want of a hook.
- 2026-12-26 — **Order from here (PM):** gate 9 (f24e8f3c05) gives the AppImage for the RTX 5070 timing. One last gate then runs on the merged branch and records the goldens, followed by PR CI and the user's Radeon run.

- 2026-12-26 — **P3.T8 built (f24e8f3c05), gate 9 running (full release suite):** extension and reach run on the device and only the finished table comes back, about 20 MB a High bake (lavapipe), a third of it per colour channel when colour is on. The double grid kernels are deleted. If any entry of a channel is made on the CPU, the CPU runs extension and reach for that channel. All 9 `LensTableGpu` tests pass standalone on lavapipe. On Master Anamorphic 50mm at High, 3 of 1,620 entry reaches differ by up to 10%, from vertices extrapolated outside the outline; only the table's greatest reach is used, and that is within 1%. The fixture's 39% extra aimed rays are probably the device's plainer first guess; left alone, real lenses gain at most 4%. Not covered by a test: a kernel-flagged entry (light but no valid fit), and the split run's output is not compared, only completed.

- 2026-12-26 — **P3.T4 and the two accuracy fixes built (a2f4b1f1ef), gate 8 pending:** reach and agreement use outline bounds and squared distances, bit-identical in 6 configurations. Reach CPU-seconds at High, colour off: Nanomorph-style 35mm 1.96 to 0.41, Orion 50mm 2.10 to 0.35, S4i 25mm 1.21 to 0.13, 2x fixture 4.91 to 0.65. With both fixes no mesh is over the limit on Master Anamorphic or the fixture.
- 2026-12-26 — **Inward rim aim kept for every short edge (PM):** on the 2x fixture it moves landings inside the outline by up to 0.0035 mm at Draft and 0.0019 mm at High (corrected; first given as 0.0005 mm from four edges), against aiming at the crossing, and it makes floats and doubles agree. One expectation widened for it: the rim vertex in `VerticesPastTheRimStayApartFromTheirInsideNeighbours`, 0.002 to 0.006. The kernels need the same order: 0.1, -0.1, crossing, give up.

- 2026-12-26 — **Outlier explained, closes the open point under P3.T3:** the 24% was a measuring error: the comparison script took the outline's centre as 0 and counted stop points the rim blocks. Measured properly, 1 of 1532 Master Anamorphic meshes is over the limit, by 1.2% (0.00124 mm) on 1 of 4522 samples. Against densely traced rays, floats and doubles are equally close (worst 0.008 to 0.010 mm, from mesh interpolation). Two small fixes go in with P3.T4: a failed t = 0.1 rim aim tries -0.1 before the crossing, and the double tracers' behind tolerance becomes 1e-5 like the floats'. On the CPU they leave no mesh over the limit on Master Anamorphic or the 2x fixture; the kernel lines are unrun. The second also touches the general double tracers, so goldens may shift slightly.

- 2026-12-26 — **P3.T7 built, gate pending:** outlines, meshes, rim crossings and agreement run on the device; no rays come back. Readback per High anamorphic bake is 18.1 MB, nearly all finished meshes (computed). Device rays are within 4% of the CPU's on real lenses, 39% more on the 2x fixture (cause not found). Against the CPU float path at High: outline within one bracket, lit landing 4.7e-5 mm, agreement 1.5e-3, same valid entries. The 95% ring rule is gone: cumulative ring energy within 0.01 at every edge, worst 0.0062. Extension and reach are still on the CPU. No test yet for cancelling mid-batch or for small batches; T8 adds them.

- 2026-12-26 — **P3.T3 built (39813c2f81):** aims run eight at a time in floats and whole-mesh passes replace the serial sweeps (most seen: 36 of 40). CPU-seconds at High, colour off: Nanomorph-style 35mm 25.0 to 12.3, Orion 50mm 25.3 to 13.1, Master Anamorphic 50mm 46.3 to 19.4, S4i 25mm 6.5 to 4.6. Same valid entries, no lit area lost. **Open:** 14 of 1526 Master Anamorphic meshes exceed the tolerance, the worst by 24% of its extent on 44 of 4526 samples near the rim. That is beyond the 3% told to the user, so it is being diagnosed before it is accepted, with the float tracers' looser `kBehindTolerance`.

- 2026-12-26 — **P3.T6 built (fc8a4626ee), gate 5 running:** coarse, bounds, fine and fit run on the device in floats, with no 64-bit shader floats and a background compile. About 12 to 16 MB comes back a High bake, against 317 (computed), nearly all of it packed rays that T7 removes. Standalone on lavapipe all 9 `LensTableGpu` tests pass. Phase images, `doubleGrids` and refused kinds stay on the CPU. Re-centred aspheric terms confirmed in C++: 17 Fujinons accepted, at most 3.3e-5 mm out, XF18-135 1.2e-5; 4 lenses still refused. Known exception: Leica summilux-c-18mm-t1.4 is up to 1.1e-3 mm out with a near object, 0.2% of a 0.47 mm blur, so inside the tolerance.
- 2026-12-26 — **Limits widened in T6 (PM accepts, ring rule for now):** single rings: 95% within one ray or 1e-3 and none over 20 rays, to be replaced in T7 by cumulative energy; front footprints outside both outlines may exceed 0.02 at 0.1% of vertices; lobe offsets are compared inside the outlines only.

- 2026-12-26 — **No bundled lens should need the double fallback (user asked):** 21 lenses are refused in floats. 17 Fujinons have right data in a badly conditioned form, so the terms are re-centred about mid-aperture in `recordAsphere` and the kernel, as part of P3.T6; their look does not change. The other 4 have wrong data and belong to M1100 - Correct Four Lens Files. The old check also missed Fujinon XF18-135, up to 0.094 mm out. Figures are from a float32 port, not yet the C++. Table: `.local/tmp/m1057/refused-lenses.md`.

- 2026-12-26 — **P3.T2 built (e9cf47085c), gate 4 pending, one departure accepted (PM):** the rim step tries t = 0.1 first and takes the true crossing only if that aim fails; a plain floor skipped vertices past a heavy cut (0.033 mm against a limit of 0.002). The kernels need the same rule. CPU-seconds at High, colour off: Nanomorph-style 35mm 37.3 to 25.4, Orion 50mm 39.9 to 25.1, S4i 25mm 8.8 to 6.5. Tables within tolerance of doubles, validity unchanged. Still in doubles: phase slopes, front footprints, mesh aims, chief search; and whole grids for about 20 of 1093 lenses (toroids, r^1 aspheres, terms past 1000 mm at the rim). One limit widened: ring density in `FieldGridMatchesTheRadialTableAtMatchingRadii`, 1e-4 to 0.01.

- 2026-12-26 — **P3.T5 built (gate runs with T2):** the drop came from tilted rays crossing the vertex plane past the conic's edge, where the clamped slope stalls Newton; both tracers now restart from the base conic. No hit found before is lost in 2.3M random rays, 18,975 gained. EF-M11-22 at its APS-C corner: failed entries 80 to 0, bake 24.8 to 10.7 CPU-seconds. Tables of wide aspheric lenses change visibly, for the better. Left: four lenses whose sag runs away inside the rim (Sigma 12-24 F4, both Sigma 14-24 F2.8, Zeiss Touit 50M), probably bad data; and EF-M11-22's `absMax` rising from 85 to 386 mm when used far past its image circle. Both diagnosed and left to follow-ups: M1100 - Correct Four Lens Files, and M1101 - Tighter Traced Lens Halo Limits. (`absMax` is in thin-lens radii, not mm.)

- 2026-12-26 — **GPU and CPU tables may differ within the tolerance (user):** 5e-4 mm or 1% of the extent for 99% of entries, rare single outliers up to about 3%. The rule that tables are bit-identical with and without a GPU is dropped.

- 2026-12-26 — **GPU-first (user's challenge, confirmed by the microbenchmark):** Phase 1057.3 bakes on the device in floats, each ray a difference from a double chief ray, and reads back only the finished table. The CPU-grid plan of the same day is superseded. The CPU path takes the same float formulation.
- 2026-12-26 — **Gate 2 (run 51936300525, eb37e5ad14):** `LensTableGpu` and `NativeZDefocusTest` pass, the round edge test landing within 3.1e-8 mm. Its recorded goldens were discarded, since the closed-form cylinder changes them.

- 2026-12-26 — **P3.T1 done (58eabcab9f):** gate 3 (run 51949523440) passed 66 of 67 lens, optics and defocus tests, CPU against GPU on lavapipe included; only the known golden is red, with no further change from the cylinder. standalone, 34 of 34 `OpticsTrace` tests pass and all five kernels validate. At Draft, colour off, CPU-seconds before and after: Nanomorph-style 35mm 30 to 24.7, Orion 50mm 35.4 to 26.9, with the same valid entries, failures and outlines and meshes within 2.4e-5 mm. Rays past the cylinder's edge now miss, where Newton reported a false hit. Expect golden changes at rounding level: `NativeZDefocusTest.GoldenAnamorphicLens` stays red until goldens are recorded at the end of the phase.

- 2026-12-26 — **CPU grid not accepted yet (user):** they doubt that no GPU method is orders of magnitude faster than the CPU. Fair: the GPU stage was judged on doubles and never profiled, and only a direct swap to floats was tried. A GPU-first design with floats made for the job, and a microbenchmark on a real card, come before M1057.P3.T2. T1 carries on, since both tracers use it.

- 2026-12-26 — **Phase 1057.3 re-planned (PM, consultant):** aiming on the GPU is dropped. After the CPU tracer is made cheap, all aiming is about 0.2 s on the bench machine (estimated), and a kernel would add waits and a second solver. This replaces "Move aims, not whole stages" and the 40% go rule. Single precision was tried and rejected: up to 7% of one mesh's extent. T2 waits for the user; T1 starts now.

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
