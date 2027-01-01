# M742 - GeoScatter Houdini Parity

First member of F48 - Scatter Toolkit (user, 2026-12-03: "match houdini, basically"). GeoScatter gets
every control of Houdini's Scatter SOP on surfaces and curves: density by attribute and by texture,
count per primitive, texture-space scattering, full relax-radius controls, every output attribute, and
pattern-based transfer of any attribute. Volumes are M743 - GeoScatter Volumes.

Code (origin/main, 2026-12-03):
- `Engine/Nodes/Geometry/GeoScatter.{h,cpp,reg.inc}`, `Tests/GeoScatter_Test.cpp`. Knobs today
  (`GeoScatter.h` ~39-51): Group, Generate By (count/density), Count, Density, Seed, Pscale, Relax Points,
  Relax Iterations, Transfer N/UV/Cd toggles, Output Source Prim, Output Source Prim UV.
- Polygons only (`GeoScatter.cpp` ~364 skips other primitive types); density is one global scalar
  (~391); `std::mt19937_64` stratified picks (~398); `relax()` (~238).
- Attribute transfer: `findTransferSource` (~324-339), `geoBlendElement`/`geoCopyElement` from
  `Engine/Nodes/Geometry/GeoInterpolate.h` (~66, ~76).
- Curves: Bezier/polyline primitives from M420 - Spline Curve Primitive.
- Houdini reference: `.local/docs/houdini/nodes/sop/scatter.md` (Parameters ~64-198).

## Scope

**In:**
- Every Houdini Scatter parameter except the volume-only ones, labels matching script names:
  Group; Generate (By Density, Count per Primitive, In Texture Space); Force Total Count + Total Count;
  Density Scale; Density Attribute (point/vertex/prim/detail); Override Prim Area (value or prim
  attribute); Density Texture (an optional image input, sampled through the UV Attribute); UV Attribute;
  Count per Prim Attribute (int or prim attribute); Max Point Limit; Global Seed; Primitive Seed
  Attribute; Randomize Point Order; Relax Iterations; Use Geometric Normals; Scale Radii By; Max Relax
  Radius; Prim Num Attribute; Prim UVW Attribute; Output Density Attribute; Output Radius Attribute;
  Output ID Attribute; Output Radius and Density in Texture Space; Point/Vertex/Primitive/Detail
  Attributes and Detail as Detail (attribute and group patterns).
- Scatter on curves by length, on polygons by area.
- A fourth Generate mode, On Projection Plane (user, 2026-12-26: parity with the Meadow scattering
  tools, https://github.com/beatreichenbach/houdini-meadow). Points are generated on a plane and
  dropped onto the surface, so they stay where they are when the surface changes. Knobs: Plane
  Translate (0,0,0), Plane Rotate (0,0,0), Plane Scale (10,10,10), Show Projection Plane (off, viewer
  guide). The mode works with Density Scale, Max Point Limit, Global Seed, Randomize Point Order, every
  Relax control, the outputs and the attribute transfer.
- Old knobs (Transfer N/UV/Cd, Output Source Prim, Pscale, Generate By) are replaced, not kept.

**Out:**
- Volumes: M743 - GeoScatter Volumes.
- Attribute Interpolate and Points From Volume: M744 - AttribInterpolate And PointsFromVolume.
- Scatter and Align: M745 - GeoScatterAlign.
- Tetrahedra (no tet primitive exists).

**Edge cases:**
- Max Point Limit exceeded: generation stops at the limit with a node warning stating the would-be count.
- Density Texture connected but no UV Attribute on the input: node error naming the attribute.
- On Projection Plane, surface that folds over itself: each point lands on the topmost surface along
  the plane's down direction. Points with nothing below them are dropped.
- On Projection Plane, Density Attribute, Override Prim Area, Density Texture and Primitive Seed
  Attribute are disabled: they would tie points to the surface. Thin by a mask with GeoPrune (M1114 -
  Point Prune Cluster And Transform) instead.
- A Plane Scale component of 0: node error.
- Negative density values: treated as zero, as Houdini does.
- Old projects with the old knobs: no migration (no backward compat).

## Decisions

- 2026-12-03 — Density Texture comes from an optional image input, not a file path (user).
- 2026-12-03 — Scatter work ships as one Feature, F48 - Scatter Toolkit, with AttribInterpolate,
  PointsFromVolume and ScatterAlign (user).
- 2026-12-03 — Lands after F21 - Geometry Operators and F11 - Texture Painting (user; F22 - Native VDB,
  also named, has landed).
- 2026-12-26 — The stable scatter of the Meadow tools is a GeoScatter mode, not a second scatter node
  (user).
- 2026-12-26 — Its point pattern is one tile of Plane Scale X by Z that repeats across the plane, relaxed
  with wrap-around at the tile edges. That is what makes a point independent of the surface's extent. A
  larger Plane Scale repeats less often. Density Scale stays points per square world unit (planner).
- 2026-12-31 — All tasks implemented in b2e2378465 on milestone/m742-geoscatter-houdini-parity (unbuilt; verified in the combined F48 gate). Knob renames: generateBy→generate, count→totalCount, seed→globalSeed; transferN/transferUV replaced by attribute patterns; fixed pscale knob and GeoScatterSampleCache removed; new defaults By Density, Total Count 5000, relax on. Density Texture is an image input, not a path. Defaults set from memory (Max Point Limit on, global seed 0, geometric normals on) and the pscale replacement are being checked against .local/docs.
- 2026-12-31 — Checked against .local/docs scatter.md: it states no defaults, so the remembered defaults stand; no plain pscale control (keep removed; randomised pscale belongs to M745 - GeoScatterAlign). Fixed in 440936f8a5: Density Attribute applies in In Texture Space (scatter.md:95), drawn at peak density then thinned per triangle; Force Total Count is By Density only (scatter.md:85).

## Phase 742.1: Generation

- [x] M742.P1.T1 — Houdini knob set
  - files: `Engine/Nodes/Geometry/GeoScatter.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoScatter.md`,
    `Tests/GeoScatter_Test.cpp`
  - approach: replace the knob set with the list under Scope In (pages: Generation, Relax, Output,
    Attributes), with Houdini's defaults and enable/visibility rules (e.g. Density Scale off under Force
    Total Count); keep today's By Density and count paths working through the new knobs; add the optional
    Density Texture image input (input 1). Update the docs page.
  - verify: existing scatter tests, ported to the new knob names, pass; a test checks the knob list and
    defaults.
  - size: M

- [x] M742.P1.T2 — Density attribute, prim area override and seeds
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: per-primitive expected count = Density Scale × density attribute (averaged over the prim
    for point/vertex classes) × area (or Override Prim Area); Force Total Count distributes exactly N by
    that weight; per-prim RNG streams from Global Seed mixed with Primitive Seed Attribute; Randomize
    Point Order shuffles the output; Max Point Limit.
  - verify: gtests: a density attribute of 0 on half the prims leaves them empty; Force Total Count gives
    exactly N; changing one prim's seed attribute changes only that prim's points; limit warning fires.
  - size: L

- [x] M742.P1.T3 — Count per Primitive
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: exact count per prim from an int or an int prim attribute; relax per primitive so points
    stay on their prim.
  - verify: gtests: each prim gets exactly its attribute's count; relaxed points keep their `primnum`.
  - size: M

- [x] M742.P1.T4 — Scatter on curves
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: polyline and Bezier primitives contribute length (density per unit length); sample by arc
    length; relax along the curve; prim UVW is the curve parameter.
  - verify: gtests: point count ≈ density × length on a known curve; all points lie on the curve.
  - size: M

## Phase 742.2: Texture space

- [x] M742.P2.T1 — In Texture Space and Density Texture
  - files: `Engine/Nodes/Geometry/GeoScatter.{h,cpp}`, `Tests/GeoScatter_Test.cpp`
  - approach: In Texture Space scatters into the UV unit square (scaled by Density Texture when
    connected, else Density Scale), then maps each point to every surface location whose UV covers it
    (triangle UV-space lookup); By Density with Density Texture multiplies each sample's density by the
    texture value at its UV. Read the image input at the node's frame; luminance or a chosen channel.
  - verify: gtests with a black/white half texture: points only land where the texture is white, for
    both modes; a mesh whose UVs tile twice gets points in both copies.
  - size: L

## Phase 742.3: Relax and outputs

- [x] M742.P3.T1 — Relax radii controls
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: per-point radius = 0.5/density (curves) or the surface equivalent of
    1/sqrt(density) per Houdini's formula, × Scale Radii By, clamped by Max Relax Radius (default half the
    bbox diagonal); relax uses N unless Use Geometric Normals; texture-space relax in UV.
  - verify: gtests: Scale Radii By 0 leaves points unrelaxed; denser regions keep higher density after
    relax.
  - size: M

- [x] M742.P3.T2 — Output attributes
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: optional `sourceprim`-style outputs renamed to Houdini's: prim num, prim uvw, density,
    radius (`pscale`), `id`, each with a name knob; computed after relax; the texture-space option
    switches radius/density to UV units.
  - verify: gtests: prim num + prim uvw reconstruct each point's P to 1e-6 on the source.
  - size: M

## Phase 742.4: Attribute transfer

- [x] M742.P4.T1 — Pattern-based attribute transfer
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: Point/Vertex attributes interpolated with `geoBlendElement` at the sample's barycentric
    weights; Primitive attributes copied; Detail attributes copied onto points; Detail as Detail kept as
    detail attributes; groups matched by the same patterns become point groups. Patterns use the
    existing attribute pattern matcher (grep `matchesPattern` under `Engine/Geo`).
  - verify: gtests: `*` transfers every attribute class correctly; `^Cd` excludes; a prim group becomes a
    point group.
  - size: M

## Phase 742.6: Projection plane

- [x] M742.P6.T1 — On Projection Plane mode
  - files: `Engine/Nodes/Geometry/GeoScatter.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoScatter.md`,
    `Tests/GeoScatter_Test.cpp`
  - approach: generate one tile of points in plane space (count = Density Scale × tile world area),
    relax it with wrap-around, repeat it over the tiles the surface's projected bounds touch, and cast
    each point along the plane's -Y with `GeoBVH`, keeping the topmost hit. The hit gives prim num, prim
    uvw and the attribute transfer. Random streams are keyed on tile and point number, never on the
    surface. Randomize Point Order orders by a hash of that key, so `id` is stable too.
  - verify: gtests: raising one corner of a grid moves no point elsewhere (exact X and Z); enlarging the
    grid keeps every existing point; a hole removes only the points over it; the count is density × area
    within 3σ; points across a tile edge are no closer than points inside a tile; a rotated plane scatters
    a wall.
  - size: L

- [x] M742.P6.T2 — Projection plane guide
  - files: `Engine/Nodes/Geometry/GeoScatter.{h,cpp}`, `Tests/gui/m742_projection_plane.py` (new)
  - approach: Show Projection Plane draws the tile outline and its down direction in the viewer, and the
    standard transform handle edits Plane Translate, Rotate and Scale, both through
    `GeoNodeHandles.h` as the other geometry nodes do.
  - verify: Xvfb script: the guide shows and hides with the knob; dragging the handle changes the knobs
    and is one undo step. Captioned screenshot.
  - size: M

## Phase 742.5: Audit

Runs last, after Phase 742.6.

- [x] M742.P5.T1 — Parameter audit
  - files: report only (PR body); `.local/docs/houdini/nodes/sop/scatter.md`,
    `Engine/Nodes/Geometry/GeoScatter.h`
  - approach: list every parameter in the Houdini doc's Parameters section and the matching GeoScatter
    knob, its default and behaviour; mark volume-only ones as M743's; flag any missing.
    Add the four projection plane knobs listed in Scope In.
  - verify: the table covers every parameter heading in the doc with no unexplained gap.
  - size: S

**Verification gate:** release build, full ctest (`GeoScatter_Test` and the attribute tests), and `--gui`
running `Tests/gui/m742_projection_plane.py`; the audit
table in the PR body has no gaps; screenshot of a texture-driven scatter shared; UAT collected at
F48 - Scatter Toolkit.
- 2026-12-31 — Gate 2 fix (15a9188415): GeoScatter added to both Node Handle tool lists; texture-space relax wraps at tile seams (points on unit-square edges were counted twice). m624's Cycles failure was a main regression from F68 (`hydraLagsStage` ignored the active renderer); fixed here and on its own as M1204 - Cycles Holds Geometry Edits (PM).
- 2026-12-31 — Gate 3 (3b4f8e5c89): turning Show Projection Plane off drops GeoScatter's handles, so the viewer falls back to Select, as for every handle node; turning it back on doesn't reselect the Node Handle tool. The GUI script reselects it; keeping the tool while the panel stays open would change every handle node and was left alone (PM).
- 2027-01-01 — Merged into feature/f48-scatter-toolkit with F48 batch 1: PR #912 as 4b74be6445 (gate 4 53002427493 and PR CI 53016868866 green) (PM).
