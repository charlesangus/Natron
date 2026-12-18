# M934 - LensFlare GPU Depth Visibility

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

From natron-executor-6, M467 - LensFlare GPU Ghosts, user decision 2026-12-15 (change-request). Feature: F31 - Lens Flares, or after it lands.

When LensFlare's Depth input is connected (USD-light occlusion from M470 - LensFlare From USD Lights, read on the host in `Engine/Nodes/Image/LensFlare.cpp` ~1754-1785), keep the node on the GPU: read the depth image in the same region and compute each light's visibility in a kernel, instead of refusing GPU placement. M467 refuses the GPU when Depth is in use (`canRenderOpOnGpu`, `NoGpuPath`). The prepare hook from M826 - Raster In The Region Recorder (`prepareOpGpu`) runs before recording, and the aperture inputs already read on the GPU through `getOpGpuInputRoI`/`Layer` (M467.P3.T4).

Acceptance sketch:
- LensFlare with Depth connected is placed on the GPU and matches the CPU result.
- No `NoGpuPath` refusal remains for Depth.

## Scope

**In:**
- A GPU kernel computing each light's visibility from the depth image read in the same region.
- Removing the Depth refusal from `canRenderOpOnGpu`.

**Assumptions:**
- Unconfirmed: the file path `Engine/Nodes/Image/LensFlare.cpp` is where LensFlare lives; check when elaborating.
