# M1046 - Renderer Data Files

Let a renderer describe itself in a JSON file, so a studio or vendor improves its support without rebuilding the app. The file fills the same `RendererTraits` and settings tables the bundled renderers fill in C++. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

File lookup: `natronRenderer.json` in the plug-in's resource folder, or `<plug-in type name>.json` in a folder listed in `NATRON_RENDERER_PATH`. The environment folder wins, whole file.

## Scope

**In:**
- A versioned schema, a loader, a reference page and a data file for the test renderer.
- Conventions: depth, normals, id offset, highlight cap, implicit-surface tessellation, engine thread rules.
- Progress: the stat names holding samples, target and percentage.
- AOV names and layouts, volume limits, settings namespaces and samples key.
- Settings page: groups, labels, order, menus, ranges and enabling conditions, as `RenderSettingsKnobs::Curated` holds them.
- USDRenderGeometrySettings: the primvars each setting writes for this renderer.

**Out:**
- Shader manifests and texture inputs: M1047 - Shader Nodes From Data and M1048 - MaterialX Projection And Volumes.
- Custom code in a data file. Deep output, log capture and process handling need a C++ adapter.
- A settings editor for the files.

**Edge cases:**
- An invalid file (bad JSON, unknown schema version, wrong type) is ignored whole: the renderer falls back to generic support, and USDRender, USDRenderSettings and the viewer show a warning with the file, the key and the reason.
- An unknown key gives a log line only, so newer files still load.
- A setting key the plug-in doesn't declare is still sent, as curated MoonRay scene variables are today.
- A project saved with a renderer that isn't installed keeps today's behaviour.
- A data file for a bundled renderer is ignored with a log line.

**Assumptions:**
- Unconfirmed: bundled renderers ignoring data files is what users want; it keeps their tested behaviour fixed.
- Files are read once at start-up; editing one needs a restart.

## Phase 1046.1: Schema and loader

- [ ] M1046.P1.T1 — Schema and loader for renderer data files
  - files: `Engine/Nodes/Scene/Renderers/RendererDataFile.{h,cpp}` (new), `Tests/Scene/RendererDataFile_Test.cpp` (new), `Engine/CMakeLists.txt`, `Tests/CMakeLists.txt`
  - approach: a pure function from bytes to traits and a `Curated` table, or an error naming the key path. Use Qt's JSON as `ShaderManifest.cpp` does, inside `FpTrapGuard`. `"schema": 1` is required. Reuse `RenderSettingsKnobs::validateGroups()`. No file lookup here.
  - verify: gtest — a file with every key round-trips to the expected structs; each malformed case gives an error naming its key; an unknown key loads.
  - size: L

- [ ] M1046.P1.T2 — Find the files and build integrations from them
  - files: `Engine/Nodes/Scene/Renderers/RendererIntegration.cpp`, `Engine/Nodes/Scene/RenderDelegates.cpp`, `Tests/Scene/RendererDataFile_Test.cpp`
  - approach: find a plug-in's resource folder through `PlugRegistry` without loading it, then apply `NATRON_RENDERER_PATH` in order. Store the error on the generic integration, so its session adds it to the warnings.
  - verify: gtest — the environment folder overrides the plug-in's file; a broken file gives generic traits plus the warning on USDRender; a bundled renderer's file is ignored.
  - size: M

## Phase 1046.2: Use the data

- [ ] M1046.P2.T1 — Generic session reads progress and settings from the file
  - files: `Engine/Nodes/Scene/Renderers/RendererSession.cpp`, `Engine/Nodes/Scene/RenderSettingsKnobs.cpp`, `Tests/TestRenderer/natronRenderer.json` (new), `Tests/Scene/GenericRenderer_Test.cpp`
  - approach: the generic progress hook reads the stat names the file gives, and the viewer's Max Samples drives the file's samples key. `curatedFor()` returns the file's table. Write the test renderer's file for its odd mode, and replace the odd-mode tests' hand-registered integration with it.
  - verify: the odd-mode tests pass from the file alone; the viewer shows samples counting to the target; the settings page has the file's groups, labels and menu.
  - size: M

- [ ] M1046.P2.T2 — Geometry settings write a renderer's primvars from the file
  - files: `Engine/Nodes/Scene/USDRenderGeometrySettings.cpp`, `Engine/Nodes/Scene/Renderers/RendererIntegration.h`, `Tests/Scene/USDRenderGeometrySettings_Test.cpp`
  - approach: `buildGroups()` (`:130`) lists Cycles and MoonRay primvars per setting. Move those names into the integrations, and have the node author the union over every installed renderer. The file maps a setting's script name to primvar names and a value kind (bool, inverted bool, int, float). Authored output for Cycles and MoonRay must not change. Tooltips keep naming only bundled renderers.
  - verify: existing tests pass unchanged; Holdout on a sphere authors the test renderer's primvar as well.
  - size: M

## Phase 1046.3: Documentation

- [ ] M1046.P3.T1 — Reference page for adding a renderer
  - files: `Engine/Nodes/Scene/docs/adding-a-renderer.md` (new), `Engine/Nodes/Scene/docs/USDRender.md`
  - approach: cover the three levels (plug-in only, data file, C++ adapter), installing a plug-in on `PXR_PLUGINPATH_NAME`, a table of every key with its default, a complete example, and what the generic level can't do. Say that a plug-in must be built against the same USD version. Name no other host application.
  - verify: a gtest loads the page's example file without errors, and checks that every key the loader knows appears on the page.
  - size: M

**Verification gate:** a remote `fast` gate with `--tests` and `--gui` is green; the test renderer renders correctly in USDRender and the viewer from its plug-in folder and data file alone, with no line of Engine or Gui code naming it.

## Decisions

- 2026-12-24 — File location (user, accepted default): beside the plug-in's `plugInfo.json`, or in an environment-variable folder, which wins.
- 2026-12-24 — An invalid file is ignored whole with a warning on the node (user, accepted default), so a renderer never runs on half its settings.
