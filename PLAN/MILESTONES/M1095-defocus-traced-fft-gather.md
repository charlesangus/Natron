# M1095 - Defocus Traced FFT Gather

Give the Defocus node the exact FFT gather for big traced-lens kernels that M294 - ZDefocus Engine Revisit adds to ZDefocus. Both nodes blend a grid of traced kernels through `lensBlendGatherRow`, so Defocus has the same cost at large blur sizes. The user chose on 2026-12-25 to keep it out of M294.

## Scope

**In:**
- Defocus picks the FFT gather for traced kernels where it costs less than the run gather, on the CPU and the GPU.
- Prompt aborts, bounded scratch memory and re-recorded references where the exact kernels move them.

**Out:**
- ZDefocus itself, and the analytic and image kernels.
- Sub-pixel kernel placement: M1064 - Sub-Pixel Traced Lens Kernel Placement. Moves stay whole pixels.
- Growing the lens cells with the blur, which M294 did for ZDefocus only.

**Edge cases:**
- Kernel Precision applies only below the threshold, since the FFT path uses the exact kernel. The docs say so, as ZDefocus's do.
- An abort while kernels are being built or during a transform ends the render within 2 s at 4K.
- The GPU scratch does not fit: fall back as ZDefocus does, with the same message.
- One constant blur size means one kernel size per frame, so the choice is made once per render, not per slice.

**Assumptions:**
- M294's pieces keep their names after its review: `BokehFft`, `BokehRunCache::tracedDense`, `ZDefocus::useFftGather`, `zdefocus_fft.slang`, `zdefocus_traced.slang`. Recheck them at the claim.

## Phase 1095.1: CPU

- [ ] M1095.P1.T1 — Share the cost rule and gather traced cells by FFT on the CPU
  - files: `Engine/Nodes/Filter/Defocus.cpp` (`lensGatherWorker` ~305, the `lensBlendGatherRow` call ~340, the band's kernel build above it), `Engine/Nodes/Filter/ZDefocus.{h,cpp}` (`useFftGather` ~3847 and the CPU cell blend), `Engine/Nodes/Filter/LensAberration.{h,cpp}`, `Tests/Native` Defocus traced tests
  - approach: move the threshold and the per-cell FFT blend out of ZDefocus into the shared filter code, with ZDefocus calling them unchanged. In Defocus, when the rule picks FFT, take `tracedDense` kernels instead of runs and convolve each needed cell and colour group with `BokehFftKernel`, blended with the same weights and whole-pixel moves. Check for cancellation per cell. Keep the test hook that forces either path.
  - verify: with FFT forced, Defocus's traced tests match the run gather over exact runs to 1e-6 relative for every Edge Mode; ZDefocus's tests and references do not move; a 4K abort test ends in under 2 s.
  - size: L

- [ ] M1095.P1.T2 — Re-record moved references and update the docs
  - files: `Tests/fixtures/native-golden/` (Defocus traced cases only), `Engine/Nodes/Filter/docs/Defocus.md`
  - approach: record on a remote gate, keep only the Defocus traced references whose scenes cross the threshold, and note the size of each change in Decisions. Document the threshold and Kernel Precision's reach.
  - verify: the gate passes with the committed references and `git status` shows no other fixture changed.
  - size: M

## Phase 1095.2: GPU

- [ ] M1095.P2.T1 — Gather traced cells by FFT on the GPU
  - files: `Engine/Nodes/Filter/Defocus.cpp` (`dispatchDefocus` ~413 and `DefocusGpuLens`, numbered as on main), `Engine/Gpu/Kernels/defocus.slang` (~259), shared recording code from `ZDefocus.cpp`'s `recordPassesGpu`, the Defocus GPU tests in `Tests/Native`
  - approach: reuse `zdefocus_traced` for the dense kernels and `zdefocus_fft` for the transforms, and blend with Defocus's own cell weights. Batch cells under the command-buffer work cap and `maxScratchBytes()`. Follow the lavapipe rules in M294's notes: no early returns in helpers and no loop bounds from push constants.
  - verify: CPU and GPU agree within the traced tolerance, FFT forced and in Auto; `largestBatchWork` stays under ZDefocus's bound; an abort ends in under 2 s; lavapipe passes inside the test limits.
  - size: L

- [ ] M1095.P2.T2 — Bench a 4K traced frame before and after
  - files: a Defocus case in `tools/bench/` beside `zdefocus_focus_rack.py`
  - approach: one 4K frame with a wide lens at blur sizes on both sides of the threshold, branch against main, in one sitting on a cloud VM, CPU and GPU. Keep the run under 30 minutes.
  - verify: the numbers are in Decisions and the FFT path is faster at every size where Auto picks it. No timing gate.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, with every Defocus, ZDefocus, BokehKernel and BokehFft test passing on CPU and lavapipe; the bench recorded; PR CI green.

## Decisions
- 2026-12-25 — (user) Kept out of M294 - ZDefocus Engine Revisit as its own milestone.
