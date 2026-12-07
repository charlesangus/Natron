# M661 - Forced Geometry Draw States

The user wants to exempt chosen scene graph items from the viewer's polygon budget
(M481 - Viewer Polygon Budgets) (user, 2026-11-29). This milestone adds two draw states. **Geometry
(Forced)** draws like Geometry but is never demoted or culled by the budget. **Geometry (Load, Forced)**
also loads payloads, like today's Load + Draw. Load + Draw is renamed **Geometry (Load Payloads)**. The
four geometry states sit behind one Geometry split button in the Scene Graph. A click applies the
variant last picked (plain Geometry at launch), and the arrow or a right-click opens a menu with all four. Qt supports this with
`QToolButton::MenuButtonPopup` plus a context-menu handler.

Code:
- `SceneDrawStateEnum` (`Engine/ScenePayload.h` ~40-45) has `BBox`, `PassThrough`, `Full` ("geometry"),
  `LoadAll` ("loadAndDraw") and `Hidden`.
- The script names are in `sceneDrawStateName` (`Engine/Nodes/Scene/SceneDrawStates.cpp` ~218), and the
  labels in `SceneGraphModel::drawStateLabel` (`Gui/SceneGraphModel.cpp` ~2430).
- The Display buttons are made in `addBulkButtons` (`Gui/SceneGraphPanel.cpp` ~2358-2364).
- The budget, from M481, is on `milestone/m481-viewer-polygon-budgets` until it merges.
  `SceneViewBudget::solve` (`Engine/Nodes/Scene/SceneViewBudget.cpp` ~495) only demotes units with
  `state == eStateDrawn` (~538). Units are built in `Gui/SceneDrawBoxes.cpp` (~563, ~1137).

## Scope

**In:**
- New enum values `eSceneDrawStateFullForced` ("geometryForced", "Geometry (Forced)") and
  `eSceneDrawStateLoadAllForced` ("geometryLoadForced", "Geometry (Load, Forced)").
- `eSceneDrawStateLoadAll` is renamed to script name "geometryLoad", label "Geometry (Load Payloads)".
- Forced rows inherit down the hierarchy exactly as Geometry and Load + Draw do today. A descendant's
  own rule still wins.
- The budget skips forced units. They are never demoted, culled or fractioned.
- The Scene Graph Display buttons: one Geometry split button replaces the separate Geometry and Load + Draw
  buttons. The arrow and a right-click open a menu of the four geometry states. A plain click applies the
  variant last picked from that menu, and the button's icon and tooltip show which. It is remembered for the
  session only and starts as plain Geometry at each launch (user).
- The Scene Graph's draw-state column, context menu, Python (`SceneDrawRule` script names) and the HUD
  ("forced" count) all show the new states.

**Out:**
- Interaction-time stand-ins (M336 - Heavy Scene Acceptance) and the GPU texture budget: forced items
  still follow both. Forcing exempts an item from the polygon budget only (user).
- Viewer renders (Cycles, MoonRay, Nucleon Utility): forced states render as their unforced twins, since
  those renderers ignore the budget (M335 - Viewer Render Draw States).
- Old projects using "loadAndDraw": no migration (no backward compat).

**Edge cases:**
- A forced PointInstancer exempts all of its instances, fractioning included.
- A forced row under a Hidden or BBox ancestor rule: the nearest rule wins, as for every draw state.

**Assumptions:**
- Unconfirmed: the remembered variant is shared by every Scene Graph panel in the session, not kept per
  panel.

## Phase 661.1: States

- [x] M661.P1.T1 — Forced draw states in the engine
  - files: `Engine/ScenePayload.h`, `Engine/Nodes/Scene/SceneDrawStates.cpp`,
    `Engine/Nodes/Scene/SceneDrawStates.h`, `Engine/Nodes/Scene/SceneDrawFilter.cpp`,
    `Tests/Scene/SceneDrawStates_Test.cpp` (or the existing draw-state test; grep `sceneDrawStateName`
    under `Tests/`)
  - approach: add the two enum values and rename LoadAll's script name. Everywhere `Full` or `LoadAll` is
    switched on (draw filter, payload loading, render-state mapping), treat `FullForced` as `Full` and
    `LoadAllForced` as `LoadAll`, through a helper `isGeometryState()` / `loadsPayloads()` /
    `isForced()` rather than new switch arms everywhere. `grep -n 'eSceneDrawStateFull\|eSceneDrawStateLoadAll'`
    over `Engine/` and `Gui/` gives the full list. Update every in-tree script and test that uses
    "loadAndDraw".
  - verify: the gtest covers name round-trips for all seven states, inheritance of a forced rule to
    descendants, and a forced Load state loading payloads exactly as LoadAll does. The existing SceneDrawFilter
    and draw-state tests still pass.
  - size: M

- [x] M661.P1.T2 — Budget exemption
  - files: `Engine/Nodes/Scene/SceneViewBudget.h`, `Engine/Nodes/Scene/SceneViewBudget.cpp`,
    `Gui/SceneDrawBoxes.cpp`, `Tests/SceneViewBudget_Test.cpp`
  - approach: add `bool exempt` to `SceneViewBudget::Unit`, set it in `SceneDrawBoxes` from the unit's
    resolved draw state via `isForced()`. `solve` skips exempt units when counting, demoting, culling and
    fractioning. Report an `exempt` count beside counted/demoted/culled, and show it in the HUD line.
  - verify: SceneViewBudget gtests: a scene over the limit with one forced heavy mesh keeps that mesh
    drawn and fully faced while the others demote. A forced mesh beyond Cull Distance stays drawn. The
    HUD counts are as expected.
  - size: M

## Phase 661.2: Scene Graph UI

- [x] M661.P2.T1 — Geometry split button and labels
  - files: `Gui/SceneGraphPanel.cpp`, `Gui/SceneGraphModel.cpp`
  - approach: in `addBulkButtons`, replace the Geometry and Load + Draw buttons with one `QToolButton`
    using `setPopupMode(QToolButton::MenuButtonPopup)`. Its default action applies the variant last
    picked, held in one in-memory value shared by every Scene Graph panel (not saved). A menu pick applies
    that state, becomes the default, and updates the button icon and tooltip in every panel. Its menu holds
    the four geometry states, and `contextMenuEvent` opens the same menu. Update `drawStateLabel`, the row
    context menu and the column delegate for the new states. Forced states get a small marker (lucide
    `lock`, vendored if it is missing) in the draw-state column.
  - verify: a GUI script, `Tests/gui/scene_draw_forced.py`, run under Xvfb on a fixture under `build/`,
    sets one row to Geometry (Forced) through the split button's menu, turns the budget on with a limit
    below the scene, and checks that row's prims stay drawn (pick or HUD counts) while others demote.
    It then clicks the button's main part on another row and checks that it also gets Geometry (Forced).
    Screenshots of the button menu and the column go to the user.
  - size: M

**Verification gate:** the build passes. ctest SceneViewBudget, SceneDrawFilter and SceneDrawStates
pass. `scene_draw_forced.py` and the existing `scene_draw_*`/`scene_viewer_*`/`scene_graph_*` GUI scripts
pass under Xvfb.

## Decisions

- 2026-11-29 — Forced polygons don't count toward the Polygon Limit: truly exempt, so a forced item never
  changes how much else demotes (user).
- 2026-11-29 — Forcing exempts an item from the polygon budget only; interaction stand-ins and the GPU
  texture budget still apply (user).
- 2026-11-29 — The split button's click applies the last-picked variant, remembered for the session only
  (user).
- 2026-12-07 — The remembered Geometry variant is session-wide across panels (unconfirmed with the user; flagged in the report). Review round 1: 9 fixed (cached forced rows, no boxes rerun on force), 2 declined, 1 deferred. Gate5 run 47915514014 green (ctest 1323/1323, GUI 14/14) with F44 containing M659 and M660; M655 and M656 merged after it with a clean trial merge. Merged into F44 - UI Polish Batch III as e83fc1634a (PR #612).
