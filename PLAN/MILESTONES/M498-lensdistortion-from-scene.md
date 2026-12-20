# M498 - LensDistortion From Scene

LensDistortion gains an optional Scene input with Camera and Lens dropdowns and a Model Source choice (Knobs / Scene), so plate undistortion uses the same lens the 3D nodes use. USDLensDistortion gains Copy From LensDistortion, which copies a solve's knobs and keys into the scene (design: `PLAN/DESIGN/2026-11-14-usd-lens-distortion-design.md`, "Authoring"). Member of F34 - Scene Lens Distortion.

## Scope

**In:**
- LensDistortion: `scene` input, `camera` ("Camera") and `lens` ("Lens") menus, `modelSource` ("Model Source": Knobs / Scene). With Scene, the model comes from `SceneLens` at each frame, and the model knobs are disabled and show the scene values.
- USDLensDistortion: `sourceNode` ("Source Node") and `copyFromLensDistortion` ("Copy From LensDistortion"), which copy values and keys.

**Out:**
- Map-only lenses driving LensDistortion: M501 - Lens Maps In The Scene (LensDistortion reports an error for a map-only lens until then).
- Projection consumers: M499 - Scene Lens In Projection Nodes, M500 - USDProject3D Lens Maps.

**Edge cases:**
- Scene with no camera or lens = None → passthrough with a warning; a dangling lens → a warning and passthrough; a bad model → an error.
- The frame is LensDistortion's own reference (its input format). Pixel-unit PanoTools parameters scale by the lens's `referenceSize`.
- Copy with `pfFile` set copies the C3/C5/centre/squeeze samples, never the file.

## Phase 498.1: Scene model source

- [x] M498.P1.T1 — Scene input, menus and Model Source in the render path
  - files: `Engine/Nodes/Transform/LensDistortion.{h,cpp}`, `Tests/Native/NativeLensDistortionScene_Test.cpp`
  - approach: add the optional scene input and the menus, filled on the main thread with a queued refresh as `USDProject3D::refreshCameraMenu` does (`USDProject3D.cpp:856-870`, `HydraRender::cameraPaths`, `SceneLens::menuEntries`). With Scene, `buildModel` comes from `SceneLens::resolve` and `buildModel` at the render time, on CPU and GPU alike (the GPU uses the same `Model` through `LensModelsGpu.h`).
  - verify: gtest: a stage lens with K1 = -0.05 gives output bit-identical to Knobs with K1 = -0.05 on CPU and on GPU; an animated scene K1 changes the output between frames; the None and dangling cases pass through and warn.
  - size: M

- [x] M498.P1.T2 — Read-only knob display of the scene lens
  - files: `Engine/Nodes/Transform/LensDistortion.cpp`, `Tests/Native/NativeLensDistortionScene_Test.cpp`
  - approach: with Scene, the model knobs are disabled. On a time change or a scene change (main thread, queued), they are set to the resolved values with no undo and no render trigger. Switching back to Knobs re-enables them and keeps the shown values.
  - verify: gtest calls the refresh directly and checks the values. The m498 GUI script (P2.T2) checks the knobs update when the timeline moves.
  - size: M

## Phase 498.2: Copy and GUI

- [x] M498.P2.T1 — Copy From LensDistortion on USDLensDistortion
  - files: `Engine/Nodes/Scene/USDLensDistortion.{h,cpp}`, `Engine/Nodes/Scene/docs/USDLensDistortion.md`, `Tests/Scene/USDLensDistortion_Test.cpp`
  - approach: a node-name menu of the LensDistortion nodes in the group, and a button that copies `model` and every row of the shared table (value and all keys, both dimensions) through the knob API in one undo step.
  - verify: gtest: copying a LensDistortion with keyed K1 and centre yields identical knob curves and an identical resolved lens at in-between times.
  - size: M

- [x] M498.P2.T2 — GUI check and docs
  - files: new `Tests/gui/m498_lens_from_scene.py`, `Engine/Nodes/Transform/docs/LensDistortion.md`
  - approach: Xvfb script: USDCamera (lens on) → LensDistortion Scene input; set Model Source to Scene; move the timeline and check the read-only knobs follow; press Copy on a USDLensDistortion. The docs describe the new controls.
  - verify: the script passes locally and in the remote `--gui` gate.
  - size: M

**Verification gate:** full build and ctest green, PR CI green, a remote GUI gate including `Tests/gui/m498_lens_from_scene.py` and `Tests/gui/m132_lens_distortion.py`, a screenshot of the Scene controls before sign-off.
- 2026-12-19 — Scene lens parameters are stored as float, so a scene K1 of -0.05 reads back as `double(-0.05f)`. The bit-identity test sets Knobs to that same value.
- 2026-12-19 — With Model Source = Scene, a model knob dimension that has keys or an expression keeps them and does not show the scene value, as USDCamera's file display does. Unkeyed knobs show the resolved values with no undo and no render.
- 2026-12-19 — LensDistortion borrows the Scene input's stage at render time like an image input, with the load set narrowed to the Camera Path, because it is not a scene node.
- 2026-12-19 — Tasks landed on milestone/m498-lensdistortion-from-scene: 0a1ce23806 (P1.T1, P1.T2), 11a5c5a7fd (P2.T1), c2ce7d2a88 + e416fd93ea (P2.T2), 156e61717f (GPU region engine skips the Scene input). Gate run 50522490206 green: ctest 1466/1466, GUI m498 43/43, m132 127/127, m497 74/74. The Copy button is labelled "Copy From Lens Distortion" to match its script name.

- 2026-12-19 — PR #728 squash-merged into feature/f34-scene-lens-distortion as 12990278e9. PR CI 50546667954 green on 58737c85bb, after the debug-only empty choice-id assert found by run 50531454550 was fixed.
