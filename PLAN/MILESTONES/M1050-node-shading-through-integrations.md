# M1050 - Node Shading Through Integrations

Take renderer shading out of the nodes. USDProject3D, USDVolumeMaterial, USDPreviewSurface, USDRenderGeometrySettings and USDMaterialSettings build Cycles, MoonRay and Storm networks or lists themselves. After this, a node fills in a neutral description of the look, and each integration has an optional hook that writes it as its own shaders. The existing network code moves behind those hooks largely as it is, and the USD authored for the bundled renderers does not change. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

A node can't know which renderer will read its scene, so it calls the hook of every installed renderer plus the bundled ones, as it already writes both Cycles and MoonRay networks today.

## Scope

**In:**
- Neutral descriptions and hooks for: camera projection, volume look, a preview surface with primvar multiplies, and the stand-in look of a prim with no material.
- Per-placement projection primvars, and the export code that strips projection data.
- USDMaterialSettings' setting lists and its MoonRay scene index.

**Out:**
- MaterialX versions for renderers with no hook: M1048 - MaterialX Projection And Volumes.
- Builder terminals, shader manifests and presets: M1047 - Shader Nodes From Data.
- Lights: M1051 - Lights Through Integrations.
- Any change to how a bundled renderer looks.

**Edge cases:**
- Storm reads the `glslfx` and `mtlx` contexts before the universal one (`USDPreviewSurface.cpp:547`), so Storm's hook decides which output it writes; hook order must not change which one Storm picks.
- Hashes and layer keys must include the set of hooks called, or installing a renderer would reuse layers authored without it.
- An export strips every hook's projection nodes and primvars, including those of renderers installed only on the exporting machine. Nodes already carry a mark (`isProjectionNetworkNode`, `USDWriteFiles.cpp:546`); primvars need the same.

**Assumptions:**
- F35 - Pyro adds about 15 lines of Cycles volume shading to USDVolumeMaterial, and M929 - Pyro Volume Material Shadows will add more. If F35 hasn't landed when the volume task starts, whoever syncs the Feature branch moves its additions into the hooks.

## Phase 1050.1: Hooks and the smaller nodes

- [ ] M1050.P1.T1 — Shading hooks, and the preview and stand-in surfaces moved onto them
  - files: `Engine/Nodes/Scene/Renderers/RendererShading.h` (new), `Engine/Nodes/Scene/Renderers/*Integration.{h,cpp}`, `Engine/Nodes/Scene/USDPreviewSurface.cpp`, `Engine/Nodes/Scene/USDRenderGeometrySettings.cpp`, `Tests/Scene/RendererShading_Test.cpp` (new)
  - approach: define the descriptions as plain structs and the hooks as virtuals returning false when unsupported. Move `authorCyclesSurface` (`USDPreviewSurface.cpp:265`), Storm's `authorMtlxSurface` (`:552`) and both halves of `authorDefaultSurface` (`USDRenderGeometrySettings.cpp:712`) into the integrations.
  - verify: a gtest compares the layer each node authors with a text copy recorded from main, and they are identical; the holdout render tests pass unchanged.
  - size: L

- [ ] M1050.P1.T2 — Material settings from the integrations
  - files: `Engine/Nodes/Scene/USDMaterialSettings.{h,cpp}`, `Engine/Nodes/Scene/Shaders/MaterialSettings.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderOutput.cpp`, `Engine/Nodes/Scene/MoonRayMaterialSettings.cpp`, `Tests/Scene/USDMaterialSettings_Test.cpp`
  - approach: `MaterialSettings::cycles()` and `moonray()` become a list each integration returns. The node makes one group per renderer that has one, with the same knob names and order as today. The value-type rules at `USDMaterialSettings.cpp:117` and the displacement special case at `:137` move with Cycles' list.
  - verify: `USDMaterialSettings_Test` and `MaterialSettingsTable_Test` pass unchanged; a list registered by the test renderer appears as its own group and is authored as `config:`.
  - size: M

## Phase 1050.2: Projection

- [ ] M1050.P2.T1 — Projection networks move into the integrations
  - files: `Engine/Nodes/Scene/USDProject3D.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Engine/Nodes/Scene/SceneProjectionCameras.{h,cpp}`, `Tests/Scene/RendererShading_Test.cpp`
  - approach: the description holds the plate, the projector matrices, the frame and reference primvar names, and the face, crop and light rules. `CyclesNetwork` (`:222`), `MoonRayNetwork` (`:428`) and Storm's glslfx surface (`:1215`) become hook bodies in their own files.
  - verify: authored layers match main's for a static, a moving and an instanced projection; `USDProject3D*` and `NatronUtilityProject3D_Test` pass unchanged.
  - size: L

- [ ] M1050.P2.T2 — Per-placement primvars and export stripping ask the integrations
  - files: `Engine/Nodes/Scene/SceneNodeAuthoring.cpp`, `Engine/Nodes/Scene/USDWriteFiles.cpp`, `Engine/Nodes/Scene/SceneOverlayBindings.cpp`, `Tests/Scene/USDWrite_Test.cpp`
  - approach: each integration says which primvars it needs from a projection's frame and reference points, replacing the MoonRay parts and Cycles flag written at `SceneNodeAuthoring.cpp:2500-2510` and `:2725`. Export strips by the same lists and by registered contexts, replacing `USDWriteFiles.cpp:814-835`.
  - verify: existing export tests pass unchanged; an export made with a hook-supplying test renderer contains none of its projection nodes, outputs or primvars.
  - size: L

## Phase 1050.3: Volumes

- [ ] M1050.P3.T1 — Volume looks move into the integrations
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.{h,cpp}`, `Engine/Nodes/Scene/USDAssignMaterial.cpp`, `Engine/Nodes/Scene/Renderers/*Integration.cpp`, `Tests/Scene/RendererShading_Test.cpp`
  - approach: the description holds the grid names, colours, density, anisotropy and emission controls, sampled per frame. Move the per-renderer branches (`:505-625`) into hooks. `USDAssignMaterial.cpp:167-190` reads grid names back from the Storm shader; make the node record them on the material instead.
  - verify: authored layers match those from before the change, ramps and animation included; the volume render tests pass unchanged on all renderers.
  - size: L

**Verification gate:** a remote `fast` gate with `--tests` is green with no image reference re-recorded; the five node files contain no `cycles`, `moonray` or `Storm` outside comments, tooltips and knob names.

## Decisions

- 2026-12-24 — Added after a gap review (user): the first plan left these networks in the nodes and only added MaterialX versions beside them.
