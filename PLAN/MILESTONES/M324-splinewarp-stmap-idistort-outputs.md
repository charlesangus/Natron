# M324 - SplineWarp STMap And IDistort Outputs

Let SplineWarp output its warp as data ready to drive an STMap and an IDistort: normalised source UVs for STMap and per-pixel displacement for IDistort, as extra layers, so the warp can be baked, reused on other plates, or applied downstream (user, 2026-11-04, SplineWarp UAT).

## Scope

**In:**
- Two opt-in data outputs: source UVs (U, V, B = 0, A) and backward displacement (X, Y).
- Two Warp-page bools that turn them on: `outputUV` "Output UV" and `outputVector` "Output Vector", each with a layer selector (`outputUVLayer` "Output UV Layer", `outputVectorLayer` "Output Vector Layer") that picks which layer the data is written to, including a user-made custom layer. Defaults: own layers `SplineWarpUV` (4 channels) and `SplineWarpVector` (2 channels).
- Both layers carry this node's own warp: field, Amount, Invert, boundaries, Map, Crop To Format. Motion blur averages the coordinates over the sub-frames.
- CPU and GPU, with docs, tests and an Xvfb GUI script.

**Out:**
- Forward (destination-from-source) vectors, which would need the field inverted.
- Writing into the Natron `forward`/`backward` motion layers.
- Any change to IDistort, and any STMap change beyond UV Alpha gating on a 4-channel non-colour layer (user, 2026-12-19).

**Edge cases:**
- Folding: either layer on → `canOfferInverseWarp` returns false and `isOpIdentity` returns false, as `outputMask` does.
- Transforms or warps folded in above the Source are left out. The coordinates are relative to the Source input as it arrives.
- Host mask, mix and the channel set do not touch the data layers; the Map scales them geometrically.
- Crop To Format under Black, outside the format: write the unclamped coordinate with A = 0, so STMap's default UV Alpha blacks it out. IDistort cannot gate on alpha (documented). Under Stretch, write the clamped coordinate.
- Output Warped off → identity UV and zero vectors. Draft renders use the draft field.
- BBox Union past the Source region of definition: IDistort crops to its Source's region of definition. Documented.

**Assumptions:**
- A layer's alpha gates STMap only when the layer has four channels.
- `addProducedPlanes` can name two planes beside `outputMask`.

## Phase 324.1: CPU data layers

- [x] M324.P1.T1 — Declare the Output UV and Output Vector knobs and their produced planes
  - files: Engine/Nodes/Transform/SplineWarp/SplineWarp.{h,cpp}
  - approach: Add `kSplineWarpParamOutputUV` and `kSplineWarpParamOutputVector` (default off, not animated) on the Warp page next to `outputMask`, each followed by a layer selector (`outputUVLayer`, `outputVectorLayer`) built the way other native nodes offer an output-layer choice with custom layers (find the existing pattern; reuse it, don't invent a new widget). The selector is greyed out while its bool is off. Register the default layers with `project->addLayer` the way `registerOutputMaskLayer` does. Extend `addProducedPlanes`, `canOfferInverseWarp` and `isOpIdentity`, and add an `isDataPlane()` helper. Mark both planes all-channels in `addProducedPlanesChannels`. Labels are the readable script names. Tooltips name no other software.
  - verify: SplineWarpKnobs_Test checks that the knobs exist, a custom layer picked in a selector is the produced plane, the layers appear in the produced planes only when their knob is on, folding is refused while either is on, and isOpIdentity is false.
  - size: M

- [x] M324.P1.T2 — Write the data planes in renderOp
  - files: Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp, Tests/Native/NativeSplineWarpOutputs_Test.cpp (new), Tests/Native/goldens/
  - approach: Add a data-plane branch in the `Plane` loop (around :2475) that reads no Source. Per pixel: field `getRow`, then `scaleRowByMap`, then the crop. Leave out the chain and the concatenated matrix. UV: U = (sx − F.x1)/F.w, V = (sy − F.y1)/F.h, where F is the Source format in pixels at render scale (its region of definition when there is no format), as `STMap::getSourceDomain`; B = 0; A = 0 where the crop sends the pixel outside under Black, otherwise 1. Vector: X = (sx − (x+0.5))/s.x, Y = (sy − (y+0.5))/s.y, in full-resolution pixels. Motion blur: average the coordinates over the sub-frames. Skip mask and mix.
  - verify: NativeSplineWarpOutputs_Test, with goldens as ≤256 px half-float crops: STMap(Source, UV layer) against the SplineWarp rgba, and IDistort(Source, Vector layer) likewise, exact for impulse and within resampling tolerance for cubic, on both solvers; Amount 0.5, Invert, a Map of 0.5, mip 1 (layer values do not depend on scale), and a Black-crop pixel whose A is 0; motion blur against hand-averaged coordinates.
  - size: L

## Phase 324.2: GPU and docs

- [x] M324.P2.T1 — Write the data planes on the GPU
  - files: Engine/Gpu/Kernels/splinewarp.slang, Engine/Nodes/Transform/SplineWarp/SplineWarpGpu.h, Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp (renderOpGpu, readsGpuInput), Tests/Native/NativeSplineWarpGpu_Test.cpp
  - approach: Add a `kSplineWarpGpuOutUV|OutVector` flag. The kernel writes its `fieldAt`/`scaleByMap`/crop coordinates in place of `readSample`, and sums and divides over the sub-frames as the CPU does. The data planes read no Source (as `maskPlane` at :2843). They take the no-chain path.
  - verify: NativeSplineWarpGpu_Test: the GPU matches the CPU within `ParityTolerance::resampling()` on both layers, with a Map, motion blur and a Black crop.
  - size: M

- [x] M324.P2.T2 — Document the layers
  - files: Engine/Nodes/Transform/docs/SplineWarp.md
  - approach: A section on the knobs, the layer channels and the conventions (cite the STMap and IDistort docs), the edge cases above and a tolerance table row. Do not name other software.
  - verify: Review against the Scope; grep finds no names of other software.
  - size: S

- [x] M324.P2.T3 — Xvfb GUI script for the layers
  - files: Tests/gui/m324_splinewarp_outputs.py
  - approach: Build Source → SplineWarp (one link) → STMap and IDistort. Turn the knobs on and view both layers and both rebuilt images. Capture screenshots at 1920x1080.
  - verify: The script passes on the remote `--gui` gate. Screenshots of the panel and the viewed layers go to the user.
  - size: M

**Verification gate:** remote `build.sh release --tests` plus `--gui Tests/gui/m324_splinewarp_outputs.py` green; NativeSplineWarpOutputs/Gpu/Knobs tests pass; screenshots approved by the user; PR CI green.

## Decisions

- 2026-12-19 — **Conventions found while elaborating (consultant):**
  - IDistort samples dst + vec: output pixel x samples `x+0.5 + (u−off)·scale` (IDistort.cpp:713-714); the offset is in full-resolution pixels, multiplied by the render scale (:521-522); it reads rgba.R/G by default (:126); output keeps the Source's region of definition. So the vector layer is source minus pixel centre, divided by the render scale.
  - STMap: origin bottom-left, p = F.x1 + u·F.w (STMap.cpp:1024-1025); F is the Source format at render scale, falling back to the region of definition (:449-461); pixel centre at (x+0.5)/w; U and V do not depend on proxy scale; defaults rgba.R/G (:213, :223), Clamp wrap (:262).
  - STMap UV Alpha is on by default (:291) and reads channel 3 only on a 4-channel layer (:430, ImageLayerDesc.cpp:410-420), hence the 4-channel UV layer.
  - SplineWarp's field gives pixel coordinates at render scale (SplineWarp.cpp:2412); the Map applies in `scaleRowByMap` (:117-142); Amount and Invert act before the solve; the Black crop writes NaN or an outside coordinate (:181-183, :1874-1876); sub-frames are summed then divided (:2675).
  - `outputMask` is the precedent for a produced layer: `addProducedPlanes` (:1457-1466), blocks folding (:2025-2028) and identity (:2357-2359).
- 2026-12-19 — **User answers (user, AskUserQuestion):** two opt-in bools, each with a layer selector for a custom channel layer ("As 1 but with layer selector for custom channel layer selection"); default own layers, not the motion layers; backward vectors only; motion blur averages the coordinates over the shutter. Mask/mix ignored on data layers and Black crop unsupported for IDistort stay as planner defaults (documented).
- 2026-12-19 — **STMap gates on any 4-channel UV layer (user, AskUserQuestion: "Fix STMap").** STMap's UV Alpha only gated when Channel U read the colour layer (STMap.cpp ~423, `used.layer.isColorLayer()`), contrary to its tooltip, so the SplineWarpUV layer's A was ignored and the Black crop could not round-trip. STMap's UV Alpha now reads the alpha of whatever layer Channel U reads when that layer has 4 channels. The earlier Decisions note citing STMap.cpp:430 misread this.
- 2026-12-19 — Phase 324.1 done: ac676c3440, b78f30adfa, 6b801bae82 on milestone/m324-splinewarp-stmap-idistort-outputs; gate 3 (run 50536294381) 1491/1491 with two retry flakes (NatronUtilityGoldenTest.TexturedSubdivisionGpu, USDComponentThumbnailTest.ASecondWriteThumbnailCancelsTheFirst).
- 2026-12-19 — Phase 324.2 done: 6ccc0aa10e; gate 4 (run 50542593249) 1491/1491 (USDRenderMoonRayDeepTest retry flake), m324_splinewarp_outputs 100/0, m148 82/0, m323 50/0. Screenshots sent to the user.
- 2026-12-19 — Review round 1 (Codex, 5 minor + 1 nit) all fixed in d5c976ce86; GPU vector-layer parity tolerance follows the source coordinate (4362c84cce). Gate 7 (run 50562330997) 1491/1491 (NatronUtilityRasterPart4 retry). UAT AppImage restaged from gate 5 (d5c976ce86).
