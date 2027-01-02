# M793 - USD Scatter Instances

The one-node scatterer, a port of Solaris Scatter Instances and the counterpart of Clarisse's Scatterer. It scatters weighted prototype groups over mesh prims on the stage, with count, density, texture, primvar, ambient-occlusion, slope, camera and proximity masks, orient-to-surface, spin, scale and peak-offset variation, material binding and random shading primvars. It authors a PointInstancer when it cooks. Every control is ported, and a live node-graph image can stand in wherever Solaris takes a texture map (user, 2026-12-05).

References and code (2026-12-05):
- `.local/docs/houdini/nodes/lop/scatterinstances.md`. Parameters by section:
  - Top level: Primitive Path, Execution Mode, Up Axis, Enable Camera, Camera Path.
  - Source Geometry: Prim Pattern, Animation; Input Primvars: Rest Primvar; Texture Coordinates: TexCoord Source, TexCoord Primvar.
  - Scattering: Point Count Method.
    - Number of Instances: count, map, primvar.
    - Instance Density: density, maps, primvar, Scatter in Texture Space.
    - Face Centroids: map, primvar, Max Point Limit, Relax Iterations, Seed.
  - Masks:
    - Up Axis Direction: Max Angle, Reverse, Cast Shadows, Invert.
    - Ambient Occlusion: Max Ray Distance, Input Min/Max, Invert.
    - Camera: frustum mask, padding, near/far overrides, Invert.
    - PointInstancers: points mask with radius, falloff, widths.
    - Meshes: objects mask with offset, falloff, bounding box only.
  - Transforms:
    - Orient to Surface: Surface Blend, Blend Variation, Spread Angle.
    - Spin: primvar, direction, variation, increments, map.
    - Scale: from scatter, variation, map.
    - Position: Peak Offset and Variation, map, Seed.
  - Prototypes: Add Prototypes from Second Input, Method; Prototype Groups: Prim Pattern, Weight.
  - Shading: Assign Material; Bind Material: Material Path, Purpose, Strength; Random Primvars: Seed. Built-in primvars `id`, `protoid`, `protogroup`.
- Point generation: the shared `GeoScatterCore` from M745 - GeoScatterAlign (F48 - Scatter Toolkit), over meshes converted with `Engine/Nodes/Geometry/GeoUsdConvert.cpp`. Image sampling: `GeoDisplace::fetchImage` / `GeoDisplaceImage::sample` (`Engine/Nodes/Geometry/GeoDisplace.cpp` ~:242, ~:699). Ray casts for AO and masks: M783 - Scene Ray Cast. Overlap option: M792 - Instance Overlap Removal. Camera mask: the shared frustum test from M1115 - Frustum Culling (`Engine/Geo/FrustumCullTest.h`).

## Scope

**In:**
- USDScatterInstances Scene node (USD Create submenu). Inputs: Scene (0), optional Prototypes scene (1, Add Prototypes from Second Input), and optional Mask image inputs (2–4: Density/Count Map, Scale/Spin Map, Peak Map). Every parameter above, with labels matching script names.
- Every "Texture Map" field takes a file path or "Input N". With an input, the node graph image is sampled through the TexCoord primvar.
- Execution Mode: only "Author PointInstancer" is offered. See Out.
- Prototype groups: rows of Prim Pattern and Weight, each matching one or more prototypes. The output instancer gets `protoIndices` plus the built-in `id`, `protoid`, `protogroup` and the Random Primvars (seeded per instance) as instance primvars, which M795 - Instance Primvars In Delegates makes render everywhere.
- Animation: deforming source meshes re-scatter per frame using Rest Primvar for stable placement, at `getSampleFrames()`.
- Natron addition: Remove Overlaps (`removeOverlaps`, off) with Overlap Shape, running M792's helper in Remove mode after the transforms are applied.
- Docs `Engine/Nodes/Scene/docs/USDScatterInstances.md`.

**Out:**
- Render-time Hydra generative procedural execution: no milestone. Authoring at cook time renders identically in every delegate.
- Image-driven attributes on native geometry: M794 - Attribute From Map.

**Edge cases:**
- No mesh matches Prim Pattern: empty instancer and a warning.
- A camera mask with no camera at Camera Path: node error.
- A texture map input not connected while selected: node error naming the input.
- AO masks on a heavy stage: AO uses `SceneRayCaster` with Maximum Ray Distance, and its cost is reported in the PR body.

**Assumptions:**
- Unconfirmed: `GeoScatterCore` (M745) exposes per-face density weighting, which Instance Density with maps needs.

## Phase 793.1: Scatter

- [x] M793.P1.T1 — Source, point generation and density masks
  - files: `Engine/Nodes/Scene/USDScatterInstances.{h,cpp,reg.inc}` (new), `Engine/CMakeLists.txt`, `Tests/USDScatterInstances_Test.cpp` (new)
  - approach: Add the Source Geometry, Texture Coordinates and Scattering sections. Convert matched meshes to `GeoDetail` in world space and generate points with `GeoScatterCore` (count, density, face centroids, relax, seed). Sample maps from a file or a node image input through UVs (the GeoDisplace pattern). Primvar-driven counts and densities.
  - verify: gtests. Count 1000 on a plane gives 1000 points on it. A density map that is black on the left half puts no points there. The same seed gives the same points.
  - size: L
- [x] M793.P1.T2 — Masks
  - files: `Engine/Nodes/Scene/USDScatterInstances.cpp`, `Tests/USDScatterInstances_Test.cpp`
  - approach: Up Axis Direction (slope), Ambient Occlusion (rays through `SceneRayCaster`), Camera (`FrustumCullTest` with padding, plus near/far), PointInstancers and Meshes proximity masks, each with Invert and falloff as documented.
  - verify: gtests. A slope mask with Max Angle 30 on a hemisphere keeps points only near the top. A camera mask keeps only points in the frustum. A mesh-proximity mask with offset 1 removes points within 1 unit of a box.
  - size: L
- [x] M793.P1.T3 — Transforms, prototypes, shading and authoring
  - files: `Engine/Nodes/Scene/USDScatterInstances.cpp`, `Engine/Nodes/Scene/docs/USDScatterInstances.md` (new), `Tests/USDScatterInstances_Test.cpp`, `Tests/gui/m793_scatter_instances.py` (new)
  - approach: Orient to Surface, Spin, Scale and Position (peak offset) with their maps and primvars. Prototype groups with weights, and second-input prototypes. Assign or Bind Material. Built-in and random primvars. Remove Overlaps. Author the PointInstancer at Primitive Path, time-sampled when the source animates.
  - verify: gtests. Weights 1:3 across two groups give about 25/75 over 10k points. Surface Blend 1 aligns every instance up axis to the normal. `protogroup` and Random Primvars are present with instance interpolation. Remove Overlaps leaves no overlapping boxes. Xvfb script: scatter trees on a terrain and render in Storm. Screenshot.
  - size: L
- [x] M793.P1.T4 — Parameter audit
  - files: report only (PR body), `.local/docs/houdini/nodes/lop/scatterinstances.md`, `Engine/Nodes/Scene/USDScatterInstances.h`
  - approach: Tabulate every Solaris parameter against its knob and default, and flag gaps (Execution Mode is justified).
  - verify: Every parameter heading is covered.
  - size: S

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m793_scatter_instances.py`. `USDScatterInstances_Test` passes. The audit table is in the PR body. A terrain-scatter screenshot is shared.

## Decisions
- 2026-12-05 — Port Solaris Scatter Instances (not the Instancer LOP) as the one-node scatterer. GeoToUSD already covers points → PointInstancer (user, grill).
- 2026-12-05 — Any texture map can be a live node-graph image input (user, grill).
- 2027-01-02 — Implemented at 94b9127a34 (syntax-checked; 9 gtests + GUI script not yet run). Remove Overlaps deferred to follow-up M1222 - USDScatterInstances Remove Overlaps: M792's `Engine/Geo/InstanceOverlap` exists only on `feature/f50-set-dressing-tools`. No USD scatter tool in the meadow dump; defaults follow the `.local/docs` scatter pages, batch 1–2 and USD conventions. Reuses `scatterGeometry()` (no `GeoScatterCore`); map fetch follows `GeoScatter::fetchTexture`; node is in the USD Prims menu (no Create submenu); test at `Tests/Scene/USDScatterInstances_Test.cpp`; camera near/far computed in the node.
- 2027-01-02 — Review round 1 (Claude opus, PR #960): 13 fixed (valid prototype indices, empty groups dropped, rigid/deforming animation, authored extent; tests for animation, masks, second-input prototypes). Fixes at fd62a084e7.
- 2027-01-02 — Gate 3: half-precision quaternions normalised before SetRotate (rigid scales and extents were ~1e-3 too large); test bound for spun dots; GUI scale 0.8 with measured floors; usd_toolbar_menu gains USDEditMaterial (missing on main too; inbox). At c9c7bb9626.
