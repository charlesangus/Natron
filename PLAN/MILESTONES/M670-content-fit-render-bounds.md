# M670 - Content-Fit Render Bounds

USDRender's region of definition is always the whole format, plus utility overscan (`USDRender::getRegionOfDefinition`, `Engine/Nodes/Scene/USDRender.cpp` ~:1172 on main, `withOverscan` ~:128). The render is always full-frame too: `prepareRender` (~:1470) sets `setup->pixels` to the format and sizes `request.width` x `request.height` from it. So a small box in the middle of the frame still renders, caches and passes downstream a full-format image. This milestone makes USDRender's RoD the screen-space bounds of the geometry the camera sees, plus a margin, and renders only that box. It reuses the narrowed-frustum, smaller-buffer path that M572 - Render Region builds for the Data Window (`RenderSettingsPrim::narrowFrustum`, the windowed `Request`). The output format stays the full format: this is a crop, not a reformat.

## Scope

**In:**
- A GL-free helper that computes the pixel bounds of the scene's renderable geometry through the render camera: per-prim world boxes from `UsdGeomBBoxCache`, honouring USDRender's Render, Proxy and Guide Purpose knobs and visibility, projected through the same conformed frustum the render uses.
- Motion blur: the bounds cover the shutter interval, meaning the camera motion frustums (`request.cameraMotion`) and the prims at the shutter samples.
- Automatic padding: the delegate's pixel filter width, plus depth of field's circle of confusion at the box's nearest and farthest depths when the camera has an f-stop.
- Knobs on USDRender: `boundingBox` ("Bounding Box", choice Geometry / Format, default Geometry) and `boundingBoxPadding` ("Bounding Box Padding", integer pixels added to the automatic padding, default 4).
- In Geometry mode, the RoD is the content box intersected with the format plus overscan, and with the Data Window when M572 - Render Region's window is set. The render covers only that box.
- Tests, docs, and an Xvfb check.

**Out:**
- The progressive delegate render in the 3D viewer (`Gui/SceneViewport.cpp`): it draws the viewport, not USDRender's output, and keeps rendering the whole view.
- Deep output windows: the F24 deep milestones take whatever window the render has, and no deep-specific work happens here.
- Displacement bounds: extents do not include displacement. Bounding Box Padding covers it, and the docs say so.
- Lights as content: lights, dome and environment lights are not geometry and never grow the box (user, 2026-11-30).
- Changing the output format or the 2D viewer's RoI.

**Edge cases:**
- Dome or environment light, or a visible background, in Geometry mode: cropped to the geometry (user, 2026-11-30). Format mode gives the full frame.
- Non-perspective projections (spherical, cylindrical, UV unwrap, or any projection the helper can't project a box through) and renders with no camera (the empty-frustum path, ~:1591): always the full format plus overscan, whatever the knob says.
- A prim entirely behind the camera adds nothing. A box that straddles the near plane is clipped against it before projection, so a ground plane running under the camera reaches the frame edges instead of flipping.
- No visible geometry: the RoD is empty and nothing renders. The node is not in error.
- Content partly outside the frame: clipped to the format plus overscan, so overscan pixels are kept.
- Main thread: the box needs the whole stage open, which the main thread never does (see `deriveOutputMetadata` ~:1375). It is served a stored box or, until one exists, the provisional full format, through the same store and provisional pattern as `findPrimIdTable`/`storePrimIdTable` and the settings summaries. A box computed for a scene that changed while it was read is never stored under the newer hash.
- Proxy scale: the RoD is canonical. The render's pixels are `toPixelEnclosing(level, par)` of it, as for the format today.
- Animation: the RoD varies per frame (the output is already frame-varying).
- Bounding Box Padding: negative values are not allowed (minimum 0).

**Assumptions:**
- Unconfirmed: `UsdGeomBBoxCache` with `useExtentsHint` is cheap enough per frame on production scenes (Lobby, Island in `.local`). M670.P2.T2 times it on Island and records the timing in `## Decisions`.
- Unconfirmed: each delegate's pixel filter width can be read from the render settings or a known delegate default. Where it can't, 2 px is used.
- Depends on M572 - Render Region providing `RenderSettingsPrim::narrowFrustum` and a windowed `Request` that every delegate honours.

## Phase 670.1: Content box math

- [ ] M670.P1.T1 — Projected geometry bounds helper
  - files: `Engine/Nodes/Scene/SceneContentBounds.{h,cpp}`, `Engine/Nodes/Scene/CMakeLists.txt` (or the list that names Scene sources), `Tests/Scene/SceneContentBounds_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: `SceneContentBounds::compute(stage, times, purposes, frustums, pixelRect)` returns a result that is `Empty`, `Unbounded` (projection not perspective or orthographic, or no frustum) or a `RectD` in the frame's pixel space. For each imageable prim with geometry, take its world box from `UsdGeomBBoxCache` (with `useExtentsHint`, purposes default plus the enabled ones), and clip the 8-corner box against the frustum's near plane, in view space, before projecting it through `ComputeViewMatrix() * ComputeProjectionMatrix()`. Union the results over prims, over every `times` sample and over every frustum (the camera motion samples). Use per-prim boxes, never one box of the whole stage, so two small objects in opposite corners stay tight per axis. Include no Qt or GL. Use the bundled gtest only (`INSTANTIATE_TEST_CASE_P`, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`).
  - verify: gtest on in-memory stages. A centred unit cube matches its hand-computed projection. A cube behind the camera gives Empty. A ground plane under the camera reaches the bottom frame edge with no flipped box. An orthographic camera works. Two times of a moving cube cover both positions. An invisible prim and a guide-purpose prim are excluded unless guides are on.
  - size: L

- [ ] M670.P1.T2 — Automatic padding
  - files: `Engine/Nodes/Scene/SceneContentBounds.{h,cpp}`, `Tests/Scene/SceneContentBounds_Test.cpp`
  - approach: add `SceneContentBounds::padding(renderer, settings, camera, nearDepth, farDepth)`, returning pixels. Start from the delegate's pixel filter width (read from the render settings the request carries, or the delegate's documented default, else 2 px). When the camera has an f-stop above 0, add the larger circle of confusion, in pixels, at the box's nearest and farthest view depths, using the thin-lens formula with the camera's focal length, focus distance and aperture. `compute` returns those depths with the box.
  - verify: gtest. A pinhole camera gives the filter width only. A known f-stop, focus and depth match a hand-computed circle of confusion. A focus distance equal to the depth adds nothing.
  - size: M

## Phase 670.2: USDRender renders the box

- [ ] M670.P2.T1 — Bounding Box knobs
  - files: `Engine/Nodes/Scene/USDRender.{h,cpp}`
  - approach: in `initializeKnobs` (after the purpose knobs, ~:256), add `boundingBox`: a `KnobChoice` labelled "Bounding Box" with Geometry (default) and Format, tooltip "Geometry: the output covers only what the camera sees of the scene's geometry, plus padding, and renders only that. Format: the whole format." Add `boundingBoxPadding`: a `KnobInt` labelled "Bounding Box Padding", minimum 0, default 4, tooltip "Extra pixels around the geometry, added to the automatic padding (pixel filter, depth of field). Raise it for displacement." Both are part of the node hash, so the RoD and the render follow them. Padding is greyed out in Format mode.
  - verify: gtest. Defaults, serialization round-trip, and the hash changes when either knob changes.
  - size: M

- [ ] M670.P2.T2 — RoD from the content box, off the main thread
  - files: `Engine/Nodes/Scene/USDRender.{h,cpp}`
  - approach: `getRegionOfDefinition` in Geometry mode returns the content box. Compute it off the main thread from `readActiveSettings(..., eSettingsLoadEverything, ...)` and the same camera path, conformed frustum, camera motion and shutter that `prepareRender` builds. Factor that camera and frustum setup out of `prepareRender` so both use one function. Pad the box (P1.T2 plus the knob), round it outward to whole pixels at full scale, and intersect it with the format plus overscan and with the Data Window rectangle when one is set. Store it keyed by the input hash, time and view, like `storePrimIdTable`. The main thread gets the stored box, or the full format marked provisional, never a stage read. `Unbounded` and Format mode give today's RoD, and `Empty` gives an empty `RectD`. Time the box computation on `.local` Island and record it in `## Decisions`.
  - verify: gtest. A centred small sphere gives a RoD that is the sphere's projection plus padding, well inside the format. Format mode gives the format. Moving the sphere (a knob edit upstream) moves the RoD. A main-thread call before any render returns the format, provisional. A Data Window set to the left half crops a centred sphere's box to the window.
  - size: L

- [ ] M670.P2.T3 — Render only the RoD
  - files: `Engine/Nodes/Scene/USDRender.cpp`
  - approach: `prepareRender` takes the RoD from P2.T2 (computed on the render thread, so never provisional) as `setup->pixels`, sizes `request.width` x `request.height` from it, and narrows `request.frustum` and every `request.cameraMotion` frustum with `RenderSettingsPrim::narrowFrustum`, using the RoD as NDC of the full conformed frame. This is the path M572 - Render Region uses for the Data Window, now fed with the intersected box. An empty RoD skips the render and outputs no pixels. The CPU copy in `render()` and the GPU window (`args.outputRect - setup.pixels`) already work relative to `setup->pixels`, so check they stay correct.
  - verify: gtest (Storm). The RoD-box render of a small sphere equals, pixel for pixel, the same pixels of a Format-mode render, and the request's buffer is the box's size.
  - size: M

- [ ] M670.P2.T4 — Delegate parity and existing RoD tests
  - files: `Tests/Scene/USDRenderContentBounds_Test.cpp`, `Tests/Scene/USDRender_Test.cpp`, `Tests/Scene/SceneLoadSetCoverage_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: write a test parametrised over delegates with `INSTANTIATE_TEST_CASE_P` (Storm, Cycles, MoonRay, Utility; an absent delegate returns early as the other delegate tests do). For each: the RoD-box render matches a crop of the Format-mode render (Storm exactly; the path tracers with a fixed seed, or on the depth and primId planes); a sphere moving under motion blur has a RoD that covers its blurred pixels (no non-zero alpha outside it in Format mode); a dome-lit scene in Geometry mode crops to the sphere. Existing assertions that the RoD equals the format (`rodOf` ~:541 and its callers, `SceneLoadSetCoverage_Test` ~:1310) either set Format mode or expect the new box: keep each test's intent.
  - verify: release gate runs both test files green for each available delegate.
  - size: L

## Phase 670.3: Docs and GUI check

- [ ] M670.P3.T1 — USDRender docs
  - files: `Engine/Nodes/Scene/docs/USDRender.md`
  - approach: document Bounding Box and Bounding Box Padding. Cover what the automatic padding includes, that lights and environments never grow the box (use Format to keep a visible environment), that displacement needs padding, non-perspective projections always rendering the full format, and how the box meets the Data Window and overscan. No reference-app names.
  - verify: the docs describe both knobs and every case above. The tooltips agree with them.
  - size: M

- [ ] M670.P3.T2 — Xvfb check of the live RoD
  - files: `Tests/gui/usdrender_content_bounds.py`
  - approach: build Sphere (small, centred) → Camera → USDRender → Viewer at 1920x1080 (recipe in `build/deeprepro/run-gui.sh`; pre-seed `checkForUpdates=false`). Assert the viewer's RoD for USDRender is the sphere's box. Translate the sphere through its knob and assert the RoD follows without a manual refresh. Set Bounding Box Padding to 40 and assert the box grows. Switch to Format and assert the RoD is the format. Take a screenshot of each state for the user.
  - verify: the script passes under Xvfb, and the user OKs the screenshots.
  - size: M

**Verification gate:** release gate green per `.local/build-mode`; `SceneContentBounds_Test`, `USDRenderContentBounds_Test` and the updated `USDRender_Test` pass for every available delegate; `Tests/gui/usdrender_content_bounds.py` passes under Xvfb at 1920x1080; the user OKs the screenshots; the Island box timing is recorded in `## Decisions`.

## Decisions

- 2026-11-30 — **Render only the box (user):** USDRender narrows the frustum and buffer to the content box rather than only reporting a tighter RoD. It builds on M572 - Render Region's narrowed-frustum path, which is why this milestone depends on M572.
- 2026-11-30 — **Geometry by default, with a knob (user):** the RoD crops to geometry even when a dome light or environment is visible. "Bounding Box: Format" restores the full frame. Non-perspective projections always use the full frame.
- 2026-11-30 — **Margin (user):** automatic padding (pixel filter, depth of field, plus the shutter sweep through the bounds sampling), plus a Bounding Box Padding knob.
- 2026-11-30 — **Not a duplicate of M572 - Render Region (planner):** M572 crops to a user-set Data Window, and this milestone computes the content's bounds. The two meet as an intersection.
