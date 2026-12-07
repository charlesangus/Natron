# M837 - 3D View Live Texture Alpha

`LiveTextureStore` un-premultiplies and colour-fills every live texture unless the consumer sets `LiveTextureSource::premultiplied`, because Storm re-multiplies the colour by the opacity a material authors. `SceneDisplayBinding` (the 3D viewer showing a node's image directly, `Engine/Nodes/Scene/SceneDisplayBinding.cpp` ~448) authors no opacity, so nothing multiplies the colour by its alpha again and any premultiplied source with partial alpha other than Paint Only shows straight colour there: Over Base paint, Reads of premultiplied EXRs, Roto and Merge outputs. M819 - Texture Painting UAT Round 1 fixed only Paint Only sources (`isPremultipliedPaintSource`, `Engine/Nodes/Scene/SceneNodeAuthoring.cpp` ~2959). This milestone decides premultiplication per consumer from what the consumer authors, and adds a check that reads the viewer back. Origin: inbox entry 2026-12-06T16:30:00-05:00. A follow-up to F11 - Texture Painting, branching from its ship branch (`ship/f11-texture-painting`).

## Scope

**In:**
- A single helper in `SceneNodeAuthoring` that says whether a live texture source is delivered as rendered (premultiplied) for a consumer, replacing `isPremultipliedPaintSource`'s Paint-Only-only rule.
- `SceneDisplayBinding`, and each other live-texture consumer that sets `premultiplied` (`USDPreviewSurface`, `USDEmissiveMaterial`, the live-texture paths of `USDLayerTexturePaint` and the layer material nodes), moved to the helper, each with its own decision recorded.
- A gtest that reads stored texels for a partial-alpha source, and a GUI check that reads the 3D viewer back.

**Out:**
- Tracking premultiplication in the host: the host does not track it (`OfxClipInstance::getPremult` answers unpremultiplied for every clip), and Natron's convention is that RGBA images are premultiplied. This milestone does not add a state flag to images.
- The 2D viewer, MaterialBake and the EXR persistence path of paint: they do not go through the store's unpremultiply.
- Changing how Storm blends translucent surfaces.

**Edge cases:**
- A consumer that authors an opacity from the same image's alpha (the opacity input of `USDPreviewSurface`, an Emissive material with Use Alpha on) must keep getting the colour divided by alpha, because Storm multiplies it back; delivering it as rendered would square the alpha.
- A source with no alpha plane (RGB, alpha-only, two channels) is unaffected: `copyRow` already covers it fully or by its one channel.
- Alpha of 0 with non-zero colour (additive, emissive-style premultiplied) stays as rendered when delivered premultiplied; the divide path guards subnormal alpha already.
- A premultiplied delivery loses the store's edge colour fill (it keeps the colour as rendered, which filters without it); the check must include a texture edge that bilinear filtering reaches.
- A disabled source node resolves to its preferred input, as `getOwnLiveTextureSource` does; the decision reads the resolved node.

**Assumptions:**
- The base is the F11 ship branch (`ship/f11-texture-painting`), since M819 - Texture Painting UAT Round 1 (done there) is not on main, and `SceneDisplayBinding`'s premultiplied handling exists only there. Verify at claim that `isPremultipliedPaintSource` is still the helper's name.
- Unverified: a Natron-rendered RGBA image is premultiplied in every node the user can wire, which is the project's convention; a source that outputs straight alpha (after an Unpremult node, say) is then shown wrong in the viewer, as it is in the 2D viewer's own premultiplied handling.

## Phase 837.1: Decide per consumer

- [ ] M837.P1.T1 — Audit the consumers and record the rule
  - files: `Engine/Nodes/Scene/SceneDisplayBinding.cpp` (~448), `Engine/Nodes/Scene/USDPreviewSurface.cpp` (~599), `Engine/Nodes/Scene/USDEmissiveMaterial.cpp` (~212), `Engine/Nodes/Scene/USDLayerTexturePaint.cpp` (~703), `Engine/Nodes/Scene/SceneNodeAuthoring.cpp`, `Engine/Nodes/Scene/LiveTextureStore.cpp` (`copyRow` ~70-120, `fill` ~1797); this file's `## Decisions`
  - approach: grep every assignment to `LiveTextureSource::premultiplied` and every caller of `getLiveTextureSource`/`getOwnLiveTextureSource` (`git grep -n "premultiplied" -- Engine/Nodes/Scene`). For each consumer write one Decisions line: does it author an opacity from this image's alpha (then straight, store divides) or not (then as rendered). The expected rule: a consumer delivers as rendered unless it authors an opacity read from that image's alpha. Note any consumer the rule leaves wrong (for example a material whose colour input and opacity input read the same image).
  - verify: the Decisions entry lists every consumer found by the grep with its choice; no consumer is missing from `git grep -n "getOwnLiveTextureSource\|getLiveTextureSource"`.
  - size: M

- [ ] M837.P1.T2 — One helper for the decision, used by every consumer
  - files: `Engine/Nodes/Scene/SceneNodeAuthoring.h` (~216) and `.cpp` (~2959), `Engine/Nodes/Scene/SceneDisplayBinding.cpp`, `Engine/Nodes/Scene/USDPreviewSurface.cpp`, `Engine/Nodes/Scene/USDEmissiveMaterial.cpp`, `Engine/Nodes/Scene/USDLayerTexturePaint.cpp`, `Tests/Scene/USDTexturePaint_Test.cpp` (~7182, the test that calls `isPremultipliedPaintSource`)
  - approach: replace `isPremultipliedPaintSource(source)` with `isDeliveredPremultiplied(source, authorsOpacityFromAlpha)`, true when the consumer authors no opacity from the source's alpha, as T1 recorded. `SceneDisplayBinding` passes false for the flag (it authors no opacity), so every source with partial alpha shows as rendered; `USDPreviewSurface` passes true for the texture named by `opacityFrom`, false otherwise; `USDEmissiveMaterial` passes its Use Alpha value. Keep the helper in one place; no consumer decides on its own. Update the existing test's calls to the new signature, keeping its Paint Only expectation.
  - verify: syntax-check the touched TUs; `git grep -n isPremultipliedPaintSource` is empty; the existing paint test case still holds (Paint Only delivered as rendered) in the phase's batch build.
  - size: M

## Phase 837.2: Check

- [ ] M837.P2.T1 — Store-level test for a partial-alpha premultiplied source
  - files: `Tests/Scene/USDTexturePaint_Test.cpp` or `Tests/Scene/SceneDisplayBinding_Test.cpp` (the fixture already in `SceneDisplayBindingTest`, ~200)
  - approach: bind a partial-alpha RGBA source that is not Paint Only (a texture paint in Over Base, and a Constant-style node with colour 0.4 at alpha 0.5) through `SceneDisplayBinding::apply`, then read the stored texels as `countStoredTexels` does. Expect the stored colour to equal the rendered colour (not divided by alpha) for the display binding, and divided for a consumer that authors opacity from alpha, using the same source. Use INSTANTIATE_TEST_CASE_P if parameterised over the two consumers; no GTEST_SKIP.
  - verify: both cases pass in the phase's batch build, and the display-binding case fails when the helper is forced to false (a temporary local edit, not committed).
  - size: M

- [ ] M837.P2.T2 — GUI readback of the 3D viewer
  - files: `Tests/gui/m837_live_texture_alpha.py` (new), helpers as in `Tests/gui/scene_viewer_display.py`
  - approach: under Xvfb, build a quad scene (a small synthetic USD stage written by the script, as `scene_viewer_display.py` does) and view in 3D: (a) a texture paint in Over Base with a soft stroke, (b) a Constant with partial alpha merged over a solid base, as the viewer's source. Read the viewer's pixels (`SceneViewport` grab, as the other scripts do) at a point where the image alpha is 0.5 and compare with colour times alpha over the viewer background; fail if the shown colour is the straight colour. Print the measured values. The view is not lit (unlit draw mode) so the colour is the texture's.
  - verify: the script passes on the branch build under Xvfb (`build.sh --gui "Tests/gui/m837_live_texture_alpha.py"`), and fails on a build with the helper forced to false for the display binding (temporary local edit).
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --appimage --gui "Tests/gui/m837_live_texture_alpha.py"` is green; the Paint Only and Over Base cases both read back premultiplied in the viewer; PR CI green.

## Decisions

- 2026-12-07 — Premultiplication is decided per consumer from whether the consumer authors an opacity from the image's alpha, not from a source flag: the host does not track premultiplication (`OfxClipInstance::getPremult`), so the only real state is Natron's convention that RGBA images are premultiplied (inbox, /cat-plan drain).
