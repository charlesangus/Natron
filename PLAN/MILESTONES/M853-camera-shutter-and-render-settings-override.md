# M853 - Camera Shutter And Render Settings Override

The Camera node authors `shutter:open`/`shutter:close` (double, frames relative to the frame), so Cycles, MoonRay and NatronUtility blur from the camera alone. RenderSettings gets one shutter override for every renderer, authored onto its render camera, replacing NatronUtility's own override. Found in F19 - Particles UAT round 4 (user, 2026-12-08). Epic: E9 - USD And 3D. Targets main.

## Scope

**In:**
- Camera knobs `shutterOpen` "Shutter Open" (default -0.25) and `shutterClose` "Shutter Close" (default 0.25): animatable, authored as double, part of the Edit Lens group in file mode.
- RenderSettings knobs (not animatable): `overrideShutter` "Override Shutter" (default off), `shutterOpen` "Shutter Open" (-0.25), `shutterClose` "Shutter Close" (0.25), the last two enabled by the first. When on, they are authored as an `over` onto the render camera in the node's layer. Disable Motion Blur also authors close = open there (in addition to `disableMotionBlur`).
- Remove NatronUtility's Override Shutter, Shutter, Shutter Offset and Shutter Custom Offset knobs, and Cycles' Motion Blur knob (no backward compatibility).

**Out:**
- Storm motion blur. Motion steps and sample counts. `motion:blurScale`. Honouring Disable Depth Of Field (follow-up). NatronUtility points (M852 - Utility Renderer Points).

**Edge cases:**
- Close <= open: no blur; the node warns "Shutter Close is not after Shutter Open".
- RenderSettings with no Camera chosen: override the input's first camera (USDRender's rule, `USDRender.cpp:2799-2806`); no camera in the input → author nothing, no error.
- A Camera node after RenderSettings has the stronger opinion and wins; the docs say so.
- A file camera's own shutter is kept unless Edit Lens is on.
- A viewer looking through another camera keeps that camera's shutter.

**Assumptions:**
- Pinned Cycles enables motion blur when the shutter is open (`.local/forks/cycles` `render_pass.cpp:448`) and reads the shutter from the camera (`src/hydra/camera.cpp:71-83`).
- hdMoonray reads the shutter from the camera (`RenderPass.cc:88-105`, `Camera.cc:270-279`); Enable Motion Blur defaults on (`MoonRaySettings.cpp:212`).

## Phase 853.1: Camera shutter

- [x] M853.P1.T1 — Camera node authors shutter:open/close
  - size: M
  - files: Engine/Nodes/Scene/USDCamera.{h,cpp}, docs/USDCamera.md, Tests/Scene/USDCamera_Test.cpp
  - approach: Add the two knobs after Focus Distance; include them in getLensKnobs and showFileValues. In authorLayer, Create{ShutterOpen,ShutterClose}Attr as double; file mode uses copyAttribute<double>/fileHolds<double>. Warn when close <= open. (Camera currently authors no shutter: `USDCamera.cpp:1022-1051`, knobs `:435-471`.)
  - verify: USDCamera tests: defaults author doubles -0.25/0.25; animated knobs write time samples; a file camera's shutter is kept until Edit Lens is on.
- [x] M853.P1.T2 — Camera node shutter blurs in all three delegates
  - size: M
  - files: Tests/Scene/USDRenderCyclesMotion_Test.cpp, MoonRayCamera_Test.cpp, NatronUtilityMotion_Test.cpp
  - approach: In each, one test builds the camera layer with USDCamera instead of hand-written usda and reuses the existing moving-cube blur check.
  - verify: -0.25/0.25 blurs and 0/0 stays sharp in each delegate.

## Phase 853.2: Render settings override

- [x] M853.P2.T1 — RenderSettings shutter override on the render camera
  - size: L
  - files: Engine/Nodes/Scene/USDRenderSettings.{h,cpp}, docs/USDRenderSettings.md, Tests/Scene/USDRenderSettings_Test.cpp
  - approach: Knobs next to Disable Motion Blur. Camera = the Camera knob, else the first of HydraRender::cameraPaths on the input; add the input's camera paths to the facts digest (`USDRenderSettings.cpp:704-710`). Author an `over` with double shutter:open/close; close = open when Disable Motion Blur is on (today written at `:583`, read at `RenderSettingsPrim.cpp:259`, applied nowhere).
  - verify: override authored only when on; Disable Motion Blur closes the shutter; nothing authored with no camera; changing the input's first camera re-authors.
- [x] M853.P2.T2 — Remove NatronUtility's shutter override
  - size: M
  - files: Engine/Nodes/Scene/UtilitySettings.cpp, Utility/UtilityRenderDelegate.h, HydraRenderImpl.{h,cpp}, Tests/Scene/USDRender_Test.cpp
  - approach: Delete the overrideShutter group and keys (`UtilitySettings.cpp:161-200`, applied at `HydraRenderImpl.cpp:4484-4510`); shutterInterval keeps the camera's interval only. Keep shutterSegments and the three blur toggles. Fix the comment at `HydraRenderImpl.h:333`.
  - verify: Utility motion and render tests pass; no overrideShutter/shutterOffset left.
- [x] M853.P2.T3 — Remove Cycles' Motion Blur knob
  - size: M
  - files: Engine/Nodes/Scene/CyclesSettings.cpp, Tests/Scene/USDRenderSettings_Test.cpp
  - approach: Drop the `cycles:integrator:motion_blur` entry (`CyclesSettings.cpp:249`; sent only when on, `RenderSettingsKnobs.cpp:1613`); Cycles follows the shutter, and Disable Motion Blur turns it off.
  - verify: settings tests and USDRenderCyclesMotion pass.
- [x] M853.P2.T4 — One override changes all three delegates the same way
  - size: L
  - files: Tests/Scene/RenderSettingsShutter_Test.cpp (new), CMake test list
  - approach: Camera at 0/0, RenderSettings override -0.25/0.25, rendered in Cycles, MoonRay and Utility; compare blur width along x with the per-delegate helpers from P1.T2. Disable Motion Blur on → sharp in all three.
  - verify: new test passes for each delegate.

**Verification gate:** remote `build.sh fast --tests` green including USDCamera, USDRenderSettings, USDRenderCyclesMotion, MoonRayCamera, NatronUtilityMotion, RenderSettingsShutter.

## Decisions

- 2026-12-09 — (user) Camera default shutter -0.25 to 0.25.
- 2026-12-09 — (user) The RenderSettings override is authored onto the render camera (option A), not applied at render time.
- 2026-12-09 — (user) Remove Cycles' Motion Blur knob.
- 2026-12-08 — Shutter attributes must be double (`HydraRenderImpl.cpp:627` reads with Get(&double)). Velocity blur for Cycles is M855 (done).
- 2026-12-09 — Gate 48420725560 green; review round 1 (8 fixed); PR CI green; merged to main (#650). Disable Motion Blur authors 0/0 (keeps the sampled moment on the frame).
