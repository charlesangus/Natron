# M501 - Lens Maps In The Scene

Lenses with no model travel in the scene as maps (design: `PLAN/DESIGN/2026-11-14-usd-lens-distortion-design.md`, "Schema sketch", map form; "Map conventions"). `NatronLens` gains `mapType`, `undistortMap`, `redistortMap` and `idistortScale`. USDLensDistortion gains image inputs and file maps, a single map is inverted for the other direction, and CardProject25D, USDProjectUV, USDProject3D and LensDistortion load maps for map-only lenses. Member of F34 - Scene Lens Distortion.

## Scope

**In:**
- The schema attributes; `SceneLens` reads maps (asset samples held between frames).
- USDLensDistortion: `undistortMapInput`/`redistortMapInput` image inputs (authored as `natron://` live images), `undistortMapFile`/`redistortMapFile` ("Undistort Map File" and "Redistort Map File"), `mapType` ("Map Type": STMap / IDistort), `idistortScale` ("IDistort Scale").
- A shared async, cancellable map loader (`natron://` through a graph render, files through OIIO) and single-map inversion through M433's inverter.
- Map-only lenses in M498's LensDistortion and in M499's and M500's consumers.

**Out:**
- Maps on the USDCamera group: none (maps are authored through USDLensDistortion).
- USDRender applying a lens (model or map): none for now (user, 2026-11-22).

**Edge cases:**
- Both a model and maps → consumers use the model; the maps are informational.
- Only one map → the other direction is its numerical inverse at map resolution.
- Alpha 0 → outside. A missing map file or URI → an error.
- IDistort values are reference pixels × `idistortScale`; overscan comes from the map's data window.

**Assumptions:**
- `OverlayPointMap::invertNumerically` (`Engine/OverlayPointMap.h:103`, currently on `feature/f25-overlay-flow`) is on main when this starts; F25 - Overlay Flow lands first (M499 already waits for it).

## Phase 501.1: Schema and loading

- [x] M501.P1.T1 — Map attributes and SceneLens map read
  - files: `Engine/Nodes/Scene/lens/generatedSchema.usda`, `Engine/Nodes/Scene/SceneLens.{h,cpp}`, `Tests/Scene/SceneLens_Test.cpp`
  - approach: add the four attributes. `LensSample` gains map paths resolved at the time (assets are held, not interpolated) plus the type and scale; `model = none` is valid when a map exists. `authorLens` writes maps.
  - verify: gtest: a time-sampled `undistortMap` resolves frame 1001's value at 1001.5; map-only with `model` none is valid; model and maps together report the model as active.
  - size: M

- [x] M501.P1.T2 — Shared lens map loader and inversion
  - files: new `Engine/Nodes/Scene/SceneLensMaps.{h,cpp}`, `Tests/Scene/SceneLensMaps_Test.cpp`
  - approach: load the needed direction as an STMap-convention float image. IDistort is converted to positions; a missing direction is built by the M433 inverter at map resolution. Loading is async, cancels quickly on abort, and is cached by asset path and sample. It returns errors, never empty images.
  - verify: gtest: an IDistort map and its STMap equivalent load to equal images; the inverse of a synthetic barrel undistort map matches the analytic redistort within one texel; an abort mid-load returns promptly.
  - size: L

## Phase 501.2: Authoring

- [x] M501.P2.T1 — USDLensDistortion map inputs and file maps
  - files: `Engine/Nodes/Scene/USDLensDistortion.{h,cpp}`, `Engine/Nodes/Scene/docs/USDLensDistortion.md`, `Tests/Scene/USDLensDistortion_Test.cpp`
  - approach: optional image inputs author `natron://` live images (per frame when the input is animated, otherwise once) through `LiveTextureStore`. The file knobs author asset paths. `model` may be set to None for map-only.
  - verify: gtest: a connected STMap input authors a resolvable URI and USDWrite with Export Live Textures writes the EXRs; a file map round-trips through USDWrite/USDRead with a rewritten path.
  - size: L

## Phase 501.3: Consumers

- [x] M501.P3.T1 — CardProject25D and LensDistortion map-only lenses
  - files: `Engine/Nodes/Transform/CardProject25D.cpp`, `Engine/Nodes/Transform/LensDistortion.cpp`, `Tests/CardProject25D_Test.cpp`, `Tests/Native/NativeLensDistortionScene_Test.cpp`
  - approach: CardProject25D feeds the loaded maps to M437's existing map stages, CPU and GPU. LensDistortion with Model Source Scene and a map-only lens warps through the map with STMap's sampler, CPU and GPU.
  - verify: gtest: map-only output equals the same maps connected as inputs (CardProject25D) or through STMap (LensDistortion), CPU and GPU parity included.
  - size: M

- [x] M501.P3.T2 — USDProjectUV map-only lenses
  - files: `Engine/Nodes/Scene/USDProjectUV.cpp`, `Tests/Scene/USDProjectUV_Test.cpp`
  - approach: sample the undistort map bilinearly at each vertex's aperture position.
  - verify: gtest: for a map baked from a barrel model, vertex UVs match the model path within one texel.
  - size: M

- [x] M501.P3.T3 — USDProject3D uses the lens's own map
  - files: `Engine/Nodes/Scene/USDProject3D.cpp`, `Engine/Nodes/Scene/SceneLensMapBake.cpp`, `Tests/Scene/USDProject3D_Test.cpp`
  - approach: for a map-only lens, author its undistort map (or the loader's inverse of its redistort map) on `lensMap` instead of baking one.
  - verify: gtest: a projection with a map-only lens matches the model-baked projection in Storm within tolerance.
  - size: M

- [x] M501.P3.T4 — GUI check
  - files: new `Tests/gui/m501_lens_maps.py`
  - approach: Xvfb script: LensDistortion STMap output → USDLensDistortion map input, model None → CardProject25D and USDProject3D; render, then abort and re-render.
  - verify: the script passes locally and in the remote `--gui` gate.
  - size: M

**Verification gate:** full build and ctest green (CPU and GPU legs), PR CI green, a remote GUI gate including `Tests/gui/m501_lens_maps.py` and `Tests/gui/scene_projection_delegates.py`. A map-only versus model projection pair shared one file each.

## Decisions

- 2026-12-20 — **Map-only lens:** `LensSample::active` still means "has a model", so a map-only lens is `!active && hasMap()` and existing callers are unchanged. The loader (`SceneLensMaps`) has no USD dependency, caches by path, file version stamp, type and scale (1 GiB, LRU), and inverts a missing direction in parallel bands. Code: 6cb8a32f3c.
- 2026-12-20 — **USDLensDistortion maps:** Model None uses the id `none` (the schema token), not `:none`. A connected map input wins over the file for its direction. File maps are one image for all frames; sequences go through the inputs. Map Type and IDistort Scale are not animatable. "IDistort Scale" has a knob-label exemption. Code: 6222cb79e9.
- 2026-12-21 — **Map-only consumers (written, gate 50839599792 running):** maps load on render threads only; the viewer leaves a projection blank until its map is loaded and never waits on the main thread. Map loads in USDWrite and component thumbnails abort with their caller. USDProjectUV loads a map per lens frame. LensDistortion's region of definition follows its `overscan` knob, not the map's data window, because that would need the map loaded to compute a region. Code: d436d07370 on milestone/m501-lens-maps-in-the-scene.

- 2026-12-21 — **Gate fixes:** a static map now loads once instead of once per frame (`SceneLensMaps::getLoadKey()`), and the slow `CardProject25DGpuLensTest` cases are their own suite. Code: 4aa9d215a1. Gate 2 (run 50853459953) then failed only `USDProject3DTest.AMapOnlyLensAuthorsItsOwnMapWhereAModelBakesOne`.
- 2026-12-21 — **Alpha 0 keeps its position:** in a lens map, alpha 0 marks a texel outside the plate but red and green may still hold a valid position. USDProject3D's `bakeFromMaps()` zeroed them, which would bend linear filtering along the plate edge; it now keeps them. Code: 8561b71714. Gate 3: run 50867385007.
- 2026-12-21 — **Map aspect:** a lens map's format spans the camera aperture's width and keeps its own aspect ratio, as lens models scale by width. It was stretched in x and y separately, so a square map under the 36x24 aperture came out squashed vertically. Fixed in all four consumers through `SceneLensMaps::getFormatFrame()`; the lens's Pixel Aspect Ratio applies to the map, or the map's own while that is 1. No warning is given when a map's aspect differs from the aperture's, because the default 36x24 camera would warn for most plates. Found by eye in the gate 3 screenshots; the GUI check now compares card pixels only and waits for up-to-date pictures. Code: 3bfcdcdb76. Gate 3 (run 50867385007) passed otherwise; gate 4: run 50876848907.
- 2026-12-21 — **Gate passed:** run 50876848907 (fast, 3bfcdcdb76): ctest 1509/1509 with no retries; GUI scripts m501_lens_maps 114/0, scene_projection_delegates 94/0, m437 106/0, m498 43/0, m499 45/0. Map and model pictures differ by 0.0 on both nodes; the six pictures were sent to the user, who has not commented yet.
- 2026-12-21 — **Review round 1 (Claude, PR #749):** 16 findings, 15 fixed and 1 declined. Declined: LensDistortion and CardProject25D keep STMap's strict alpha rule, because a map-only lens there must equal the same map through STMap; USDProjectUV and USDWrite use the renderers' rule (filtered alpha above 0.5). Notable fixes: a scope holder waiting on another thread's map load lets new readers past a pending writer (`SceneWriteBarrier::WaitScope`); SceneFileSource's digest includes the stamps of lens map files named in its layers, though not those named only inside payloads; USDWrite puts textures in a temporary directory and renames them just before the scene files. Code: b2354956a1. The fixes are large enough for a second round. Gate 5: run 50893645791.
- 2026-12-21 — **Review round 2 (Claude, b2354956a1 only):** 6 findings (2 medium, 4 low), all fixed in c230361c13. A failed map load is forgotten after 5 s, or at once by Reload, Clear Caches or Free GPU Memory. Known limits: a texture rename that fails part-way during an export for a reason other than a directory in the way is not rolled back, and a render whose key has not changed retries a failed map only after a Reload or cache clear. Gate 5 was cancelled as outdated; gate 6: run 50897583402.
- 2026-12-21 — **Final gate and merge:** gate 6 caught a test compile error (e08c283dc3). Gate 7 (run 50914825596): every GUI script passed except a `m113_warp.py` crash in the viewer render that does not come from this branch (inbox), and three new gtests failed. Two of them rendered a live map on the main thread, which is refused on purpose. The third expected the map size from before the one-texel pad. Both were test bugs, fixed in 4849cff90b. Gate 8 (run 50923991283) passed ctest 1510/1510; a MoonRay deep test passed only on retry. Squash-merged PR #749 into `feature/f34-scene-lens-distortion`, then merged main into the Feature branch (2d417fc3a5).
