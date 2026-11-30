# M313 - USDBakeTextures Node

A standalone Write-like node whose main job is baking a scene's bound look, per channel, into UDIM texture files. It shares M53 - Projected Texture Painting's MaterialBake engine and its pluggable backend. It also finishes M234 - Camera Projection Nodes' USDWrite bake for meshes that aren't card-like (user, 2026-11-02 /cat-grill).

## Scope
**In:**
- New `USDBakeTextures` writer node. Per frame it bakes the chosen channels of the materials bound to matched meshes into one UDIM EXR set per channel, through `MaterialBake::bakeTiles` and the PreviewSurface backend. It runs on the writer render queue, is cancellable, and never blocks the GUI.
- `MaterialBake` gains a channel filter and UV-island padding.
- Computed surface maps: ambient occlusion (Embree, whole scene or self) and normal maps (tangent space in the MikkTSpace convention, object or world space).
- USDWrite, with Bake To Texture on, bakes projections onto meshes with their own UVs as UDIM textures read through those UVs, instead of overwriting `st`.

**Out:**
- High-to-low-res trace transfer, cage, lighting/LPE channels, curvature/cavity/thickness/displacement maps, denoising, mip-mapped output (renderer features; file a stub if wanted).
- Other backends (MaterialX, renderer); the engine's pluggable interface covers them later.

**Edge cases:**
- A mesh without the UV primvar is skipped with a warning naming it; in USDWrite it keeps today's projected `st`.
- Each mesh bakes its own UDIM file set (user, 2026-11-30); UV overlap within one mesh: the later face wins.
- Projections onto self-occluding meshes bake exactly what the live shader shows (no occlusion test).
- Instanced meshes: warn and skip.
- A path without `<UDIM>`: error before rendering.
- Abort mid-bake: files already written stay; no warning.

**Assumptions:** `PLUGIN_GROUP_USD_*` from M520 - USD Toolbar Category And Submenus isn't on this branch yet; only `PLUGIN_GROUP_3D_USD` exists (`Global/Macros.h:275`).

## Phase 313.1: Engine

- [x] M313.P1.T1 — Let callers choose which channels to bake
  - files: `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MaterialBake_Test.cpp` (new)
  - approach: add `std::set<std::string> purposes` to `TilesArgs` (empty = today's behaviour); `bakeTiles` (cpp:1316) intersects it with what the backend adds; diffuseColor baked only when selected.
  - verify: a new gtest bakes {roughness} only and gets one file set, no diffuse files; USDTexturePaint tests stay green.
  - size: M
- [x] M313.P1.T2 — Pad UV islands
  - files: `MaterialBake.{h,cpp}`, `MaterialBake_Test.cpp`
  - approach: `int padding` texels in `TilesArgs`; after each tile, dilate covered texels into uncovered ones by nearest-neighbour rings, parallel as at cpp:1173, with a cancel check per ring.
  - verify: a gtest on a quad island with padding 4: texels 1-4 outside the island equal the edge, texel 5 untouched.
  - size: M

## Phase 313.2: Surface Maps

- [x] M313.P2.T1 — Per-texel shading frame from the bake raster
  - files: `Engine/Nodes/Scene/SceneRaster.{h,cpp}`, `libs/mikktspace/mikktspace.{c,h}` (vendored, zlib; record the source), `Tests/Scene/SceneRaster_Test.cpp`
  - approach: `BakeArgs::shadingFrame`; when set, `BakeBuffers` adds `worldShadingNormal` (authored normals interpolated, face normal without them) and `worldTangent` (xyz + bitangent sign in w) from MikkTSpace over the triangulated corners and `st`; nothing extra when off.
  - verify: UV sphere: shading normal = normalised position within 1e-3; tangent parallel to dP/du; a quad's tangent = +X with sign +1.
  - size: M
- [x] M313.P2.T2 — Bake ambient occlusion
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}` (new), `MaterialBake.{h,cpp}`, `MaterialBake_Test.cpp`
  - approach: `TilesArgs` gains `occlusionSamples`, `occlusionDistance`, `occlusionScope` {self, scene}. Once per `bakeTiles` build a `UtilityScene` from `SceneRaster::triangulateMeshes` over `drawnMeshes(stage, {})` and `EmbreeTracer::update` with a stop flag tied to `cancelled`; per covered texel, cosine-weighted Hammersley rays seeded by texel index, offset along the face normal (offset scaled to scene size), tMax = distance, `occluded()` batched per row; self scope uses an `OcclusionFilter` whose caster mask holds only the baked mesh. AO = 1 - blocked/samples, linear, scalar convention (R=G=B, A=1, `MaterialBake.h:49`). Computed purposes (`ambientOcclusion`) bypass `Backend::addPurposes` and bake only when named in P1.T1's `purposes`; cancel check per row.
  - verify: plane under a parallel plane at h, distance D: AO = (h/D)^2 within 2/sqrt(samples); plane under a box: AO rises with distance from the box and is 1 past D; self scope with the box gives 1; abort mid-tile returns false with an empty error.
  - size: L
- [x] M313.P2.T3 — Bake normal maps
  - files: `MaterialBakeMaps.{h,cpp}`, `MaterialBake.cpp`, `MaterialBake_Test.cpp`
  - approach: `TilesArgs::normalSpace` {tangent, object, world}. Evaluate PreviewSurface `normal` through the backend's Source path (vec3, fallback (0,0,1), after scale/bias and layer paint), decode with the renderer's frame, re-encode in the P2.T1 MikkTSpace frame. Tangent → purpose `normal`, n*0.5+0.5; object/world → `objectNormal`/`worldNormal`, signed [-1,1] in half. No `normal` input → flat file plus a warning naming the mesh.
  - verify: sphere, tangent mode, no input → (0.5,0.5,1) and a warning; a constant (0.6,0,0.8) input round-trips within 1e-3; object mode = normalised position.
  - size: M

## Phase 313.3: USDBakeTextures node

- [x] M313.P3.T1 — Node and knobs
  - files: `Engine/Nodes/Scene/USDBakeTextures.{h,cpp,reg.inc}`
  - approach: mirror the USDWrite `NodeSpec` (`USDWrite.h:89-102`, `isWriter`). Knobs (label = script name): `filename` "Filename" (`<UDIM>` and a frame token), `primPattern` "Prim Pattern", `uvPrimvar` "UV Primvar" (st), `resolution` "Resolution" (1024), `padding` "Padding" (4), one toggle per purpose (`MaterialBake.cpp:65-75`) — `diffuseColor` "Diffuse Color" on; `emissiveColor`, `specularColor`, `metallic`, `roughness`, `clearcoat`, `clearcoatRoughness`, `opacity`, `occlusion` off — `ambientOcclusion` "Ambient Occlusion" (off), `occlusionSamples` "Occlusion Samples" (64), `occlusionDistance` "Occlusion Distance" (10, scene units), `occlusionScope` "Occlusion Scope" {Whole Scene, Self} (Whole Scene), `normal` "Normal" (off), `normalSpace` "Normal Space" {Tangent, Object, World} (Tangent), and `frameRange`/`firstFrame`/`lastFrame` as in USDWrite; tooltips on all.
  - verify: a gtest creates the node and checks every script name, label and default.
  - size: M
- [x] M313.P3.T2 — Render path
  - files: `USDBakeTextures.cpp`
  - approach: in `writeFrameRange`, evaluate the scene per frame, `LiveTextureStore::prepare`, match meshes as `USDTexturePaintCache::matchedMeshes` does, then `bakeTiles`; tie `cancelled` to render abort; report backend warnings once through a persistent message; no main-thread work.
  - verify: `Tests/Scene/USDBakeTextures_Test.cpp`: a mesh with UVs over tiles 1001 and 1002 and constant inputs gives the expected files and texel values per channel, a two-frame range works, and an abort stops it with no error.
  - size: M

## Phase 313.4: USDWrite bake on non-card meshes

- [x] M313.P4.T1 — Bake projections onto UV'd meshes as UDIM textures
  - files: `Engine/Nodes/Scene/USDWrite.{h,cpp}`
  - approach: behind a new `bakeToTexture` "Bake To Texture" knob (default off; user, 2026-11-30), in `bakeProjections` (cpp:1034-1364) a bound mesh with `primvars:st` gets the projection baked by `bakeTiles` (diffuseColor) next to the export; new knobs `bakeTexturePath` "Bake Texture Path" (default `<file>_proj.<UDIM>.exr`) and `bakeResolution` "Bake Resolution"; `BakedSurface` reads the `<UDIM>` file through the mesh's own `st` (not overwritten); a time-varying projection bakes per frame with a frame token; meshes without `st` keep today's projected-`st` path; drop the behind-camera (cpp:2121) and ignored-controls (cpp:2130) warnings for texture-baked meshes.
  - verify: a new USDWrite_Test case projects onto a cube with its own UDIM UVs: exported `st` unchanged, tile files match the live evaluation, faces behind the camera get the outside value.
  - size: L

## Phase 313.5: GUI test, docs, icon

- [x] M313.P5.T1 — GUI script at 1920x1080
  - files: `Tests/gui/m313_usd_bake_textures.py`
  - approach: Card → USDAssignMaterial → USDBakeTextures; render three channels plus `ambientOcclusion` at 64 samples at 2048 while a QTimer ticks every 50 ms and the gaps are checked; then abort.
  - verify: files exist, no tick gap over 200 ms, abort returns within 1 s.
  - size: M
- [x] M313.P5.T2 — Node docs
  - files: `Engine/Nodes/Scene/docs/USDBakeTextures.md` (new), `docs/USDWrite.md`
  - approach: every knob and the file naming (`purposePath`); the AO definition, the normal encodings and convention (MikkTSpace), and the flat-map case; add the texture-bake rule to the USDWrite docs; no reference software named.
  - verify: the doc build passes and every knob script name appears.
  - size: M
- [x] M313.P5.T3 — Icon
  - files: `Gui/Resources/Images/NativeNodes/USDBakeTextures.png`, `.icon` in the NodeSpec
  - approach: match USDWrite.png's size and style.
  - verify: the icon shows in the toolbar and on the node in the Xvfb shot.
  - size: M

**Verification gate:** SceneRaster, MaterialBake, USDBakeTextures, USDWrite and USDTexturePaint ctests pass; `m313_usd_bake_textures.py` passes under Xvfb at 1920x1080; green PR CI. The UAT AppImage and screenshots fold into F11 - Texture Painting's UAT.

## Decisions

- 2026-11-29 (PM, consultant) — Elaborated from the stub after M53 and M234 landed on feature/f11-texture-painting. Reference: a texture-baker ROP's UV attribute, resolution, per-channel files and island expansion; its renderer features are Out, so this is not a port.
- 2026-11-29 (user) — AO and tangent-space normal maps are In now (not a stub); high-to-low trace transfer stays Out unless asked. Projection bakes do not test occlusion (match the live look). Output is EXR half only. Open: whether USDWrite bakes projections onto UV'd meshes automatically or behind a knob (explained to the user, awaiting answer).
- 2026-11-29 (PM, consultant) — AO and normal maps added as Phase 313.2 (old P2-P4 renumbered P3-P5): AO via EmbreeTracer over a UtilityScene snapshot (no GPU device), purposes ambientOcclusion / normal / objectNormal / worldNormal; tangent space in the MikkTSpace convention (vendored, zlib). AO keeps the scalar R=G=B convention. Natron's own decoder uses a per-triangle frame, so a stub to switch it to MikkTSpace is filed to the inbox.
- 2026-11-29 — Phase 313.1 in 7f73e239be (milestone/m313-usdbaketextures-node), not yet built: an unknown or empty-result channel choice is an error before any file is written; padding copies a side neighbour then a corner one per ring; Backend::bakeMesh reports covered texels (alpha can't, since projections give covered texels alpha 0).
- 2026-11-29 — Phase 313.2 in 7f73e239be: mikktspace vendored (libs/mikktspace, upstream 3e895b49d05e, zlib; licence in tools/license/components); extra worldDpDu/worldDpDv buffers to decode the normal input in the renderer's frame; channel table fromMesh flag (ambientOcclusion, normal); normalSpace picks the file name normal/objectNormal/worldNormal; AO rays on the face normal; cancelled must be thread-safe. Gate m313-gate1 (phases 1-2).
- 2026-11-30 (user) — USDWrite's texture bake is behind a Bake To Texture knob, default off (exports stay fast and file-free unless ticked). An all-unavailable channel choice is an error before writing; padding copies the nearest edge texel (no blending).
- 2026-11-30 (PM) — P4.T1 in 4e10c1b605: Bake To Texture (off) with Bake Texture Path / Bake Resolution disabled while off; checks before rendering (<UDIM>, .exr, resolution ≥ 1); time-varying projections bake per frame (.NNNN inserted if no frame token); padding fixed at 4; all baked meshes share one tile set (later mesh wins on overlap); a material covering meshes with and without st rebinds the st ones to a sibling <material>_bakedTexture; overscan warning also dropped for texture-baked meshes; deforming meshes bake world positions per frame. Defect being fixed: baked colour was premultiplied while the surface also uses alpha as opacity (double darkening) — bake writes straight colour.
- 2026-11-30 (user) — UDIM tile sets are per mesh, not shared: each baked mesh writes its own file set (USDWrite's Bake To Texture and USDBakeTextures), so meshes that each use 0-1 UV space don't overwrite each other. Replaces the 'later mesh wins on UV overlap' edge case.
- 2026-11-30 (user) — Refinement: a Bake Grouping toggle (Per Mesh default / Per Material); each group's tiles go in its own folder (<dir>/<group>/<channel>.<UDIM>.exr); texture asset paths in the exported USD are Relative (default) or Absolute via Bake Path Mode, and the texture directory can be a custom absolute or relative path.
- 2026-11-30 (PM) — Bake Path Mode not added: USDWrite's existing Asset Paths knob (Relative default / Absolute) already rewrites every asset path including baked textures; Bake Texture Path resolves relative to File's folder. Default USDWrite path <file>_textures/<group>/proj.<UDIM>.exr; USDBakeTextures suggests textures/<group>/<channel>.<UDIM>.####.exr. Bake Grouping: Per Mesh (default) / Per Material.
- 2026-11-30 (PM) — gate2 failed USDWriteProjectionTest: per-mesh baked materials lost to USDAssignMaterial's collection bindings (mesh now excluded from those collections before the direct bind) and the bake tests expected premultiplied plate values (they now expect straight colour). Fixed in c708b13b56; m313-gate2b green (phases 3-4). Phase 5 dispatched.
- 2026-11-30 (PM) — Phase 5 in c92bf78339 (+ fd68ff8627 test fix). m313-gate3 release: SceneRaster/MaterialBake/USDBakeTextures/USDWrite/USDTexturePaint ctest 9/9; m313_usd_bake_textures.py 60/60 (bake with no tick gap over 200 ms, cancel within 1 s). Screenshots fold into F11's UAT. PR + Codex review next.
- 2026-11-30 (PM) — Merged into feature/f11-texture-painting via PR #422 (review r1: 5 fixed, 1 declined, 2 deferred to inbox; gate4 + PR CI green).
