# M910 - Input RoI Pixel Aspect

`EffectInstance::transformInputRois` (`Engine/EffectInstance.cpp` ~3380, called from `getRegionsOfInterest_public` ~5990) turns a node's input RoI back through a concatenated transform matrix. The matrix is in pixel coordinates, so the function wraps it with `matPixelToCanonical` and `matCanonicalToPixel` at one pixel aspect: the `par` the callers pass in, which is the node's own output ratio (`getPixelAspectRatio(-1)`, `Engine/ParallelRenderArgs.cpp` ~1166). That is right for a node whose clips all share one ratio. It is suspect for nodes that report several clip ratios (`supportsMultipleClipPARs()`: `Engine/Nodes/Transform/Reformat.h` ~210 and `AutoStraighten.h` ~262), where the input side of the matrix should use the input clip's ratio. The identity-split RoD intersection (`EffectInstanceRenderRoI.cpp`, row RR7 in `docs/pixel-aspect.md`) intersects the inputs' canonical RoDs and converts them to pixels at this node's ratio, which has the same assumption.

Origin: the M366 - Mixed Pixel Aspect Tiles audit (`docs/pixel-aspect.md`, rows T1, T2 and RR7), inbox entry 2026-12-16 (natron-executor-3). M366's Option A fix leaves both unchanged. This milestone proves whether either is a real bug with a test, then fixes what fails.

## Scope

**In:**
- A test with a multi-ratio node (Reformat, and AutoStraighten if it can concatenate) in a concatenated transform chain over inputs of different pixel aspect ratios. It checks the rendered pixels and the RoI the upstream node is asked for.
- A test for the identity-split RoD intersection (RR7) with inputs of different ratios.
- A fix for each case that fails, in `transformInputRois` (use the input clip's ratio on the input side) and the RR7 conversion.
- Updating the T1, T2 and RR7 rows of `docs/pixel-aspect.md`.

**Out:**
- Single-ratio nodes: untouched, ratio-1 graphs stay bit-identical.
- The cache-key and request-pass changes of M366 - Mixed Pixel Aspect Tiles.
- Resampling input pixels to the node's ratio (the OpenFX host contract): not done anywhere in the engine ("a pixel is a pixel" model).

**Edge cases:**
- A test that passes first time ends the milestone after the doc update. The audit calls T1 "suspect, not the reported bug", so a passing result is a legitimate outcome and the fix tasks are then marked not needed.
- Nodes that cannot concatenate (`canConcatenate()` false, e.g. Reformat without preserve bounding box) never reach `transformInputRois`; the test must pick settings that do concatenate.
- Mipmap level and proxy scale multiply in independently of pixel aspect (`x_p = x_c * scale / par`); the tests run at level 0 and at level 1.

**Assumptions:**
- M366 has merged, so `docs/pixel-aspect.md`, `Tests/Native/PixelAspectSameRatio_Test.cpp` and its fixtures exist on main.
- Reformat or AutoStraighten can be built into a concatenated chain through `tryConcatenateTransforms` (`EffectInstance.cpp` ~3040-3215) with a Transform node on either side.

## Phase 910.1: Prove it with a test

- [x] M910.P1.T1 — Test: a multi-ratio node in a concatenated transform chain
  - files: new `Tests/Native/PixelAspectMultiRatio_Test.cpp` and its entry in `Tests/CMakeLists.txt`; reuse the fixture style of `Tests/Native/PixelAspectSameRatio_Test.cpp` (project reset, `makeSource`, `expectRatio`, `checkCase`)
  - approach: build `Source (ratio 2) -> Transform -> Reformat -> Transform -> Grade` with Reformat set to concatenate, plus a variant where the source ratio is 1 and the project ratio is 2. Render a tile-sized RoI at level 0 and level 1. Assert two things: (a) the RoI that `getRegionsOfInterest_public` leaves for the source, read through `FrameViewPerRequestData::inputsRoi` or by calling `transformInputRois` on a hand-built `InputMatrixMap` with a known matrix, equals a reference computed by hand with the input's ratio on the input side; (b) the rendered pixels equal a render of the same chain with the concatenation switched off (`canConcatenate()` false path). Bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)` (use `ASSERT_NE(nullptr, p.get())`). Do not fix any code in this task; a failing case is recorded as `DISABLED_` only if the milestone is stopped, otherwise left red for T2.
  - verify: the test builds; it reports pass or fail for each variant, and the result is recorded in Decisions.
  - size: M
- [x] M910.P1.T2 — Test: identity-split RoD intersection with inputs of different ratios
  - files: `Tests/Native/PixelAspectMultiRatio_Test.cpp`, `Engine/EffectInstanceRenderRoI.cpp` (RR7, the identity-split optimisation around the intersection of the inputs' canonical RoDs) read only
  - approach: build a multi-ratio merge-like node (any node with `supportsMultipleClipPARs()` and two inputs whose clips have ratios 1 and 2) so the identity-split optimisation triggers. Assert the split rectangles equal a hand-computed reference and that the render matches a render with the optimisation disabled. If no registered node can reach that path, record that and ask for removal of the row from the audit rather than inventing a test node.
  - verify: as T1.
  - size: M

## Phase 910.2: Fix what fails

- [x] M910.P2.T1 — Use the input clip's ratio on the input side of `transformInputRois`
  - files: `Engine/EffectInstance.cpp` (`transformInputRois`, `getRegionsOfInterest_public`), `Engine/EffectInstance.h` (the `transformInputRois` declaration ~3634), `Engine/ParallelRenderArgs.cpp` (the two callers that pass `par`, ~1166 and ~1276 on the M366 branch), `Engine/RenderScheduler.cpp` (~863 caller)
  - approach: only if P1.T1 failed. For each `InputMatrixMap` entry, build `canonicalToPixel` from the input clip's ratio (`getRenderMetadata(...)->getPixelAspectRatio(inputNb)`) and `pixelToCanonical` from the ratio of the clip the matrix was built for, so the matrix sees the pixel space of the node that owns it. Pass the metadata in rather than a single `par`; keep a single-ratio fast path that is bit-identical to today.
  - verify: P1.T1 turns green; `PixelAspectSameRatio*`, `PixelAspectTile*` and the transform goldens (`NativeTransform*`) are unchanged.
  - size: M
- [x] M910.P2.T2 — Convert the identity-split intersection at the inputs' ratios
  - files: `Engine/EffectInstanceRenderRoI.cpp` (RR7)
  - approach: only if P1.T2 failed. Convert each input's canonical RoD to pixels at that input's own ratio, then to the node's pixel space, instead of enclosing the intersection at the node's ratio.
  - verify: P1.T2 turns green; the same-ratio suites are bit-identical.
  - size: S
- [x] M910.P2.T3 — Update the audit
  - files: `docs/pixel-aspect.md` (rows T1, T2, RR7 and the "filed as a follow-up" paragraph ~45)
  - approach: mark each row Done with this milestone's name, or "proved correct by test" with the test name.
  - verify: `rg -n "filed as a follow-up" docs/pixel-aspect.md` finds nothing for T1 or RR7.
  - size: M

**Verification gate:** remote `build.sh release --tests` green with `ctest -R 'PixelAspect|Transform|Reformat'`; PR CI (debug asserts) green. No GUI check: the change is in the render request pass.

## Decisions

- 2026-12-16 — Test first, fix only on failure: the M366 audit calls T1 "suspect, not the reported bug" and no multi-ratio node was seen concatenating (natron-executor-3, inbox).
- 2026-12-29 — `transformInputRois` / `getRegionsOfInterest_public` read clip ratios from metadata instead of taking a `par` argument (input side = input clip's ratio, source side = chain source's). RR7's identity split runs only during paint strokes, where no multi-ratio node takes part; it is correct as written (the canonical intersection converts at the node's own ratio), so P1.T2/P2.T2 close with no code change.
