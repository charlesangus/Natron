## Pending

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
