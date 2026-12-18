# M323 - SplineWarp Map Input

Add an optional Map input to SplineWarp. The selected Map channel scales the solved warp's displacement at each output pixel, so a matte can limit or soften the warp without extra curves. The convention is the one IDistort's Map already uses, through the shared `MapInput` helper. A disconnected Map changes nothing.

Context: the inputs are Source, Mask and Vectors (`Engine/Nodes/Transform/SplineWarp/SplineWarp.h:82-91`), with MaskMix and EdgeMode stages (`:111-116`). Amount (`SplineWarp.cpp:306-317`, [0,1]) works before the solve. The Map works after it, on what `SplineWarpField::getRow()` returns inside `sampleField` (`SplineWarp.cpp:2083-2109`, inside `renderOp`, `:1877`). The Source RoI is set at `:1772-1832`. The GPU side is `renderOpGpu` (`:2272`, two input views at `:2403`), `readsGpuInput` (`:2245`), and `splinewarp.slang` with `SplineWarpGpuParams` (23 words, `SplineWarpGpu.h`). The precedent is `Engine/Nodes/Filter/MapInput.h` (`kMapInputSpec`, `kMapWarpKnobHints`, `MapPlane`): IDistort reads it at `IDistort.cpp:426-434` and does the exact copy where m = 0 at `:680`. On the GPU, `stmap.slang` `warpMap` (`:147`) uses `mapremap.slang`. The reference SplineWarp has no map input; Houdini's Distort has a separate per-pixel `scale` input that multiplies the distortion.

## Scope
**In:**
- A `Map` Aux input (index 3) with Map Channel (alpha by default), Invert Map, Map Response and Map Gamma, from `MapInput::createKnobs(..., kMapWarpKnobHints)` on the Warp page.
- Per output pixel, with m the remapped Map value in [0,1] and c the pixel centre: s' = c + m·(s − c), and J' = I + m·(J − I) + (s − c)⊗∇m. ∇m comes from central differences of the Map, read one pixel past the window.
- The same rule for every motion-blur sub-frame and for the outputMask plane.
- CPU and GPU, tests, docs, and a GUI check.

**Out:**
- An ISplineWarp I-variant or Make-I-node entry.
- A warning when the Map is disconnected.
- Map values above 1 or below 0.
- Renaming the shared Map knob labels ("Invert Map" against `mapInvert`) belongs to whoever owns `MapInput`; that would be an E14 stub, not this milestone.
- No (un)premult-by knob.

**Edge cases:**
- Map disconnected, or m == 1 with zero gradient: s and J pass through untouched, so the existing goldens stay bit-exact.
- m == 0: the pixel is the Source pixel exactly, through the existing left-in-place copy.
- Outside its image the Map follows its own edge mode. Black reads as a black pixel: no warp unless Invert Map is on. Stretch repeats the nearest edge pixel.
- The channel does not resolve: the Map reads black everywhere.
- Mask and Mix still blend the warped result against the Source afterwards. The Map changes geometry, the Mask changes pixels.
- Concatenated input: the Map scales before `cropRowToFormat` and `mapRowThrough`.
- Render scale and proxy: the Map is fetched at `mappedScale`. m has no units, and ∇m is per render-scale pixel, so J' does not depend on scale.
- Motion blur: the Map is read once, at the render time.
- RoD: unchanged, because partial warps lie between each point and its full destination, which the existing RoD already covers.
- isOpIdentity: still true only when the warp is identity. The Map is never inspected to decide identity.

**Assumptions:**
- `MapInput::read()` can run in `renderOp` before the band threads, as it does in IDistort.
- The extra GPU binding fits the wrapAux layout `iwarp.slang` uses.

## Phase 323.1: Map input on the CPU
- [x] M323.P1.T1 — Add the Map input, knobs and RoIs
  - files: SplineWarp.h, SplineWarp.cpp, Tests/Native/SplineWarpKnobs_Test.cpp
  - approach: Append `kMapInputSpec` as `kSplineWarpInputMap 3` and hold a `MapInput _map`. Create the Map knobs on the Warp page with `kMapWarpKnobHints`, then call `declareLayerKnob`, `getInputHint` and `getInputLayersRead`. The Map RoI is the window grown by one pixel. With the Map connected, the Source RoI is its whole RoD clipped to crop format, as in IDistort, because ∇m bounds no footprint. Until P2.T1, `canRenderOpOnGpu` returns false while the Map is connected.
  - verify: the knob test checks the names, labels, defaults and input labels, and that the RoIs with and without a Map are right
  - size: M
- [x] M323.P1.T2 — Scale the field by the Map in renderOp
  - files: SplineWarp.cpp, Tests/Native/NativeSplineWarpMap_Test.cpp (new), Tests/CMakeLists.txt
  - approach: Read a `MapPlane` before any image is locked. In `sampleField`, after `getRow` and before the crop and concatenation steps, apply the In formula to sx, sy and jac. Skip pixels where m == 1 with zero gradient, and skip everything when the Map is disconnected. This covers every sub-frame and the outputMask plane.
  - verify: these cases pass (old gtest, `INSTANTIATE_TEST_CASE_P` only):
    - a black Map gives the Source exactly
    - a white Map, and no Map, are bit-exact with the existing render
    - a constant 0.5 Map with the impulse filter matches `Resampler::interpolate` at c + 0.5·(s − c)
    - Map outside its image under Black and under Stretch, Invert Map, and a channel that does not resolve
  - size: L
- [x] M323.P1.T3 — Test scale, tiling, motion blur, outputMask and mask/mix with a Map
  - files: Tests/Native/NativeSplineWarpMap_Test.cpp
  - approach: test-only. Cases:
    - mip 1 against the downscaled full-resolution render
    - two half windows against the whole window, bit for bit
    - motion blur with a Map
    - the outputMask plane scaled like the image
    - Mask and Mix applied after the Map
  - verify: the new cases pass, and `NativeGolden_Test` SplineWarp is unchanged
  - size: M

## Phase 323.2: GPU and docs
- [x] M323.P2.T1 — Read the Map in splinewarp.slang
  - files: Engine/Gpu/Kernels/splinewarp.slang, SplineWarpGpu.h, SplineWarp.cpp, Tests/Native/NativeSplineWarpGpu_Test.cpp
  - approach: Import `mapremap`, bind the Map as a third view, and add the map words to the params (update the static_assert), as `WarpGpu.h` and `warpMap` do. Use the CPU's lerp in the same order, the same m == 1 skip and the same left-in-place test. Make `readsGpuInput` and `getOpGpuInputRoI` handle the Map, and lift the P1.T1 GPU gate.
  - verify: the GPU matches the CPU within `ParityTolerance::resampling()` on lavapipe in these cases: Map connected, disconnected, outside its image, unresolved channel, invert with smooth response and gamma, motion blur, masked and mixed
  - size: L
- [x] M323.P2.T2 — Document the Map
  - files: Engine/Nodes/Transform/docs/SplineWarp.md, SplineWarp.h (spec description), Engine/Nodes/docs/edge-policy.md (rows at :117/:146)
  - approach: Add a Map section written like IDistort.md's: the formula, output-space sampling, edge mode, Mask and Mix, and motion blur. Add the tolerance rows and a SplineWarp Map edge-policy row. Never name the reference product or Houdini.
  - verify: the docs agree with the tests. grep finds neither name.
  - size: M

## Phase 323.3: GUI check
- [x] M323.P3.T1 — Add the GUI script
  - files: Tests/gui/m323_splinewarp_map.py
  - approach: Pattern it on m274_splinewarp_controls.py. A checker Source, one link, and a Ramp Map. Screenshots of the viewer with no Map, with the ramp Map and with Invert Map on, plus the Warp page at 1920x1080. Assert drawn pixels: the warp fades along the ramp, and the black end is unwarped.
  - verify: passes under Xvfb through a remote `--gui` gate
  - size: M
- [ ] M323.P3.T2 — Map knobs in a group
  - files: the SplineWarp knob setup, its docs and the GUI script
  - approach: put the Map knobs in a collapsible group, closed by default (user, UAT 2026-12-18: "good but put the map knobs in a twirldown").
  - verify: the GUI script passes, with a new screenshot of the group closed and open.
  - size: S

**Verification gate:**
- The remote `fast --tests` gate is green, including `NativeSplineWarpMap*`, `SplineWarpKnobs`, `NativeSplineWarpGpu` on lavapipe and an unchanged SplineWarp golden.
- `--gui Tests/gui/m323_splinewarp_map.py` passes.
- The user has approved the screenshots.
- PR CI is green.

## Decisions

- 2026-12-16 (PM default, reversible): the Map value is clamped to [0,1], the shared `MapInput` convention, so the Map only weakens or limits the warp and never boosts or reverses it. This also keeps the RoD and the Source RoI bounded. Other defaults: the Map scales displacement rather than acting as a second mask (Mask and Mix remain the image blend); it is sampled in output space; and outside its image it follows the Map's own edge mode. If the user wants values below 0 or above 1, the Out item and P1.T1's RoI change.
- 2026-12-16: Phase 323.1 is written (27934a874b) but not yet compiled; this session has no Docker. Test tolerances: the black Map under motion blur is compared at 1e-5 against the Source, because averaging the sub-frames can move the last bit. The half Map under motion blur is compared at 1e-4. The first fast gate checks the new API calls.
- 2026-12-16: Phase 323.1 gate green on 27934a874b (run 49827902844): fast ctest 1413/1413. USDRenderMoonRayDeepTest passed only on retry; filed to the inbox.
- 2026-12-16: Phase 323.2 written (7d627b6fc4), not yet compiled. Known GPU/CPU difference: under Stretch, when the Map window (output plus one pixel) misses the Map image entirely, the GPU reads black while the CPU repeats the nearest edge pixel. IDistort's GPU Map path behaves the same way, and no test covers that case. The GUI script (P3.T1) is being written so one remote gate checks phases 2 and 3 together (--tests --gui).
- 2026-12-16: Phases 323.2 and 323.3 gate green. Fast ctest 1413/1413 (run 49849776230, at 6bfe42f7ce), including NativeSplineWarpGpuTest on lavapipe; USDRenderViewerRefineTest and USDRenderMoonRayDeepTest passed only on retry, both filed. The first GUI run failed on the script's geometry: Boundary BBox was left on, which pins the frame edges. Fixed in 69e0abf05b; the --from-run re-check 49858065851 passed 47/47. Measured moved fractions: no Map about 0.47; ramp white 0.487, middle 0.273, black 0.000; invert swaps them.
- 2026-12-16: PR #686, round 1 review (Claude opus; codex capped): 0 major, 3 minor, 4 nit, all fixed in 698e4cd425. The fixes add RenderScaleKeepsTheMapGradientTerm and OutputMaskWithAMapFrameMatchesTheCpu, and document the Stretch difference. SplineWarp ctest 20/20 (run 49860921107), and replies are posted. Remaining: user OK on the 4 screenshots, then gh pr ready, full PR CI, and merge.
- 2026-12-18 — UAT (user): approved, with one change: put the Map knobs in a twirldown (P3.T2).
- 2026-12-18 — Merged as PR #686 (963373c198) after the user approved the group screenshots; PR CI green on re-run after a GitHub checkout outage.
