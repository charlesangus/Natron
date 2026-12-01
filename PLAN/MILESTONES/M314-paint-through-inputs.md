# M314 - Paint-Through Inputs

Extra 2D inputs on TexturePaint. Each is Screen-aligned and movable in the 3D view, or projected through a scene camera, animated cameras included. The Reveal/Paint Through brush paints them onto the surface (user, 2026-11-02 /cat-grill). Built on `USDTexturePaint` (M53 - Projected Texture Painting's `TexturePaint`, renamed). M427 - Native Geometry Texture Painting has not started, so the paint-through logic lives in self-contained pieces (`PaintThrough.{h,cpp}`, `PaintThroughProjection.{h,cpp}`, `USDTexturePaintThroughView`, `Gui/PaintThroughHandles.{h,cpp}`) that M427's base-class extraction can move (user, 2026-11-14). Member of F11 - Texture Painting.

Acceptance sketch:
- A TexturePaint node exposes extra 2D inputs, each with a Screen/Camera mode.
- In Screen mode the input can be moved, scaled and rotated in the 3D view; in Camera mode it projects through the chosen scene camera on every frame.
- The Reveal/Paint Through brush paints the input's pixels into the current layer.

## Scope

**In:**
- Nine optional Image inputs, `Bg2`…`Bg10` (a Variadic `InputSpec`, `Engine/Nodes/NodeSpec.h:96-105`). They line up with the brush Source menu's "background 2…10" (`Engine/RotoContextPrivate.h:1870-1885`), as RotoPaint's inputs do (`Engine/RotoPaint.cpp:182-196`). "background" stays the session view.
- A "Paint Through" page with one group per input (`bg2`…`bg10`, collapsed). Each group holds `bg<N>Mode` (Screen | Camera, default Screen), `bg<N>Camera` and `bg<N>CameraPath`, `bg<N>FitMode` (default Fill), and `bg<N>Translate`, `bg<N>Rotate`, `bg<N>Scale`. A node-level `previewOpacity` ("Preview Opacity", default 0.5). Labels are the readable script names ("Bg2 Camera Path").
- Reveal and Clone with a paint-through Source, in Buffer and Direct sessions.
- A preview of the active input in the 3D view. In Screen mode it gets translate, rotate and scale handles.
- gtests, an Xvfb GUI script, and node docs.

**Out:**
- `GeoTexturePaint` support and moving this code into the shared base: M427 - Native Geometry Texture Painting.
- Occlusion or back-face culling from the projection camera: none, as in USDProject3D v1 (M234 - Camera Projection Nodes).
- A per-input frame hold: none. Use an upstream FrameHold.

**Edge cases:**
- The Source names an unconnected input: the stroke reveals nothing, as in RotoPaint.
- The camera path does not resolve, or no Scene is connected: a node warning names the path and that input reveals transparent black. The node's output does not error.
- Points behind the projector, or outside its frame: transparent black.
- The input's aspect differs from the camera aperture: map with `bg<N>FitMode`, as USDProject3D does (`computeProjector`'s fit).
- An input with an infinite RoD (a Constant): use the project format. An infinite RoD that has no format is a node error. Large plates are never capped.
- An input is disconnected after strokes used it: those strokes reveal nothing until it is reconnected, and they stay saved.

**Assumptions:**
- `SceneProjectionCameras::computeProjector` (`Engine/Nodes/Scene/SceneProjectionCameras.h`) can be called off the main thread on a `SceneQueryPool` lease, as `USDTexturePaintView` uses it (`USDTexturePaintView.cpp:364,424`).
- The 3D view shows the node's viewer-UI Source choice (`sourceTypeChoice`, `Engine/RotoPaintInteract.h:158`, added at `USDTexturePaint.cpp:695`).

## Phase 314.1: Core and node surface

- [x] M314.P1.T1 — Add USD-free paint-through types, knob builder and placement maths
  - files: `Engine/Nodes/Scene/PaintThrough.{h,cpp}`, `Tests/Scene/PaintThrough_Test.cpp`
  - approach: `namespace PaintThrough`: `ModeEnum`, `Placement {translate, rotateDegrees, scale[2]}`, and `Knobs` (weak knobs of one input). `createKnobs(holder, page, inputLabel)` builds the group and knobs, with the camera menu wired as in `USDProject3D.h:45-54`. `placementToPaintSpace(placement, inputAspect, sessionAspect)` returns a row-major 3x3 paint-space matrix. The input is fitted to the view height and centred, then scaled, rotated about its centre and translated in view heights, so the result does not depend on viewer size. It uses `USDTexturePaintView::paintSpaceBounds`. Tooltips do not mention other applications.
  - verify: gtest `PaintThroughTest.*`. Identity placement maps the input centre to the paint-space centre. Rotating 90° and scaling by 2 move known corners where expected. Results agree across aspects 1, 16/9 and 9/16.
  - size: M
- [x] M314.P1.T2 — Project world points through a scene camera onto an input
  - files: `Engine/Nodes/Scene/PaintThroughProjection.{h,cpp}` (USD), `Tests/Scene/PaintThrough_Test.cpp`, `Tests/fixtures/texture-paint-quad-projector.usda` (the quad of `texture-paint-quad.usda` plus `/World/Projector`, its translate keyed at frames 1 and 10)
  - approach: `Projector::resolve(stage, path, time, inputAspect, fit, &error)` wraps `computeProjector`. `toInput(worldPoint, &u, &v)` divides by w and reports behind or outside. `sampleBilinear(rgba, w, h, u, v, out)` is a free function.
  - verify: gtest. At frame 1 the quad centre maps to (0.5, 0.5); at frame 10 it maps elsewhere. A point behind the camera reports false. A missing path errors and names the path.
  - size: M
- [ ] M314.P1.T3 — Give USDTexturePaint the Bg2…Bg10 inputs, the Paint Through page and cache-key coverage
  - files: `Engine/Nodes/Scene/USDTexturePaint.{h,cpp}`, `Tests/Scene/USDTexturePaint_Test.cpp`
  - approach: extend `kInputs` (`USDTexturePaint.h:173-175`) with `{ .label = "Bg", .role = InputRole::Variadic, .optional = true, .time = InputTime::Any, .count = 9, .firstNumber = 2 }`. Call `PaintThrough::createKnobs` per input in `initializeKnobs()` (`USDTexturePaint.cpp:490`). Add `previewOpacity`. Refresh the camera menus from the Scene input with a `SceneMenuRefresh` each (`SceneNodeKnobs.h:277`), as USDProject3D does. Have `getFramesNeeded`/`getRegionsOfInterest` ask nothing of the Bg inputs. `getTileCacheKey` (`USDTexturePaint.cpp:1171-1233`) adds each Bg input's hash and knob hashes, but only for inputs that a stroke of an unfrozen session reads through its Source. Update the node description.
  - verify: gtests. `getInputLabel(1..9)` returns Bg2…Bg10. The knob names and labels match. Paint-through knobs survive save and load. Changing Bg2 changes the tile key only while a live stroke reads it.
  - size: M

## Phase 314.2: Buffer sessions

- [x] M314.P2.T1 — Add the internal `USDTexturePaintThroughView` node
  - files: `Engine/Nodes/Scene/USDTexturePaintThroughView.{h,cpp,reg.inc}`, `Tests/Scene/USDTexturePaint_Test.cpp`
  - approach: mirror `USDTexturePaintView` (`USDTexturePaintView.h:64-193`). Inputs: Scene (optional) and Image. Knobs: session camera, prim pattern, mode, camera path and fit. It renders paint space at the requested mipmap. Screen mode outputs the input fitted, with identity placement, because the stroke's own Transform places it. Camera mode gets world positions with `SceneRaster::renderCamera` (explicit session camera, matched prims, cancellable), projects them with P1.T2 at the render time, and samples the input bilinearly. The ROI asks for the input's RoD. Aborts promptly through `abortInfo`/`cancelled`.
  - verify: gtest `PaintThroughViewScreenFitsTheInput`: a CheckerBoard on Bg2 renders its checker centred in paint space. gtest `PaintThroughViewProjectsThroughTheAnimatedCamera` (projector fixture): frames 1 and 10 differ, and at frame 1 the quad centre takes the plate centre.
  - size: L
- [x] M314.P2.T2 — Read paint-through views as the Reveal/Clone source in Buffer sessions
  - files: `Engine/Nodes/Scene/USDTexturePaint.{h,cpp}`, `Tests/Scene/USDTexturePaint_Test.cpp`
  - approach: keep one view per (session, input), created and synced the way session views are (`ensureSessionView`/`syncSessionViews`, `USDTexturePaint.cpp:4836-4910`, and the load loop at 853-866). Create views eagerly for connected inputs and resync them on input or knob changes. `getPaintTreeRevealSource` (`:4799-4803`) returns the session view for `inputNb` 0 and the paint-through view for 1–9 (null when unconnected). Run `refreshRotoPaintTree` when views are created.
  - verify: gtests. `RevealFromBg2PaintsTheInputIntoTheBuffer`: a Constant red on Bg2 gives red where the stroke lands, and the base elsewhere. `RevealFromAnUnconnectedInputPaintsNothing`. `RevealThroughCameraLandsTheProjectedPlateInTheTile`.
  - size: M
- [x] M314.P2.T3 — Make each stroke keep its placement and frame from pen-down
  - files: `Engine/Nodes/Scene/USDTexturePaintInteract.cpp`, `Tests/Scene/USDTexturePaintInteract_Test.cpp`
  - approach: in `penDown` (`USDTexturePaintInteract.cpp:~152-205`), after `beginPaintStroke`, if the tool is Reveal or Clone and its Source names a paint-through input, write the stroke's Transform knobs. Screen mode writes the paint-space placement, composed with the clone offset for Clone. Camera mode writes identity. Static texture mode sets Time Offset Mode to absolute at the paint frame; Animated mode keeps relative 0. This uses the stroke's existing TimeOffset/FrameHold nodes (`Engine/RotoDrawableItem.cpp:248-275`).
  - verify: gtests. `MovingThePlacementLeavesEarlierStrokes`. `StaticModeRevealsTheFramePaintedAt` (projector fixture, painted at frame 10, rendered at frame 1, gives the frame-10 projection). `AnimatedModeFollowsTheCameraPerFrame`.
  - size: M

## Phase 314.3: Direct sessions

- [x] M314.P3.T1 — Let TexelSplat Reveal and Clone read a paint-through sampler
  - files: `Engine/Nodes/Scene/TexelSplat.{h,cpp}`, `Tests/Scene/TexelSplat_Test.cpp`
  - approach: `Stroke::through` is a `std::shared_ptr<const ThroughSampler>` with `sampleWorld(pos, rgba)` and `samplePaint(x, y, rgba)`. When it is set, Reveal (`TexelSplat.cpp:1112-1113`) uses `sampleWorld(hit.position)` in Camera mode and `samplePaint(sourceTransform·project(hit))` in Screen mode. Clone (`:1114-1121`) samples it in place of the base, and `needsBase` (`:1195`) skips it. Include `through` in the stroke-equality check (`:1742`). Keep it USD-free in the header.
  - verify: gtests on the constant-grey quad with a synthetic sampler. Reveal over red returns the sampler's colour. A sampler reporting outside leaves the texel. Clone offsets the sample.
  - size: M
- [x] M314.P3.T2 — Build paint-through samplers for Direct strokes
  - files: `Engine/Nodes/Scene/USDTexturePaint.cpp`, `Engine/Nodes/Scene/PaintThrough.{h,cpp}`, `Tests/Scene/USDTexturePaint_Test.cpp`
  - approach: `directStrokeOf` (`USDTexturePaint.cpp:~3890-3926`) sets `cloneFromBase` only for Source 1. For Sources 2–10 it builds a sampler at the stroke's own frame, honouring its Time Offset/Mode for paint-through even though Direct ignores them elsewhere. The input image is fetched with `renderNodeImageIfAny` (`Engine/NodeColorSampler.h:63`) on the baker thread, abortable. The image is cached per (input hash, frame) on the `USDTexturePaintDirect` state and dropped when the session closes.
  - verify: gtests `DirectRevealMatchesBufferRevealWithinATexelOfItsEdge`, once in Screen mode and once in Camera mode. A cancelled Direct paint with a paint-through source returns quickly with the pages untouched.
  - size: L

## Phase 314.4: 3D view

- [x] M314.P4.T1 — Add GL-free geometry for the Screen handles
  - files: `Gui/PaintThroughHandles.{h,cpp}`, `Gui/CMakeLists.txt`, `Tests/PaintThroughHandles_Test.cpp`, `Tests/CMakeLists.txt` (list it beside `SceneGizmo_Test.cpp`)
  - approach: modelled on `Gui/SceneGizmo.h`. From the placement, input aspect and view size, build a centre square (translate), four corner boxes (uniform scale), edge midpoints (axis scale) and a lever above the top edge (rotate). Add `hitTest(pixel)` and `dragTo(handle, pressPlacement, press, pixel)`, which returns the new placement. Away from the handles, the image interior stays paintable.
  - verify: gtest `PaintThroughHandlesTest.*`: each handle hit-tests, and drags give the expected translate, scale and rotate.
  - size: M
- [x] M314.P4.T2 — Add the engine side of the preview and active input
  - files: `Engine/Nodes/Scene/USDTexturePaint.{h,cpp}`, `Tests/Scene/USDTexturePaint_Test.cpp`
  - approach: `getActivePaintThroughInput()` returns the input the selected Reveal/Clone tool's `sourceTypeChoice` names, or -1. Also add `get/setPaintThroughPlacement(input, time)` (set is one undo step) and `renderPaintThroughPreview(input, camera, w, h, time, abortInfo, &rgba)`, which renders a preview-only `USDTexturePaintThroughView` with the placement applied.
  - verify: gtests. The active input follows the tool and Source, and is -1 for Solid. The preview matches the P2.T1 output at the same camera. An aborted preview returns at once.
  - size: M
- [x] M314.P4.T3 — Draw the preview and handles and take handle drags before painting
  - files: `Gui/SceneViewport.{h,cpp}`, `Tests/gui/m314_paint_through.py`
  - approach: `refreshPaintOverlays` (`SceneViewport.cpp:13865`) also renders the active input's preview on its worker. A camera move aborts it, and a refresh runs at most every 100 ms. `drawPaintOverlays` (`:13969`) draws it at Preview Opacity, plus the handles in Screen mode. The press handler (`:14060-14088`) tries the paint-through handles after `beginHandleDrag` and before `beginPaint`. A drag previews locally, and the release writes the placement as one undo step.
  - verify: Xvfb GUI script `m314_paint_through.py` at 1920x1080, with one PNG per screenshot. USDRead(`texture-paint-quad.usda`) feeds USDTexturePaint, with a CheckerBoard on Bg2. Choose Reveal and Source background 2, drag the centre handle, and check `bg2Translate` changed and Undo restores it. A plain drag elsewhere paints, and the tile read back through a Write holds checker colours. Then switch to Camera on the projector fixture and check that painting at frame 10 lands the frame-10 projection.
  - size: L

## Phase 314.5: Docs

- [x] M314.P5.T1 — Document paint-through inputs
  - files: `Engine/Nodes/Scene/docs/USDTexturePaint.md`
  - approach: describe the Bg inputs, Screen and Camera modes, the handles, Preview Opacity, and the rule that a stroke keeps the placement and frame it was painted at. Name no other applications.
  - verify: the docs build or lint target passes; review for knob-label accuracy.
  - size: M

**Verification gate:** full ctest green on the remote gate and on PR CI (debug asserts), including `PaintThroughTest`, `PaintThroughHandlesTest`, the new `USDTexturePaintTest`/`TexelSplatTest`/`USDTexturePaintInteractTest` cases, and the existing ones. `m314_paint_through.py`, `m315_direct_texel_paint.py`, `m53_usd_texture_paint.py` and `m53_usd_texture_paint_overlay.py` pass via `build.sh --gui`. Screenshots are shared with the user; UAT happens at F11 - Texture Painting.

## Decisions

- 2026-11-30 — Inputs are Bg2…Bg10 and are chosen with the brush Source menu: the existing Reveal/Clone wiring (`RotoDrawableItem.cpp:909-917`) routes "background N" to input N-1, so no new brush or selector is needed.
- 2026-11-30 — Camera mode picks a camera by path on the Scene input's stage, with a menu as USDProject3D/USDRender have: the cameras usually live in the scene that is painted, and a second scene input would duplicate it.
- 2026-11-30 — A stroke keeps the Screen placement, and in Static texture mode the frame, it was painted at (stroke Transform plus absolute Time Offset): moving a stencil to paint again must not move earlier strokes. Animated mode keeps relative 0 so the projection follows each frame. The input's image, mode and camera path stay live, as RotoPaint's Reveal reads its Bg live. (user confirmed the frozen frame, 2026-11-30)
- 2026-11-30 — Handles are a centre square, corner and edge boxes and a rotate lever, with no drag-anywhere translate: plain drags over the image must keep painting.
- 2026-11-30 — No projection-camera occlusion or culling, matching USDProject3D v1; paint still lands only where the session camera sees the mesh.
- 2026-11-30 — Direct-session Clone with a paint-through source always samples in paint space at the clone offset (samplePaint), in Camera mode too, matching Buffer sessions where Clone shifts the projected view by the stroke transform; only Reveal uses sampleWorld in Camera mode.
- 2026-11-30 — Direct Camera-mode Reveal reads the world point (sampleWorld) only when the stroke Transform is identity; with a moved source it samples in paint space, matching the Buffer path, which moves the projected image in paint space.
- 2026-11-30 — Direct strokes' source transform is the inverse of the full clone Transform (was translation only), and cloneFromBase applies only to Source 1 (was >= 1, so paint-through sources cloned from the base).
- 2026-12-01 — Fixed a pre-existing F11 stall exposed by Camera-mode sweeps: ViewerCurrentFrameRequestScheduler::renderCurrentFrame let any viewer claim a paint node's stroke/neat render, so a viewer not fed by USDTexturePaint held its neat render pending and RotoPaintInteract deferred later strokes until the next input. Only viewers in the paint node's hasViewersConnected() may now claim it (6d324cf70b).
- 2026-12-01 — UI screenshots approved (user, 2026-12-01).
