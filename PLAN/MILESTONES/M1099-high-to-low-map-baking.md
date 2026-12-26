# M1099 - High To Low Map Baking

`USDBakeTextures` and `USDMeshMaps` take a second, detailed scene. Each texel of the low-resolution mesh looks along a ray for the detailed surface and takes its normal, curvature, occlusion and other mesh maps from there, laid out on the low mesh's UVs. M313 - USDBakeTextures Node left this out unless asked; it is now asked for (user, 2026-12-26). Code references are to origin/main at cd500e4239; re-check them at claim.

## Scope

**In:**
- An optional High input on both nodes. Unconnected, nothing changes.
- Every mesh map from the detailed surface: Normal, Ambient Occlusion, Bent Normal, Curvature, Convexity, Cavity, Thickness, Position and ID.
- Controls, shown only while High is connected: Match By {Name, All}, Low Suffix (`_low`), High Suffix (`_high`), Cage Suffix (`_cage`), Front Distance (0.1 scene units), Back Distance (0.1 scene units), Ray Direction {Smoothed, Shading Normal}.
- Optional cage meshes in the Scene input.
- A `miss` channel, off by default, white where no detail was found.
- Docs and a GUI test.

**Out:**
- Material channels (diffuse, roughness and so on) from the detailed mesh: needs materials evaluated at any point, not over a UV raster.
- Displacement and height maps. Skew painting and cage editing in the viewer.
- Making the low mesh or its UVs.

**Edge cases:**
- Match By Name: a low mesh pairs with every detailed mesh whose name, without its suffix, is the same or continues it after `_` (`bolt_low` with `bolt_high` and `bolt_high_ring`). All: every low mesh sees every detailed mesh.
- A low mesh with no match: uses its own surface, with a warning naming it.
- Several hits on one ray: the one nearest the low surface.
- A back-facing hit: ignored.
- A miss: the low mesh's own surface value, and one warning per mesh with its share of missed texels.
- A cage with a different point count or topology from its low mesh: ignored, with a warning. Cage meshes are never baked or occluders.
- Occlusion, thickness and curvature trace only the detailed meshes, never the low ones. With Match By Name, Occlusion Scope Self means the matched meshes together.
- Tangent-space normals are written in the low mesh's MikkTSpace frame.
- ID by UV Island uses the low mesh's islands; the others use the detailed mesh's.
- Low and High at different transforms: compared in world space, as placed.

**Assumptions:**
- `EmbreeTracer` holds a ten-million-triangle detailed scene in reasonable memory. P1.T1 measures it.

## Phase 1099.1: Transfer

- [ ] M1099.P1.T1 — Find the detailed surface for each texel
  - files: new `Engine/Nodes/Scene/MeshMapTransfer.{h,cpp}`, `Engine/CMakeLists.txt`, new `Tests/Scene/MeshMapTransfer_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: input is a tile raster of the low mesh and a trace scene of the detailed meshes. Start each ray Front Distance above the low point and follow the direction down to Back Distance below it. Smoothed uses normals averaged over points at one position, so hard edges leave no gaps. With a cage, the ray runs from the matching cage point through the low point. Give each texel its hit's mesh, face, position, face normal and shading normal, or a miss. Check cancel per row.
  - verify: gtest — a plane under a bumpy plane returns the bumps' positions within 1e-4; a hard-edged low cube in a rounded one has no miss at its edges with Smoothed, and some with Shading Normal; a cage of the cube gives the same as Smoothed; of two shells the nearer wins. Record memory and build time for ten million triangles.
  - size: L
- [ ] M1099.P1.T2 — Pair the meshes
  - files: `Engine/Nodes/Scene/MeshMapTransfer.{h,cpp}`, `Tests/Scene/MeshMapTransfer_Test.cpp`
  - approach: a function from the low and detailed mesh paths, the mode and the suffixes to the pairs, cages and unmatched meshes, by the rules in Scope. Names compare without the parent path. A low mesh without the suffix pairs by its whole name.
  - verify: gtest — the Scope examples; `bolt_low` doesn't match `bolted_high`; an unmatched mesh and a mismatched cage are reported by name.
  - size: M
- [ ] M1099.P1.T3 — Compute maps at the found surface
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MeshMapTransfer_Test.cpp`
  - approach: map functions read position, normals, mesh and face from the raster today; let the transfer's results stand in for them, keeping the low mesh's tangent frame for encoding. Trace against the detailed scene. Normal is the detailed shading normal, without either material's normal input. Add the `miss` channel and the per-mesh warnings.
  - verify: gtest — a sphere baked onto a low-resolution sphere gives world normals equal to the normalised positions within 1e-2; decoding the tangent map in the low mesh's frame gives them back; curvature matches the detailed sphere's; a low mesh inside the detailed one does not darken its occlusion; misses take the low surface.
  - size: L

## Phase 1099.2: Nodes

- [ ] M1099.P2.T1 — High input on USDBakeTextures
  - files: `Engine/Nodes/Scene/USDBakeTextures.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/USDBakeTextures_Test.cpp`
  - approach: an optional second scene input and the controls in Scope, through the knob helper M1098 - USDMeshMaps Live Node shares. Read both stages at the frame. Prim Pattern picks low meshes only. Chosen material channels still bake from the low mesh.
  - verify: gtest — controls appear only with High connected; without it every file is unchanged; names pair over two low meshes; warnings name unmatched meshes; an abort during the search leaves no error.
  - size: M
- [ ] M1099.P2.T2 — High input on USDMeshMaps
  - files: `Engine/Nodes/Scene/USDMeshMaps.{h,cpp}`, `Engine/Nodes/Scene/MeshMapCache.{h,cpp}`, `Tests/Scene/USDMeshMaps_Test.cpp`
  - approach: the same input and controls, plus a Miss layer. Cache the search's result per tile under the low, cage and detailed digests and the search settings, so changing a map's own setting doesn't search again.
  - verify: gtest — layers equal the files `USDBakeTextures` writes; changing Curvature Radius runs no new search; changing Front Distance does; editing the detailed mesh recomputes.
  - size: M
- [ ] M1099.P2.T3 — GUI test
  - files: new `Tests/gui/m1099_high_to_low.py`
  - approach: a generated detailed mesh and its low version with UVs; bake Normal, Curvature and Ambient Occlusion, apply Normal to the low mesh and view it beside the detailed one. Drag Front Distance on USDMeshMaps with the heartbeat timer.
  - verify: the low mesh's lit image is closer to the detailed one with the map than without; no heartbeat gap over 200 ms; cancel within 1 s; one captioned side-by-side screenshot.
  - size: M
- [ ] M1099.P2.T4 — Docs
  - files: `Engine/Nodes/Scene/docs/USDBakeTextures.md`, `Engine/Nodes/Scene/docs/USDMeshMaps.md`
  - approach: naming meshes, setting the two distances, when to use a cage, reading the miss map, and fixing gaps at hard edges and wavy lines on cylinders. Name no other software.
  - verify: the docs build passes and every new script name appears.
  - size: M

**Verification gate:** MeshMapTransfer, MaterialBake, USDBakeTextures, USDMeshMaps and SceneRaster ctests pass; `m1099_high_to_low.py`, `m1098_mesh_maps.py` and `m1097_utility_maps.py` pass at 1920x1080; the docs build passes; PR CI is green. The user accepts a bake of their own high and low asset pair on an AppImage with a steps file.

## Decisions

- 2026-12-26 — Its own milestone after the maps and the live node, so they ship sooner (user).
- 2026-12-26 — Mesh maps only; material channels from the detailed mesh stay out until asked for.
