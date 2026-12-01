# M430 - Viewer 2D/3D Switch

Let the Viewer show an image node's 3D source in the 3D view, switched by hand, instead of choosing 2D or 3D only from the active input's data kind (`ViewerTab::onActiveInputDataKindChanged`, `Gui/ViewerTab.cpp:1545-1732`). `USDRender` shows the scene it renders. `USDTexturePaint` (and `GeoTexturePaint`, once M427 - Native Geometry Texture Painting adopts the hook) shows its input textured with its own output, while the 2D view shows the UDIM image (user, 2026-11-14, M427 grill: "a nice feature for other nodes, like USDRender, too"). Member of F11 - Texture Painting. Design: `PLAN/DECISIONS/2026-11-14-native-geometry-texture-painting.md`.

Today the viewer picks 3D only when input A's effective kind is Scene or Geometry (`Engine/ViewerInstance.cpp:3938-3946`, `:7165-7205`), and the 3D view shows the payload of that same node (`evaluateSceneInput`, `:3988-4054`). M430 adds a third case: an image node that declares a display source. With the viewer's `view3D` knob on, the viewer evaluates the scene of the input that node names. If the node asks for it, the viewer appends a viewer-private layer that binds the node's output to the matched meshes as a `natron://` UDIM live texture (`LiveTextureSource`, `Engine/Nodes/Scene/LiveTextureStore.h:175`). Nothing is authored into the graph.

Acceptance sketch:
- Viewing a `USDRender` offers a 2D/3D switch. 3D shows its input scene, and the render's camera is available.
- Viewing a `USDTexturePaint` in 3D shows its input geometry textured with its output. (`GeoTexturePaint` adopts this in M427.)
- Image nodes without a 3D source offer no switch.

## Scope

**In:**
- A USD-free hook: `struct SceneDisplaySource { int sceneInput; std::string cameraPath; std::optional<OutputBinding> bindOutput; }`, where `OutputBinding` is `{ primPattern, uvPrimvar, textures: [{imageLayer, surfaceInput}] }`. It is exposed as `virtual bool EffectInstance::getSceneDisplaySource(double time, ViewIdx view, SceneDisplaySource*) const`, which returns false by default. It is cheap, callable from any thread and never evaluates an input.
- A per-viewer knob `view3D` ("View 3D", bool, default off, saved with the project, not animated). It is added to `knobRequestsRender` (`Engine/ViewerInstance.cpp:648-664`) and to `kViewerKnobNames` (`Gui/ViewerTab.cpp:95-125`).
- The viewer's engine route: what is shown (image / scene / image-with-scene), the 3D evaluation of the source's input, the deferred-load re-evaluation (`evaluateSceneForLoadSet`, `:7121`), wipe disabled while 3D is shown, and the render camera published with the evaluated scene.
- `SceneDisplayBinding`, which authors the binding layer: a `UsdPreviewSurface` material under a viewer-private root, with `UsdUVTexture` nodes reading the node's own output as UDIM live textures through the UV primvar. Each matched mesh, and its `materialBind` GeomSubsets, gets a `material:binding` to it, with `bindMaterialAs = strongerThanDescendants`. The layer is appended strongest with `SceneOps::appendLayer` (`SceneOps.h:190`).
- `USDRender` implements the hook (Scene input plus the camera it renders through). `USDTexturePaint` implements it (Scene input plus a binding from Prim Pattern, UV Primvar and its purpose metadata).
- A toolbar switch: a checkable "3D" button in the second row, between the stretch and the colour picker (`Gui/ViewerTab.cpp:871-886`).
- The scene tools in image-with-scene mode: the scene graph, selection actions, the transform target and camera lookup act on the node feeding the source's scene input.
- A "Render Camera (<path>)" entry at the top of the 3D view's Look Through menu.
- gtests, an Xvfb GUI script, and node docs.

**Out:**
- `GeoTexturePaint`'s adoption: M427 - Native Geometry Texture Painting implements the hook with its Geometry input. It also adds the viewer's Geometry-kind display route (`evaluateGeometryInput` on the named input) and the binding on `GeoViewerLayer` prims. M430 treats a Geometry-kind `sceneInput` as no source.
- Other image nodes that read a scene (none today besides the internal paint views): they adopt the hook when wanted.
- Drawing the 3D view with `USDRender`'s renderer, render settings or resolution gate: the 3D view keeps its own renderer menu.
- A keyboard shortcut for the switch.
- Showing input B in 3D: only A is shown, as today.

**Edge cases:**
- A node without a source, a disabled source node, or a Geometry-kind source before M427: the switch is disabled and the viewer shows 2D. `view3D` keeps its value.
- Scene or Geometry kind on A: always 3D, as today. The switch shows checked and disabled.
- The source's scene input is unconnected: the 3D view is empty and shows the scene error "<node>: Scene input is not connected". An empty input keeps the 3D view, as today (`ViewerTab.cpp:1557-1561`).
- A Dot or a Group boundary between the viewer and the source node: the hook is asked of the node the viewer would render, with identities resolved as for images.
- Prim Pattern matches no mesh, or matched meshes lack the UV primvar: the scene shows untextured, and the 3D view's HUD names why. No node warning is added, because the layer is the viewer's own.
- Payloads the user has not loaded: matching runs only on the stage composed with the viewer's load set, so it never loads or opens payloads by itself. Loading more later re-evaluates through the load-set path, and the newly loaded meshes are bound then.
- An ancestor bound with `strongerThanDescendants`: that binding still wins, as USD resolves it. The HUD names the prims left unbound.
- Output Mode is Paint Only: unpainted texels show the texture's own transparent black, as any material reading that output would.
- A UDIM tile above 1100: the existing `LiveTextureSource` warning shows in the HUD.
- A bake lands: the node's hash changes, so the binding layer's URI version changes and the 3D view refreshes. Unbaked strokes keep drawing as the M53 and M314 overlays do.
- Two viewers on one node: each authors its own layer from the same inputs, which compose identically.
- Switching to 2D: the scene's layers are released (`clearScene`). The 2D image renders as before.

**Assumptions:**
- `USDRender::getSettingsSummary` (`USDRender.h:259`) is main-thread-safe and never evaluates the input, so a `cameraPath` field added to `SettingsSummary` can feed the hook.
- `USDTexturePaintCache::matchedMeshes` (`USDTexturePaint.cpp:1031`) can be called from outside the node with a pattern expression parsed from the hook's string. M427 moves it with the shared base.
- The viewport prepares the live textures recorded in a payload entry, as it does for `USDPreviewSurface` image inputs.

## Phase 430.1: Hook and viewer engine route

- [x] M430.P1.T1 — Add the USD-free `SceneDisplaySource` hook
  - files: `Engine/SceneDisplaySource.h` (new), `Engine/EffectInstance.h`, `Engine/EffectInstance.cpp`, `Engine/CMakeLists.txt`, `Tests/Scene/ViewerScene_Test.cpp`
  - approach: define the struct and `OutputBinding` as in Scope, with comments: `sceneInput` names an input of Scene kind (Geometry is reserved for M427); `cameraPath` is the camera the node renders through, empty for none; `textures` maps an image layer to a UsdPreviewSurface input (`diffuseColor`, `roughness`, `metallic`, `normal`, `emissiveColor`). Add the virtual next to `producesSceneData` (`EffectInstance.h:1072`), with a default that returns false. Document it as cheap, any-thread and non-evaluating.
  - verify: gtest `SceneDisplaySourceTest.PlainImageNodeHasNone`: a Blur returns false and leaves the struct untouched.
  - size: M
- [x] M430.P1.T2 — `USDRender` declares its Scene input and render camera
  - files: `Engine/Nodes/Scene/USDRender.{h,cpp}`, `Tests/Scene/USDRender_Test.cpp`
  - approach: (superseded 2026-12-01, see Decisions) the hook's `camera` is a callback `std::function<std::string(const ScenePayload&, const std::shared_ptr<const SceneLoadSet>&)>` that the viewer calls on the evaluated scene; USDRender's `renderCameraOf` resolves it with `prepareRender`'s rule (settings prim's camera, else the first camera, stopping at an unloaded prim). Override the hook: `sceneInput = 0`, the camera callback, no binding.
  - verify: gtests. With a settings prim naming `/World/Cam2`, the hook returns that path. Without a settings prim it returns the first camera. With no scene it returns true, with input 0 and an empty path.
  - size: M
- [x] M430.P1.T3 — Add the viewer's `view3D` knob and what-is-shown state
  - files: `Engine/ViewerInstance.{h,cpp}`, `Engine/ViewerInstancePrivate.h`, `Tests/Scene/ViewerScene_Test.cpp`
  - approach: create `view3D` with `createViewerKnob` (as at `ViewerInstance.cpp:984`) and add it to `knobRequestsRender`. Add `enum ActiveDisplayEnum { eActiveDisplayImage, eActiveDisplayScene, eActiveDisplayImageScene }` and `getActiveInputDisplay()`. The value is ImageScene when A is image-kind, its resolved node's hook returns a Scene-kind input, and `view3D` is on. Add `canSwitchTo3D()`. `refreshActiveInputDataKind` (`:7165-7205`) also tracks the display state and switchability and emits when either changes. A `view3D` edit calls it. `isWipeDisabledByDataKind` (`:7005-7015`) is true while 3D is shown.
  - verify: gtests on USDRead(`texture-paint-quad.usda`) → USDRender → Viewer. With `view3D` off the display is Image and `canSwitchTo3D()` is true. Turning it on gives ImageScene and emits `activeInputDataKindChanged` once. A Constant on A gives Image and `canSwitchTo3D()` false, and `view3D` is unchanged. The knob survives save and load.
  - size: M
- [x] M430.P1.T4 — Evaluate the source's input scene for the 3D view
  - files: `Engine/ViewerInstance.{h,cpp}`, `Engine/ViewerInstancePrivate.h`, `Tests/Scene/ViewerScene_Test.cpp`
  - approach: in the args setup (`:3903-3946`), when the display is ImageScene for texture 0, set `sceneUpstream`. Set `activeInputToRender` to the source node's `getInput(sceneInput)` (null gives the "not connected" error) and keep the source node in `ViewerArgs::displaySource`. `evaluateSceneInput` evaluates that input as now, then (in P2.T3) applies the binding. Store the hook's `cameraPath` beside `lastScene` and expose it through `getLastEvaluatedSceneDisplay(0, &cameraPath, &sourceNode)`. Route `evaluateSceneForLoadSet` (`:7121`) the same way. Abort checks stay as they are.
  - verify: gtests. With USDRender in ImageScene, `getLastEvaluatedScene(0)` has the stack hash of USDRead's payload, and the published camera path is the fixture camera. With an unconnected Scene input the scene is not ok and the error names the input. Turning `view3D` off clears `lastScene[0]`. `evaluateSceneForLoadSet` returns the same stack.
  - size: L

## Phase 430.2: Output binding

- [x] M430.P2.T1 — Live texture source of a node's own output
  - files: `Engine/Nodes/Scene/SceneNodeAuthoring.{h,cpp}`, `Tests/Scene/LiveTexture_Test.cpp`
  - approach: factor the body of `getLiveTextureSource` (`SceneNodeAuthoring.h:163`) so that `getOwnLiveTextureSource(const EffectInstance& source, const EffectInstance& consumer, layer, &out, &udimError)` reads the source node itself rather than what is connected to an input. It uses the same frame range, `varying`, `contentHash` and `kNatronMetadataKeyUdimTiles` rules. The existing function calls it.
  - verify: gtest. For a USDTexturePaint with tiles 1001 and 1002, the source is a UDIM set with those tiles, and `getUri` holds `<UDIM>`. A Constant gives a single static texture.
  - size: M
- [x] M430.P2.T2 — Author the viewer-private binding layer
  - files: `Engine/Nodes/Scene/SceneDisplayBinding.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/Scene/SceneDisplayBinding_Test.cpp` (new), `Tests/fixtures/texture-paint-quad-bound.usda` (new: the quad with a bound material and a `materialBind` GeomSubset)
  - approach: `SceneDisplayBinding::apply(base payload, source effect, OutputBinding, context, abort, &payload, &messages)`. It composes `base` on a `SceneQueryPool` lease with the context's load set, never loading more, and matches meshes with `USDTexturePaintCache::matchedMeshes`. It authors `/__NatronViewerPreview/<sourceName>` with a `UsdPreviewSurface` and one `UsdUVTexture` per `textures` entry, read through a `UsdPrimvarReader_float2` on `uvPrimvar`. Each file is the P2.T1 URI and `sourceColorSpace` is `raw`. Each matched mesh and its `materialBind` subsets get a binding with `strongerThanDescendants`. The root prim carries `hidden = true`. The live sources are recorded with `recordLiveTexture`, as `USDPreviewSurface::authorLayer` does (`USDPreviewSurface.h:156-159`). The layer is appended with `SceneOps::appendLayer` and hashed from the base stack hash, binding fields and live source versions, memoised on that hash. If nothing matches, base is returned with a message.
  - verify: gtests on both fixtures. The bound mesh and its subset resolve (`ComputeBoundMaterial`) to the preview material, and the texture file holds `<UDIM>`. An ancestor with `strongerThanDescendants` keeps its material and is reported. No match returns base unchanged and the message names the pattern. An unloaded payload's meshes are not matched. An aborted apply returns at once.
  - size: L
- [x] M430.P2.T3 — Apply the binding in the viewer and declare it on `USDTexturePaint`
  - files: `Engine/ViewerInstance.cpp`, `Engine/Nodes/Scene/USDTexturePaint.{h,cpp}`, `Tests/Scene/ViewerScene_Test.cpp`, `Tests/Scene/USDTexturePaint_Test.cpp`
  - approach: when the hook has `bindOutput`, `evaluateSceneInput` and `evaluateSceneForLoadSet` call `SceneDisplayBinding::apply` on the evaluated payload and publish the messages with the scene error for the HUD. `USDTexturePaint` overrides the hook with `sceneInput = 0`, the Prim Pattern and UV Primvar values (`USDTexturePaint.h:57-58`), and textures taken from its plane-to-purpose mapping (`deriveOutputMetadata`, `USDTexturePaint.cpp:965-986`), keeping only the purposes listed in P1.T1. This adds one override only; M314's edits are elsewhere in the file.
  - verify: gtests. Viewing USDTexturePaint in ImageScene publishes a stack one layer taller than USDRead's, binding `/World/Quad`. After a bake the URI version changes. Changing Prim Pattern to match nothing drops the layer and sets the message.
  - size: M

## Phase 430.3: Viewer GUI

- [x] M430.P3.T1 — Toolbar switch and the 3D route in `ViewerTab`
  - files: `Gui/ViewerTab.cpp`, `Gui/ViewerTab.h`, `Gui/ViewerTabPrivate.h`
  - approach: a checkable `Button` "3D" (`objectName` `viewer3DButton`, fixed `buttonSize`) sits after the second row's stretch, before `pickerButton`. Its tooltip says it shows the scene the viewed node renders or paints, and that the button is disabled for nodes without one. Clicking sets `view3D`. `refreshAllFromViewerKnobs` and `onActiveInputDataKindChanged` set its checked state from the effective display and its enabled state from `canSwitchTo3D()`. `onActiveInputDataKindChanged` decides `scene` from `getActiveInputDisplay() != eActiveDisplayImage`. In ImageScene mode, `getSceneViewedNode()` (`:1735`) returns the node feeding the source's scene input, so the scene graph, selection actions, transform target and camera lookup act on that scene node.
  - verify: covered by the P3.T4 GUI script. Also check by hand that the 2D path is unchanged for a plain image node.
  - size: M
- [x] M430.P3.T2 — Offer the render camera in the 3D view
  - files: `Gui/SceneViewport.{h,cpp}`, `Gui/ViewerTab.cpp`
  - approach: add `SceneViewport::setRenderCameraPath(const QString&)`. The Look Through menu (`SceneViewport.cpp:15036-15060`) lists "Render Camera (<path>)" first when it is set and on the stage, plus its "Lock to" entry. The view never looks through it unless asked. `ViewerTab::showEvaluatedScene` sets the path from `getLastEvaluatedSceneDisplay` and clears it outside ImageScene. The paint overlay code M314 changes is not touched.
  - verify: covered by the P3.T4 GUI script.
  - size: M
- [x] M430.P3.T3 — Keep the preview root out of the scene graph and picking
  - files: `Gui/SceneGraphPanel.cpp`, `Gui/SceneViewport.cpp` (pick filter only), `Engine/Nodes/Scene/SceneDisplayBinding.h` (exports the root path)
  - approach: the scene graph's tree build skips `/__NatronViewerPreview` (`ViewerStageSource`, `SceneGraphPanel.cpp:143-175`, feeds it the viewport's stage). Picks that resolve under that root are dropped. Bound meshes still pick as themselves.
  - verify: covered by the P3.T4 GUI script.
  - size: M
- [x] M430.P3.T4 — Xvfb GUI script for the switch
  - files: `Tests/gui/m430_viewer_2d_3d_switch.py` (new), `Tests/gui/m511_viewer_toolbar_fit.py` (also asserts the second row)
  - approach: at 1920x1080, saving one PNG per screenshot, check the following. (a) On USDRead(`texture-paint-quad.usda`) → USDRender → Viewer, `viewer3DButton` is enabled and unchecked, and 2D shows the render [shot]. (b) Clicking it shows the 3D view with the quad [shot]. The Look Through menu's first entry is "Render Camera (/World/Camera)", and picking it looks through that camera [shot]. The scene graph lists the USDRead's prims. (c) Connect USDRead → USDTexturePaint, paint and bake a red stroke as `m53_usd_texture_paint.py` does, then view USDTexturePaint. In 3D, the pixel at the stroke is red and away from it the base shows [shot]. The scene graph has no `__NatronViewerPreview`. (d) Moving A to a Constant gives 2D with the button disabled. Moving back gives 3D again. (e) Save, reopen, and the viewer opens in 3D on USDRender. (f) USDRead on A has the button checked and disabled. Both toolbar rows fit.
  - verify: the script passes via `build.sh --gui`.
  - size: L

## Phase 430.4: Docs

- [x] M430.P4.T1 — Document the 3D view of image nodes
  - files: `Engine/Nodes/Scene/docs/USDRender.md`, `Engine/Nodes/Scene/docs/USDTexturePaint.md`
  - approach: USDRender: View 3D shows the input scene, and the Render Camera entry looks through the camera it renders with. USDTexturePaint: View 3D shows the matched meshes with the output bound as a preview, which overrides their material in the Viewer only. Name no other applications. The USDTexturePaint text goes in its own section, to rebase cleanly over M314.
  - verify: the docs lint target passes; a review checks knob and label accuracy.
  - size: M

**Verification gate:** full ctest green on the remote gate and on PR CI (debug asserts). This includes `SceneDisplaySourceTest`, `SceneDisplayBindingTest`, and the new `ViewerScene`, `USDRender`, `USDTexturePaint` and `LiveTexture` cases, plus the existing ones. `m430_viewer_2d_3d_switch.py`, `m511_viewer_toolbar_fit.py`, `m53_usd_texture_paint.py`, `m53_usd_texture_paint_overlay.py`, `m376_geometry_display.py` and (once merged) `m314_paint_through.py` pass via `build.sh --gui`. Screenshots are shared with the user; UAT happens at F11 - Texture Painting. The diff touches no GUI-bench-rule paths.

## Decisions

- 2026-11-30 — The display source is a declarative `EffectInstance::getSceneDisplaySource()` virtual, and the viewer authors the binding: one shared author, the viewer keeps its own scene/geometry evaluation, load set and caching, and M427 adds only its Geometry route plus an override. Rejected: a NodeSpec flag, which cannot carry USDRender's camera or USDTexturePaint's knob-driven pattern; node-authored display scenes, where each node re-implements composition and the geometry path's in-place `natrongeo` refresh is lost; a per-node knob, which is clutter. (user confirmed 2026-12-01)
- 2026-11-30 — The switch is a checkable "3D" button at the right of the viewer's second toolbar row, beside the colour picker: it is visible in both modes, and the second row ends in a stretch, while the first row had only about 44 px to spare at 1920x1080 (M511 - Viewer Toolbar Fits 1920x1080). (user confirmed 2026-12-01)
- 2026-12-01 — Supersedes the entry above (user, 2026-12-01: "make the 2d 3d button look like our geometry cube and make it first in the first row"): the switch is an icon-only checkable button showing the app's geometry cube icon, placed first in the viewer's first toolbar row; row 1 must still fit 1920x1080.
- 2026-11-30 — Image nodes default to 2D, and Scene or Geometry kinds are always 3D: viewing an image node shows its image unless asked, matching today and the compositing-viewer convention that 3D display of a texture is opt-in. (user confirmed 2026-12-01)
- 2026-11-30 — The switch persists per viewer as the saved `view3D` knob and is sticky across active-input changes. A node without a source shows 2D without clearing it, and returning to one with a source shows 3D again. This works like a pane that stays in 3D and lets A flip between render nodes without re-toggling. (user confirmed 2026-12-01)
- 2026-11-30 — The 3D view keeps its free camera and its own renderer. The render camera is the first Look Through entry and is never entered automatically, as a scene viewport lists the render settings camera without switching to it. Showing USDRender's renderer output is the 2D view's job. (user confirmed 2026-12-01)
- 2026-11-30 — The output binding overrides the matched meshes' own materials in the Viewer only, from a viewer-private layer that is never authored into the graph: the paint target nearly always has a material, so binding only unmaterialled meshes would hide the paint being checked. (user confirmed 2026-12-01)
- 2026-11-30 — In image-with-scene mode the scene tools act on the node feeding the source's scene input: selection and edits belong to the scene, and an image node cannot take scene edits downstream of itself. (user confirmed 2026-12-01)
- 2026-12-01 — (superseded below) USDRender's display camera comes from its settings summary, which reads only the settings prim's payloads: a first camera inside an unopened payload is not offered until loaded, matching the viewer's never-load-payloads rule; the UV-unwrap bake camera exception is not mirrored.
- 2026-12-01 — The preview binding binds every matched mesh and subset for allPurpose, preview and full (strongerThanDescendants) so a mesh's own purpose-specific binding cannot win; anything still resolving elsewhere is reported by name. It uses its own 4-entry memo keyed with the load-set hash, because SceneLayerMemo cannot return messages on a hit.
- 2026-12-01 — Superseding the settings-summary camera: `SceneDisplaySource.cameraPath` became a `camera` callback the viewer runs on the evaluated scene and its load set; USDRender resolves it with the same rule as `prepareRender` (`renderCameraOf`), and "first camera" stops at an unloaded prim, so payloads are never opened. Reason: the summary path needed a 2D render before the camera appeared, which failed the acceptance criteria.
- 2026-12-01 — UI screenshots approved, cube-icon View 3D button first in row 1 (user, 2026-12-01).
