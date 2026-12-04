# M747 - Provisional AOV Layer Test Race

`USDRenderAovTest.AProvisionalLayerAnswerIsCorrectedOnceTheSettingsAreRead` (`Tests/Scene/USDRender_Test.cpp` ~3582) fails intermittently: M746 PR CI run 47266526849 attempt 2 failed it on the first run and on ctest's rerun, while attempt 1 of the same SHA passed. Failure output: settled layers `{depth, primId, rgba}`, expected `CryptoObject00`; active renderer `HdNatronUtilityRendererPlugin`; active settings prim `/Render/rendersettings`; "layer refreshes since the provisional answer: 0". The test came in with M285 - Utility Renderer AOVs. Found 2026-12-04 by bosley-executor-2.

## Scope

**In:**
- Find why the settings-derived layer list is not applied (zero refreshes after the provisional answer) and fix the cause: in the product if a user could keep a stale provisional layer list, in the test if it reads before a legitimate async step settles.

**Out:**
- Loosening the checks or adding retries.

## Phase 747.1: Fix

- [ ] M747.P1.T1 — Make the provisional-layer correction deterministic
  - files: `Tests/Scene/USDRender_Test.cpp` (USDRenderAovTest), `Engine/Nodes/Scene/USDRender.{h,cpp}` (provisional layer answer, settings-summary job, layer refresh)
  - approach: Trace the provisional layer answer → settings read → layer refresh path; find what can skip or delay the refresh; fix it.
  - verify: gate with `--repeat-test '^USDRenderAovTest$':40` and no failures.
  - size: M

## Decisions
