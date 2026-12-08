# M826 - Raster In The Region Recorder

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Gives the engine's GPU region recorder (`runGpuRegion`, `Engine/GpuRegionTask.{h,cpp}`) raster capability. A region member can then record M472 - GPU Raster Pipelines draws (an RGBA32F additive attachment, `drawIndexedIndirect`) inside the region's own submission, ordered after upstream GPU work such as a GPU-resident aperture image input. This revisits M472's queue split. Draws record only through an opt-in raster context (`GpuRecordContext::createRaster`) on the graphics queue, while region segments record on compute contexts (user decision of 2026-11-19 in M472's Decisions). The design must also let a member submit mid-region and read results back. LensFlare reads its per-ghost preprocess statistics (`recordLensFlarePreprocess`, then `lensFlarePreprocessStats` and `selectGhosts`) back once per light. Alternatively, the design shows how such a node avoids the readback. The node hook is an opt-in custom GPU render for Point and generator ops in `StagedImageEffect` (`Engine/Nodes/Image/StagedImageEffect.{h,cpp}`). Today its `canRenderOnGpu` and `renderGpu` are FINAL, and `ImageNode<OP>`'s `gpuOp()` gives only a `GpuOpRef` kernel for Point and Composite ops, so a generator op cannot record custom GPU work. The first consumer is LensFlare in F31 - Lens Flares: M467 - LensFlare GPU Ghosts' P3.T1 is blocked on this milestone (user decision 2026-12-07, option B: GPU placement through the region recorder). Origin: inbox entry 2026-12-07T09:00:00Z.

Blocked on: a design and research pass on the engine scheduler (`Engine/RenderScheduler.cpp`, `Engine/GpuRegionTask.cpp`: segments, `submitChain`, the strip path) and M472 - GPU Raster Pipelines' code (`Engine/Gpu/GpuRecord.{h,cpp}`, `GpuRaster.{h,cpp}`, `GpuPipelineCache`). The pass sets out the compute/raster queue-split trade-offs and how a mid-region submit and readback fits the region's record-then-submit chain. The user's choice between the queue-split options must then be recorded.

Acceptance sketch:
- A Point or generator op opts into a custom GPU render through `StagedImageEffect` and records both dispatches and draws into the region's work. Nodes that do not opt in keep their FINAL path and their behaviour unchanged.
- A region holding a raster member renders in one region run, ordered after its upstream GPU members, with no CPU round-trip of its inputs. Existing compute-only regions keep their current submission and overlap. GPU suites and region benches do not regress.
- A member can ask for a mid-region submit and host readback of a small buffer, with abort still polled and stops still fast, or the design shows a documented route by which LensFlare's preprocess avoids it. LensFlare's per-light statistics then reach `selectGhosts` either way.
- On a device without a graphics-capable family or `rasterFloatBlend`, a raster member is refused by `canRenderOnGpu` and renders on the CPU, counted with its reason.
- A gtest runs a two-member region on lavapipe, a compute member feeding a raster member that draws additively, and matches a CPU reference. Abort during it returns within 1 s.
- M467 - LensFlare GPU Ghosts' P3.T1 can be implemented on the result with no further engine change.

## Scope

**Out:**
- LensFlare's own GPU ghost rendering: M467 - LensFlare GPU Ghosts (P3.T1).
- Raster contexts outside the region recorder (the Utility tracer, particles), which keep their own contexts.

## Decisions

- 2026-12-07 — Queue model B: a region with any raster member records wholly on the graphics queue; compute-only regions keep the async compute queue (user, 2026-12-07). The readback model (R1/R2/R3) is still open.
- 2026-12-07 — Readback model R2: LensFlare's ghost preprocess (cull, divisions, grid fit) runs before the region records — CPU or its own small GPU submission — cached per light direction; no mid-region sync point. Checked: preprocess reads only knobs and light direction; the optional Ghost Aperture and Starburst Aperture image inputs feed only the raster and starburst passes, so R2 holds whether LensFlare heads a region or sits inside one behind a GPU-resident aperture input (user, 2026-12-07).
