## Pending
### 2026-12-30 — test-failure: USDRenderMoonRayTest.RerunIsIdentical flips between two values at one pixel
- type: change-request
- refs: none (flake; from natron-executor-7's F56 - Delegate Render Fixes batch 1 gate)
- Gate run 52684947827 (release, integration/f56-batch1 37f2b16e11) failed `USDRenderMoonRayTest.RerunIsIdentical` on both attempts (`Tests/Scene/USDRenderMoonRay_Test.cpp` ~1313/1317, 3 differing values). Both attempts differ at the same pixel (index 1864, pixel 466), and only two values ever appear: first attempt 0.0691 then 0.0493, ctest rerun 0.0493 then 0.0691. So each render independently lands in one of two discrete states, not a first-vs-second-render difference. A read-only trace found nothing in the batch (M426, M945, M971, M995) that touches this scene (two unbound implicit Cubes, a DistantLight, a DomeLight, 32x32); the M252 - MoonRay Rendering decision of 2026-11-03 already notes single-machine MoonRay final renders are progressive-only with atomically summed overlapping passes. Suggested diagnosis: read MoonRay's per-pixel weight/sample-count AOV for both renders; if they differ at that pixel the read-back takes a frame whose last pass overshot or hadn't finished, and the fix is in `HydraRenderImpl.cpp`'s completion wait (`moonRaySamplesOf` ~554-583, convergence waits ~4457/~4618) or in hdMoonray stopping exactly at the sample target. Not loosening the tolerance.

### 2026-12-29 — follow-up: superseded cooks erase a standing failure
- type: change-request
- refs: none (new milestone; found in M1160 - Curve Cook Test Flakes)
- Found in M1160 - Curve Cook Test Flakes. When a curve node's cook is cancelled because its own expression flipped validity, `runJob` replaces the key's recorded failure with the cancel, so that key may never reach a standing failure and the node can keep retrying across flips. Possible change: keep the running cook when the current key's failure already stands, instead of cancelling it. This changes how superseded cooks are handled in `CurveNetCookScheduler.cpp`; worth a small milestone in F32 - Curve Networks or after it ships.

### 2026-12-30 — main: network nodes refuse kernel graph builders
- type: change-request
- refs: none
- `NetworkNode::refusesInputNode()` (`Engine/Nodes/Network/NetworkNode.cpp` ~1337, from F35 - Pyro, 895548222d) refuses, on a network-kind input, any network-kind upstream that is not a `NetworkNode`. Builders that expose network ports (`KernelGroup`, the geometry kernel graph) are `NodeGroup`s, so on main a geometry kernel graph likely can't feed a geometry network node. Found in F32 - Curve Networks, where it broke a Curve Kernel Graph feeding the Curve Viewer; F32 fixes it by accepting any `NetworkPorts` upstream, which reaches main when F32 ships. If main needs it sooner, cherry-pick that change with a geometry gtest.

### 2026-12-30T10:00:00-05:00 — change-request
- refs: M1168
- Add to M1168 - Gate Flakes Round 5's Sightings and cover it in the scan (from natron-executor-networked-1's M1100 - Correct Four Lens Files, PR CI run 52662825529, debug, job 163030498810):
- `ProgressiveRenderTest.AMoonRayRenderPublishesOnlyPassesThatCarryANewImage` (`Tests/Scene/ProgressiveRender_Test.cpp:2860`): 3 values differ between the final frame and the one-shot render, e.g. value 2036 is 0.13867 against 0.14911. Passed on retry. Possibly related to the `USDRenderMoonRayTest.RerunIsIdentical` entry (also 3 values at one pixel); not checked.
- `PyroCollisionTest`: timed out at 300 s, then passed alone in 82 s, 34 s of it in `StepWithAColliderGpuMatchesCpu`.
- `Filters/NativeTransformGpuFilterTest`: timed out at 310 s, then passed alone in 94 s.
- The two timeouts look like load on the runner while tests run in parallel; that is not confirmed.
