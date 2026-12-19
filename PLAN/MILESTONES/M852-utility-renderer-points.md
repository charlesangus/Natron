# M852 - Utility Renderer Points

NatronUtility renders nothing for a points prim: `GetSupportedRprimTypes` lists only `mesh` (Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp:665) and `CreateRprim` errors on other types (:722-727). This milestone renders UsdGeomPoints as **Disc** (default), **Sphere** or **Pixel**, chosen by a "Point Shape" render setting, with a "Point Blend" Opaque (default) / Additive setting, in both Raster (default) and Ray modes, on GPU and CPU. Found in F19 - Particles UAT round 4 (user, 2026-12-08). Epic: E19. Targets main.

Design basis: shading (ShadeHit/ShadeSurface/ResolveHits) is shared CPU/SPIR-V (Utility/CMakeLists.txt:10-17); intersection differs — Embree on CPU (WavefrontCpu.cpp:491, Embree 4 has SPHERE_POINT and ray-facing DISC_POINT with time steps), Vulkan ray queries on GPU with an existing procedural-AABB path for movers (GpuTracer.cpp:1031-1036, 1099-1104; Intersect.slang:195-246; runs on lavapipe). Velocities are already resolved to point time samples (UtilityRendererPlugin.cpp:183-187). Raster mode draws a visibility buffer and rebuilds camera hits from it (RasterHits.slang:4-15). ~40 B/point (AABB + xyz,r) vs ~1.4 KB for a tessellated sphere. A ray-facing disc fits inside its sphere's box, so one GPU structure serves Disc and Sphere and switching shape rebuilds nothing.

## Scope

**In:**
- `points` rprim sized by `widths` (constant or vertex; radius = w/2; GeoUsdConvert writes widths = 2·pscale). Missing `widths` → 1.0 plus a scene warning.
- Frame-only render settings (no engine rebuild): `pointShape` "Point Shape" Disc / Sphere / Pixel; `pointBlend` "Point Blend" Opaque / Additive.
- Disc: radius w/2, facing the origin of whichever ray hits it (camera rays face the camera, so Raster impostors and Ray hits agree; shadows are round discs from any light, never edge-on); two-sided, normal toward the ray.
- Sphere: analytic.
- Pixel: the one pixel containing the projected centre, full coverage; width and jitter ignored; camera rays only (no shadows/reflections).
- Opaque: points occlude each other, shaded like surfaces; displayColor/displayOpacity (vertex/varying per point, constant/uniform per prim), materials, PointInstancer placements, `primvars:<name>` AOV, motion blur (time samples, velocities, transforms), AOVs, picking ids, deep, Project3D.
- Additive: every point in front of the nearest mesh adds albedo × opacity to beauty (unlit) and opacity to alpha (unclamped, matching ParticleRender); no occlusion among points, hidden by meshes in front, camera rays only, no shadows; excluded from every data AOV (depth, normals, ids, primvars, motion vectors, Cryptomatte, deep), which keep the mesh behind.
- Raster mode: Discs as camera-facing impostor quads, Pixels as point primitives, both writing correct depth and (placement, point) ids into the visibility pass; Spheres traced after the raster pass bounded by raster depth; Additive into a ONE/ONE attachment depth-tested against meshes without writing depth.
- Ray mode: all three shapes and both blends.
- Tests, Cycles parity (Sphere/Opaque), ParticleRender parity (Disc/Additive), a million-point bench, a GUI script.

**Out:**
- BasisCurves (file a stub under E19). Discs oriented by `normals`; Gaussian, sprite, card shapes. Per-point pick ids (`elementId`); selection highlight. `st` on points. Size caps.
- Follow-up candidate (user suggestion, not planned here): the 3D side of ParticleRender may become redundant — Space 3D (ParticleRender.cpp:1630-1650), Camera input/`cameraPath` (:1652-1660), `particleRenderProject` (:883), GPU splat (:1149, :1318), Blend Over-by-id/Additive (:1740-1750), Shape Disc/Gaussian and sprite/card/orientation knobs. Utility would not cover Gaussian falloff, sprites, oriented cards, Over by id, 2D space. Decide with the user after M852 using the P5.T3 parity result.

**Edge cases:** width ≤ 0 or non-finite → excluded (Pixel still draws). Wrong widths count → warning + constant fallback. Count changes inside the shutter → existing topology-varies rule (drawn at the frame, unblurred). Time-sampled widths sampled per step (parity scenes keep widths constant). Ray starting inside a sphere → far root. Centre behind the camera → not drawn (Pixel/Disc). Pixel motion: each pass/sample draws the point at its own time. Very large counts: chunked builds with stop polling (EmbreeTracer.cpp:54, 241-269); GPU over-budget via `Tracer::Status`.

**Assumptions (verify in P1/P3):** the velocity resolver covers `points`; lavapipe supports AABB ray queries and point lists at size 1; Embree DISC_POINT takes motion time steps.

## Phase 852.1: Scene and settings
- [x] M852.P1.T1 — Point geometries in UtilityScene, `UtilityPoints` rprim
  - size: M
  - files: Utility/UtilityScene.{h,cpp}, new Utility/UtilityPoints.{h,cpp}, UtilityRenderDelegate.cpp (:665, :722), new Tests/Scene/NatronUtilityPoints_Test.cpp
  - approach: `Geometry::kind` Triangles/Points + radii; `atShutter` samples xyz,r per step; sync points, widths (missing → 1.0 + setWarning), colours, AOV primvar, material, categories, instancer transforms; factor out UtilityMesh's primvar helpers.
  - verify: scene gtests for widths bindings, missing/mismatched warning, velocities-only prim gaining PointMotion.
- [x] M852.P1.T2 — Point Shape and Point Blend settings
  - size: M
  - files: UtilityRenderDelegate.h (beside :96), UtilityRenderDelegate.cpp settingDescriptors (:902), Engine/Nodes/Scene/UtilitySettings.cpp, HydraRenderImpl.cpp frameSettings (:1120), Wavefront.h WavefrontFrame, UtilityRenderPass.cpp (~:982)
  - approach: token settings, labels = script names, frame settings.
  - verify: changing either keeps the engine (onlyUtilityFrameSettingsDiffer) and reaches WavefrontFrame.

## Phase 852.2: Ray mode, CPU
- [x] M852.P2.T1 — Embree point geometry
  - size: M
  - files: Utility/EmbreeTracer.cpp, Utility/Tracer.h
  - approach: SPHERE_POINT / DISC_POINT, FLOAT4 (xyz,r) per time step, chunked; Pixel adds none. Hit convention (both tracers): primitive = point index; u,v = octahedral direction centre→hit (disc: its facing direction).
  - verify: tracer gtests for t, decoded normal per shape, misses.
- [x] M852.P2.T2 — Shade point hits
  - size: L
  - files: Kernels/UtilityTypes.slang (GeometryRecord padding → kind, radius offset), UtilityKernels.h, Surface.slang, ShadeHit.slang (:119-192), ShadeSurface.slang surfaceAt (:407)
  - approach: branch on kind for position, normal, colour, primvars, motion vectors; lavapipe rules (storage buffers, no push-constant loops, no variable-index local array fills, single exit in inlined helpers).
  - verify: CPU renders of the fixture: depth/normal/id/colour for Disc and Sphere; existing CPU suites green.
- [x] M852.P2.T3 — Pixel points in Ray mode
  - size: L
  - files: new Kernels/PointPixels.slang (CPU + SPIR-V), Wavefront.cpp, WavefrontCpu.cpp
  - approach: per sample, project each Pixel point at the sample's time, keep the nearest, merge into camera hits by t.
  - verify: one pixel per point; mesh in front hides it; motion smears.
- [x] M852.P2.T4 — Additive in Ray mode, CPU
  - size: L
  - files: Tracer.h (accumulatePoints), EmbreeTracer.cpp (filter callback), Wavefront.cpp, film add path
  - approach: sum albedo × opacity and opacity over point hits before the nearest mesh; Pixel via P2.T3; data AOVs untouched.
  - verify: overlaps sum, mesh in front hides, depth/id AOVs show only the mesh.

## Phase 852.3: Ray mode, GPU
- [x] M852.P3.T1 — Procedural points in GpuTracer/Intersect.slang
  - size: L
  - files: GpuTracer.{h,cpp}, Kernels/Intersect.slang
  - approach: one AABB BLAS for Sphere/Disc, swept boxes per segment for moving points, separate top-level list keeping the triangle fast path (:302-305); shape from the params buffer; shadow linking via casts(); compile inside the first submit's 30 s on lavapipe.
  - verify: GPU matches CPU within tolerance on lavapipe in the published image.
- [x] M852.P3.T2 — Additive accumulation on GPU
  - size: M
  - files: new Kernels/AccumulatePoints.slang, WavefrontGpu.cpp
  - approach: query point structures over [tMin, mesh t] without committing, summing as P2.T4.
  - verify: GPU Additive matches CPU Additive.

## Phase 852.4: Raster mode
- [x] M852.P4.T1 — Rasterise Discs and Pixels into the visibility pass
  - size: L
  - files: Kernels/RasterVisibility.slang (or new raster entries), CMakeLists.txt slang_add_raster, GpuTracer.cpp RasterScene, RasterHits.slang, RasterShadeAccumulate.slang
  - approach: Discs as camera-facing quads with a fragment ray-disc test (discard misses, write SV_Depth); Pixels as a size-1 point list snapped to the centre pixel; both write (placement, point); RasterHits rebuilds point hits.
  - verify: Raster and Ray agree for Disc and Pixel within NatronUtilityRaster_Test tolerance; mesh-only scenes unchanged.
- [x] M852.P4.T2 — Trace Spheres after the raster pass
  - size: M
  - files: RasterHits.slang or WavefrontGpu.cpp
  - approach: trace camera rays against point structures with tMax = raster depth; skipped without Sphere points.
  - verify: Raster and Ray agree for Sphere.
- [x] M852.P4.T3 — Additive in Raster mode
  - size: L
  - files: RasterVisibility / new additive raster entry, WavefrontGpu.cpp, film add
  - approach: Discs and Pixels into a ONE/ONE float attachment, depth-tested against mesh depth without writing; Spheres via P3.T2 bounded by raster depth.
  - verify: Raster Additive matches Ray Additive; data AOVs unchanged.

## Phase 852.5: Tests and GUI
- [x] M852.P5.T1 — Shape × blend × mode × device matrix
  - size: M
  - files: Tests/Scene/NatronUtilityPoints_Test.cpp, Tests/fixtures (small usda)
  - approach: AOVs, deep, motion (velocities and time samples), cancel stops; BenchAMillionPoints (pattern NatronUtilityMotion_Test.cpp:748); no caps.
  - verify: passes on CPU and lavapipe.
- [x] M852.P5.T2 — Cycles parity (Sphere, Opaque)
  - size: M
  - files: new test using CyclesTestUtils.h cyclesOrSkip
  - approach: per-sphere coverage and mean colour; stored crops ≤256 px half-float.
  - verify: passes; fails when widths are ignored.
- [x] M852.P5.T3 — ParticleRender 3D parity (Disc, Additive)
  - size: M
  - files: same test file
  - approach: same points through Utility (Disc, Additive) and ParticleRender (Space 3D, Disc, Additive, same camera); compare within tolerance; record the result for the follow-up.
  - verify: passes, or documented differences go to the user.
- [x] M852.P5.T4 — GUI script
  - size: M
  - files: Tests/gui/m852_utility_points.py (pattern m405_particles.py, natron_utility_viewer.py)
  - approach: particle loop and GeoScatter into Utility; every shape × blend in both modes; assert drawn coverage; screenshots.
  - verify: passes on a remote --gui gate; screenshots to the user.

**Verification gate:** NatronUtility* and points suites pass in PR CI (CPU + lavapipe, debug asserts); remote gate `--tests --gui Tests/gui/m852_utility_points.py`; UAT shows particles as Disc, Sphere, Pixel, Opaque and Additive with widths, displayColor and motion blur.

## Decisions
- 2026-12-09 — (user) Point shape is selectable: Disc (default) / Sphere / Pixel; discs rasterise in Raster mode; an Opaque/Additive point blend override. Missing widths → 1.0 + warning.
- 2026-12-09 — Disc faces the hitting ray's origin; Additive points are excluded from data AOVs (consultant choice, confirm at UAT along with unclamped Additive alpha).
- 2026-12-09 — (user suggestion) The 3D side of ParticleRender may become redundant; decide after M852.
- 2026-12-09 — Additive points use displayColor × displayOpacity, unlit (matches ParticleRender; ignores bound materials). Confirm at UAT.
- 2026-12-13 — Task checkboxes caught up after the fact: every task landed in the phase commits ae5b4185df..74dc20013a on m852-utility-renderer-points (PR #654); the per-task plan commits were missed.
- 2026-12-13 — Discs ignore their own point for rays spawned from it (CPU and GPU), instead of Embree's old "ray starts within the radius" rejection, which hid discs from a camera inside their radius. (PM call on the fixer's options.)
- 2026-12-13 — The GUI script's Raster section skips on runners without a usable GPU, like the other Raster GUI scripts; Raster coverage stays in ctest on lavapipe. (PM call.)
- 2026-12-13 — (user) Cycles parity narrowed to uncoloured spheres: hdCycles corrupts the heap on points with vertex displayColor + material (pre-existing Cycles-fork bug, filed to the inbox as a follow-up milestone).
- UAT accepted 2026-12-18 (user) with two tweaks, no further UAT: point render settings go in a twirldown (collapsible group); point alpha is clamped to 0-1 in additive mode too. Verify mechanically, then merge.
- 2026-12-18 — Merged as 1685440d40 (PR #654) after PR CI green on d3a61d06ba (main 963373c198); main then gained only M717 LiveSession files, merged per the disjoint-main decision.
