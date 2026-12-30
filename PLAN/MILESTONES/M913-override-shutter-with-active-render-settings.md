# M913 - Override Shutter With Active Render Settings

M750 - USDRender Settings Without A Camera found a gap it did not own (inbox 2026-12-16T11:30:00Z, natron-executor-6). A USDRenderSettings node with Make Active off and no camera chosen authors its Override Shutter onto the input scene's first camera (`USDRenderSettings::renderScene`, `Engine/Nodes/Scene/USDRenderSettings.cpp` ~795-835, the `readsInputCamera` branch). If something upstream already made another render settings prim active, USDRender renders through that active prim's camera instead, so the override lands on a camera that is not rendered. HEAD before M750 had the same gap. This milestone resolves the active prim's camera first, so the override goes to the camera that is rendered.

## Scope

**In:**
- In the `readsInputCamera` branch (authorsShutter, no chosen camera, Make Active off, non-empty upstream), look for the stage's active render settings prim (`renderSettingsPrimPath` stage metadata, as `SceneNodeAuthoring::appendUpstreamMetadata` already reads it for the facts digest). When one exists and its camera relationship has a target that is a camera in the scene, that camera takes the override. Only when there is no active prim, or it names no camera, does the first camera of the input take it, as today.
- The cache facts digest (`reads.factsDigest`, ~870-878) includes the resolved camera path, as it does the first camera now, so a change of the active prim or its camera re-authors the layer. The remembered-camera cache (`_inputCamera`, keyed on content hash and load set) stays valid for the same inputs.
- The Override Shutter tooltip (~160-164) and `Engine/Nodes/Scene/docs/USDRenderSettings.md` say which camera is overridden: the Camera knob's; else, with Make Active off, the active settings prim's camera, else the input's first camera.

**Out:**
- Make Active on with no camera chosen: unchanged (USDRender fails on the missing camera, M750).
- A render product's own camera override: `RenderSettingsPrim::standardAttributes` resolves it for USDRender; this node's override stays on the prim's camera, not a product's. Mention the limit in the doc.
- Any change to what USDRender renders through.

**Edge cases:**
- The active prim names a camera the input scene lacks: fall back to the first camera, as for no active prim.
- The active prim is the one this node itself authors: that is Make Active on, not this branch.
- The active prim's camera attribute is time-sampled or the rel has several targets: use the first target, as `standardAttributes` does.

**Assumptions:**
- `RenderSettingsPrim::standardAttributes` (`Engine/Nodes/Scene/RenderSettingsPrim.cpp` ~243-290) or the helper `readActiveSettings` in `USDRender.cpp` can be called on the pooled stage the branch already borrows (`SceneQueryPool::instance().borrow`). P1.T1 confirms, and shares that resolver instead of duplicating it.

## Phase 913.1: Override the camera that is rendered

- [x] M913.P1.T1 — Resolve the active prim's camera before the input's first camera
  - files: `Engine/Nodes/Scene/USDRenderSettings.cpp` (`renderScene` ~795-870, `authorLayer`), `Engine/Nodes/Scene/USDRenderSettings.h` (`_inputCamera` memo), `Engine/Nodes/Scene/RenderSettingsPrim.{h,cpp}` if the resolver needs exposing
  - approach:
    - In the stage-borrowing block that finds `cameras.front()`, first read the stage's `renderSettingsPrimPath`. If the prim exists and `UsdRenderSettingsBase::GetCameraRel()` has a first target that is a `UsdGeomCamera` on the stage, use that path.
    - Reuse `RenderSettingsPrim`'s existing camera reading rather than a second implementation.
    - Keep the result in the same `_inputCamera.path` memo, and keep it in `facts` so the layer re-authors when it changes.
    - Name no other application in comments or messages.
  - verify: new tests in `Tests/Scene/USDRenderSettings_Test.cpp` beside `WithMakeActiveOffTheShutterOverrideFollowsTheInputsFirstCamera` (~1603), using `INSTANTIATE_TEST_CASE_P` only if parameterised (the bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`):
    - an upstream USDRenderSettings (Make Active on) names `/World/B` while the input's first camera is `/World/A`; this node (Make Active off, no camera) overrides the shutter on `/World/B` and leaves `/World/A` alone;
    - the active prim names no camera: the override lands on the first camera;
    - re-pointing the active prim's camera moves the override and removes it from the old camera.
  - size: M

- [x] M913.P1.T2 — Tooltip and docs
  - files: `Engine/Nodes/Scene/USDRenderSettings.cpp` (Override Shutter tooltip ~160-164), `Engine/Nodes/Scene/docs/USDRenderSettings.md`
  - approach: describe the three-step camera choice above, and the product-override limit. No mention of other applications.
  - verify: the tooltip text matches the behaviour tested in P1.T1; docs build with the node docs check in the gate.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests` covering `ctest -R 'USDRenderSettings|RenderSettingsShutter|USDRender'`.

## Decisions

- 2026-12-16 — Filed as a follow-up by M750's implementer; the planner default is to resolve the active prim's camera first and fall back to the input's first camera (no user decision recorded).
- 2026-12-29: P1.T1 and P1.T2 committed as 5d7c149213 on milestone/m913-override-shutter-with-active-render-settings; the camera reading is shared through a new `RenderSettingsPrim::primCamera`. Gate pending.
