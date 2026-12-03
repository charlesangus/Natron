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
- Old knobs (Transfer N/UV/Cd, Output Source Prim, Pscale, Generate By) are replaced, not kept.

**Out:**
- Volumes: M743 - GeoScatter Volumes.
- Attribute Interpolate and Points From Volume: M744 - AttribInterpolate And PointsFromVolume.
- Scatter and Align: M745 - GeoScatterAlign.
- Tetrahedra (no tet primitive exists).

**Edge cases:**
- Max Point Limit exceeded: generation stops at the limit with a node warning stating the would-be count.
- Density Texture connected but no UV Attribute on the input: node error naming the attribute.
- Negative density values: treated as zero, as Houdini does.
- Old projects with the old knobs: no migration (no backward compat).

## Decisions

- 2026-12-03 — Density Texture comes from an optional image input, not a file path (user).
- 2026-12-03 — Scatter work ships as one Feature, F48 - Scatter Toolkit, with AttribInterpolate,
  PointsFromVolume and ScatterAlign (user).
- 2026-12-03 — Lands after F21 - Geometry Operators and F11 - Texture Painting (user; F22 - Native VDB,
  also named, has landed).

## Phase 742.1: Generation

- [ ] M742.P1.T1 — Houdini knob set
  - files: `Engine/Nodes/Geometry/GeoScatter.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoScatter.md`,
    `Tests/GeoScatter_Test.cpp`
  - approach: replace the knob set with the list under Scope In (pages: Generation, Relax, Output,
    Attributes), with Houdini's defaults and enable/visibility rules (e.g. Density Scale off under Force
    Total Count); keep today's By Density and count paths working through the new knobs; add the optional
    Density Texture image input (input 1). Update the docs page.
  - verify: existing scatter tests, ported to the new knob names, pass; a test checks the knob list and
    defaults.
  - size: M

- [ ] M742.P1.T2 — Density attribute, prim area override and seeds
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: per-primitive expected count = Density Scale × density attribute (averaged over the prim
    for point/vertex classes) × area (or Override Prim Area); Force Total Count distributes exactly N by
    that weight; per-prim RNG streams from Global Seed mixed with Primitive Seed Attribute; Randomize
    Point Order shuffles the output; Max Point Limit.
  - verify: gtests: a density attribute of 0 on half the prims leaves them empty; Force Total Count gives
    exactly N; changing one prim's seed attribute changes only that prim's points; limit warning fires.
  - size: L

- [ ] M742.P1.T3 — Count per Primitive
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: exact count per prim from an int or an int prim attribute; relax per primitive so points
    stay on their prim.
  - verify: gtests: each prim gets exactly its attribute's count; relaxed points keep their `primnum`.
  - size: M

- [ ] M742.P1.T4 — Scatter on curves
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: polyline and Bezier primitives contribute length (density per unit length); sample by arc
    length; relax along the curve; prim UVW is the curve parameter.
  - verify: gtests: point count ≈ density × length on a known curve; all points lie on the curve.
  - size: M

## Phase 742.2: Texture space

- [ ] M742.P2.T1 — In Texture Space and Density Texture
  - files: `Engine/Nodes/Geometry/GeoScatter.{h,cpp}`, `Tests/GeoScatter_Test.cpp`
  - approach: In Texture Space scatters into the UV unit square (scaled by Density Texture when
    connected, else Density Scale), then maps each point to every surface location whose UV covers it
    (triangle UV-space lookup); By Density with Density Texture multiplies each sample's density by the
    texture value at its UV. Read the image input at the node's frame; luminance or a chosen channel.
  - verify: gtests with a black/white half texture: points only land where the texture is white, for
    both modes; a mesh whose UVs tile twice gets points in both copies.
  - size: L

## Phase 742.3: Relax and outputs

- [ ] M742.P3.T1 — Relax radii controls
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: per-point radius = 0.5/density (curves) or the surface equivalent of
    1/sqrt(density) per Houdini's formula, × Scale Radii By, clamped by Max Relax Radius (default half the
    bbox diagonal); relax uses N unless Use Geometric Normals; texture-space relax in UV.
  - verify: gtests: Scale Radii By 0 leaves points unrelaxed; denser regions keep higher density after
    relax.
  - size: M

- [ ] M742.P3.T2 — Output attributes
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: optional `sourceprim`-style outputs renamed to Houdini's: prim num, prim uvw, density,
    radius (`pscale`), `id`, each with a name knob; computed after relax; the texture-space option
    switches radius/density to UV units.
  - verify: gtests: prim num + prim uvw reconstruct each point's P to 1e-6 on the source.
  - size: M

## Phase 742.4: Attribute transfer

- [ ] M742.P4.T1 — Pattern-based attribute transfer
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: Point/Vertex attributes interpolated with `geoBlendElement` at the sample's barycentric
    weights; Primitive attributes copied; Detail attributes copied onto points; Detail as Detail kept as
    detail attributes; groups matched by the same patterns become point groups. Patterns use the
    existing attribute pattern matcher (grep `matchesPattern` under `Engine/Geo`).
  - verify: gtests: `*` transfers every attribute class correctly; `^Cd` excludes; a prim group becomes a
    point group.
  - size: M

## Phase 742.5: Audit

- [ ] M742.P5.T1 — Parameter audit
  - files: report only (PR body); `.local/docs/houdini/nodes/sop/scatter.md`,
    `Engine/Nodes/Geometry/GeoScatter.h`
  - approach: list every parameter in the Houdini doc's Parameters section and the matching GeoScatter
    knob, its default and behaviour; mark volume-only ones as M743's; flag any missing.
  - verify: the table covers every parameter heading in the doc with no unexplained gap.
  - size: S

**Verification gate:** release build, full ctest (`GeoScatter_Test` and the attribute tests); the audit
table in the PR body has no gaps; screenshot of a texture-driven scatter shared; UAT collected at
F48 - Scatter Toolkit.
