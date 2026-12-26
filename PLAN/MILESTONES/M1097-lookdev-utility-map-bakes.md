# M1097 - Lookdev Utility Map Bakes

`USDBakeTextures` bakes the utility maps lookdev masks are built from: Curvature, Convexity, Cavity, Thickness, Bent Normal, Position and ID. They join the Ambient Occlusion and Normal maps M313 - USDBakeTextures Node already bakes (user, 2026-12-26). The map code is built so M1098 - USDMeshMaps Live Node can compute the same maps in the graph. Code references are to origin/main at cd500e4239; re-check them at claim.

## Scope

**In:**
- Seven new toggles on `USDBakeTextures`, all off by default, each writing its own UDIM file set through the existing `<group>` and `<channel>` tokens:

  | Toggle | Channel name | Value |
  |---|---|---|
  | Curvature | `curvature` | Signed: positive on convex, negative on concave, 0 on flat. Mean curvature times Curvature Radius, so a sphere of that radius gives 1. |
  | Convexity | `convexity` | Curvature's positive part. |
  | Cavity | `cavity` | Curvature's negative part, made positive. |
  | Thickness | `thickness` | Mean depth below the surface, as a share of Thickness Distance, 0 to 1. |
  | Bent Normal | `bentNormal`, `objectBentNormal`, `worldBentNormal` | Mean unblocked direction, in Normal Space, encoded as Normal is. |
  | Position | `position`, `worldPosition` | Object or world position. |
  | ID | `id` | A flat colour per element. |

- Their settings, greyed out while unused: Curvature Radius (0.1 scene units), Curvature Samples (64), Thickness Distance (1 scene unit), Thickness Samples (64), Position Space {Object, World}, Position Range {Raw, Bounds}, ID By {Mesh, Material, Subset, UV Island}. Bent Normal uses the Occlusion settings and Normal Space.
- Computed maps written one at a time, so choosing many does not hold them all in memory.
- Docs and a GUI test.

**Out:**
- Maps as images in the graph: M1098 - USDMeshMaps Live Node.
- Tracing from a low-resolution mesh to a detailed one: M1099 - High To Low Map Baking.
- Outputs of a shader network: M1085 - Bake Shader Outputs. Lit renderer bakes: M316 - Delegate UV Baking.
- Edge-wear or dirt presets, blurring and contrast: done with ordinary nodes on the maps.
- Displacement maps, denoising, GPU tracing.

**Edge cases:**
- Hard edges: the value rises towards the edge from Curvature Radius away, however coarse the mesh. Curvature never depends on mesh density.
- A mesh without authored normals that is a subdivision surface: curvature uses smoothed point normals, so facets don't show as edges. A polygonal one uses face normals.
- A sheet or blade thinner than Curvature Radius: reads weaker than a thick edge. Documented.
- An open mesh: a thickness ray that leaves without a hit counts as the full Thickness Distance, so a single-sided card is 1.
- Every bent-normal ray blocked: the surface normal.
- Position Range Bounds on a mesh flat along an axis: 0 on that axis, never NaN.
- ID colours come from a hash of the prim path, material path, subset path, or mesh path plus island number, so they don't change between frames, sessions or when other prims are added. A face in no subset, or a mesh with no material, takes its mesh's colour.
- Padding copies the nearest texel, so IDs never blend.
- Curvature, thickness and ID look only at the mesh being baked; neighbours never change them.
- Only computed maps chosen, with no material bound: bakes; no "gives nothing to bake" error.
- Abort in any map: returns within 1 s, with no error; files already written stay.
- Instanced meshes and meshes without the UV primvar: skipped with today's warnings.

**Assumptions:**
- `Tracer::intersect` through `EmbreeTracer` gives a hit's instance and primitive cheaply enough for 64 probes a texel; ambient occlusion only uses `occluded`.
- The bake reads a subdivision surface's control cage, as it does today. These maps follow it.

## Phase 1097.1: Map engine

- [ ] M1097.P1.T1 — Compute any set of maps, one at a time
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}` (`kPurposes` ~:74, `bakeTiles` ~:1546), `Tests/Scene/MaterialBake_Test.cpp`
  - approach: split `bakeMeshMaps` into a per-tile, per-mesh raster kept by the caller, and one function per map that fills one RGBA plane from it. `OcclusionScene` becomes the shared trace scene: it keeps each mesh's triangles and is built once per `bakeTiles`. `bakeTiles` computes, pads, writes and frees each `fromMesh` map before starting the next. Material purposes keep today's path. No change to any existing file's contents.
  - verify: existing MaterialBake, USDBakeTextures and USDTexturePaint ctests pass unchanged; a new case bakes ambient occlusion and object normals together and gets the same texels as baking each alone.
  - size: L
- [ ] M1097.P1.T2 — Keep corner normals and face indices
  - files: `Engine/Nodes/Scene/SceneRaster.{h,cpp}` (`TriangulatedMesh`, `BakeBuffers`, `bakeUV`, `bakeRows`), `Tests/Scene/SceneRaster_Test.cpp`
  - approach: two opt-in additions, costing nothing when off. `TriangulatedMesh` gains world shading normals per triangle corner: authored ones, else smoothed point normals on a subdivision surface, else the face normal. `BakeBuffers` gains the authored face index of each covered texel, -1 where not covered.
  - verify: gtest — a sphere's authored corner normals equal its normalised positions within 1e-3; a cube with scheme none keeps face normals and with catmullClark gets smoothed ones; each texel of a four-face grid holds its own face's index.
  - size: M

## Phase 1097.2: The maps

- [ ] M1097.P2.T1 — Curvature, convexity and cavity
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MaterialBake_Test.cpp`
  - approach: per texel at p with normal n, probe the surface inside the radius r: pick a point on a disc of radius r about p, and cast through it along n, the tangent or the bitangent (half, quarter, quarter), so faces beyond a hard edge are found too. For each hit q within r, with normal m, on the same mesh, sum dot(m - n, q - p) and |q - p|², weighted by the inverse of the chance of picking q over all three axes. The value is r times the ratio of the sums, which is exactly r / R on a sphere of radius R. Skip hits closer than the ray offset. Same Hammersley and per-texel seed as ambient occlusion; cancel check per row. Convexity and cavity are the two halves of the same pass, computed once when several are chosen.
  - verify: gtest — a sphere of radius 1 with r 0.25 gives 0.25 within 3%, and -0.25 turned inside out; a plane gives 0 within 1e-4; a cube's face is 0 further than r from an edge and rises steadily towards it; an L-shaped inside corner is negative; a 1x1 and a 50x50 face cube agree within noise; convexity minus cavity equals curvature.
  - size: L
- [ ] M1097.P2.T2 — Thickness
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MaterialBake_Test.cpp`
  - approach: cosine-weighted rays into the mesh about -n, from just below the face. A ray's depth is its hit distance times its cosine to -n, capped at Thickness Distance; a miss counts as that distance. The value is the mean depth over Thickness Distance.
  - verify: gtest — a wide slab of thickness h gives h / D within 2% away from its rim, and 1 when h exceeds D; a single-sided card gives 1; a neighbouring mesh inside the distance changes nothing.
  - size: M
- [ ] M1097.P2.T3 — Bent normal
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MaterialBake_Test.cpp`
  - approach: the normalised sum of ambient occlusion's unblocked ray directions, with its samples, distance and scope; when both maps are chosen, trace once and fill both. Write it in Normal Space through the frames Normal uses, named `bentNormal`, `objectBentNormal` or `worldBentNormal`.
  - verify: gtest — an open plane gives (0.5, 0.5, 1) in tangent space within noise; beside a tall wall it leans away from the wall; a sealed box's inside gives the surface normal; ambient occlusion is bit-identical with and without bent normal chosen.
  - size: M
- [ ] M1097.P2.T4 — Position
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MaterialBake_Test.cpp`
  - approach: the raster's world position, taken to the mesh's own space for Object. Bounds maps each axis of the mesh's bounding box, in that space, to 0-1. Named `position` or `worldPosition`.
  - verify: gtest — a moved and scaled cube's object positions equal the unmoved cube's; Bounds spans exactly 0 to 1 at the corners; a flat card gives 0 along its normal.
  - size: M
- [ ] M1097.P2.T5 — ID
  - files: `Engine/Nodes/Scene/MaterialBakeMaps.{h,cpp}`, `Engine/Nodes/Scene/MaterialBake.{h,cpp}`, `Tests/Scene/MaterialBake_Test.cpp`
  - approach: from P1.T2's face indices. Mesh and Material hash the prim path and the preview-purpose bound material path. Subset uses the mesh's `UsdGeomSubset` children, a later one winning on overlap. UV Island joins faces that share an edge with equal UVs at both ends. The hash picks a hue, saturation and brightness that keep colours bright and apart; islands are numbered by their lowest face.
  - verify: gtest — two meshes, two subsets and two islands each give two flat colours at least 0.1 apart; adding a third mesh leaves the first two colours alone; padding holds only existing colours.
  - size: M

## Phase 1097.3: Node, docs and GUI

- [ ] M1097.P3.T1 — Knobs
  - files: `Engine/Nodes/Scene/USDBakeTextures.{h,cpp}`, `Tests/Scene/USDBakeTextures_Test.cpp`
  - approach: the toggles and settings in Scope, script names matching their labels (`curvature`, `curvatureRadius`, `idBy`, ...). Group the panel under Material, Surface Maps and Output headings, keeping every existing script name. Occlusion settings enable for Ambient Occlusion or Bent Normal; Normal Space for Normal or Bent Normal; Curvature settings for any of its three maps. Radii and distances of zero or less, or no samples, are errors before any file is written. Tooltips say what the value means and what to use it for.
  - verify: gtest — names, labels, defaults and enabled states; each toggle alone writes exactly its own files over two tiles; a mesh with no material bakes; an abort during curvature stops with no error.
  - size: M
- [ ] M1097.P3.T2 — GUI test
  - files: new `Tests/gui/m1097_utility_maps.py`
  - approach: follow `m313_usd_bake_textures.py`. Bake every new map of a cube and a sphere at 1024 with its heartbeat timer running, load each file through Read into the viewer, then cancel a second bake.
  - verify: the files exist and are not constant where they shouldn't be; no heartbeat gap over 200 ms; cancel closes the dialog within 1 s; one captioned screenshot of the panel and one contact sheet of the maps.
  - size: M
- [ ] M1097.P3.T3 — Docs
  - files: `Engine/Nodes/Scene/docs/USDBakeTextures.md`
  - approach: every new control and channel name, what each value means, how the radius relates to scene units, the thin-blade limit, and short recipes for edge wear (Convexity), dirt (Cavity times Ambient Occlusion) and translucency (Thickness). Mention loading the maps as raw data. Name no other software.
  - verify: the docs build passes and every new script name appears.
  - size: M

**Verification gate:** SceneRaster, MaterialBake, USDBakeTextures, USDWrite and USDTexturePaint ctests pass; `m313_usd_bake_textures.py` and `m1097_utility_maps.py` pass at 1920x1080; the docs build passes; PR CI is green. The user accepts the maps on an AppImage with a steps file, on a production-density asset.

## Decisions

- 2026-12-26 — Curvature and cavity, thickness, bent normal and position, and ID maps are all wanted (user).
- 2026-12-26 — Files first, then a live node, as two milestones; high-to-low baking is its own milestone (user).
- 2026-12-26 — Curvature is traced within a radius rather than read from the mesh's points: point-based curvature depends on tessellation and shows nothing inside large flat faces next to a hard edge. `GeoMeasure` already gives the point-based kind for geometry.
