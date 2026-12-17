# M749 - USDRender Settings Freshness

USDRender's settings summary (renderer, output format, overscan, Utility device) can go stale in two
ways, and this milestone closes both. First, `USDRenderRendererTest.SceneDefaultFallsBackToNatronUtilityThenStorm`
(`Tests/Scene/USDRender_Test.cpp` ~1479-1511, added by M285 - Utility Renderer AOVs, PR #513) fails
under parallel ctest load: with Natron Utility forced unavailable it still resolves
`HdNatronUtilityRendererPlugin`, then passes on the serial rerun (M286's gate run 47212644685). It
affects every gate. The summary caches never see a change in delegate availability: neither
`settingsScopeKey` nor the content-digest cache holds `RenderDelegates::sceneDefaultFallback()`'s
answer, so a summary read before the toggle can be served after it. Second,
`USDRender::storeSettingsSummary()` drops a summary when the node's hash moved during the read (a
USDRead's hash is a placeholder until its file is walked), and nothing refreshes the main-thread
readers that were given a provisional one. The output format and other summary-derived state can
then stay stale until an unrelated edit. M285 fixed the same pattern for the layer list (provisional
answers recorded per frame, corrected once a spec is cached, at most one refresh). This milestone
applies that record-and-correct approach to the settings summary. Both come from the 2026-12-03
inbox: the flaky test (natron-executor-5, 23:30) and "USDRender Provisional Settings Refresh" (09:30).

## Scope

**In:**
- A deterministic `SceneDefaultFallsBackToNatronUtilityThenStorm`: settle the settings worker after toggling `RenderDelegates::setUtilityUnavailableForFallback`, then read.
- Any real race the repro finds in the production path behind it.
- An availability generation in `RenderDelegates`, folded into every settings-summary cache key, so a summary resolved under one availability is never served under another.
- Record-and-correct for provisional settings summaries: a main-thread reader given a provisional summary is corrected when the read is dropped because the hash moved (`storeSettingsSummary` ~1231, `readGivenSettingsSummaries` ~1105). The worker reads it again under the current hash and invalidates the output metadata once, and only when the summary differs.
- Regression tests for both, and a GUI check that a USDRender fed by a freshly loaded USDRead shows the settings prim's format without any other edit.

**Out:**
- The layer-list (spec AOV) correction: already done by M285 - Utility Renderer AOVs (`settleGivenSpecLayers` ~1573).
- The primId table's provisional path (`storePrimIdTable` ~2007): it already invalidates on a hash move.
- Render settings that name no camera: M750 - USDRender Settings Without A Camera.

**Edge cases:**
- The hash moves on every read (a scene that keeps re-walking): rereads go through `_settingsSummariesRereads` on later worker jobs, which the worker defers while renders run. There is never a tight loop, and at most one output-metadata invalidation per stored summary that differs from what readers were given.
- The node is deleted or deactivated while a reread is posted: `isSettingsNodeLive` stops it, as today.
- A provisional summary that equals the read one causes no invalidation.
- A renderer chosen on the node (not Scene Default) never depends on availability, so its summary keys do not move with the generation.
- The flag is toggled while a settings read is in flight: that read's result is not stored under the new generation.

**Assumptions:**
- In production, delegate availability is fixed after `RenderDelegates::list()` first probes (`RenderDelegates.cpp` ~117-145), so the generation only moves through the test hook. It still makes the caches correct by construction if availability ever becomes dynamic.

## Decisions

- 2026-12-04 — Availability enters the cache keys, not a cache flush: a generation counter folded into `settingsScopeKey` and the `_settingsSummariesByContent` key keeps each cache honest without a global "clear all USDRender caches" call. A flush would have to reach every node and races in-flight reads.

## Phase 749.1: Fresh settings summaries

- [x] M749.P1.T1 — Make the Scene Default fallback test deterministic and re-resolve on availability changes
  - files: `Engine/Nodes/Scene/RenderDelegates.cpp`, `Engine/Nodes/Scene/RenderDelegates.h` (~104-125), `Engine/Nodes/Scene/USDRender.cpp` (`settingsScopeKey` ~640, `summarizeSettings` ~898-985, `appendNodeContentHash` ~1736-1770), `Tests/Scene/USDRender_Test.cpp` (`SceneDefaultFallsBackToNatronUtilityThenStorm` ~1479, `USDRenderRendererTest::TearDown` ~1358)
  - approach: first reproduce. Run `USDRenderRendererTest.SceneDefaultFallsBackToNatronUtilityThenStorm` with `--gtest_repeat=200` while 3-4 other test binaries run in parallel, and find which path serves Natron Utility after the flag is set. Candidates: a summary from `_settingsSummariesByScope` or `_settingsSummariesByContent`, whose keys ignore availability; a node hash computed before the toggle (`appendNodeContentHash` ~1765 calls `sceneDefaultFallback()`, but the hash is not recomputed when the flag flips); a settings or menu job still running across the toggle. Then fix production: add `RenderDelegates::availabilityGeneration()` (an atomic bumped by `setUtilityUnavailableForFallback` when the value changes). Fold it into `settingsScopeKey`'s hasher and the `_settingsSummariesByContent` key whenever the node's renderer is Scene Default. Do not store a summary whose read began under an older generation. When the generation moves, make sure each USDRender's node hash and output metadata are invalidated: on the main thread, walk the project's USDRender nodes from the setter's caller in tests, or have `getSettingsSummary` compare a remembered generation. Then fix the test: after `setUtilityUnavailableForFallback(true)` and again before `false`, call `settleSceneJobs()` and `USDRender::waitForSettingsReads()` on each node, so no read straddles the toggle. Restoring the flag stays in `TearDown`. Wait on real conditions only, never a longer sleep. Keep the test's assertions as they are.
  - verify: `USDRender_Test --gtest_filter='USDRenderRendererTest.SceneDefault*' --gtest_repeat=200` run 4 times in parallel, alongside the full ctest in another shell, with `grep -c FAILED` = 0 on every log. Also a new test, `USDRenderRendererTest.AvailabilityChangeReResolvesSceneDefault`, which resolves Scene Default on one node (Natron Utility), flips the flag, settles, and gets Storm from the same node. The whole `USDRender_Test` binary passes.
  - size: L

- [x] M749.P1.T2 — Correct provisional settings summaries dropped by a hash move
  - files: `Engine/Nodes/Scene/USDRender.cpp` (`getSettingsSummary` ~988-1057, `postSettingsRead` ~1059-1103, `readGivenSettingsSummaries` ~1105-1149, `rereadSettingsSummary` ~1152, `storeSettingsSummary` ~1231-1270), `Engine/Nodes/Scene/USDRender.h` (~428-445, members ~556-582), `Tests/Scene/USDRender_Test.cpp`
  - approach: mirror M285's `_specLayersGiven` / `settleGivenSpecLayers` (~1573) pattern for summaries. Today `storeSettingsSummary`'s `!nodeAtHash` branch, and `readGivenSettingsSummaries`'s "given under a hash the node left" branch, erase the `GivenSettingsSummary` and nothing tells the readers. Instead, move it into a per-frame record of what main-thread readers hold (keyed by time and view, not hash; kept when a posted read is dropped), and call `rereadSettingsSummary(time, view)` so a later worker job reads under the current hash. When a summary is stored under the node's current hash and a record exists for its frame, compare. If they differ, queue one `invalidateOutputMetadata()` (as the existing `differs` path does), then erase the record. Bound the record map like the others (`kMaxSettingsSummaries`). Add a test hook only if the existing `setSettingsScopeStoreHookForTesting` (USDRender.h ~235) cannot move the hash mid-read. The natural repro is a USDRead whose file is walked by the read itself. Comments follow the project's comment policy.
  - verify: new test `USDRenderNodeTest.AProvisionalSettingsSummaryIsCorrectedWhenTheHashMovesDuringTheRead`. A USDRead of a scene whose active settings prim asks for a resolution different from the project format; ask `getSettingsSummary` on the main thread before the worker read completes (provisional = project format); move the hash during the read (hook, or a fresh USDRead walk); `settleSceneJobs()`; then the main-thread summary and the node's RoD equal the prim's resolution. Also check that the output metadata was invalidated at most once more than without the move (count with a test counter or the existing `settingsSummaryReadCount()`), and that an unchanged summary causes no invalidation. Run it with `--gtest_repeat=50` under parallel load and grep FAILED = 0.
  - size: L

- [x] M749.P1.T3 — GUI check that a loaded USDRead's settings format reaches the viewer
  - files: `Tests/gui/m749_usdrender_settings_refresh.py`, a small `.usda` fixture under `Tests/fixtures/` (settings prim at 320x180, camera, one mesh; reuse an existing USDRender fixture if one fits)
  - approach: under the Xvfb harness (`Tests/gui/guitest.py`, as `Tests/gui/m285_utility_aovs.py` uses it), create USDRead on the fixture and USDRender, connect, view USDRender, and wait for renders to finish by polling the viewer's state, not with fixed sleeps. Make no other edit, then check that the viewer's displayed format and RoD are 320x180, not the project format. Repeat after File → reload of the project with the same graph. Save one screenshot of the viewer showing the format.
  - verify: the script passes in a remote gate's `--gui` run; the screenshot shows the 320x180 frame.
  - size: M

**Verification gate:** PR CI green. A remote gate passes the full ctest and `--gui` with `m749_usdrender_settings_refresh.py`. `USDRender_Test --gtest_filter='USDRenderRendererTest.*:*ProvisionalSettingsSummary*' --gtest_repeat=100` under parallel load in the gate or locally shows 0 FAILED lines. The screenshot is sent to the user.
- **Root cause and gate (2026-12-16, PM):**
  - **Cause of the flaky test:** the settings-summary caches never knew when delegate availability changed. The per-hash, content and scope caches were all affected, and the node hash only folded in the fallback once the scope was known. A read from before the toggle, or one straddling it, was served afterwards.
  - **Fix:** `RenderDelegates::availabilityGeneration()` is now part of the scope key, the digest and the content hash whenever Scene Default is in use. When the generation moves, the stored summaries are dropped and the hash is refreshed on the main thread.
  - **Gate:**
    - Gate 1 (49893260458, 937968a252; one link OOM rerun): ctest 1412/1412, `^USDRenderRendererTest$` ×30 with 0 FAILED, m253 and m748 pass.
    - The GUI script needed three fixes: warnings were counted as errors, it reopened `.ntp` instead of `.ntpz`, and the test scene rendered black. A control run on a pre-M749 build (49918733291) was black too, so it was not a regression.
    - With a mesh-card fixture modelled on m822, GUI run 4 passed 27/27 at d2af633b57. The screenshot was sent to the user.

Shipped: PR #689 squash-merged as 844907e210 on 2026-12-17.
