# M930 - Viewer Purpose Defaults

Change the scene viewer's purpose defaults to the M229 - 3D Viewer Guides And Display design: proxy on, render off, guide off. Today render and guide default on, against M229's "proxy on, render off, guide off" (`PLAN/MILESTONES/M229-3d-viewer-guides-and-display.md:47`). Motivation: M547's Max Vis Resolution authored a render-purpose full volume plus a proxy-purpose preview; with render on by default the viewer draws both. It changes every scene's default display, so it lands and gets tested on its own.

User decision 2026-12-14, from M547 - Pyro Look And Post-Process (change-request).

Acceptance sketch:
- A fresh scene viewer shows proxy purpose only; render and guide purposes are off until switched on.
- No existing GUI test fails because render-only prims no longer show by default.

## Scope

**In:**
- The defaults `showProxy`, `showRender`, `showGuidePurpose` in `Gui/SceneViewport.cpp` (~1545-1547).
- The purpose menu (~21240-21256) and `Gui/SceneDisplayBar.cpp` (~161) so they show the new defaults.
- Checking the default-plus-proxy bounding-box caches (`Gui/SceneViewport.cpp` ~4860, `Gui/SceneDrawBoxes.cpp` ~1734).
- Updating any GUI test that relies on render-only prims showing by default.

## Decisions

- 2026-12-14 — (user) The scene viewer's purpose defaults become proxy on, render off, guide off, matching M229.

## Scout notes (origin/main; stub line numbers have drifted)

- Defaults live in `SceneViewport::Impl`-side renderer state: `Gui/SceneViewport.cpp:1901-1903` (`showProxy/showRender/showGuidePurpose = true`); header comment "all of them by default" at `Gui/SceneViewport.h:979`.
- The menu and display-bar icon are derived, not hardcoded: `purposeActions` checks sync from the getters at `SceneViewport.cpp:29022-29024`; `SceneDisplayBar.cpp:79-101` (`purposesIcon`) and `:483` read the actions. So the default flip needs no menu edit beyond verifying.
- Not saved per viewer: state is only published as the `natronScenePurposes` property (`SceneViewport.cpp:21596`) and set via `setShowPurposes` (`:21701`, menu at `:28838`); no project/serialization path stores purposes (grep of Gui/Engine finds none). Project load therefore has nothing to preserve; a task confirms this.
- Bounding-box caches already use `{default, proxy}` (`SceneViewport.cpp:5645`, `:9730`; `SceneDrawBoxes.cpp:1734`, `:2083`; `SceneTransformWidget.cpp:162`), so they already match the new defaults.
- Do NOT change `HydraRender::Request::showRender = true` (`Engine/Nodes/Scene/HydraRenderImpl.h:255`): `NatronUtilityPurpose.TheHostDrawsDefaultAndRenderUntilAskedOtherwise` (`Tests/Scene/NatronUtilityPurpose_Test.cpp:~190`) pins it, and it is the engine default, not the viewer's.

## Phase 1.1: Flip the defaults

- [x] M930.P1.T1 — Default the scene viewer to proxy on, render off, guide off
  - files: `Gui/SceneViewport.cpp` (~1901-1903), `Gui/SceneViewport.h` (comment ~979, ~1962), `Tests/SceneViewport_Test.cpp` (~1387)
  - approach: set `showRender = false` and `showGuidePurpose = false`, keep `showProxy = true`; fix the header comments. Do not touch `HydraRender::Request` defaults, `showGuides` (the separate guides overlay toggle, `:1900`) or the `params.showGuides = showGuidePurpose || editor->showsGuidePurpose()` line (~3162). Update the `SceneViewport_Test.cpp:1387` expectation to proxy-only (rename the message "a new view draws the proxy purpose only"); add expectations that `setShowPurposes(true,true,true)` still turns all three on.
  - verify: ctest `SceneViewportStorm.AutoLightsALightlessShadedSceneAndSceneLightsDoesNot` passes with the new expectation; `NatronUtilityPurpose.TheHostDrawsDefaultAndRenderUntilAskedOtherwise` still passes unchanged.
  - size: M

- [x] M930.P1.T2 — Confirm menu, display bar and saved state follow the new defaults
  - files: `Gui/SceneViewport.cpp` (~21596, ~29022, ~28838), `Gui/SceneDisplayBar.cpp` (~79-101, ~483), `Tests/SceneViewport_Test.cpp`
  - approach: read-through plus one gtest. Check that nothing else seeds purposes (project load, Viewer node knobs, settings): `git grep -n 'showRender\|setShowPurposes\|natronScenePurposes' -- Gui Engine`. If any restore path exists, it must apply saved values after construction (a saved all-on view stays all-on). Add a gtest that a new renderer's `getShowProxy/Render/GuidePurpose` are true/false/false and that after `setShowPurposes(true,true,true)` they read true/true/true (the saved-values shape).
  - verify: ctest `SceneViewportStorm.*` (new test name `NewViewDrawsProxyPurposeOnly`); GUI script check in T4.
  - size: M

## Phase 1.2: Bounding boxes

- [x] M930.P1.T3 — Pin that framing and draw boxes ignore render and guide prims at the new defaults
  - files: `Tests/SceneDrawBoxes_Test.cpp` (add case; mirror an existing fixture), `Gui/SceneDrawBoxes.cpp` (~1734, ~2083) and `Gui/SceneViewport.cpp` (~5645, ~9730) only if the test fails
  - approach: the caches already take `{default, proxy}`, so expect no source change. Write a test with a stage holding a default box, a proxy box and a large render-purpose box; assert the world bound equals default plus proxy (render excluded). If a path shows render prims in a bound while render is off, fix it there.
  - verify: ctest `SceneDrawBoxes*` new case `BoundsExcludeRenderPurpose`.
  - size: M

## Phase 1.3: GUI scripts relying on all-on defaults

- [x] M930.P1.T4 — Update scene_viewer_display.py and m602_viewer_toolbars.py
  - files: `Tests/gui/scene_viewer_display.py` (docstring l.13, checks l.275-284), `Tests/gui/m602_viewer_toolbars.py` (docstring l.20, checks l.392-395, `set_purposes(purposes_before)` restore l.~404)
  - approach: scene_viewer_display: purposes start `[True, False, False]`; the blue render-purpose sphere is NOT drawn at start; Display > Purposes > Render now shows it (`[True, True, False]`), and the existing "hides it" step becomes the second toggle. m602: `purposes_before == ["proxy"]`, message "starts with the proxy purpose shown"; the icon loop already sets each state explicitly and restores `purposes_before`, so keep it. Keep screenshot names unchanged.
  - verify: `Tests/gui/scene_viewer_display.py` and `Tests/gui/m602_viewer_toolbars.py` pass under `gui-local.sh` (Xvfb).
  - size: M

- [x] M930.P1.T5 — Update natron_utility_viewer.py
  - files: `Tests/gui/natron_utility_viewer.py` (docstring l.2-5, start check l.727-728, `set_render_purpose` calls ~l.389 and ~l.735)
  - approach: the script's USDRead stage has a render-purpose ball. Start check becomes `natronScenePurposes == [True, False, False]`. Because render now starts off, the "hidden" frame is the initial one: drop the first `set_render_purpose(v, False)` call (~l.735) or keep it as a no-op-safe idempotent call, then turn render on for the purpose frame as before. Update the docstring ("purposes start proxy only").
  - verify: `Tests/gui/natron_utility_viewer.py` passes under `gui-local.sh`.
  - size: M

- [x] M930.P1.T6 — Sweep for any other script or test that needs render or guide purpose on
  - files: `Tests/gui/*.py` (viewer scripts), `Tests/Scene/*_Test.cpp`; edits only where a hit is found
  - approach: `git grep -n -E 'natronScenePurposes|scenePurposes|setShowPurposes|getShowRender|getShowGuidePurpose|token purpose = "(render|guide)"|USDComponentGeometry'` over Tests. Scout found only the three scripts above and `SceneViewport_Test.cpp:1387`; `m586_component_builder.py` and `usd_toolbar_menu.py` mention USDComponentGeometry but make no purpose or pixel assertions; the non-GUI `Tests/Scene/*` tests build `HydraRender::Request` themselves (unaffected). Also grep GUI scripts that pixel-check scenes authored with render/guide purpose (pyro, VDB, SDF: `m1070`..`m1075`, `f22_*`, `m720`, `m1011`) and make any hit turn the purpose on explicitly via `setShowPurposes` or the menu.
  - verify: grep result recorded in the task note; `Tests/gui/f22_vdb_sequence.py` and `Tests/gui/m720_level_set_display.py` pass at the gate as spot checks.
  - size: M

**Verification gate:** ctest -R 'SceneViewport|SceneDrawBoxes|NatronUtilityPurpose' green (plus the full ctest on the remote gate); remote gate `--gui` with `Tests/gui/scene_viewer_display.py`, `Tests/gui/m602_viewer_toolbars.py`, `Tests/gui/natron_utility_viewer.py`, `Tests/gui/f22_vdb_sequence.py`, `Tests/gui/m720_level_set_display.py`; GUI failures fixed locally per the board constraint before a second gate.
- 2026-12-30 — `renderProgressive` (non-Storm renderers) shows guide prims when the editor asks for them, as the Storm path already does, so geometry overlays authored as guide purpose stay visible now that guide purpose defaults to off.
