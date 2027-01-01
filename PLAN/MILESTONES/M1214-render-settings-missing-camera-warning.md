# M1214 - Render Settings Missing Camera Warning

**Status:** stub
**Blocked on:** F38 - Scene Authoring And Lighting landing on main (the render product authoring is on its branch).

## Goal

USDRenderSettings warns on the node while its render product's camera does not resolve. This is split out of M975 - Render Settings Camera Re-Render (its Phase 975.3), which shipped the re-render and automatic camera pick into F56 - Delegate Render Fixes.

## Context

Found in M781 - Light Group Authoring. With no camera chosen, or with one the stage doesn't hold, the settings node authors a render product that USD's `UsdRenderComputeSpec` drops ("Could not find camera <>", on stderr only). Every AOV ticked on the node then vanishes from the render, and nothing on the node says so.

Carried task from M975 (re-check against the code once F38 lands):

- [ ] M1214.P1.T1 — USDRenderSettings warns while its product's camera does not resolve
  - files: `Engine/Nodes/Scene/USDRenderSettings.cpp` (product authoring and the menu apply path, including `SceneNodeAuthoring::applyMenuChoices` from M975), `Tests/Scene/USDRenderSettings_Test.cpp`
  - approach: After each menu apply and each authoring pass, check whether the chosen camera is in the latest camera list. If it isn't, or none is chosen, post a quiet warning on the node naming the problem and the path, for example "The render product names no camera, so its AOVs will not render." or "Camera /Cam is not on the input scene; the product and its AOVs will be dropped." Clear only the text this node posted, as `ImageWrangle::takeBackMessage` does. Because the warning comes from the menu apply, it updates on topology changes with no cook. Tests: no camera, warning shown; camera chosen, warning cleared and AOVs render; camera deleted after a user pick (`cameraAutoPicked` false), warning shown again. Wait for the camera menu refresh (`refreshCameraMenu` → `wait` → `applyCameraMenu`) before asserting, never a fixed sleep.
  - verify: The new tests pass, and so does the `USDRenderSettings_Test` suite.
  - size: M → sonnet

**Verification gate:** `tools/ci/remote/build.sh release --tests` with `USDRenderSettings_Test` green.
