# M821 - Particle GPU Transfer And Births

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Make the particle GPU path keep its speed advantage end to end. Measure the real benefit of each of the four options below, then implement every one that the measurements justify (the user's instruction is to pursue any and all of them, so the default is to implement unless a measurement shows no gain). Today (code at M820 - Particles UAT Round 1's branch):

- The whole particle state is uploaded at the start of every frame from the previous frame's cached result (`ParticleLoopEnd.cpp` ~511) and read back in full at the end for the frame cache (~685); particles stay on the GPU only across substeps.
- Each substep records its kernels and then `submitAndWait`s (~540, ~671); an emitter forces an extra submit-and-wait before it births (~576-583), as does a side-input node (~635-643); `ParticleGpuState::append` reads counts back via `syncCounts` (`Engine/Geo/ParticleGpuState.cpp` ~651, ~805-829). CPU and GPU never overlap.
- Births are sampled on the CPU (`particleEmitBirth`) and only the new rows are uploaded (`ParticleGpuState.cpp` ~645-767).

Options, each to be benched before and after:
- (a) Keep the state resident on the GPU across frames when the previous frame is the one this solve just produced; make the end-of-frame cache readback asynchronous, overlapped with the next frame's first substep.
- (b) Remove per-substep stalls: sample substep k+1's births on the CPU while step k runs; carry particle counts on the GPU (indirect dispatch / atomic append) instead of `syncCounts` readbacks.
- (c) Birth all of a frame's substeps in one batch — keep CPU/GPU parity for time-varying sources (sample each substep's source time as today).
- (d) Sample births on the GPU from a CDF/point table uploaded once per source change, for point, surface, curve and volume emission (M820's volume sampler), with CPU parity. Mind the lavapipe pitfalls (first-submit compile timeout, Mesa 25.2+ push-constant loops / variable-index array fills).

Member of F19 - Particles (ships with it, user 2026-12-06). Epic: E22 - Simulation And Solvers.

Blocked on: M820 - Particles UAT Round 1 merging into `feature/f19-particles` (it renames every particle file and adds volume emission that (d) must cover), and a baseline bench run of `tools/bench/particle_gpu_bench.py` (births + substeps sweep, 100k–1M particles, birth rates up to millions/s) on the GPU host or a cloud VM — elaboration orders and sizes (a)–(d) from those numbers.

Acceptance sketch:
- A before/after bench table for each implemented option, run in one sitting on the same GPU host or VM (CPU vs GPU, several particle counts, substeps and birth rates), recorded in the milestone's Decisions.
- No full-state upload or readback per frame during an uninterrupted forward solve; the frame cache still fills.
- No CPU wait between substeps on the emitter path when (b) lands.
- CPU/GPU parity tests pass for every emission type, including volume; existing particle GUI scripts pass.
- Cancel stays prompt and the UI stays responsive during GPU solves.
