# M740 - GeoPin Object Solve

Second member of F47 - Geometry Pin Alignment. GeoPin aligns a piece of geometry to a plate, in the style
of KeenTools GeoTracker's pins: looking through the shot camera with the geometry wireframed over the
plate, click pins onto the mesh and drag them to where those points sit in the plate; a solve moves the
geometry to match. Pins are keyed per frame and the solved transform is keyed and interpolated.

Code (2026-12-03):
- Solvers in-tree: Ceres (`libs/CMakeLists.txt` ~27, linked by `Engine/CMakeLists.txt` ~233), Eigen
  (`libs/Eigen3`), libmv. No PnP exists.
- Picking on F40 - 3D Viewer Tools: Hydra `TestIntersection` hit point (`Gui/SceneViewport.cpp` ~9551-9564)
  and `pickComponents` (~9806). Closest-point barycentrics: `Engine/Geo/GeoBVH.cpp` (~101, ~147).
- Transform knobs to mirror: `Engine/Nodes/Geometry/GeoTransform.h` ~42-53 (translate, rotate,
  rotateOrder, scale, uniformScale, pivot). USD side: `Engine/Nodes/Scene/USDEditTransform.*`.
- Polymorphic geometry/scene node pattern: M726 - Polymorphic FrameHold And TimeOffset (F21).
- Plate: M739 - Look-Through Plate Background.

## Scope

**In:**
- GeoPin node, polymorphic: Source is native geometry or a USD scene (Prim Path knob picks the prim);
  Camera input (scene, camera prim path); optional Plate input (image) shown behind the scene through
  M739's hook while the panel is open.
- Mode knob: Geometry (this milestone) or Camera (M741 - GeoPin Camera Solve And Export).
- Pins anchored on the surface (prim + barycentric/prim-uv, any surface point), each with keyed 2D image
  positions per frame.
- Solve: minimise pin reprojection error through the camera; DOF grows with pins — 1 pin moves in the
  screen plane, 2 add roll and distance, 3+ give the full rigid pose; optional Solve Scale (uniform).
  A prior on the current pose keeps under-constrained solves stable.
- Interact (look-through, panel open): click on the mesh adds a pin, drag a pin re-solves live, Delete
  removes, pins and their residuals drawn; the solved transform is keyed on that frame; keys interpolate.
- Buttons: Solve Frame, Solve Keyed Frames, Clear Pins, Remove Key.
- Output: native geometry transformed like GeoTransform; USD: an xform override authored on the prim.

**Out:**
- Camera mode, focal estimate and export: M741 - GeoPin Camera Solve And Export.
- Automatic tracking between keys (user, 2026-12-03: keyframed only; tracking is a later milestone).
- Deformable / non-rigid fitting.

**Edge cases:**
- Pin behind the camera or off-mesh after an upstream change: ignored in the solve, flagged red.
- No camera connected: node error "connect a camera"; the interact is inactive.
- Upstream topology change: pins whose primitive is gone are dropped with a warning.
- Animated input geometry: pins follow the surface (anchored by prim + uv), so they track deformation.

**Assumptions:**
- Unconfirmed: pins sit anywhere on the surface (prim + prim-uv), not only on vertices.

## Decisions

- 2026-12-25 (user): F47 UAT accepted apart from the plate alpha fix and Export Transform. No further UAT; verify the new control mechanically (gate, gtest, GUI script), then merge.

- 2026-12-25 (user, F47 UAT round 1): add an Export Transform button in Geometry mode, the counterpart of Export Camera. It bakes the solved transform onto a GeoTransform for native geometry, or onto a USD transform node for a USD Source. Added on the F47 branch before the Feature merges.

- 2026-12-03 — Keyframed pin alignment, no automatic tracking yet (user).
- 2026-12-03 — Geometry or camera solve, optional focal (user).
- 2026-12-03 — Polymorphic: native geometry or USD prim (user).
- 2026-12-03 — The plate is a generic viewer feature (M739) that GeoPin turns on (user).
- 2026-12-24 — Solve Scale replaces depth: through a fixed camera, scaling about the camera centre and moving nearer give the same image, so with Solve Scale on and 3+ pins the pins' depth stays at the initial pose and uniform scale is solved instead.
- 2026-12-24 — Pin pixels match the viewer plate: origin bottom-left, y up, one unit per format pixel; the format width spans the horizontal aperture, centred on the aperture offsets.
- 2026-12-24 — Gate 3 (run 51627472931) fixes in d9a9e47d69: path knobs get the single prim-path hint; GeoPin's image render fails cleanly (it never outputs images, and uninitialised pixels broke CacheEquivalenceSweep); the tool takes the frame from SceneViewport::setScene too (keys landed on frame 0); the tool follows pin/pose knob changes outside gestures (undo didn't redraw). Re-gated together with M741 - GeoPin Camera Solve And Export, stacked on it.
- 2026-12-24: review round 1 on PR #807 (Claude opus; Codex out of quota): 2 major, 5 minor, 5 nit, all fixed in f31aa2cc85 (milestone/m740-geopin-object-solve). Solves run on a worker with a modal cancellable progress dialog when the GUI is up (the existing pattern for long node actions), synchronous headless; Clear Pins, Remove Key and solves are one undo step each.
- 2026-12-24: screenshots (pins, aligned, deleted; no plate drawn) approved by the user.

## Phase 740.1: Solver

- [x] M740.P1.T1 — Pin pose solver (7496b6fca1, milestone/m740-geopin-object-solve)
  - files: `Engine/Geo/GeoPinSolve.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/GeoPinSolve_Test.cpp`
    (new)
  - approach: a Ceres problem over a rigid pose (angle-axis + translation, optional log uniform scale)
    minimising pixel reprojection of 3D anchor points through a pinhole camera (world-to-camera matrix,
    focal, aperture, film offset, image size), with a weighted prior to an initial pose; parameter blocks
    held constant by pin count (1: screen-plane translation; 2: + roll and depth; 3+: all). Interface
    leaves room for solving the camera pose and focal (M741).
  - verify: gtests on synthetic cameras: 4+ exact pins recover a random pose to 1e-6; 1 pin moves only in
    the screen plane; noisy pins converge within tolerance; under-constrained solves stay near the prior.
  - size: L

## Phase 740.2: Node

- [x] M740.P2.T1 — GeoPin node, native geometry (e1d5b6ac60, milestone/m740-geopin-object-solve)
  - files: `Engine/Nodes/Geometry/GeoPin.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoPin.md`
    (new), `Engine/CMakeLists.txt`, `Tests/GeoPin_Test.cpp` (new)
  - approach: inputs Source, Camera, Plate; knobs Mode (Camera greyed until M741), Solve Scale, pin table
    (serialized: id, prim, uv, keyed 2D positions), animated translate/rotate/scale/pivot outputs; cook
    applies the keyed transform like GeoTransform; Solve Frame / Solve Keyed Frames run P1.T1 with the
    camera evaluated at each frame and set keys.
  - verify: gtests: synthetic pins on a cube solve to a known transform and the cooked P matches; keys
    interpolate between frames; pin table round-trips through save/load.
  - size: L

- [x] M740.P2.T2 — GeoPin on USD scenes (e1d5b6ac60, milestone/m740-geopin-object-solve)
  - files: `Engine/Nodes/Geometry/GeoPin.{h,cpp}`, `Tests/Scene/GeoPinScene_Test.cpp` (new)
  - approach: polymorphic like M726: with a scene on Source, a Prim Path knob picks the prim; anchors use
    the prim's mesh points; the solved transform is authored as an xform override (as USDEditTransform
    does) in the output scene.
  - verify: gtests: a USD cube pinned synthetically ends at the expected world transform in the output
    stage; native path unchanged.
  - size: L

## Phase 740.3: Interaction

- [x] M740.P3.T1 — Pin interact in look-through (5ace8646eb, milestone/m740-geopin-object-solve)
  - files: `Gui/SceneViewport.{h,cpp}`, `Engine/Nodes/Geometry/GeoPin.cpp`
  - approach: with GeoPin's panel open, look through its camera and request its Plate via M739's hook,
    wireframe the source; click → pick the surface hit (F40 picking + `GeoBVH` closest point) → add pin;
    drag → set the pin's 2D key and run a throttled, cancelable solve, keying the transform; draw pins,
    their anchors' projections and residual lines; one undo step per drag.
  - verify: build passes; GUI script below.
  - size: L

- [x] M740.P3.T2 — GeoPin GUI script (4a63244719, milestone/m740-geopin-object-solve)
  - files: `Tests/gui/m740_geopin.py`
  - approach: plate = a render of a cube at a known offset pose; pin four cube corners on the untransformed
    cube and drag each to its plate pixel; check the solved translate/rotate are within tolerance of the
    known pose and a key exists on the frame.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest, GUI script under Xvfb; screenshots of a pinned,
aligned mesh over its plate shared and approved; UAT collected at F47 - Geometry Pin Alignment.
