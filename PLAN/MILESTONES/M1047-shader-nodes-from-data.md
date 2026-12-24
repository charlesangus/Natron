# M1047 - Shader Nodes From Data

Let a renderer's data file bring its own shader nodes. A file can point at a shader manifest and layout in the JSON format Cycles and MoonRay already use; the shaders then appear as nodes, and the material builder's Output node gains that renderer's terminals. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

## Scope

**In:**
- Shader targets registered at run time: type table, conversions, colour, label and menu group.
- Output terminals and material settings per registered target.
- An optional preview mapping for the renderer's surfaces.
- Material builder presets supplied by the renderer.

**Out:**
- Built-in MaterialX translation to a new renderer's native shaders; a renderer that takes MaterialX reads the `mtlx` output itself (user, 2026-12-24).
- Building nodes from USD's shader registry with no manifest (user, 2026-12-24).
- Generating manifests for third-party renderers.

**Edge cases:**
- A target name or node id already taken is an error in the data file, reported as M1046 - Renderer Data Files reports others; the bundled target wins.
- A project using a renderer's shaders opens where that renderer isn't installed: no link or value may be lost on save. M1047.P2.T2 covers it.
- A manifest error in one node drops that node only, as for bundled manifests.
- No preview mapping: the automatic preview is the default grey surface.

**Assumptions:**
- Unverified: saved builder links refer to ports by name, so ports added after the bundled ones don't shift them.

## Phase 1047.1: Targets from data

- [ ] M1047.P1.T1 — Shader targets become registered data
  - files: `Engine/Nodes/Scene/Shaders/ShaderManifest.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererIntegration.h`, `Tests/Scene/ShaderRegistration_Test.cpp`
  - approach: replace the fixed renderer list in `readManifest()` and `registerBuiltinShaderPlugins()`, and the hand-written colours, labels and type tables in `registerShaderPortTypeTables()`, with a `ShaderTarget` each integration supplies. Nothing changes for the bundled targets, and start-up still maps attributes only when a node is first built.
  - verify: `ShaderRegistration_Test`, `ShaderNode_Test` and `ShaderNodeCost_Test` pass unchanged; a test target registers two nodes from an in-memory manifest.
  - size: L

- [ ] M1047.P1.T2 — Data file section for shaders
  - files: `Engine/Nodes/Scene/Renderers/RendererDataFile.{h,cpp}`, `Tests/TestRenderer/shaders.json`, `Tests/TestRenderer/shaders_layout.json`, `Tests/TestRenderer/natronRenderer.json`, `Tests/Scene/RendererDataFile_Test.cpp`
  - approach: add `shaders` with the target name, material render context, label, colour, manifest and layout paths relative to the file, and a type table mapping manifest types to port classes. Register the shaders at start-up with the bundled ones, on the main thread.
  - verify: gtest — the test renderer's two shaders can be created by plug-in id; a path that doesn't exist gives an error naming the key.
  - size: M

## Phase 1047.2: Materials

- [ ] M1047.P2.T1 — Output terminals per registered target
  - files: `Engine/Nodes/Scene/Shaders/ShaderOutput.{h,cpp}`, `Engine/Nodes/Scene/USDMaterialBuilder.cpp`, `Tests/Scene/ShaderOutput_Test.cpp`
  - approach: build `shaderOutputTerminals()` from the registered targets, adding new ones after the bundled ones, with labels and types from the target. The builder authors each on its material render context. Replace the target list at `USDMaterialBuilder.cpp:69` with the registered targets. The Output node's description must read correctly with any set of renderers.
  - verify: `ShaderOutput_Test` and `USDMaterialBuilder*` tests pass unchanged; a network of the test renderer's shaders reaches it, as its stats show.
  - size: L

- [ ] M1047.P2.T2 — Projects keep shaders of a renderer that isn't installed
  - files: `Engine/Nodes/Scene/Shaders/ShaderOutput.cpp`, `Engine/Nodes/Network/NetworkNode.cpp`, `Tests/Scene/USDMaterialBuilder_Test.cpp`
  - approach: first find out how a saved project loads a network node whose plug-in is missing, and how builder links are stored. Then make the Output node keep a saved link to a terminal that isn't registered, shown disabled with a message naming the renderer, and make the missing shader nodes keep their values.
  - verify: gtest — save with the test renderer's shaders, load without them, save again, load with them: links and values are intact.
  - size: L

- [ ] M1047.P2.T3 — Preview mapping from the data file
  - files: `Engine/Nodes/Scene/Shaders/PreviewTranslation.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererDataFile.cpp`, `Tests/Scene/ShaderPreviewTranslation_Test.cpp`
  - approach: allow a `preview` section in `preview_map.json`'s per-renderer format, and merge it into the table. The builder's automatic preview tries Cycles, then MoonRay, then other targets in registration order.
  - verify: existing tests pass unchanged; a test renderer surface gives the mapped preview colour in Storm.
  - size: M

- [ ] M1047.P2.T5 — Material builder presets from the integrations
  - files: `Gui/Resources/PyPlugs/initGui.py`, `Engine/Nodes/Scene/Shaders/ShaderManifest.{h,cpp}`, `Engine/PyAppInstance.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererDataFile.cpp`
  - approach: the preset menu lists four builders by hand (`initGui.py:120-126`). Each shader target instead names its presets (label, object name, surface shader, Output port), a Python call returns them, and the script builds the menu from that. Data files can add presets. An early return from the new binding must not lose the Python error.
  - verify: the menu shows the same four entries in the same order, checked by the existing GUI script; the test renderer's preset makes a builder with its shader connected.
  - size: M

- [ ] M1047.P2.T4 — Document the shader section
  - files: `Engine/Nodes/Scene/docs/adding-a-renderer.md`, `Engine/Nodes/docs/shader-manifest.md`, `Engine/Nodes/Scene/docs/USDMaterialBuilder.md`
  - approach: document the `shaders`, `presets` and `preview` keys and the manifest format for third parties, with the test renderer's files as the worked example.
  - verify: the documentation gtest that checks every loader key is described passes with the new keys.
  - size: M

**Verification gate:** a remote `fast` gate with `--tests` and `--gui` is green; a GUI script builds a material from the test renderer's shaders in a builder and renders it with the test renderer.

## Decisions

- 2026-12-24 — Shader nodes come from manifests a data file names (user), rather than from USD's shader registry or MaterialX alone.
