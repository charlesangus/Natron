# M623 - Native Geometry Scene Index Instancing

Member of F41 - Native Geometry Scene Index. Extend GeoSceneIndex (M622 - Native Geometry Scene Index Core) to every instancing form GeoUsdConvert emits. Renderer plugins see data after UsdImaging's own chain, so the scene index must do UsdImaging's PointInstancer and native-instance jobs itself. Background: `PLAN/DESIGN/2026-11-26-m617-research/bypass-feasibility.md` §1 (Packed / instancing row) and §2.

## Scope

**In:**
- PointInstancer partitions become a Hydra instancer prim with `instancerTopology` and instance primvars (positions, orientations, scales, protoIndices), and prototype prims with `instancedBy`.
- Native instances (`instanceable` with internal references) are synthesised as Hydra instancers.
- Packed USD prims (an `over` on the source path) draw as they do in a geometry view today: bounds guides only. Those guides are M625 - Native Geometry Viewer Stage Readers' to move.
- Instancing fixtures in the parity oracle.
- Packed copies' `viewportlod` (Display As from M680 - CopyToPoints 2.0 Parity) honoured in the viewer, and a million-copy CopyToPoints that orbits smoothly (user, 2026-11-30).

**Out:**
- Packed instances in viewer Cycles: M616 - Packed Instances In Viewer Cycles. Cycles and MoonRay viewers keep the staged path.

**Edge cases:**
- Zero instances gives an instancer with empty topology, not a missing prim.
- A protoIndices-only change dirties only the instance primvar, not the prototypes.
- Instances of one prototype with different `viewportlod` values split into one instancer per value, so each draws its own way.

## Phase 623.1: Instancing

- [x] M623.P1.T1 — Point instancers as Hydra instancers
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.h/.cpp`, `Tests/Scene/GeoSceneIndex_Test.cpp`
  - approach: map GeoUsdConvert's PointInstancer partitions and Prototypes children (`GeoUsdConvert.cpp` ~1170-1196, 1477-1530) to an instancer prim (`HdInstancerTopologySchema`, instance-rate primvars) plus prototype prims carrying `HdInstancedBySchema`. Extend M622.P1.T2's diffing, so an instance-transform change dirties only the instancer primvars.
  - verify: GeoSceneIndex_Test checks the instancer topology, the instance primvars and instancedBy for a copy-to-points detail with two prototypes. A transform-only change dirties only the instancer's primvars.
  - size: L
- [x] M623.P1.T2 — Native instances as synthesised instancers
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.h/.cpp`, `Tests/Scene/GeoSceneIndex_Test.cpp`
  - approach: for GeoUsdConvert's native-instance mode (`instanceable` + internal references, ~1511-1513), emit one prototype per distinct source and one instancer whose instance transforms are the packed prims' transforms. This is the job UsdImaging's native-instancing propagation does today. Packed USD prims emit no geometry.
  - verify: GeoSceneIndex_Test checks that a packed native detail with three instances of one prototype gives one prototype and one instancer with three transforms.
  - size: L
- [x] M623.P1.T3 — Instancing fixtures in the parity oracle
  - files: `Tests/Scene/GeoSceneIndexParity_Test.cpp`
  - approach: add the M623.P1.T1 and T2 fixtures. Compare flattened per-instance world transforms and prototype geometry, not raw prim layout, because UsdImaging's propagated prototypes use different paths.
  - verify: the parity test passes for both instancing modes.
  - size: M

- [x] M623.P1.T4 — Honour viewportlod on instanced copies
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.h/.cpp`, `Tests/Scene/GeoSceneIndex_Test.cpp`
  - approach: Read the packed primitive's `viewportlod` string (full/points/box/centroid/hidden, written by CopyToPoints' Display As in M680 - CopyToPoints 2.0 Parity, or by any node). Group instances by value: full → the prototype; box → a bounds prototype (the same box guide as a bounds draw mode); centroid → a single-point prototype; points → a points prototype from the prototype's points; hidden → no instances. Also honour a `primvars:viewportlod` / drawMode arriving from USD the same way.
  - verify: GeoSceneIndex_Test: a detail with packed copies at each of the five values gives the expected prototype per instancer and no instances for hidden.
  - size: M
- [x] M623.P1.T5 — A million-copy orbit bench
  - files: `tools/bench/heavy_scene_bench.py` (or a sibling bench script), `tools/bench/README.md`
  - approach: Add a bench preset: a 1,000-polygon mesh packed-copied onto 1,000,000 scattered points by CopyToPoints, viewed in the geometry viewer, orbited like `budget_orbit`, reporting fps and the time from cook to first frame. Run it on the GPU host or a cloud GPU, before and after this milestone in one sitting.
  - verify: the bench runs and its before/after numbers are in `## Decisions`.
  - size: M

**Verification gate:** GeoSceneIndex_Test and GeoSceneIndexParity_Test pass in ctest, including the instancing and viewportlod fixtures; the million-copy bench runs before and after on a cloud RTX 3090 (the ≥30 fps orbit target moved to M626 - Native Geometry Viewer Bench And Checks, after the viewer cutover). PR CI is green against the F41 - Native Geometry Scene Index branch.

## Decisions

- 2026-11-30 — CopyToPoints viewer half lands here (user): drawing CopyToPoints' packed copies as Hydra instancers, Display As (`viewportlod`) and a million-copy orbit bench extend this milestone rather than a new one.
- 2026-12-01 — protoIndices is served only as `instancerTopology/instanceIndices` (how UsdImaging hands it to Hydra), not also as a primvar; a protoIndices-only change dirties only `instancerTopology/instanceIndices`. Instance transforms are `hydra:instanceTranslations/Rotations/Scales` (instance interpolation). A detail with zero instances gets no instancer partition from GeoUsdConvert, so there is nothing to serve, matching the staged path. Task verifies are batched into one remote gate per phase (Docker unavailable).
- 2026-12-01 — Native instances (M623.P1.T2): the instancer is the native partition's own Xform (e.g. `/geo/instances_0`), serving `hydra:instanceTransforms`; prototypes stay at their convert paths under the class container, which is now served as a typeless prim. `instance_<i>` prims are not served. Point-instancer ↔ native switches are a retype.
- 2026-12-01 — viewportlod (M623.P1.T4): nothing writes `viewportlod` yet (M680 - CopyToPoints 2.0 Parity is todo), so it is built to M680's spec: the packed primitive's string wins, then the instance prim's `primvars:viewportlod`/`model:drawMode`, then the prototype root's. Stand-ins are extra prototype slots in the same instancer (`proto_<k>_points|_box|_centroid`), so instance primvars never change. Instancers nested inside a prototype read only USD-authored levels.
- 2026-12-01 — Million-copy orbit bench (M623.P1.T5), cloud RTX 3090 (Vast, driver 580.95), one VM, before = F41 tip 1f9a81b94c, after = d844a29c6b: million_copy_orbit cook→first frame 2700 ms / 2732 ms, orbit 29.6–29.8 fps both; copy_orbit_10k 1345 / 1366 ms, ~29.7 fps both. Before and after are identical because nothing draws through GeoSceneIndex until M624 - Native Geometry Viewer Cutover wires it into Storm, and every run sits at ~29.8 fps whatever the copy count, which points to the bench's orbit driver pacing at ~30 Hz rather than the renderer. So the ≥30 fps gate can't be met or failed here: it moves to M626 - Native Geometry Viewer Bench And Checks (task M626.P1.T4), which runs after the cutover and must first lift the driver's ceiling. Results: `.local/vast/runs/cloud-gpu-20261201T162153Z/`.
