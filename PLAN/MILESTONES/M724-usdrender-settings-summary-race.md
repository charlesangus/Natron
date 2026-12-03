# M724 - USDRender Settings Summary Race

`USDRenderNodeTest.ACameraOnlyEditFindsTheSettingsSummaryWithoutEvaluatingTheScene` (`Tests/Scene/USDRender_Test.cpp` ~1144-1145) failed on first try in M427 - Native Geometry Texture Painting's gates 12 and 13 under parallel load (`settingsSummaryEvaluationCount` 32 vs 31, `settingsSummaryReadCount` 20 vs 19) and passed on the serial retry. M427's code paths are no-ops in this test (no off-graph viewers exist).

Suspected race, from reading the code (unconfirmed): a settings-summary evaluation is only stored in the scope cache if USDRender's hash didn't move while it ran (`USDRender.cpp` ~960-971, `storeSettingsSummary` ~1244-1250 drops it silently). The Settings Prim menu refresh job lands separately and moves the hash (`applySettingsPrimMenu` → `populateChoices`, ~516-522). The test's `settleSettingsWorker` (~1104-1119) waits only for the settings worker, not the menu job. When the menu job lands mid-evaluation the summary is dropped, nothing re-reads it, and the next camera-only edit misses the cache and evaluates once more. Users hit the same gap: a dropped summary costs an extra scene evaluation later.

## Scope

**In:**
- Confirm the cause and fix it in the product: a summary dropped because the hash moved is re-read under the new hash (or not dropped when the move doesn't affect it), so no later edit pays for a lost evaluation.
- Make the test settle every async step it depends on (the menu job too), so its counts are deterministic.

**Out:**
- Loosening the count checks or retrying.

## Phase 724.1: Fix

- [x] M724.P1.T1 — Close the dropped-summary gap and make the test deterministic
  - files: `Engine/Nodes/Scene/USDRender.cpp` (settings worker, `storeSettingsSummary`, Settings Prim menu job), `Tests/Scene/USDRender_Test.cpp` (`settleSettingsWorker`, ~1100-1150)
  - approach: Trace every async step between the test's measured edits (worker reads, menu job, hash moves). Confirm the drop-on-hash-move path is what adds the evaluation; fix the product so a dropped summary is re-read (or kept when still valid), then make `settleSettingsWorker` wait for the menu job as `refreshSettingsPrimMenuOf` does. Record the cause in Decisions.
  - verify: `ctest -R USDRenderNodeTest --repeat until-fail:30 -j4` passes in the gate, plus the full suite.
  - size: M

## Decisions
- 2026-12-02 — Cause (implementer's trace, PM): a settings summary read for the render-settings scope was dropped silently when the node's hash moved during the read (`summarizeSettings` checks hash and scope key before keeping it); only main-thread readers asked again, so the next camera edit paid an evaluation. A dropped read now queues its time/view and the settings worker re-reads it under the new hash. Chosen over keeping it under the new hash, since a same-key check can't rule out a read from an in-between state. Menu refills that keep the chosen entry don't move the hash; any hash move outside the scope causes the drop. The test-side settle was already done on main by M697's `settleSceneJobs`. (PM default)
- 2026-12-02 — The regression test first flaked 2/30 because it snapshotted the evaluation count after the held read was released, so the background re-read could already have counted; the snapshot now happens while the read is held. Gate 2: USDRenderNodeTest repeated 40x in parallel, 0 failures. (PM)
