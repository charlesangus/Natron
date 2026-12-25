# M741 - GeoPin Camera Solve And Export

Last member of F47 - Geometry Pin Alignment. GeoPin's Camera mode holds the geometry fixed and solves the
camera instead, optionally estimating focal length; the node then outputs a USD camera, and an Export
Camera action bakes it into a USDCamera node.

Code (2026-12-03):
- Solver, node and interact: M740 - GeoPin Object Solve (`Engine/Geo/GeoPinSolve.*`,
  `Engine/Nodes/Geometry/GeoPin.*`).
- Camera node: `Engine/Nodes/Scene/USDCamera.{h,cpp}` (focal, aperture, transform knobs).

## Scope

**In:**
- Mode = Camera: solve the camera's world pose from the same pins; **Solve Focal Length** (enabled with
  ≥4 pins on the frame) also solves focal with aperture fixed.
- In Camera mode the node outputs a USD scene holding the solved camera (at a Camera Path knob, default
  `/cameras/geopin_cam`), keyed per solved frame and interpolated, so it can be merged into a stream or
  edited downstream (user, 2026-12-03).
- **Export Camera** button: creates a USDCamera node beside GeoPin with the solved transform and focal
  baked as keys on every solved frame.

**Out:**
- Lens distortion solving: F34 - Scene Lens Distortion.
- Multi-frame bundle adjustment (each frame solves on its own).

**Edge cases:**
- Mode switched with keys present: keys belong to the mode that set them; switching modes keeps both
  sets and shows the active one.
- Focal solve with <4 pins: the toggle is ignored for that frame with a status message.
- Export with no solved frames: refused with a message.

**Assumptions:**
- Unconfirmed: in Camera mode the output is the solved camera scene, replacing the geometry output; the
  geometry still draws in the interact as the pin target.

## Decisions

- 2026-12-25 — Camera-mode screenshots from gate 4 (pins, wireframe, aligned, exported) approved (user: "Screenshots approved").
- 2026-12-24 — Review round 1 on PR #813 (Claude opus; codex exhausted): 9 findings fixed in 6aea2e618b, milestone/m741-geopin-camera-solve-and-export. Camera mode now draws the Source surface as a wireframe through the solved camera, and Focal Length is in millimetres to match USDCamera. Rebased onto F47 after M740 merged; PR retargeted to feature/f47-geometry-pin-alignment.
- 2026-12-03 — Camera mode outputs a USD camera; Export Camera creates a baked camera node (user: "export
  camera as action creates a baked camera node, node outputs usd camera which user can merge into a
  stream or manipulate at will").
- 2026-12-24 — Claimed stacked on M740 - GeoPin Object Solve's branch while that milestone is in review/gate (work-ahead rule, user 2026-10-27); its PR is retargeted to the Feature branch once the parent merges there.
- 2026-12-24 — Output camera path is a new `outputCameraPath` knob (default `/cameras/geopin_cam`); `cameraPath` stays M740's input-camera selector, so the object solve is untouched. Camera mode is solvable in the viewer: `Gui/GeoPinTool` joins P1.T2 so drags key the camera knobs and undo covers them.
- 2026-12-24: the focal solve's ±10x bound is measured from the Camera input's lens (focalReference), not the seed camera; seeding drag solves from the last result had let focal and depth ratchet ~200x (gate 2). Fixed in 29797567f2 with replayed-drag tests.

## Phase 741.1: Camera solve

- [x] M741.P1.T1 — Camera pose and focal in the solver (eb50b96d99, milestone/m741-geopin-camera-solve-and-export)
  - files: `Engine/Geo/GeoPinSolve.{h,cpp}`, `Tests/GeoPinSolve_Test.cpp`
  - approach: add a camera-pose problem (geometry fixed) with the same DOF-by-pin-count rule and prior,
    and an optional focal parameter block (log focal, bounded) enabled with ≥4 pins.
  - verify: gtests: synthetic scenes recover camera pose to 1e-6 and focal within 0.1% from 6 exact pins;
    focal is held with 3 pins.
  - size: M

- [x] M741.P1.T2 — Camera mode in GeoPin (3c887c74bd, milestone/m741-geopin-camera-solve-and-export)
  - files: `Engine/Nodes/Geometry/GeoPin.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoPin.md`,
    `Gui/GeoPinTool.{h,cpp}`, `Tests/GeoPin_Test.cpp`
  - approach: enable Mode = Camera: solves write keyed camera transform and focal knobs; output kind
    becomes scene, authoring a camera prim at Camera Path (aperture copied from the input camera) at each
    frame; the interact keeps looking through the solved camera.
  - verify: gtests: a camera-mode solve on a synthetic cube outputs a camera prim whose world transform
    and focal match the known camera.
  - size: L

## Phase 741.2: Export

- [x] M741.P2.T1 — Export Camera action (99028ac497, milestone/m741-geopin-camera-solve-and-export)
  - files: `Engine/Nodes/Geometry/GeoPin.cpp`, `Tests/GeoPin_Test.cpp`
  - approach: a button that creates a USDCamera node next to GeoPin and sets keys for translate, rotate
    and focal on every solved frame, plus aperture from the input camera; one undo step.
  - verify: gtest: after export, the new node's evaluated transform and focal match GeoPin's output at
    two keyed frames.
  - size: M

- [x] M741.P2.T2 — Camera mode GUI script (6d4476761f, milestone/m741-geopin-camera-solve-and-export; runs in the milestone gate)
  - files: `Tests/gui/m741_geopin_camera.py`
  - approach: plate rendered from a known camera; pin six cube corners in Camera mode with Solve Focal
    Length; check the solved camera within tolerance; press Export Camera and check a USDCamera node
    appeared with keys.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest, GUI scripts under Xvfb; UAT collected at
F47 - Geometry Pin Alignment.
