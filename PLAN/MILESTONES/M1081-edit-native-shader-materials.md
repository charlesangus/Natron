# M1081 - Edit Native Shader Materials

Extend `USDEditMaterial` to open Cycles, MoonRay and USD Preview Surface networks, not only MaterialX ones. All the networks a material has load together into the one Output node, each on its own terminals. M1080 - USDEditMaterial Node supplies the reader, the loader, the write-back and the interface; this milestone maps the other shader ids and types to nodes. Code references are to origin/main on 2026-12-26; re-check them at claim. Ships on its own after F67 - Material Editing lands.

## Scope

**In:**
- Loading and writing back Cycles, MoonRay and Preview Surface networks, including `UsdUVTexture`, `UsdPrimvarReader_*` and `UsdTransform2d`.
- Materials that hold several networks at once.
- Ramps, curves and array inputs of the native shaders.
- The material settings the Output node has knobs for (`config:` attributes).

**Out:**
- Shaders of renderers added through data files: they load once M1047 - Shader Nodes From Data registers them, with no work here.
- Converting a network from one renderer to another: none.
- Arnold, RenderMan and other shaders with no nodes: they load as placeholders.

**Edge cases:**
- Preview Surface that the builder generated automatically: loads as an ordinary editable network. Loading never turns the automatic preview on, so an edit to the Cycles surface doesn't rewrite it.
- MaterialX on the universal output: still read as MaterialX, by its shader ids.
- One shader read by two terminals or two outputs: one node.
- Shaders sitting directly under the material rather than in a renderer's scope: loaded the same, and written back where they are.
- A ramp whose arrays differ in length, or that the ramp knob can't hold: loads as a placeholder value with a warning, and is left as it is.
- An input the installed renderer version no longer has: listed in a warning and kept on the prim.

**Assumptions:**
- The manifests' shader ids match those in assets exported by other applications. Where a renderer has older names for a shader, M1081.P1.T1 lists them.

## Phase 1081.1: Native networks

- [ ] M1081.P1.T1 — Load Cycles and MoonRay networks
  - files: `Engine/Nodes/Scene/Shaders/MaterialReader.{h,cpp}`, `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderManifest.{h,cpp}`, new `Tests/Scene/USDEditMaterialNative_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: add a lookup from target and `info:id` to a network plug-in, and read the `cycles` and `moonray` outputs. Convert values by the manifest's knob kind, the inverse of `inputValueType()` and `authorValue()`; put the two directions side by side so they can't drift apart.
  - verify: gtest — for every shader in both manifests, a builder with each knob set away from its default is authored, loaded and compared: all values match, and the write-back layer is empty.
  - size: L

- [ ] M1081.P1.T2 — Ramps, curves and arrays
  - files: `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.cpp`, `Engine/Nodes/Scene/Shaders/MaterialEditAuthoring.cpp`, `Tests/Scene/USDEditMaterialNative_Test.cpp`
  - approach: join the position, value and interpolation arrays of a ramp back into its one knob, and read curves and tables. An edited ramp writes all of its arrays; an untouched one writes none.
  - verify: gtest — a Cycles RGB ramp and curve and a MoonRay ramp round-trip exactly; moving one point writes that ramp's arrays only; mismatched arrays give the warning and stay as they are.
  - size: M

- [ ] M1081.P1.T3 — Load Preview Surface networks
  - files: `Engine/Nodes/Scene/Shaders/MaterialReader.cpp`, `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.cpp`, `Engine/Nodes/Scene/USDEditMaterial.cpp`, `Tests/Scene/USDEditMaterialNative_Test.cpp`
  - approach: read the universal output through the preview target's nodes, tell it from MaterialX by shader id, and never author the automatic preview.
  - verify: gtest — a texture-mapped preview material with a primvar reader and a transform loads; changing its roughness writes one attribute; a material with preview, Cycles and MaterialX networks loads all three and an edit to one leaves the others alone.
  - size: M

- [ ] M1081.P1.T4 — Load material settings
  - files: `Engine/Nodes/Scene/Shaders/MaterialReader.cpp`, `Engine/Nodes/Scene/Shaders/MaterialEditAuthoring.cpp`, `Tests/Scene/USDEditMaterialNative_Test.cpp`
  - approach: read the `config:` attributes listed by `shaderOutputSettings()` into the Output node's knobs, and write back changed ones only.
  - verify: gtest — a displacement method on the stage shows on the Output node; changing it writes that attribute alone.
  - size: M

## Phase 1081.2: Together

- [ ] M1081.P2.T1 — Render, check in the UI and document
  - files: `Tests/Scene/USDEditMaterialRender_Test.cpp`, new `Tests/gui/usd_edit_material_native.py`, `Engine/Nodes/Scene/docs/USDEditMaterial.md`
  - approach: edit one value in a Cycles, a MoonRay and a preview network and render each in its renderer, checking Storm structurally. The GUI script loads a material holding all three at 1920x1080 under Xvfb and checks that the networks sit apart in the graph.
  - verify: gtest — each edit changes its own renderer's image and no other's; the script passes and a screenshot of the network goes to the user.
  - size: M

**Verification gate:** the release gate is green with an AppImage; `USDEditMaterial*_Test`, `MaterialReader_Test` and `USDMaterialBuilder*_Test` pass; `usd_edit_material*.py` pass under Xvfb; the user accepts the AppImage UAT, with a steps file beside it.

## Decisions

- 2026-12-26 — **A follow-up to the MaterialX node, not part of it (user):** MaterialX editing arrives sooner.
- 2026-12-26 — **All of a material's networks load at once (cat-plan):** the Output node already has every renderer's terminals, and the user can see why one renderer looks different from another.
