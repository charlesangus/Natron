# M969 - LensDistortion Scene Mode Overlay And Chain Tests

Pin the overlay point map and warp-chain concatenation of LensDistortion with Model Source = Scene against the same lens given through knobs, and make a scene-lens error inside a concatenated chain behave as the user decides (recommended: fail the render as the same error does when LensDistortion renders unchained).

Raised by natron-executor-4, 2026-12-20 (refs M498 - LensDistortion From Scene). Merging main (with F25 - Overlay Flow) into F34 - Scene Lens Distortion made `prepareOverlayMap` and `getInverseWarpMap` in `LensDistortion.cpp` use the scene lens, and neither path is tested with Model Source = Scene.

Today (F34 tree): `canOfferInverseWarp` (~l.1546) calls `renderModel` but tests only `lens.mapped`, so a lens resolution error still offers a chain step; `getInverseWarpMap` then returns null and the chain renders black, while unchained `renderOp` fails ("Rendering Failed"). Map-only scene lenses already decline chaining (~l.1551). Knob-mode invalid models render black chained or not. The only chain error the framework carries is the infinite-region error (`InverseWarpChain::prepare`, `postWarpChainError`).

## Scope

**In:**
- gtests: `prepareOverlayMap` and `getInverseWarpMap`/chain concatenation with Model Source = Scene (model lens) match Model Source = Knobs with the same values, both directions.
- A scene-lens resolution error in a chain behaves per the user's pick; a test pins it.
- GUI script coverage: the overlay drawn through a scene-mode LensDistortion.

**Out:**
- Concatenating map-only scene lenses (they decline chaining today; unchanged).
- Knob-mode invalid-model behaviour (renders black chained or not; unchanged).
- Per-step chain errors in `InverseWarpChain` unless the user picks option B.

**Edge cases:**
- Pass-through scene lens (None, dangling, no camera): `prepareOverlayMap` gives an identity leg; in a chain it offers a map from an empty model; the chain output equals the Source.
- Map-only scene lens: the overlay goes through `mappedOverlayLeg` (pending, then mapped); the node does not chain.
- Aborted scene evaluation (Error status, empty message): declining is harmless, no message is posted.
- Overlay with an Error status: an unmappable leg (overlay hidden), not a crash.

**Assumptions:**
- `prepareOverlayMap` runs off the GUI thread, or `SceneLensSource::resolveInput` stays cheap there through `_sceneCache`. Not verified; if it runs on the GUI thread and evaluates the scene, that becomes a follow-up row.

## Phase 969.1: Engine tests and chain error

- [x] M969.P1.T1 — Test scene-mode overlay map and chain concatenation against knob mode
  - files: Tests/Native/NativeLensDistortionScene_Test.cpp (new cases; reuse the WarpChainSampling helpers from Tests/Native/NativeLensDistortion_Test.cpp and the OverlayPointMap usage in Tests/OverlayPointMap_Test.cpp ~l.910)
  - approach: one LensDistortion with Model Source = Scene from a camera whose lens is a known model, and a Knobs-mode twin with the same values. (a) Overlay: map a grid of points forward and back through `prepareOverlayMap` on each and compare (1e-6), Distort and Undistort. (b) Chain: Transform → scene LensDistortion → consumer; assert `tryConcatenateTransforms` gives a warpChain, compare `WarpChainSampling::offeredMap` sampling with the knob twin (1e-4), as in `TransformsAroundItResampleTheSourceOnce`. (c) Pass-through lens: identity leg, chained output equals the Source. (d) Map-only lens: `canOfferInverseWarp` false, overlay leg pending then mapped after `OverlayMapFetch::waitForFetches`. Old bundled gtest: no GTEST_SKIP, ASSERT_TRUE(bool(ptr)).
  - verify: the new cases pass in ctest on the F34 tree without engine changes
  - size: M
- [x] M969.P1.T2 — Scene-lens error inside a chain behaves per the user's pick, pinned by a test
  - files: Engine/Nodes/Transform/LensDistortion.cpp (`canOfferInverseWarp`, the `getInverseWarpMap` comment), Tests/Native/NativeLensDistortionScene_Test.cpp
  - approach: option A (user, 2026-12-21): in `canOfferInverseWarp`, return false when `renderModel` returns false as well as when `lens.mapped`; reword the `getInverseWarpMap` comment. Test: a scene-mode LensDistortion whose scene lens fails to resolve, under a Transform consumer: no warpChain through it, the consumer render fails, the error is LensDistortion's persistent message, same result as an unchained render. (B: extend InverseWarpChain with a step error posted on the consumer. C: no engine change; assert black plus the message on LensDistortion only.) The existing tests may lack an Error-status fixture; build one if so.
  - verify: the new test passes; existing NativeLensDistortionChainTest cases still pass
  - size: M

## Phase 969.2: GUI check

- [x] M969.P2.T1 — Overlay through a scene-mode LensDistortion in the GUI script
  - files: Tests/gui/m498_lens_from_scene.py (new section `overlay`)
  - approach: add a Roto (or CornerPin handle) above LensDistortion1 with Model Source = Scene, following m435_overlays_through_warps.py's `roto-lens` section. Check that the drawn point moves as the knob-mode overlay does for the same K1, then change the camera's K1 and check the overlay follows without a manual refresh. Section only, no screenshot.
  - verify: the script passes in the remote gate
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/m132_lens_distortion.py Tests/gui/m435_overlays_through_warps.py Tests/gui/m498_lens_from_scene.py"` green, and the user's pick of the chain-error option recorded in `## Decisions`.
- 2026-12-22 — **Review (Claude; Codex out of quota for round 2):** round 1 had 1 major, 2 minor and 1 nit, all fixed (2381453331). The major one: a chained scene lens now builds its map from the model it was offered on, through the new `EffectInstance::getInverseWarpMapFactory`. `setPersistentMessage` now returns false when it drops a message. Gate 4 found that Scene-mode `getInverseWarpMap` built a map on an invalid model for a pass-through lens; it now returns null unless the lens resolves (5e5e64a98d). Round 2 had 1 minor and 2 nits, all fixed (e96420c3a5): the factory now captures the crop together with the model.
- 2026-12-22 — **Done:** gate 6 (run 51004522280) green: ctest 1521/1521 (EdgePolicyMatrix passed only on retry), m132 127/0, m435 198/0, m498 72/0. PR #758 squash-merged into feature/f34-scene-lens-distortion (a625c36224).

## Decisions
- 2026-12-21 — **Chain error (user):** option A. A Model Source = Scene LensDistortion whose scene lens fails to resolve leaves the warp chain, so the render fails exactly as it does unchained; the error stays on LensDistortion. Rejected: carrying the error down the chain (B) and keeping black (C).
- 2026-12-21 — **P1.T1 done** (b19a1d6886, milestone/m969-lensdistortion-scene-chain-tests): six cases. `PassThroughSceneLensChainsAsTheSource` is expected to fail until P1.T2: a pass-through scene lens offers an inverse warp built on an invalid model, which writes NaN; P1.T2 also makes a pass-through lens leave the chain or offer an identity map.
- 2026-12-21 — **P1.T2 done** (873c591d30): in scene mode `canOfferInverseWarp` offers a step only for a resolved model; errors, pass-through and map-only lenses decline. A pass-through lens declines rather than offering an identity step (unchained it already passes its Source through), so Transforms around it no longer fold into one chain. Knob mode is unchanged.
- 2026-12-21 — **P2.T1 done** (e777996281): `overlay` section in `m498_lens_from_scene.py` compares the CornerPin handle drawn through the scene-mode lens with a Knobs-mode twin, then follows a camera K1 edit without a refresh.
