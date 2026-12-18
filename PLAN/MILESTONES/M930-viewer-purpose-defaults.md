# M930 - Viewer Purpose Defaults

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

User decision 2026-12-14, from M547 - Pyro Look And Post-Process (change-request).

Change the scene viewer's purpose defaults to the M229 - 3D Viewer Guides And Display design: proxy on, render off, guide off. Today render and guide default on, against M229's "proxy on, render off, guide off" (`PLAN/MILESTONES/M229-3d-viewer-guides-and-display.md:47`). Motivation: M547's Max Vis Resolution authored a render-purpose full volume plus a proxy-purpose preview; with render on by default the viewer draws both. It changes every scene's default display, so it lands and gets tested on its own.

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
