# M878 - Scene Index Material Bindings

Last member of F11 - Texture Painting, added when main was merged into the Feature branch (user decision 2026-12-15, option B). F41 has Storm draw viewer geometry from the native `GeoSceneIndex` instead of a USD layer. F11's display-source binding (`SceneDisplayBinding`) still binds painted materials by authoring USD overs (a GeomSubset plus `material:binding`) over the geometry's layer. Under Storm, `HdMergingSceneIndex` puts the stage input first, so those overs break three things:
- the stage's identity xform overrides the native world xform;
- the over subsets are typeless, so they never reach Storm;
- every bake re-adds the mesh rprim, the rebuild F41 avoids.

Painted textures on native geometry are therefore wrong in Storm; other renderers are fine. In this milestone, `GeoSceneIndex` serves the bindings and subsets itself, and the material stays a USD layer.

## Scope

**In:**
- A USD-free material assignment from the display binding: the material path, the whole meshes it covers, and its (mesh, faces) subsets with a subset name.
- `GeoSceneIndex` serving `HdMaterialBindingsSchema` (allPurpose and preview) on the target meshes, and a typed geomSubset child carrying indices and a binding for each subset.
- The same assignment authored as USD overs for non-Storm delegates, appended after the geometry layer, through one Engine helper that both `GeoDisplay` and the tests use.

**Out:**
- Serving the material network from the scene index (option C, rejected): the material, live and UDIM textures stay in USD.
- Changes to how `primPattern` display sources bind USD stage prims.

**Edge cases:**
- An assignment naming a mesh or faces absent from the current snapshot: serve nothing for it, with no error, and serve it once the mesh appears.
- A binding change with unchanged geometry: only `materialBindings` is dirtied, and a subset prim added or removed. The mesh is never removed or re-added.
- No display source: no assignment, and no bindings or subsets served.
- A large detail: the assignment is rebuilt only when the selection or geometry changes, not on every frame.

## Phase 878.1: Assignment and serving

- [x] M878.P1.T1 — Material assignment in the payload
  - files: `Engine/ScenePayload.{h,cpp}`, `Engine/Nodes/Scene/SceneDisplayBinding.cpp`
  - approach:
    - Add `GeoMaterialAssignment`: material path, mesh paths, (path, faces) subsets, subset name, content hash, and the overs `SceneLayerEntry`.
    - Add `withGeometryBinding()` and `getGeometryBinding()` to `ScenePayload`; `isSameStack` and `isEmpty` must account for the assignment.
    - Split `authorBindingLayer`: the material layer stays on the stack, and the subset and binding overs become the assignment's separate entry.
  - verify: `Tests/Scene/SceneDisplayBinding_Test.cpp` asserts the assignment for a two-face group on `/geo/grid`: subsets `{"/geo/grid",{0,1}}` and no whole meshes. The material, subset and `st` checks still pass on the stage the helper composes.
  - size: M

- [x] M878.P1.T2 — GeoSceneIndex serves bindings and subsets
  - files: `Engine/Nodes/Geometry/GeoSceneIndex.{h,cpp}`
  - approach:
    - Add `setMaterialBindings(std::shared_ptr<const GeoMaterialAssignment>)`, taking the same viewer lock as `update()`.
    - Serve `HdMaterialBindingsSchema` (allPurpose and preview) only on mesh partitions present in the snapshot.
    - Serve a typed geomSubset child named after the subset, with indices and a binding.
    - On change, send a dirty at the `materialBindings` locator, plus an add or remove for the subset prim.
  - verify: new `GeoSceneIndex` tests check that:
    - the subset prim is a geomSubset with indices {0,1}, bound to the material for both purposes;
    - `/geo/grid` itself carries no binding;
    - changing the binding sends only dirties, with the mesh's added and removed notice counts unchanged.

    `GeoSceneIndexParity` compares against UsdImaging of the geometry layer plus the overs.
  - size: L

## Phase 878.2: Wiring and checks

- [x] M878.P2.T1 — GeoDisplay feeds the index, others get the overs
  - files: `Gui/GeoDisplay.cpp`, `Engine/SceneOps.{h,cpp}` (or `ScenePayload`) for the composing helper, `Tests/Scene/ViewerScene_Test.cpp`
  - approach:
    - Under Storm, `editStage` passes the assignment to the index next to `index->update`.
    - For other delegates, an Engine helper appends `assignment->overs` after the geometry layer. `stagedPayload` and the tests both use that helper.
    - `ViewerScene_Test`'s bound-mesh counting composes through the helper. With no display source, the test asserts there is no assignment.
  - verify: `ViewerScene_Test` and `SceneDisplayBinding_Test` pass.
  - size: M

- [x] M878.P2.T2 — Storm GUI check
  - files: `Tests/gui/m878_scene_index_binding.py` (new)
  - approach: under Storm, paint a primitive group on a transformed native mesh and grab the view. The test checks the textured faces sit at the mesh's world transform and the other faces keep the base material. It then bakes and checks the mesh's added and removed notice counts are unchanged.
  - verify: the script passes in a remote `--gui` gate; screenshots go to the user.
  - size: M

**Verification gate:** full ctest green on lavapipe (debug and release); the F11 paint GUI scripts pass, plus a new Storm GUI check: a painted primitive group on native geometry shows its texture at the right world transform, only on its faces, and a bake doesn't re-add the mesh. Screenshots go to the user before sign-off.

## Decisions

- 2026-12-15 (user): option B. The display binding becomes a USD-free assignment served by `GeoSceneIndex`, and the material stays a USD layer. Options A (reorder the merge so geometry comes first) and C (serve the whole material network from the scene index) were rejected. The merge of main into the Feature branch makes only the minimal call-site fix: the convert comes from `getGeometry()`, and the tests compose the non-Storm stack. F11 - Texture Painting ships after this milestone.
- 2026-12-15: P1.T1 and P1.T2 implemented in e84e7c9b3d on milestone/m878-scene-index-material-bindings; not compiled yet (no Docker here), the gate comes after P2. Under Storm, `editStage` has to read the assignment from the original payload, because `withGeometryLayer` strips it. Unverified: whether a bare `UsdImagingSceneIndex` resolves bindings, so the parity check's material comparison may test nothing.
- 2026-12-15: P2 is in 6e2848c56d. Under Storm, GeoDisplay passes the assignment to the index on the sync thread, under the viewer lock, right after `update()`. `hasPendingEdits` compares assignment hashes, so a binding-only change is still synced. `Tests/gui/m878_scene_index_binding.py` uses the existing `natronGeoIndexAdded`/`natronGeoIndexRemoved` counters. Its tilt check depends on USDToGeo in local space being served with the world xform, which hasn't been confirmed.
- 2026-12-15: Gate 49544606585 on 646e044847 compiled; 4 failures, all fixed in 01dac16908.
  - **Merge regression:** main's USDComponentOutput thumbnail passed its URI name as an image plane. It now renders `rgba`, and `thumbnail` goes into the content hash.
  - **Test bug, UDIM:** `scene_live_texture_udim` drew bounding boxes, because Initial Draw defaulted to BBox.
  - **Test bug, pick:** `m361_geo_pick` looked for the hover outline at the cube's centre.
  - **Test bug, m878:** USDToGeo in local space doesn't apply the root xform, so the flat mesh is correctly served with identity; and Direct paint never draws a stroke overlay.
  - **New coverage:** a section in `m878_scene_index_binding.py` and `GeoSceneIndex.ABoundMeshKeepsItsAncestorsWorldTransform` exercise a bound mesh under a transformed packed parent, the case where the stage's identity xform used to override the native world matrix.
  - **Icons:** four F11 Geometry/Modify nodes got icons in 357e8a2b02, which main's `node_icons_present` requires; sent to the user.
- 2026-12-15: The release gate (49617397065, on 15135d91bf) found a product bug. With a paint panel already open, plugging the paint node's Geometry input never re-checked the preview, so the merge rendered unbound. Fixed in 18e6e38c78: `ViewerInstance` follows the preview node's input changes. New gtest: `ViewerSceneTest.GeometryPaintPreviewAppliesOncePluggedIntoTheViewedGeometry`. Re-checking on upstream rewiring is filed to the inbox.
- 2026-12-16: The milestone gate passed on 78953d27cc. Release: ctest 1464/1464 and 32 GUI scripts. Debug: ctest 1464/1464. GeoWrangleGpuTest and USDTexturePaintTest passed only on retry; both are filed. Review round 1 (Codex) raised 6 findings, all fixed. Screenshots were sent to the user. Squash-merged as #674 into `ship/f11-texture-painting` (9c44c47c7f).
