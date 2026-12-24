## Pending

- **2026-12-23 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 1 (run 51478112986, e43571ed4c): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (36.3 s), passed on retry.
- **type:** change-request
  **refs:** M916
  **from:** natron-executor-2, 2026-12-23
  **body:** PR #774 (M755 - MoonRay Image-Driven Refinement) CI run 51417247362: "Build · release" linking Tests/Tests failed with "ld terminated with signal 9 [Killed]" (runner OOM, M916 - Tests Link Runner OOM). Re-ran failed jobs.

- **2026-12-23 · test failure · refs M779 · from natron-executor-6**
  M779 - USD Light Filters gate (run 51425533803, 409a1382ed): `USDLightFilterDelegates` (MoonRay ignores filterLink) and `USDLightTest` (:751, light:filters not authored) failed including the rerun; `USDRenderMoonRayLooksTest` timed out and passed on retry. A fixer is on the two failures in the lane.

### 2026-12-23 change-request (refs M779)
M779 - USD Light Filters gate1 (run 51460612372) failed in Dev image: check_manifest_drift.sh found moonray_lightfilters.json source commit 13cc6efb7571 instead of the pinned openmoonray 2a77213e0eb9. Stamp fixed on the lane; no test ran.

