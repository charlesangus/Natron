## Pending

### 2026-12-24 change-request (refs M916)
M294 - ZDefocus Engine Revisit gate22 (run 51500576661, 0bfdd27a61) hit the runner link OOM (`ld terminated with signal 9` linking Tests/Tests). Rerun --failed.

### 2026-12-24T01:11:27-05:00 — info
- refs: none
- Flaky test, seen at the M478 - Cinema And Vintage Lens Prescriptions gate (run 51496740466, fast, 7b2e54e89e): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed at USDRenderMoonRay_Test.cpp:3517 and passed on the serial retry. That branch touches no USD code. For the current flakes milestone.
