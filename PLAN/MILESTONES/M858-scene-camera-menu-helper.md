# M858 - Scene Camera Menu Helper

Cleanup deferred from M470 - LensFlare From USD Lights' review (PR #626, finding 9, inbox 2026-12-09): the code that refreshes a node's scene camera menu is copied in LensFlare (`Engine/Nodes/Generator/LensFlareUsdLights.cpp`, `Implementation::refreshMenu`), `USDProjectUV` and `USDProject3D`. `SceneCameraPathKnobs` (the knobs and `refreshMenu(cameras, ...)`) and `SceneMenuRefresh` (the worker, `start`/`take`) already exist in `Engine/Nodes/Scene/SceneNodeKnobs.h`; what is copied is the glue around them: choose the input, build the evaluation context from the camera path, run the search for `HydraRender::cameraPaths`, and apply the result. Factor it into one shared helper beside them and switch all three, with no behaviour change.

The code to change is on F31 - Lens Flares' branch (`origin/feature/f31-lens-flares`, which holds M470); `origin/main` has the two USD nodes but not LensFlare yet. Epic: E24 - Lens Optics. Deps: M470 - LensFlare From USD Lights.

## Scope

**In:**
- One helper on `SceneCameraPathKnobs` (`Engine/Nodes/Scene/SceneNodeKnobs.h`, `SceneNodeAuthoring.cpp` ~195-300) that starts a camera-menu refresh for a node and applies the result to the menu, replacing the body of `USDProject3D::refreshCameraMenu` (~867) and `USDProjectUV::refreshCameraMenu` (~718) and of `LensFlareUsdLights::Implementation::refreshMenu`.
- The queued, coalesced scheduling each copy also repeats (`_cameraMenuRefreshPending.exchange(true)` then `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`, USDProject3D ~857, USDProjectUV ~708, LensFlare `scheduleMenuRefresh`), as a second helper in the same place.
- Switching the three callers; the nodes keep `refreshCameraMenu()` (the tests call it) as a thin wrapper.

**Out:**
- `USDRenderSettings::refreshCameraMenu` and `applyCameraMenu` (`Engine/Nodes/Scene/USDRenderSettings.cpp` ~372-440): its camera menu is a plain `KnobChoice` with no path knob and walks `Traverse()`, so it is a different shape; it stays as it is.
- `USDRender`'s and `USDVariant`'s prim menus (`SceneMenuRefresh::WorkFunc` users with other searches).
- Any change to what a menu lists, to `SceneMenuRefresh`'s worker or to the viewer load-set following.

**Edge cases:**
- The three differ in two inputs only: which input is searched (USDProject3D `kUSDProject3DInputCamera`; USDProjectUV input 1, else input 0; LensFlare `sceneInput`) and `readDownstream` passed to `refreshMenu` (true for USDProject3D, false for the other two). The helper takes both as arguments so each node's behaviour stays as it was.
- With no input connected the context stays the viewer's own and the search lists nothing, as today.

**Assumptions:**
- The helper can live in the Engine library next to `SceneNodeAuthoring`, which all three already include; LensFlare's file already uses `SceneNodeAuthoring::borrowMenuScene`, so no new dependency is added.

## Phase 858.1: Shared helper and callers

- [ ] M858.P1.T1 — Add the shared camera-menu refresh helper
  - files: `Engine/Nodes/Scene/SceneNodeKnobs.h` (`SceneCameraPathKnobs` ~123), `Engine/Nodes/Scene/SceneNodeAuthoring.cpp` (`SceneCameraPathKnobs::refreshMenu` ~230; `SceneMenuRefresh` ~893-1120)
  - approach: add `std::shared_ptr<SceneMenuJob> SceneCameraPathKnobs::startMenuRefresh(SceneMenuRefresh& refresh, EffectInstance* effect, const EffectInstancePtr& input, bool readDownstream) const`, holding the code now copied in the three: `refresh.getContext(effect, &noViewer)`, the `getCameraMenuContext(viewerContext, getPath())` and `getMappedContextId()` context when an input exists, a fresh `SceneLoadReach`, the work lambda (reach add of "/", `borrowMenuScene`, `HydraRender::cameraPaths`, `countMenuUnsearched`) and an apply that calls `refresh.take(job)` then `refreshMenu(...)` with `job->hasNoViewer()`. The lambda captures `input` weakly and `time` as the copies do. Add `static void scheduleQueued(EffectInstance* effect, std::atomic<bool>* pending, const std::function<void()>& refresh)` for the coalesced queued call (a free function or a `SceneMenuRefresh` member, whichever keeps the include list shorter). Doc comments follow the header's style; no behaviour differs from the copies.
  - verify: the Engine library compiles (`tools/ci/local/syntax-check.py --root <worktree> Engine/Nodes/Scene/SceneNodeAuthoring.cpp`); the three callers still build as before since nothing is switched yet.
  - size: M

- [ ] M858.P1.T2 — Switch USDProject3D and USDProjectUV to the helper
  - files: `Engine/Nodes/Scene/USDProject3D.cpp` (ctor ~629, `scheduleCameraMenuRefresh` ~855, `refreshCameraMenu` ~867, `applyCameraMenu` ~904), `Engine/Nodes/Scene/USDProject3D.h` (~155, ~219), `Engine/Nodes/Scene/USDProjectUV.cpp` (~424, ~708, ~718, ~759), `Engine/Nodes/Scene/USDProjectUV.h` (~141, ~207)
  - approach: replace each `refreshCameraMenu()` body by one call to `_camera.startMenuRefresh(_cameraMenuRefresh, this, input, readDownstream)` (USDProject3D: camera input, `true`; USDProjectUV: input 1 else input 0, `false`), and the pending-flag block by the scheduling helper. Remove `applyCameraMenu` and `_cameraMenuRefreshPending` when nothing else uses them (grep first; `Tests/Scene` calls only `refreshCameraMenu()`). Keep `_cameraMenuRefresh.setRerun` pointing at `refreshCameraMenu`.
  - verify: `USDProject3D_Test`, `USDProjectUV_Test` and `SceneLoadSetCoverage_Test` (the `refreshCameraMenu()` cases at `Tests/Scene/USDProject3D_Test.cpp` ~889-912, `USDProjectUV_Test.cpp` ~329-343, `SceneLoadSetCoverage_Test.cpp` ~1622-1711) pass unchanged in a remote `--tests` gate.
  - size: M

- [ ] M858.P1.T3 — Switch LensFlare to the helper, with a menu test
  - files: `Engine/Nodes/Generator/LensFlareUsdLights.cpp` (`Implementation` ~497-575, ctor ~577), `Engine/Nodes/Generator/LensFlareUsdLights.h`, `Tests/Scene/LensFlareUsdLights_Test.cpp` (new case; the file has no menu case today)
  - approach: in `Implementation`, make `refreshMenu()` one call to `camera.startMenuRefresh(menuRefresh, effect, effect->getInput(sceneInput), false)` and `scheduleMenuRefresh()` the scheduling helper. LensFlare has no automated check of its camera menu, so add a case before the swap that proves the behaviour is kept: expose the refresh the way the USD nodes do (a public `refreshCameraMenu()` on `LensFlareUsdLights`, or a test-only friend) and, with a Scene input holding two cameras, assert the camera menu lists both paths and that picking one sets Camera Path; run it on the pre-change code first (record that in the commit message), then switch. Follow the pattern of the `USDProjectUV_Test.cpp` ~329-343 cases. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`.
  - verify: the new case and the existing `LensFlareUsdLights.*` cases pass in a remote `--tests` gate; `Tests/gui/m470_lensflare_usd_lights.py` passes via `build.sh --gui Tests/gui/m470_lensflare_usd_lights.py`.
  - size: M

**Phase 858.1 gate:** one remote gate `build.sh release --tests --gui Tests/gui/m470_lensflare_usd_lights.py` with zero `FAILED`/`FAIL` lines counted; a grep of `Engine/Nodes` for `getCameraMenuContext(` shows it called only from the helper (and `USDRender` if it already uses it for other reasons).

**Verification gate:** the phase gate is green, the three nodes' `refreshCameraMenu` bodies are one call each (diff shows more lines removed than added), and PR CI (debug, release) is green.
