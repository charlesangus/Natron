# M1064 - Sub-Pixel Traced Lens Kernel Placement

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Defocus and ZDefocus blend traced-lens bokeh from a grid of kernels, one per part of the frame, and shift each kernel into place by a whole number of pixels. Place them at sub-pixel positions, so that a tiny change in a lens setting can no longer make pixels jump and the result sits closer to the true bokeh.

What was measured in M478 - Cinema And Vintage Lens Prescriptions, on 64x48 test images:

- `BokehKernel::quantised` rounds each kernel weight to 1/32 of the peak, and `lensBlendGatherRow` in `LensAberration.cpp` rounds each cell's shift with `lround`. A chief-ray change of about 1e-5 mm flipped one weight level, which moved the kernel's centre across a half pixel and changed a pixel by 0.0143. The Petzval 100mm reference moved by 0.0097 in blue the same way.
- Against finer meshes with sub-pixel shifts, the whole-pixel shifts alone account for 0.0255 rms and 0.221 at worst on the anamorphic image. Mesh coarseness and weight rounding account for about 0.0056 rms.
- With sub-pixel shifts the same two changes shrink to 0.0060 (most of it a real mesh repair) and 6.7e-5.
- Taking the centres from the unrounded weights is a smaller change that gives nearly the same stability, but keeps the whole-pixel error.

Where to look: `LensAberration.cpp` near line 759, its GPU mirrors in `defocus.slang` near 252 and `zdefocus.slang` near 473, and `BokehKernel.cpp` near 1455. The effect in animation (a focus pull or a moving point of light) has not been looked at, nor has the cost.

Blocked on: M294 - ZDefocus Engine Revisit, which is changing the same kernels (coarser lens cells, an exact FFT gather) and re-recording the references.

Acceptance sketch:

- A slow focus pull on small highlights shows no whole-pixel jumps, on the CPU and the GPU.
- Error against the finer reference falls on the anamorphic and Petzval images, with frame times measured before and after.
- Every per-cell traced-lens reference is re-recorded.
