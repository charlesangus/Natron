# M1098 - USDMeshMaps Live Node

A node that turns the meshes of a scene into utility maps in the graph: one layer per map, one image per UDIM tile. An artist grades and combines them with ordinary nodes and plugs the result into a material input, with no bake to disk. Changing a radius updates the look (user, 2026-12-26). It computes the maps M1097 - Lookdev Utility Map Bakes adds, with the same code. Code references are to origin/main at cd500e4239; re-check them at claim.

## Scope

**In:**
- `USDMeshMaps`, with a Scene input and an image output. Layers: Ambient Occlusion, Curvature, Convexity, Cavity, Thickness, Bent Normal, Normal, Position and ID.
- Controls: Prim Pattern, UV Primvar, Resolution, Padding, Output Tile, a toggle per map that says whether its layer exists, and the same map settings as `USDBakeTextures`, with the same script names and defaults.
- Every UDIM tile the matched meshes cover, declared so a material input reads the whole set.
- Only the layers something asks for are computed. A map is recomputed only when a setting or mesh it reads changes.
- Docs, icon, GUI test and an example project.

**Out:**
- Writing UDIM sets to disk: `USDBakeTextures`.
- Material channels and normal-map inputs: `USDBakeTextures` bakes those. Normal here is the mesh's own.
- Native geometry input: convert with `GeoToUSD` first.
- High-to-low tracing: M1099 - High To Low Map Baking.
- GPU tracing.

**Edge cases:**
- All matched meshes share one tile set; where UVs overlap, the later mesh wins, with a warning naming both. Prim Pattern separates them.
- A tile no mesh covers: transparent black, with a message.
- Texels off the islands and their padding: zero alpha.
- No matching mesh, or none with the UV primvar: an error naming the pattern or primvar.
- Wired into a material that is assigned downstream of its own scene input: works, as there is no loop.
- A light, camera or material edit upstream: no map is recomputed. A mesh transform recomputes only world-space maps and whole-scene occlusion.
- A deforming mesh: recomputed per frame; a static one is computed once for all frames.
- Proxy scale in the viewer: maps are computed at the scaled tile size, with radii unchanged.
- No upper limit on Resolution.

**Assumptions:**
- `TexturePaintBase` is the pattern to follow for rendering the tile named by the render context (`getRenderTile`, `getExtraContextReads`) and for declaring tiles (`kNatronMetadataKeyUdimTiles`).
- Tracing on the CPU at 1024 and 64 samples is fast enough to tweak with. P1.T3 measures it.

## Phase 1098.1: Node

- [ ] M1098.P1.T1 — Compute one map of one tile in memory
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, new `Tests/Scene/MeshMapTiles_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: a function taking a stage, meshes, UV primvar, tile, size, padding, map and settings that returns the padded RGBA plane and coverage. `bakeTiles` calls it too, so the two can't drift.
  - verify: gtest — each map's plane equals the texels of the file `bakeTiles` writes for the same settings, to half-float precision; a cancel returns false with no error.
  - size: M
- [ ] M1098.P1.T2 — The node
  - files: new `Engine/Nodes/Scene/USDMeshMaps.{h,cpp,reg.inc}`, `Global/Macros.h`, `Engine/CMakeLists.txt`, `Tests/Native/NativePluginList_Test.cpp`, new `Tests/Scene/USDMeshMaps_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: a multi-planar native effect. The output is Resolution square. It renders the tile in the render context, else Output Tile, declares that read, and declares the covered tiles in its metadata. `render` computes only the requested planes. Colour carries the first enabled map, so the viewer shows something at once. Share knob creation with `USDBakeTextures` through one helper instead of copying it.
  - verify: gtest — knobs match `USDBakeTextures` by name and default; requesting one layer computes one map; tiles 1001 and 1002 render different images under their contexts; the edge cases' errors and messages appear.
  - size: L
- [ ] M1098.P1.T3 — Cache maps by what they read
  - files: new `Engine/Nodes/Scene/MeshMapCache.{h,cpp}`, `Engine/Nodes/Scene/USDMeshMaps.cpp`, `Engine/CMakeLists.txt`, `Tests/Scene/USDMeshMaps_Test.cpp`
  - approach: key each plane on the map, its own settings, tile, size, padding, and a digest of the mesh data it reads (points, topology, UVs, normals; transforms only for world-space maps and whole-scene occlusion). Keep the built trace scene under a digest too, so tiles and maps share it. Charge both to the node cache's memory budget and evict least recently used. Two renders wanting the same plane compute it once.
  - verify: gtest — changing Curvature Radius recomputes curvature only; a light edit upstream recomputes nothing; four tiles build one trace scene; eviction frees memory. Record the time per map at 1024 and 2048 on a one-million-triangle mesh in the PR.
  - size: L
- [ ] M1098.P1.T4 — Cancel and stay responsive
  - files: `Engine/Nodes/Scene/USDMeshMaps.cpp`, `Engine/Nodes/Scene/MaterialBakeMaps.cpp`, `Tests/Scene/USDMeshMaps_Test.cpp`
  - approach: tie `cancelled` to the render's abort through every stage: stage read, trace-scene build, raster, each map's rows, padding. A superseded render drops its partial plane. No stage work on the main thread, metadata included: read the covered tiles once per scene and keep them.
  - verify: gtest — an abort in each stage returns within 200 ms on the one-million-triangle mesh; metadata for an unchanged scene reads no mesh.
  - size: M

## Phase 1098.2: In a look

- [ ] M1098.P2.T1 — Drive a material with the maps
  - files: `Tests/Scene/USDMeshMaps_Test.cpp`, `Engine/Nodes/Scene/LiveTextureStore.cpp` or `Engine/Nodes/Scene/SceneNodeAuthoring.cpp` if a gap shows
  - approach: wire USDMeshMaps' Convexity through Grade into a `USDMaterialBuilder` image input and a USDPreviewSurface roughness, over a two-tile mesh. Check the tiles are declared through the Grade, that data layers are read raw with no colour conversion, and that an edit re-renders only changed tiles. Fix what doesn't hold.
  - verify: gtest — the authored texture is a `<UDIM>` live texture with both tiles; texel values reach it unchanged, negatives included; a radius edit changes the texture's address, a camera edit doesn't.
  - size: M
- [ ] M1098.P2.T2 — GUI test
  - files: new `Tests/gui/m1098_mesh_maps.py`
  - approach: build the P2.T1 graph, view each layer, then drag Curvature Radius while watching the 3D view, with the heartbeat timer from `m313_usd_bake_textures.py`.
  - verify: every layer shows; the look changes with the radius; no heartbeat gap over 200 ms during the drag; one captioned screenshot of the graph with the lit result.
  - size: M
- [ ] M1098.P2.T3 — Docs, icon and example
  - files: new `Engine/Nodes/Scene/docs/USDMeshMaps.md`, `Engine/Nodes/Scene/docs/USDBakeTextures.md`, new `Gui/Resources/Images/NativeNodes/USDMeshMaps.png`, new `examples/mesh-maps/`
  - approach: document every control and layer, when to use this node and when to bake, and that maps recompute only when what they read changes. The icon matches USDBakeTextures' style. The example, made by a script like `examples/texture-painting/make_example.py`, shows edge wear and dirt on a generated asset. Name no other software.
  - verify: the docs build passes with every script name present; the icon shows in the toolbar; the example opens and renders without warnings.
  - size: M

**Verification gate:** MeshMapTiles, USDMeshMaps, MaterialBake, USDBakeTextures, LiveTexture and NativePluginList ctests pass; `m1098_mesh_maps.py` and `m1097_utility_maps.py` pass at 1920x1080; the docs build passes; PR CI is green. The user accepts the example and a production asset on an AppImage with a steps file.

## Decisions

- 2026-12-26 — A live node as well as files: no round trip through disk, and settings update the look (user).
- 2026-12-26 — A new node rather than an image output on `USDBakeTextures`: that one is a Write-like node whose output is its scene.
