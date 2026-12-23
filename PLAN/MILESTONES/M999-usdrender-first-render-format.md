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

- [ ] M999.P1.T1 — Failing test: the first render has the settings' format
  - files: `Tests/Scene/USDRender_Test.cpp`, `Tests/Scene/RenderSettingsTestUtils.h` (read, `configure()`)
  - approach: with a project format differing from the settings prim's resolution (project 640x360, prim 320x180), create the USDRead, settings node and USDRender, and with no GUI access and no `waitAllIdle`, render through the same entry a script's Write uses (`renderNodePlanesDirect` or a Write node render in a new test). Assert the output format and RoD equal the prim's 320x180. Also a second case of a render with no settings prim (project format) to pin the fallback.
  - verify: the first case fails on main with the project format.
  - size: M
- [ ] M999.P1.T2 — Read the settings before answering the format
  - files: `Engine/Nodes/Scene/USDRender.cpp` (`getSettingsSummary` ~1272, `outputFormat` ~2134, `getPreferredMetadataAt`, `getRegionOfDefinition`)
  - approach: in `getSettingsSummary`, when called from a render thread or a non-GUI main thread (no viewer waiting: `getApp()->isBackground()` or a render thread), read the summary synchronously instead of returning the provisional one, as the worker would (`readGivenSettingsSummaries`); keep the provisional path for the interactive main thread. Make the metadata hash change when the real summary arrives so the first answer is not cached.
  - verify: the T1 test passes; `USDRenderSetupReuseTest` and the settings-refresh GUI script `Tests/gui/m749_usdrender_settings_refresh.py` stay green.
  - size: L

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui Tests/gui/m749_usdrender_settings_refresh.py`, PR CI green. Not applicable: GUI bench.
