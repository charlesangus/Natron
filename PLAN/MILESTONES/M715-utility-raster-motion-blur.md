# M715 - Utility Raster Motion Blur

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Utility raster mode's motion blur renders one full pass per time sample, so cost is linear in samples: fine at 1 sample, slow at the 32 fast-moving objects need. The blur must be done in the shader so overlapping edges are correct, not as a post effect.

- **Lead option (user, 2026-11-30): stochastic rasterization.** Draw each moving triangle once as its swept hull over the shutter. Give each pixel sub-sample its own time, using sample-rate shading at 8x or 16x MSAA, so 32 samples take 2-4 passes over moving prims only. The fragment shader tests coverage and computes depth and attributes at that sample's time, so the depth test resolves overlaps per sample. Static prims draw once as usual. Add per-object sample counts by screen-space velocity. References: Akenine-Moller et al. 2007, "Stochastic Rasterization using Time-Continuous Triangles"; McGuire et al. 2010, "Real-Time Stochastic Rasterization on Conventional GPU Architectures".
- **Worth exploring (user): analytic time coverage.** Compute the exact time interval each triangle covers each pixel, keep the intervals in per-pixel lists in the style of order-independent transparency, and resolve visibility by depth over time. Possibly exact and noise-free, but per-pixel memory is unbounded and the resolve is complex. Reference: Gribel et al. 2011, "Analytical Motion Blur Rasterization with Compression".

Blocked on: a quality and cost measurement of the lead option against 32-sample ground truth, which decides the approach before any tasks are written.

Acceptance sketch:
- 32-sample-quality motion blur on moving prims costs a few passes, not 32.
- Overlapping moving edges resolve correctly per sample.

## Scope

**Out:**
- Post-process velocity blur, which cannot get overlaps right.
- Ray-traced time, which belongs to the GPU path tracer rather than this mode.
