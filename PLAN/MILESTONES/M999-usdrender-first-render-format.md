# M999 - USDRender First Render Format

A USDRender rendered right after its graph is built writes a picture of the format its render settings name, not of the project format. From natron-executor-5's inbox entry of 2026-12-22, found in M567 - USD Light Linking (run 50873896326): the first PNG from each Write was 1920x1080 with the 480x270 picture in a corner. Read from the code, not checked on main: `USDRender::outputFormat` (`Engine/Nodes/Scene/USDRender.cpp` ~2134) answers the project format until the node's settings summary has been read, and `getSettingsSummary` (~1272) on the main thread returns a provisional summary (the project's format) while the settings worker reads the real one off-thread. It hits scripted and command-line renders, where nothing looks at the node before the render.

## Scope

**In:**
- A test that renders a USDRender as the first thing a script does after building its graph and checks the output format.
- Reading the settings before the format is answered when a render, metadata or RoD query comes from outside the GUI's lazy refresh.

**Out:**
- The viewer's responsiveness: the GUI keeps the provisional summary while the worker reads (the main thread must not block there).
- Changing which format a settings prim names.

**Edge cases:**
- Settings reads need the scene evaluated; a blocking read must be cancellable and must not deadlock the worker (`_settingsWorker`, `postSettingsRead` ~1345).
- Both `getPreferredMetadataAt` (~2170) and `getRegionOfDefinition` (~2187) must agree, and the cached metadata must refresh when the real summary arrives.

**Assumptions:**
- Confirmed in code (main 93424c738d): the provisional summary path at ~1312-1331 and the project-format fallback in `outputFormat`. Unverified: that the bug reproduces on main and which entry point a script render takes (`renderNodePlanesDirect` vs a Write in a script).

## Phase 999.1: Reproduce and fix

- [x] M999.P1.T1 — Failing test: the first Write render has the settings' format
  - files: `Tests/Scene/USDRender_Test.cpp`, `Tests/Scene/RenderSettingsTestUtils.h` (`configure()`), with a blocking Write render modelled on `Tests/RenderOutput_Test.cpp` or `Tests/BlockingRenderIdle_Test.cpp`
  - approach: project 640x360, settings prim 320x180. Create the USDRead, settings node and USDRender, then connect a Write to the USDRender on the main thread (connecting caches metadata, as a script does: `NodeInputs.cpp` ~1095). With no `waitAllIdle`/`settleSceneJobs`, render frame 1 blocking through `startWritersRendering(eRenderModeBlocking, ...)` so the frame is set up on a render thread; not `renderNodePlanesDirect` from the gtest main thread. Read the file back and assert 320x180; also assert a metadata-cache probe right after the connect so the failure shows the cause. A second case with no settings prim pins the 640x360 fallback.
  - verify: on main the first case writes 640x360 because the render thread hit the provisional NodeMetadata cached at connect.
  - size: M
- [x] M999.P1.T2 — Never cache NodeMetadata or RoD derived from a provisional answer
  - files: `Engine/EffectInstance.h`/`.cpp` (new `markActionResultsProvisional()` and a thread-local beside `computingProvisionalComponents` ~148; `getMetadataAttempt` ~9578-9586; `getRegionOfDefinition_public` ~6490-6528), `Engine/Nodes/Scene/USDRender.cpp` (`getSettingsSummary` ~1374)
  - approach: copy the components pattern (save the outer flag, clear, derive, OR it back so a downstream Write is not cached either). Skip `setMetadataResult`/`setRoDResult` when set, leaving `*validated` alone. USDRender calls the mark next to `markOutputMetadataProvisional()` wherever it returns a provisional summary. Keep the queued `invalidateOutputMetadata` on arrival; no change to `isBackground()` or the worker.
  - verify: T1 passes; `USDRenderSetupReuseTest`, `USDRenderAovTest.*` and the OFX metadata tests stay green; `Tests/gui/m749_usdrender_settings_refresh.py` stays green.
  - size: M
- [x] M999.P1.T3 — Rewrite the test that pinned the caching
  - files: `Tests/Scene/USDRender_Test.cpp` (`AProvisionalSettingsSummaryIsCorrectedWhenTheHashMovesDuringTheRead` ~1433)
  - approach: ~1479 becomes `ASSERT_FALSE(isRodCached(givenHash)) << "a provisional RoD was cached"`; the two "cached provisional RoD was not dropped" checks become "the RoD asked after the read is 64x32"; the hash-move half stays. `USDRenderAovTest.AProvisionalLayerAnswerIsCorrectedOnceTheSettingsAreRead` goes through the unchanged components path.
  - verify: the gate's ctest passes.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui Tests/gui/m749_usdrender_settings_refresh.py`, PR CI green. Not applicable: GUI bench.
- 2026-12-29 (opus consultant, natron-executor-7) — Provisional USDRender answers are kept out of the EffectInstance actions cache (a thread-local mark like `markComponentsProvisional`) instead of being read synchronously on background apps. The planned `isBackground()` switch is true in gtest apps and false in a GUI app, so it would break the main-thread provisional tests and still leave GUI-script Write renders wrong. The cause: connecting a Write caches the provisional NodeMetadata/RoD on the main thread (`NodeInputs.cpp` ~1095 → `getMetadataAttempt` ~9572-9586), the render thread's snapshot reads that entry under the same hash (`ParallelRenderArgs.cpp` ~2482), and the correction is queued to a main thread the blocking render keeps busy. Watch the m749 script for repaint churn, since the main thread now re-derives while the summary is provisional.
- 2026-12-29 (natron-executor-7) — P1 committed as 648acacd4a. Also skips caching in `getTimeInvariantMetadata` (USDRender derives it through `getPreferredMetadataAt`), and adds `EffectInstance::hasMetadataInCache` for T1's probe. `deriveOutputMetadata` (~2520, prim-id table missing) does not take the new mark yet; for the review to weigh.
- 2026-12-30 — Review r2 on #892 (1 medium): getMetadataOverRange no longer caches a range summary built from provisional per-frame answers; fixed in 71e0f96c01 with test ARangeSummaryOfProvisionalAnswersIsNotCached. Round closed; full gate g4 (7690828b09) was green, the fix needs a re-gate.
