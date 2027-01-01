# M1115 - Frustum Culling

Member of F48 - Scatter Toolkit. Two nodes that drop or hide what a camera cannot see, to keep heavy scatters light: GeoFrustumCull for native points and primitives, and USDFrustumCull for point instancers on a stage. Both offer padding, a back offset and a distance limit with random falloff. Feature parity with the Meadow scattering tools (user, 2026-12-26); every control is ported.

References and code (origin/main cd500e4239, 2026-12-26):
- Source: https://github.com/beatreichenbach/houdini-meadow (GPLv3); its behaviour is written down below.
- Camera from a Scene input on a geometry node: `GeoCameraProjection::cameraMatrices` and `cameraPaths` (`Engine/Nodes/Scene/GeoCameraProjection.h`), as used by `Engine/Nodes/Geometry/GeoUVProject.{h,cpp}` (Camera input, Camera Path knob).
- Viewer-only hiding: packed primitives with `viewportlod` = Hidden (`Engine/Geo/GeoPacked.h` ~:85, `Engine/Nodes/Scene/GeoSceneIndex.cpp` ~:674).
- Existing readers of `invisibleIds`: `SceneRayCaster.cpp` (~:778), `USDToGeo.cpp` (~:760), `SceneDrawFilter.cpp` (~:1123). Node template: `Engine/Nodes/Scene/USDPrune.{h,cpp}`, which also has the point instancer pattern knobs.

## Scope

**In:**
- **GeoFrustumCull** (inputs Points, Camera Scene): Group, Group Type, Method (Points, Primitives), Camera (`cameraPath`; empty uses the scene's first camera), Padding (0, as a fraction of the frame), Back Offset (1), Limit Distance (None, Distance, Falloff), Min Distance (100; Falloff only), Max Distance (1000).
  - Points deletes culled points. Primitives keeps the geometry and hides culled packed primitives in the viewer, leaving renders unchanged.
- **USDFrustumCull** (one Scene input): Point Instancers (prim pattern), Camera, Padding (0), Back Offset (0), Limit Distance, Min Distance (1000), Max Distance (1000). It adds culled instances to each instancer's `invisibleIds`, keeping those already there.
- The shared test: the frustum check runs from a camera moved back along its view axis by Back Offset, so objects just outside the frame that still cast into it survive. Distance is measured from the real camera. Distance culls beyond Max Distance; Falloff culls a random share that rises from none at Min Distance to all at Max Distance, fixed per point position.
- An animated camera or animated instances: GeoFrustumCull evaluates at the current frame; USDFrustumCull authors time samples at the node's sample frames.
- Docs page, icon and tab-menu entry for each node.

**Out:**
- Culling whole prims or lights on a stage: no milestone.
- Culling by occlusion: no milestone.
- The camera mask inside M793 - USD Scatter Instances is that milestone's; it uses this milestone's shared test.

**Edge cases:**
- No camera at Camera, or no Camera Scene input: node error; nothing is culled.
- Orthographic camera: supported by the same matrices.
- An instancer with authored `ids`: `invisibleIds` gets ids, not array positions. Without `ids`, positions are the ids.
- Max Distance below Min Distance in Falloff: a hard cut at Min Distance.
- Motion blur: the union over the shutter is not taken; Padding covers it. The docs page says so.

**Assumptions:**
- Unconfirmed: nothing hides a plain (not packed) polygon in the viewer today, so Primitives leaves those visible and the node says so in an info message.

## Decisions

- 2026-12-26 — Two nodes, one per data kind, as the source has (user: one node per tool).
- 2026-12-26 — Camera frame aspect follows GeoUVProject's camera projection, so both agree on what is in frame (planner).
- 2026-12-31 — All tasks implemented in a83b588b9b on milestone/m1115-frustum-culling (unbuilt; verified in the combined F48 gate). Deviations: neither node has a Format/Fit control, both fit the camera to the project default format with Fill (as USDProjectUV); Points mode also deletes primitives using a culled point (as GeoDelete); a packed primitive is judged by its first point; USDFrustumCull follows USDSetAttribute/USDProjectUV for authoring since no node writes invisibleIds yet; USDFrustumCull fails with no camera in the scene. Risk: the GUI script's through-the-camera equality assumes the viewer frames the camera like the nodes (Padding 0.3 margin).

## Phase 1115.1: Nodes

- [x] M1115.P1.T1 — Shared frustum test
  - files: `Engine/Geo/FrustumCullTest.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/FrustumCullTest_Test.cpp` (new)
  - approach: a USD-free struct built from camera-to-world and camera-to-frame matrices plus Padding, Back Offset, limit mode and distances, with `bool culled(position)`. Falloff randomness hashes the position's bits through `geoRandomBits`.
  - verify: gtests: points inside, outside each edge, and behind the camera; Padding 0.1 keeps a point 5% outside; Back Offset 1 keeps a point just beside the lens; Falloff at the midpoint culls 50% ± 2% of 10k points and gives the same answer every run; an orthographic camera works.
  - size: M

- [x] M1115.P1.T2 — GeoFrustumCull node
  - files: `Engine/Nodes/Geometry/GeoFrustumCull.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoFrustumCull.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoFrustumCull_Test.cpp` (new)
  - approach: the camera input and path menu as GeoUVProject has them. Points mode deletes the culled points of the group. Primitives mode sets `viewportlod` to Hidden on packed primitives whose anchor point is culled and leaves the others' value alone.
  - verify: gtests: a 100×100 point grid and a known camera keep exactly the points an independent projection finds in frame; Primitives keeps the primitive count and hides the expected ones; moving the camera to another frame changes the result; a missing camera errors.
  - size: M

- [x] M1115.P1.T3 — USDFrustumCull node
  - files: `Engine/Nodes/Scene/USDFrustumCull.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDFrustumCull.md` (new), `Engine/CMakeLists.txt`, `Tests/USDFrustumCull_Test.cpp` (new)
  - approach: for each matched instancer, transform `positions` by its local-to-world and test them. Author `invisibleIds` as the union of the input's and the culled ids: one default value when neither camera nor instancer varies, else a sample per sample frame.
  - verify: gtests: culled ids match T1 on the same points; authored `ids` are honoured; ids already invisible stay so; an animated camera gives different samples on two frames; a static setup authors no time samples.
  - size: M

- [x] M1115.P1.T4 — Viewer check and parameter audit
  - files: `Tests/gui/m1115_frustum_cull.py` (new); audit report in the PR body
  - approach: Xvfb script: scatter boxes on a large grid, cull with a camera through each node, view from outside the camera so the frustum shape is visible, and confirm that looking through the camera gives the same image with the node on and off. Tabulate every parameter in Scope In against the knob, default and behaviour.
  - verify: the script passes with one captioned screenshot per node; the table has no unexplained gap.
  - size: M

**Verification gate:** release build, full ctest including the three new tests, and `--gui` running `Tests/gui/m1115_frustum_cull.py`; the audit table is in the PR body with no gaps; no docs page, tooltip or comment names the source tools or Houdini; UAT collected at F48 - Scatter Toolkit.
- 2026-12-31 — Gate 2 fix (15a9188415): the GUI script uses a 1.5:1 project format and samples only inside CullCam's frame, because looking through a camera shows more than the frame the nodes cull to (PM).
- 2027-01-01 — Merged into feature/f48-scatter-toolkit with F48 batch 1: PR #912 as 4b74be6445 (gate 4 53002427493 and PR CI 53016868866 green) (PM).
