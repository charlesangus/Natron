## Pending

- **2026-12-23 · flake · refs M908** — from natron-executor-1. M735 - UV View Display phase-1 gate (run 51502280091, 6c9987647d): USDRenderMoonRayTest failed in shard 2 (108 s, "{sendFailed} Message send from computation failed for ProgressiveFrame"), passed on retry; the branch does not touch MoonRay or USDRender.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M893 - Volume Look In USDVolumeMaterial PR CI (run 51475635536, 079ef3430b): passed only on retry: NatronUtilityGoldenTest, ParticleGpuBirthTest, ParticleSolverGpuGraphTest, USDRenderMoonRayTest (refs M908).
- **2026-12-23 · flake · refs M906** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 2 (run 51489629412, 907fb0ead8): NatronUtilityRasterPart4 passed only on retry.
- **2026-12-23 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 1 (run 51478112986, e43571ed4c): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (36.3 s), passed on retry.

### 2026-12-23 change-request (refs M916)
F52 - Geometry Groups And Cleanup main-sync gate (run 51481208742, a76449ca6b) hit the runner link OOM again: `collect2: fatal error: ld terminated with signal 9 [Killed]` linking Tests/Tests. Rerun --failed.

### 2026-12-23 change-request (refs M916)
M874 - GeoAttribDelete Node gate1 (run 51482722432, 5d653fdc29) hit the runner link OOM: `ld terminated with signal 9` linking Tests/Tests. Rerun --failed.
- **2026-12-23 · flake · refs M906** — from natron-executor-5. M785 - Viewer Surface Snapping gate 5 (run 51469072339, bf2f223a59): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (42 s) and failed again on rerun; unrelated to the change.

### 2026-12-23 change-request (refs M906)
Tests/gui/m404_geo_solver.py on the M873 - Solver Re-Solve On Node Delete repro gate (run 51482684504, d95817a128): `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` (1.03 s) and `[seek] the GUI thread never stalls for 100 ms or more` (106.0 ms) failed — runner-timing flakes, unrelated to the change. Also `[edit] the scene view shows frame 10` failed from a test race (asked_ms taken after the edit's resync); fixed in the M873 lane.

### 2026-12-23 change-request (refs M779)
Follow-up from M779 - USD Light Filters: Storm, Cycles and Nucleon Utility ignore USD light filters entirely (probe table in M779's Decisions, gate run 51472111798). New milestone(s) wanted: light-filter support per delegate where the renderer can express it (Cycles light groups/falloff nodes, Storm barn-door/decay approximation, Nucleon Utility in-tree), so the USDLightFilter node's warning can shrink.

### 2026-12-23 change-request (refs M906)
M779 - USD Light Filters gate2 (run 51472111798, ee1d2760b8): USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory and SceneGizmoDragTest.DraggingAnArrowSetsTranslateAsOneUndoableEdit failed then passed on retry. USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed both attempts (1.119 s vs < 1 s), under investigation on the lane.

### 2026-12-23 change-request (refs M906)
F52 - Geometry Groups And Cleanup main-sync gate (run 51481208742, a76449ca6b): USDRenderMoonRayTest failed then passed on retry.

### 2026-12-23T23:47:13-05:00 — change-request
- refs: M1029, M1026
- From M1028 - ICC Engine (code 09609b366c). For M1029 - Monitor Profiles and M1026 - Print Preview And Soft Proof: (1) `ViewerGpuProcess::_pipelines` never evicts, so every new proof or monitor cube keeps its GPU textures; bound the pipelines that have a tail. (2) `Gui/SceneViewport.cpp` builds its own display pipeline and cannot take a `DisplayTail` yet. (3) OCIO's ICC `FileTransform` maps XYZ D65 to device in the forward direction. (4) HDR views are not refused by `getDisplayProcessor` with a tail; the proof UI must decide. (5) Only M1026: `IccTransform::distance` and the distance cube take a black point compensation option; without it, every black deeper than the ink reads as out of gamut, so choose the gamut warning's default.

### 2026-12-24T04:50:00Z — info
- refs: none
- Flake: `USDRenderMoonRayTest` failed once and passed on ctest's retry in the remote `fast --tests` gate of M952 - Kernel Function Catalogue (run 51503333554, shard 2, branch milestone/m952-kernel-function-catalogue at 1fd3bb32bd). The milestone touches only the kernel catalogue and parser, nothing in MoonRay or USD rendering. File it under the current flakes milestone.
