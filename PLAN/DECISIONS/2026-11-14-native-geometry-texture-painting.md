# Native geometry is a first-class texture-painting source

2026-11-14. Asked in `/cat-discuss` whether F11 - Texture Painting works on native geometry as well as USD, the user ruled out the `GeoToUSD` route as the answer: "We need native geometry support as a first class member, not via conversion." TexturePaint (M53 - Projected Texture Painting) reads only a composed `UsdStage`, so native geometry needed a `GeoToUSD` node first, and no test covered that path. After weighing one node with a Scene|Geometry input against a split, the user chose the split, in line with the SOP/LOP rule of `2026-09-18-geometry-is-a-fourth-data-kind.md`: `USDTexturePaint` (M53's node, renamed now, before F11's UAT) and `GeoTexturePaint` (M427 - Native Geometry Texture Painting) share one base, with a `GeoDetail` mesh source under SceneRaster. A third node, `GeoAttribPaint` (M429 - GeoAttribPaint Node), ports the Attribute Paint SOP and outputs geometry. Native UV Project, Flatten and Layout come in M428 - Native UV Operators, and a Viewer 2D/3D switch for image nodes with a 3D source in M430 - Viewer 2D/3D Switch. Rendering native geometry still crosses into USD through `GeoToUSD`.

## 2026-12-03 — F11 UAT round 2 decisions (user)

- USDCube gets a 3×2 UV atlas so each face paints on its own (user: "Yes, update the cube uvs").
- USDTexturePaint performance: keep the live texture stable during a stroke (user chose this one). Per-tile projection cache and a smaller default tile were not chosen.

## 2026-12-04 — F11 UAT round 3 findings (user)

- First USDTexturePaint stroke had hard grey edges (premult), gone after baking; GeoTexturePaint Buffer mode the same; Output=paint shows strokes unpremultiplied.
- "Paint over bg" must bake the stroke and composite it over the untouched background at texture resolution; the bg must not go through the buffer (blocky from afar).
- Clone offset can't be set in 3D: Ctrl-drag orbits.
- Performance still an issue; study Blender's texture paint for techniques.
- USDBakeTextures after USDLayerMaterial bakes only the input texture, not the paint.
- Rename USDLayerMaterial: it layers paint over a material, not a layered material; user suggested USDLayerTexturePaint or similar.
- Streaky flicker while painting, as if the stroke's RoD lags the stroke.
- Performance follow-up (user, 2026-12-04, after the Blender study): do both — make Direct the default paint model AND rework Buffer to draw only new dabs into a persistent buffer. Also fix the Direct overlay toggling, stroke restarts from Catmull-Rom tail changes, full mip regen per patch, and per-patch disk reads.
