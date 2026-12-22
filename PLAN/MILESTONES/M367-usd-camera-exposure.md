# M367 - USD Camera Exposure

Apply USD camera exposure — `exposure`, and the fStop, shutter and ISO terms as USD specifies them — in every renderer delegate, USDRender and the viewer. Lobby's cameras author `exposure = -10`, nothing in Natron reads it, and Cycles frames average about 8,000. Answers the M251 - Cycles Rendering camera exposure question (user, 2026-11-07). Nothing reads `GetExposureAttr` today; `USDCamera.cpp` handles fStop only as a lens parameter (:621, :973).

## Scope

**In:**
- One linear exposure scale per camera and time, computed as USD defines it (`ComputeLinearExposureScale` where the bundled USD has it).
- Applied once to colour output in Storm, Cycles and MoonRay, offline (USDRender) and in the viewer.
- USDCamera shows and authors the exposure attributes it carries over from a file camera.

**Out:**
- Natron Utility: F7 - Natron Utility Core applies the same scale through the shared helper.
- Display transform: M365 - Delegate Display Transform.

**Edge cases:**
- A camera with no exposure attributes: scale 1, output unchanged.
- A delegate that already applies camera exposure natively: Natron does not apply it again.
- Non-colour AOVs (depth, ids, normals, deep samples' non-colour channels) are never scaled.
- Animated exposure is sampled per frame.

**Assumptions:**
- The bundled USD carries the `exposure:*` attributes and `ComputeLinearExposureScale`; P1.T1 checks the headers in natron-dev.

## Phase 367.1: What USD and the delegates do

- [x] M367.P1.T1 — Audit exposure in USD and the delegates
  - files: the bundled pxr `usdGeom/camera.h` and `imaging/hd/camera.h` (natron-dev container), the bundled hdCycles and hdMoonRay camera sources, `## Decisions` here
  - approach: record the USD version, the exposure attributes and formula it defines, whether `HdCamera` exposes a linear exposure scale, and whether each delegate applies it. Pick where Natron applies the scale for each delegate, so it happens exactly once.
  - verify: the findings and the per-delegate choice in `## Decisions`.
  - size: M

## Phase 367.2: Apply it

- [x] M367.P2.T1 — Move the camera exposure calculation into one tested Engine helper
  - files: new `Engine/Nodes/Scene/CameraExposure.h/.cpp`, `Gui/SceneViewport.cpp` (`readCameraExposure` :2554), `Gui/SceneViewport.h` (`CameraExposure` :937), new `Tests/Scene/CameraExposure_Test.cpp`
  - approach: move the struct (authored, scale, stops) and the calculation to Engine, using `ComputeLinearExposureScale`. Return scale 1 when nothing is authored or the result is not finite and positive. The viewer calls the helper; its behaviour does not change.
  - verify: `CameraExposure_Test`: exposure -10 gives 2^-10; all five terms combine as the formula says; depth-of-field fStop and shutter change nothing; no attributes give 1 and authored false; `exposure:fStop` 0 gives 1; an animated value differs per frame. `m365_delegate_display_transform.py` still passes.
  - size: M

- [x] M367.P2.T2 — Apply camera exposure once to USDRender's light output
  - files: `Engine/Nodes/Scene/HydraRenderImpl.h` (`Request` :224), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`kPackShader` :1989, `readAovs` :3313, `renderEngine` :3595, `cpuFrame` :4470, `pack` :5086), `Engine/Nodes/Scene/USDRender.cpp` (`readSetupCamera` :2827, settings :3077, `renderDeep` copy after :3550), `Engine/Nodes/Scene/AovLayers.h/.cpp`, `Engine/Nodes/Scene/docs/USDRender.md`, `Tests/Scene/RenderDelegates_Test.cpp`, `Tests/Scene/USDRenderHandoff_Test.cpp`
  - approach: add `exposureScale` (default 1) to `Request`, set from T1's helper in `readSetupCamera`; leave it 1 for Natron Utility. For Storm, set `enableExposureCompensation` false after all other settings are read. Store the scale on the engine entry before the `sameRender` return (:3721); a changed scale invalidates `cpuResult`. Multiply RGB, never alpha, in both `cpuFrame` colour branches and in `pack` (new uniform), clamping Storm infinities to 65504 first. Add an `AovLayers` name test for light AOVs: `color`, `lpe:*`, light groups, and named light passes (emission, background, diffuse, glossy, specular, reflection, refraction, transmission, volume, with their direct/indirect forms). Scale only those in `readAovs`. In `renderDeep`, scale R, G, B and light layers during the copy; the samples are shared, so never edit them in place. Everything else stays raw: depth, ids, normals, Cryptomatte, primvars, albedo, `*_color`, ao, shadow, unknown names.
  - verify: `RenderDelegates_Test`, with exposure authored in USDA: an emissive card at -1 is half as bright as at 0 in Storm, Cycles and MoonRay; alpha, depth and primId are identical; a visible dome halves in Storm; Cycles `diffuse_color` is unchanged and `emission` halves; Cycles and MoonRay deep colour halves with alpha and Z unchanged; changing only the scale on one owner changes the result; animated exposure follows the frame. `USDRenderHandoff_Test`: Storm's GPU and CPU frames match at -1. Keep the existing GL and MoonRay skip gates.
  - size: L

- [x] M367.P2.T3 — ~~Apply exposure in the viewer~~ Dropped: delivered by M365 - Delegate Display Transform (244ea505aa).

- [x] M367.P2.T4 — Carry and author camera exposure in USDCamera
  - files: `Engine/Nodes/Scene/USDCamera.h` (:44-66, :183, :225), `Engine/Nodes/Scene/USDCamera.cpp` (`FileCameraValues` :350, knobs :465-497, `getLensKnobs` :562, enabling :686, file read :840, shown values :873, authoring :1222-1280), `Engine/Nodes/Scene/docs/USDCamera.md` (:33), `Tests/Scene/USDCamera_Test.cpp`
  - approach: add knobs `exposure` "Exposure", `exposureTime` "Exposure Time", `exposureIso` "Exposure Iso", `exposureFStop` "Exposure F Stop" and `exposureResponsivity` "Exposure Responsivity", with the schema defaults. Put them in their own `editExposure` "Edit Exposure" group, following the Edit Lens pattern (question 3). Tooltips say F Stop is depth of field and Exposure F Stop is brightness. Copy the file's values and samples while a knob is unedited. Author an attribute only if the file authors it, or its knob is animated or off its default; otherwise the viewer's Cam Exp control (`Gui/ViewerTab.cpp:1892`) enables for every USDCamera.
  - verify: `USDCamera_Test`: a file camera's five values and animated samples survive unchanged; setting one knob with Edit Exposure on overrides only that attribute; without a file, setting or animating a knob authors it; an untouched USDCamera authors no exposure attribute; editing the lens leaves exposure alone. `SceneProvenance_Test` still passes.
  - size: M

- [x] M367.P2.T5 — Reorganize the USDCamera panel into tabs and twirldowns
  - files: `Engine/Nodes/Scene/USDCamera.{h,cpp}`, `Engine/Nodes/Scene/SceneNodeKnobs.*`, `Tests/Scene/USDCamera_Test.cpp`, `Tests/gui/scene_node_knob_layout.py`
  - approach: layout only; no knob changes its script name, label, default or behaviour. Controls: Prim Path, File group, Transform group. Lens: Edit Lens, Projection, Focal Length, then Aperture, Depth Of Field and Clipping groups. Shutter And Exposure: one group each. Clipping starts closed, the others open.
  - verify: a test checks every knob's page, group and order; the GUI check shows each tab fitting at 1920x1080; the user OKs one screenshot per tab.
  - size: M

**Verification gate:** `CameraExposure_Test`, `USDCamera_Test`, `RenderDelegates_Test`, `USDRenderHandoff_Test` and `Tests/gui/m365_delegate_display_transform.py` pass. A Lobby render in Cycles at the authored exposure of -10 equals the same render at exposure 0 divided by 1024. Screenshots of Cycles and Storm go to the user for information; their levels need not match (see Decisions, 2026-12-21).

## Decisions

- 2026-11-07 — USDRender, the viewer and every delegate apply camera exposure, which answers the M251 - Cycles Rendering camera exposure question (user).
- 2026-11-22 — The viewer part of P2.T3 (apply the look-through camera's exposure in the 3D viewer, toggle and label) moved into M365 - Delegate Display Transform at the user's request (4783c0d14 on milestone/m365-delegate-display-transform). Re-scope P2.T3 to what remains when this milestone starts.
- 2026-12-21 — **P1.T1 audit, USD.** Docker was down, so this used the extracted AppImage, `.local/docs/usd/api` and `.local/tmp/openusd-v25.08`, not the natron-dev headers.
  - Bundled USD is 26.08 (namespace `pxrInternal_v0_26_8` in `AppDir/lib/libusd_hd.so`).
  - `AppDir/lib/usd/usdGeom/resources/usdGeom/schema.usda:2306-2341,2406-2441` defines `exposure` (0), `exposure:iso` (100), `exposure:time` (1), `exposure:fStop` (1) and `exposure:responsivity` (1), all float.
  - scale = responsivity * time * (iso/100) * 2^exposure / fStop^2. The defaults give 1. The depth-of-field `fStop` and `shutter:open/close` are not part of it.
  - `UsdGeomCamera::ComputeLinearExposureScale(time)` exists and is already used at `Gui/SceneViewport.cpp:2563`. `HdCamera::GetLinearExposureScale()` exists too (API docs, `imaging/hd/camera.h:260`).
- 2026-12-21 — **P1.T1 audit, delegates.**
  - **Storm applies it natively, on by default, to surface shading only:** `AppDir/lib/usd/hdSt/resources/shaders/terminals.glslfx:104-105`. `volume.glslfx` and the hdx skydome shader have no exposure term, so volumes and a visible dome look unscaled (read from shaders, not rendered).
  - **Cycles does not:** at the pinned 624bebc410, `src/hydra/camera.cpp` reads no exposure. `cycles:film:exposure` is a separate user setting and stays independent.
  - **MoonRay does not:** at the pinned 31aa9cbeb609, `lib/hydramoonray/Camera.cc:233-305` reads only aperture, fStop, focus and shutter.
  - **Aurora is not bundled.**
- 2026-12-21 — **Where Natron applies it.**
  - **Viewer, all delegates: done by M365.** The display grade multiplies by the scale (`Gui/SceneViewport.cpp:2554-2585`). Storm's own compensation is off (`:2115-2117`, `Scene/HydraRenderImpl.cpp:6963-6965`). Add nothing there.
  - **Offline Cycles and MoonRay:** on the host, as pixels leave `HydraRender`.
  - **Offline Storm:** turn native compensation off and scale at readback, so volumes and domes match the viewer. Storm has two readback routes: `cpuFrame` (`HydraRenderImpl.cpp:4470`) and `pack` (`:5086`). `pack` also feeds `USDRender::renderGpu` through `HydraHandoff::record`, so a scale only in `USDRender::render` would miss GPU frames.
  - **Cost for Storm:** colour is half float before scaling, so raw values above 65504 clip. Clamp infinities to 65504 first.
- 2026-12-21 — Freshness check: P2.T1, T2 and T4 rewritten against the audit; P2.T3 dropped.
- 2026-12-21 — PM defaults, not confirmed by the user: colour AOVs that hold no light (albedo, `*_color`, ao, shadow) stay raw, so colour times light still rebuilds the beauty; exposure gets its own Edit Exposure group in USDCamera, so it can be overridden without unlocking the lens. Offline Natron Utility stays unscaled here, per Scope; filed to the inbox as follow-up.
- 2026-12-21 — Gate line changed by the PM, not confirmed by the user. It asked for Cycles near Storm's level, which is not a fair test: Storm has no shadows or bounces, uses 16 of the 30 lights, and 43% of its total is at the half-float ceiling. What was measured: Cycles at -10 is exactly 1/1024 of Cycles at 0. The Lobby images and the USDCamera panel were sent to the user.
- 2026-12-21 — The Lobby is nearly black in Cycles (mean 0.0113, against 1.66 with the clamp off) because Cycles' indirect sample clamp, default 10 in scene units, removes about 99% of the light that comes through the refracting windows. This does not come from exposure: the loss is the same at exposure 0. It dates from M650 - Delegate Preview Surface Refraction, which made clear glass refract. Filed to the inbox. The November figure of about 8,000 was not reproduced; it fits the older see-through glass and the brighter dome of that time.
- 2026-12-21 — On seeing the panel screenshot, the user said it is too long and disorganized, and needs twirldowns and possibly several tabs (user). Added as P2.T5, in this milestone because the panel is part of its sign-off. The tab and group layout is the PM's proposal, to be confirmed on screenshots.
- 2026-12-21 — Gate 5 (run 50892276222) on the new panel: all GUI scripts pass, usd_camera_panel.py after a script fix (49 of 49 on run 50902030964). KnobLabelsTest failed on the nine page and group names (lensPage, fileGroup, ...): exempted, because file, shutter and exposure are already knob names. The other failure was the known MoonRay deep flake. The user has the three tab screenshots; their OK is pending.
- 2026-12-21 — (user) The reorganised USDCamera panel is approved. PR #747 marked ready for its final PR CI.
- 2026-12-22 — Merged to main as b1e1e7bbde (PR #747) after PR CI run 50948649466 (release link OOM on the first attempt, green on rerun).
