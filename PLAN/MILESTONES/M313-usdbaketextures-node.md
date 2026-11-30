# M313 - USDBakeTextures Node

A standalone Write-like node whose main job is baking a scene's bound look, per channel, into UDIM texture files. It shares M53 - Projected Texture Painting's MaterialBake engine and its pluggable backend. It also finishes M234 - Camera Projection Nodes' USDWrite bake for meshes that aren't card-like (user, 2026-11-02 /cat-grill).

## Scope
**In:**
- New `USDBakeTextures` writer node. Per frame it bakes the chosen channels of the materials bound to matched meshes into one UDIM EXR set per channel, through `MaterialBake::bakeTiles` and the PreviewSurface backend. It runs on the writer render queue, is cancellable, and never blocks the GUI.
- `MaterialBake` gains a channel filter and UV-island padding.
- USDWrite bakes projections onto meshes with their own UVs as UDIM textures read through those UVs, instead of overwriting `st`.

**Out:**
- High-to-low-res trace transfer, cage, lighting/LPE channels, AO/curvature/cavity/thickness/normal/displacement maps, denoising, mip-mapped output (renderer features; file a stub if wanted).
- Other backends (MaterialX, renderer); the engine's pluggable interface covers them later.

**Edge cases:**
- A mesh without the UV primvar is skipped with a warning naming it; in USDWrite it keeps today's projected `st`.
- UV overlap: the later mesh wins (as the engine does now).
- Projections onto self-occluding meshes bake exactly what the live shader shows (no occlusion test).
- Instanced meshes: warn and skip.
- A path without `<UDIM>`: error before rendering.
- Abort mid-bake: files already written stay; no warning.

**Assumptions:** `PLUGIN_GROUP_USD_*` from M520 - USD Toolbar Category And Submenus isn't on this branch yet; only `PLUGIN_GROUP_3D_USD` exists (`Global/Macros.h:275`).

## Phase 313.1: Engine

- [ ] M313.P1.T1 — Let callers choose which channels to bake
  - files: `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MaterialBake_Test.cpp` (new)
  - approach: add `std::set<std::string> purposes` to `TilesArgs` (empty = today's behaviour); `bakeTiles` (cpp:1316) intersects it with what the backend adds; diffuseColor baked only when selected.
  - verify: a new gtest bakes {roughness} only and gets one file set, no diffuse files; USDTexturePaint tests stay green.
  - size: M
- [ ] M313.P1.T2 — Pad UV islands
  - files: `MaterialBake.{h,cpp}`, `MaterialBake_Test.cpp`
  - approach: `int padding` texels in `TilesArgs`; after each tile, dilate covered texels into uncovered ones by nearest-neighbour rings, parallel as at cpp:1173, with a cancel check per ring.
  - verify: a gtest on a quad island with padding 4: texels 1-4 outside the island equal the edge, texel 5 untouched.
  - size: M

## Phase 313.2: USDBakeTextures node

- [ ] M313.P2.T1 — Node and knobs
  - files: `Engine/Nodes/Scene/USDBakeTextures.{h,cpp,reg.inc}`
  - approach: mirror the USDWrite `NodeSpec` (`USDWrite.h:89-102`, `isWriter`). Knobs (label = script name): `filename` "Filename" (`<UDIM>` and a frame token), `primPattern` "Prim Pattern", `uvPrimvar` "UV Primvar" (st), `resolution` "Resolution" (1024), `padding` "Padding" (4), one toggle per purpose (`MaterialBake.cpp:65-75`) — `diffuseColor` "Diffuse Color" on; `emissiveColor`, `specularColor`, `metallic`, `roughness`, `clearcoat`, `clearcoatRoughness`, `opacity`, `occlusion` off — and `frameRange`/`firstFrame`/`lastFrame` as in USDWrite; tooltips on all.
  - verify: a gtest creates the node and checks every script name, label and default.
  - size: M
- [ ] M313.P2.T2 — Render path
  - files: `USDBakeTextures.cpp`
  - approach: in `writeFrameRange`, evaluate the scene per frame, `LiveTextureStore::prepare`, match meshes as `USDTexturePaintCache::matchedMeshes` does, then `bakeTiles`; tie `cancelled` to render abort; report backend warnings once through a persistent message; no main-thread work.
  - verify: `Tests/Scene/USDBakeTextures_Test.cpp`: a mesh with UVs over tiles 1001 and 1002 and constant inputs gives the expected files and texel values per channel, a two-frame range works, and an abort stops it with no error.
  - size: M

## Phase 313.3: USDWrite bake on non-card meshes

- [ ] M313.P3.T1 — Bake projections onto UV'd meshes as UDIM textures
  - files: `Engine/Nodes/Scene/USDWrite.{h,cpp}`
  - approach: in `bakeProjections` (cpp:1034-1364), a bound mesh with `primvars:st` gets the projection baked by `bakeTiles` (diffuseColor) next to the export; new knobs `bakeTexturePath` "Bake Texture Path" (default `<file>_proj.<UDIM>.exr`) and `bakeResolution` "Bake Resolution"; `BakedSurface` reads the `<UDIM>` file through the mesh's own `st` (not overwritten); a time-varying projection bakes per frame with a frame token; meshes without `st` keep today's projected-`st` path; drop the behind-camera (cpp:2121) and ignored-controls (cpp:2130) warnings for texture-baked meshes.
  - verify: a new USDWrite_Test case projects onto a cube with its own UDIM UVs: exported `st` unchanged, tile files match the live evaluation, faces behind the camera get the outside value.
  - size: L

## Phase 313.4: GUI test, docs, icon

- [ ] M313.P4.T1 — GUI script at 1920x1080
  - files: `Tests/gui/m313_usd_bake_textures.py`
  - approach: Card → USDAssignMaterial → USDBakeTextures; render three channels at 2048 while a QTimer ticks every 50 ms and the gaps are checked; then abort.
  - verify: files exist, no tick gap over 200 ms, abort returns within 1 s.
  - size: M
- [ ] M313.P4.T2 — Node docs
  - files: `Engine/Nodes/Scene/docs/USDBakeTextures.md` (new), `docs/USDWrite.md`
  - approach: every knob and the file naming (`purposePath`); add the texture-bake rule to the USDWrite docs; no reference software named.
  - verify: the doc build passes and every knob script name appears.
  - size: M
- [ ] M313.P4.T3 — Icon
  - files: `Gui/Resources/Images/NativeNodes/USDBakeTextures.png`, `.icon` in the NodeSpec
  - approach: match USDWrite.png's size and style.
  - verify: the icon shows in the toolbar and on the node in the Xvfb shot.
  - size: M

**Verification gate:** MaterialBake, USDBakeTextures, USDWrite and USDTexturePaint ctests pass; `m313_usd_bake_textures.py` passes under Xvfb at 1920x1080; green PR CI. The UAT AppImage and screenshots fold into F11 - Texture Painting's UAT.

## Decisions

- 2026-11-29 (PM, consultant) — Elaborated from the stub after M53 and M234 landed on feature/f11-texture-painting. Reference: a texture-baker ROP's UV attribute, resolution, per-channel files and island expansion; its renderer features are Out, so this is not a port.
- 2026-11-29 (user) — AO and tangent-space normal maps are In now (not a stub); high-to-low trace transfer stays Out unless asked. Projection bakes do not test occlusion (match the live look). Output is EXR half only. Open: whether USDWrite bakes projections onto UV'd meshes automatically or behind a knob (explained to the user, awaiting answer).
