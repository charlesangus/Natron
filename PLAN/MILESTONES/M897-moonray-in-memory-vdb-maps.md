# M897 - MoonRay In-Memory VDB Maps

Size L. Deps: none (M893.P2.T2 gains a dependency on it).

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Generally useful beyond pyro: any MoonRay shader network can sample in-memory VDBs. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md`.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

Lets USDMaterialBuilder networks for MoonRay sample in-memory VDB grids with `OpenVdbMap`. Two sources are covered: the grids of the volume the material is bound to, and VDBs made in the node graph and fed to the builder. The user never writes a file. The design mirrors the live-texture route. MoonRay renders in a separate execComp process (`Engine/Nodes/Scene/LiveTextureResolver.cpp:79`) and opens textures by path, so a Hydra material filter swaps a Natron URI for the path of a file Natron keeps (`Engine/Nodes/Scene/LiveTextureSceneIndex.h` class comment, `LiveTextureSceneIndex.cpp:274-300`). For VDBs that file already exists: every volume reaches every renderer as a content-hashed `<cache>/vdb/<hash>.vdb` (`Engine/Geo/GeoVDB.cpp:1054-1112`, `Engine/Nodes/Geometry/GeoUsdConvert.h:486-500`), and the GeoSceneIndex-served volumes from M802 name the same file (`Engine/Nodes/Geometry/GeoSceneIndex.cpp:213-247`). MoonRay's `OpenVdbMap::update()` reads `texture`, or the `openvdb_geometry`'s model path plus its xform, via `OpenVdbSampler` → `openvdb::io::File` (upstream moonray `dso/map/OpenVdbMap/v1/OpenVdbMap.cc:60-125`, `lib/rendering/shading/OpenVdbSampler.cc:24-59`). So the MoonRay core needs no change. At most hdMoonray needs one (our fork, pinned in `tools/ci/local/deps/pins-image.json:64`, built with no patches by `tools/ci/local/build-moonray.sh:6-10`).

## Scope
**In:**
- **Bound-volume grids.** An `OpenVdbMap` with `vdb_source` = "from OpenVdbGeometry" and no `openvdb_geometry` means "the volume this material is bound to". The MoonRay volume-field filter (`Engine/Nodes/Scene/MoonRayVolumeFields.h`) gives each bound volume its own copy of the material in MoonRay's render index, then points the copy's map at that volume's `.vdb` and grid, with the volume's transform.
- **Graph VDB inputs.** A `vdb_inputs` manifest key, the counterpart of `image_inputs` (`Engine/Nodes/Scene/Shaders/manifest/moonray_layout.json:87`), on `OpenVdbMap`/`OpenVdbMap_v2.texture`. Builder inputs fed by geometry author a `natronvdb://<node>/<grid>?v=<hash>` URI. The MoonRay material filter replaces it with the path `geoEnsureVDBFile()` returns in `geoVDBCacheDirectory()`.
- USDWrite export rewrites `natronvdb://` URIs to written `.vdb` sidecars, as it does live textures (`Engine/Nodes/Scene/USDWriteFiles.cpp:1351`).
- Per-frame updates. The content hash sits in the path, so a changed grid gives a new path, and `OpenVdbMap` reloads on `hasChanged(attrTexture)`.

**Out:**
- Storm (the builder has no Storm target) and Cycles maps (Cycles volume nodes already read the volume's own grids by name).
- Distributed Arras renders (not built, `build-moonray.sh:11-12`).
- Sharing one in-memory tree between VdbGeometry and the map. Each one reads the file itself.

**Edge cases:**
- One material bound to several volumes: one copy per volume. A volume whose grids change makes a new copy path and no stale reuse.
- A grid name that is absent from the file: the map's `default_value` and a node warning. MoonRay's warning is off by default.
- A `natronvdb://` URI whose source failed or was deleted: the filter drops the map and writes `default_value`, as live textures write magenta (`LiveTextureSceneIndex.cpp:~260-271`).
- An abort while the file is being written: no path is substituted, and the next update retries.

**Assumptions:**
- hdMoonray passes a material `SceneObject*` parameter given as an rprim path to the rdl object. Unverified: M897.P1.T1 settles it, and the fallback is baking the prim transform into a sibling file.

## Phase 897.1: Spike
- [x] M897.P1.T1 — Bound-volume route spike
  - files: `.local/tmp/f35/n1-spike.md` (report), scratch USD under `build/`
  - approach: Hand-author a MoonRay `BaseVolume` with emission_color ← RampMap ← RgbToFloatMap ← OpenVdbMap on a translated and scaled volume. Try (a) `openvdb_geometry` given as the volume path through hdMoonray, and (b) `texture` = the field file. Read hdMoonray's material translation (`.local/forks/hdMoonray-m664/lib/hydramoonray/`) for SceneObject parameters.
  - verify: the report shows renders with the emission aligned to density or not, and names the route: (a) unpatched, (a) with a named hdMoonray patch, or (b) with a baked-transform file.
  - size: M

## Phase 897.2: Bound-volume grids
- [x] M897.P2.T1 — Per-volume material copies in the MoonRay volume filter
  - files: `Engine/Nodes/Scene/MoonRayVolumeFields.{h,cpp}`, `Engine/Nodes/Scene/DelegateSupport.{h,cpp}`, `Tests/Native/MoonRayVolumeFields_Test.cpp`
  - approach: Find materials that hold a bound-volume `OpenVdbMap`. For each bound volume, author a copy under a hashed path and fill the map by the spike's route. Rebind the volume. Mirror the existing emission-material binding.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`, compare with `nullptr`.
  - verify: the filtered render index has one copy per volume, each naming its own file and grid; a grid change re-dirties only that copy.
  - size: L
- [x] M897.P2.T2 — hdMoonray SceneObject binding (only if the spike chose a patched (a))
  - files: `.local/forks/hdMoonray-*` (fork branch), `tools/ci/local/deps/pins-image.json`
  - approach: Resolve a material SceneObject parameter holding an rprim path to that rprim's rdl geometry. Commit it on the fork branch and bump the pin.
  - verify: the spike scene renders aligned in the published image.
  - size: L

## Phase 897.3: Graph VDB inputs
- [x] M897.P3.T1 — `natronvdb://` sources and filter substitution
  - files: `Engine/Nodes/Scene/Shaders/ShaderManifest.cpp` (`vdb_inputs`), `manifest/moonray_layout.json`, `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp`, `Engine/Nodes/Scene/USDMaterialBuilder.cpp:157-176`, `Engine/Nodes/Scene/LiveTextureSceneIndex.cpp` (or a sibling `VdbMapSceneIndex.cpp`), `Tests/Native/USDMaterialBuilder_Test.cpp`
  - approach: Builder inputs connected to geometry hash their VDB primitives the way `LiveTextureSource` hashes images. A `texture` fed by one authors the URI, and the filter swaps in the `geoEnsureVDBFile()` path, holding it for the render, as `TextureHolds` does.
    - Old gtest rules as above.
  - verify: the authored USD carries the URI; the filtered network carries an existing `.vdb` path whose grid matches; an upstream edit changes the path.
  - size: L
- [x] M897.P3.T2 — USDWrite export of VDB URIs
  - files: `Engine/Nodes/Scene/USDWriteFiles.cpp`, `Tests/Native/USDWriteFiles_Test.cpp`
  - approach: Mirror the live-texture branch at `:1351`, copying the cache file beside the layer.
  - verify: the exported layer names a sidecar `.vdb` that opens with the grid.
  - size: M

**Verification gate:** full ctest green, including `MoonRayVolumeFields_Test`, `USDMaterialBuilder_Test` and `USDWriteFiles_Test`. A MoonRay render test (CI leg with MoonRay) of a Pyro-sourced in-memory volume whose emission comes from a USDMaterialBuilder network (OpenVdbMap(temperature, bound volume) → RgbToFloatMap → RampMap → BaseVolume.emission_color) is non-black and aligned with the density. The same network fed a graph VDB through a builder input renders. Renders go to the user.

## Decisions
- 2026-12-18 — Serve VDBs as existing content-hashed cache files with a filter rewrite, not via a MoonRay grid registry or an openvdb stream: execComp is a separate process, `OpenVdbSampler` only takes a path, and every volume already has the file on the disk tier.
- 2026-12-18 (user): pursue in-memory VDB reads for MoonRay shader networks as a general capability, reusing the live-texture pattern (a per-renderer filter rewriting paths).
- 2026-12-18 (user): if the spike shows hdMoonray does not map the `openvdb_geometry` binding, patch our hdMoonray fork (bump the pin, rebuild the image) rather than baking the prim transform into an extra .vdb.
- 2026-12-18 (user): graph-produced VDBs fed to materials live on the size-managed disk cache (`<cache>/vdb/<hash>.vdb`), not tmpfs.
- 2026-12-19 — Spike (report `.local/tmp/f35/n1-spike.md`, renders under `build/m897-spike/renders/`): route (a) unpatched fails — hdMoonray fills `SceneObject*` material params only via coordSys binding names (`Material.cc:126-161, 186-191`), so `openvdb_geometry` never resolves to the volume (no emission). Route (b) `texture` = field file glows only on an untransformed volume (samples in file space). Chosen route, per the user's standing decision: (a) with an hdMoonray patch — in `lib/hydramoonray/Material.cc` `makeMoonrayShader`, an absolute prim path in a `SceneObject*` param resolves to that rprim's rdl `VdbGeometry`; bare names keep the coordSys lookup. M897.P2.T2 is therefore required.
- 2026-12-19 — Spike finding for M893: MoonRay `BaseVolume.emission_color` only emits when the volume has a vec3 grid bound as `field:emission` (emission = that grid × colour). A temperature → ramp → emission_color network glows on no route without one.
- 2026-12-19 — P2.T2: hdMoonray fork commit a653291045 (branch m897-sceneobject-prim-path, `Material.cc` resolves absolute prim paths in SceneObject params to the rprim's geometry); openmoonray ceb69635ba (branch natron/m897-sceneobject-prim-path); pin bump e089c3e5e2 on the milestone branch, snapshot uploaded; dev-image run 50501447525.
- 2026-12-19 — P2.T1 implemented in 73b29667aa (uncompiled until the gate). Convention: a bound-volume map is an `OpenVdbMap` with `vdb_source == 1` and `openvdb_geometry` unset and unconnected; the copy sets it to the volume's absolute path. Copies live under the volume (`<volume>/__natronBoundVolume_<hash>`) so an existing render index finds them on traversal; copied nodes are renamed under the copy path so hdMoonray doesn't share shaders between copies. `OpenVdbMap_v2` (vector `openvdb_geometry`) is skipped. Open risk for the render verify: a grid change dirties the copy but keeps its path — check that OpenVdbMap reloads; if not, fold the field file and grid into the hash.
- 2026-12-19 — P3.T1+T2 implemented in d51c33425c (uncompiled until the gate). URI: `natronvdb://<node>/<grid>?v=<16 hex content hash>` (Asset-typed so asset-path rewriting visits it); missing grid → `v=0` + node warning, the filter substitutes the map's default. New `VdbMapStore` (grids by URI) and `VdbMapSceneIndex` (MoonRay filter + holds). USDWrite copies the cache file to `<textures dir>/<node>_<grid>.vdb`. Small edit to `NetworkNode.{h,cpp}` (a `vdb` port kind takes geometry) — overlaps M482 - Geometry VOP Node's files; expect a trivial merge. Known gap: the disk cache can't pin files, so a file evicted mid-render isn't protected (the hold re-writes it on the next filter pass).
- 2026-12-19 — Gate 5 (run 50536664178, 15e23fdc4f) green: full ctest incl. MoonRayVolumeFields_Test, USDMaterialBuilderVdbMap_Test, USDWrite_Test and the three MoonRayVdbMapRender Golden* tests (bound volume still/moved/moved-after-render, graph VDB); renders sent to the user. Fixes on the way: vdb_source is authored as a token (filter now accepts it); shader audit reads vdb_inputs; interface mappings left alone (USD 26.08 keeps them material-relative).
- 2026-12-19 — Review: two Claude rounds (Codex exhausted). Round 1: 11 findings, 9 fixed, 2 deferred to the inbox (frame-range export of graph VDBs; missing-grid warning). Round 2: 5 findings fixed — bound-volume copies keep a fixed path and reload in place via a texture key (no per-edit map leak); builder layers hold exactly the grids they name. Gate 8 (9996f995f1) green; the MoonRay deep suite flaked again (passed on retry).
- 2026-12-19 — PR CI 50560112893 green after rerunning a runner-OOM release link; squash-merged #730 into feature/f35-pyro as 2890ff7175.
