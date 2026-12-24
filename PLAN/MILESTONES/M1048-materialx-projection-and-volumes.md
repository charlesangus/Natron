# M1048 - MaterialX Projection And Volumes

Give renderers with no look translator of their own a MaterialX version of USDProject3D and USDVolumeMaterial, and let data-file renderers use live node textures. Today both nodes author shading for Storm, Cycles and MoonRay only, so any other renderer gets a default surface with no warning. Line numbers are from origin/main 15c739c11a (2026-12-23); re-check them at claim.

## Scope

**In:**
- A MaterialX projection network and a MaterialX volume network, made at render time from the neutral looks of M1050 - Node Shading Through Integrations, for renderers without a translator.
- Live textures in a data-file renderer's texture inputs, when it reads images through OpenImageIO.
- A node warning naming each renderer in use that can't show the node's result.

**Out:**
- Changing how Storm, Cycles, MoonRay or Nucleon Utility draw either node; they keep their own networks.
- Live textures for renderers with their own image readers, which would need files on disk: none.
- Projection for a renderer that takes neither MaterialX nor a native network.

**Edge cases:**
- The MaterialX version is made only in the scene index of a renderer with no translator, so Storm, which also reads `mtlx`, never sees it.
- A material with a native Cycles or MoonRay network keeps it: `MtlxSceneIndex` already leaves an authored native context alone.
- Anything MaterialX can't express (per-stop volume emission ramps, for example) is approximated, and named in the node's warning only when that renderer is used.

**Assumptions:**
- Unverified: the Cycles backend draws grid-driven MaterialX volumes well enough to test with. It maps `ND_volume`, `ND_anisotropic_vdf` and `ND_absorption_vdf` (`Mtlx/MtlxCyclesClosures.cpp:1178-1190`), but reading a grid through geompropvalue in a volume was not checked.
- Third-party renderers support MaterialX volumes unevenly, so the volume look there is best effort.

## Phase 1048.1: Projection

- [ ] M1048.P1.T1 — MaterialX network for camera projection
  - files: `Engine/Nodes/Scene/Renderers/MtlxShading.{h,cpp}` (new), `Engine/Nodes/Scene/Renderers/RendererIntegration.cpp`, `Tests/Scene/USDProject3DMtlx_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: the generic integration's projection translator, with the same projector maths as Cycles' translator from standard nodedefs (position, geompropvalue for the per-placement frame and reference points, dot products, image) and an unlit surface on the `mtlx` context. Match the frustum, backface and outside-the-frame behaviour of the Cycles version. The MaterialX step that follows then translates it for a renderer with a backend, which is how the test runs it through Cycles.
  - verify: gtest — with Cycles' own translator switched off, Cycles renders the MaterialX one within a small tolerance of the native image, for a moving camera, an instanced mesh and a deforming mesh.
  - size: L

## Phase 1048.2: Volumes

- [ ] M1048.P2.T1 — MaterialX network for volume materials
  - files: `Engine/Nodes/Scene/Renderers/MtlxShading.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererIntegration.cpp`, `Tests/Scene/USDVolumeMaterialMtlx_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: the generic integration's volume translator writes a MaterialX volume with density, colour, absorption, anisotropy and emission from the named grids. Use the volume nodedefs the Cycles backend maps. If it can't read a grid through geompropvalue, test on the authored network and record the gap here.
  - verify: gtest — the authored network passes MaterialX validation and binds the right grid names; with Cycles' own translator switched off, Cycles draws a visible volume of similar density; Storm's, Cycles' and MoonRay's own references are unchanged.
  - size: L

## Phase 1048.3: Textures and warnings

- [ ] M1048.P3.T1 — Live texture inputs from the integration
  - files: `Engine/Nodes/Scene/LiveTextureSceneIndex.{h,cpp}`, `Engine/Nodes/Scene/Renderers/RendererDataFile.cpp`, `Engine/Nodes/Scene/docs/adding-a-renderer.md`, `Tests/Scene/LiveTexture_Test.cpp`
  - approach: `MaterialFilter(bool cycles)` and the texture table (`:205-240`) become data: shader id, file input and whether the ids are native. `registerSceneIndices()` (`:618`) registers for each integration that has a table. A data file adds one under `liveTextures`, and the page says it needs OpenImageIO with the app's plug-in on its path.
  - verify: existing live texture tests pass unchanged; the test renderer's image shader receives the shared-memory name of a live texture, as its stats show.
  - size: M

- [ ] M1048.P3.T2 — Warn when a renderer can't show a node's result
  - files: `Engine/Nodes/Scene/DelegateSupport.{h,cpp}`, `Engine/Nodes/Scene/USDRender.cpp`, `Tests/Scene/GenericRenderer_Test.cpp`
  - approach: the look scene index's diagnostics report each neutral look that had no translator, or whose MaterialX the live engine doesn't take. After a render, warn once per look type with the prims, as `warningText()` does. A live texture bound for a renderer with no texture table warns the same way.
  - verify: gtest — a renderer that takes neither context warns about projection by name; one that takes `mtlx` doesn't; the four bundled renderers give no new warnings on the existing scenes.
  - size: M

**Verification gate:** a remote `fast` gate with `--tests` and `--gui` is green with no bundled renderer's image reference re-recorded; projection renders correctly through Cycles with its own translator switched off.

## Decisions

- 2026-12-24 — MaterialX versions of projection and volumes are included (user), rather than a warning alone.
