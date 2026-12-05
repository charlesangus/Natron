# M786 - Drop To Surface

Member of F50 - Set Dressing Tools. A non-physics placement node, USDDropToSurface, settles prims and point instances onto the scene below them, and it re-drops them when the ground changes. A viewer command drops the current selection by baking into the current USDEditTransform. The rigid-body version stays M587 - Physics Drop Layout.

Code (origin/main, 2026-12-05):
- Pattern-matching Scene node to copy: `Engine/Nodes/Scene/USDEditTransform.{h,cpp}` (`renderScene` ~:676: `SceneNodeAuthoring::matchPattern`, `getFreeOpName`, `authorValue` over `getSampleFrames`, `emitSceneLayer` with `SceneLayerMemo::Key::eUpstreamReadFacts`).
- Ray casting: M783 - Scene Ray Cast (`SceneRayCaster`).
- Instance selection: M576 - Point Instance Extract And Prune (`InstanceSelector`).
- Houdini reference: `.local/docs/houdini/nodes/lop/drop.md` (physics, for contrast only).

## Scope

**In:**
- USDDropToSurface Scene node, registered in the USD Edit submenu. It has one Scene input and an optional Collision Scene input (1). Without input 1, the input stage minus the dropped prims is the collision set. Knobs:
  - Prim Pattern (`primPattern`): prim patterns plus `/instancer[...]` entries. A bare instancer path drops all its instances.
  - Collision Pattern (`collisionPattern`, default everything): narrows what counts as ground.
  - Collision Purpose (`collisionPurpose`: Default, Render, Proxy).
  - Direction (`direction`: −Y World (default), −Z World, −X World, Down Local Axis, Custom). Custom uses Custom Direction (`customDirection`).
  - Contact (`contact`: Bounds Bottom (default), Pivot).
  - Align To Normal (`alignToNormal`, off), with Up Axis (`upAxis`, +Y) and Align Amount (`alignAmount`, 0–1, blends between the original and the aligned orientation).
  - Offset (`offset`, along the hit normal, default 0).
  - Search From Above (`searchFromAbove`, on): the ray starts above the prim's bounds top, so a prim that is already sunk still finds the surface.
  - Max Distance (`maxDistance`, default unlimited): misses beyond it leave the prim unchanged.
  - Miss Action (`missAction`: Leave In Place, Hide, Deactivate).
- Prims get a world-space matrix op authored in Replace form, the same way M577 - USDConstraint Node authors its constrained matrix. Instances get edited `positions` (and `orientations` when aligning) on the instancer, authored only in this node's layer.
- Per-frame evaluation: time samples at `getSampleFrames()` only when the input transforms or the collision geometry vary over time. Otherwise one default value.
- Layer memo keyed on a digest of the computed results, so an upstream edit that does not move anything leaves the layer in place.
- Viewer command "Drop Selection To Surface" (shortcut End, as in common DCCs). It runs the same solver on the selected prims (or instances) against the visible stage and writes the result into the current USDEditTransform (or M788 - Modify Point Instances for instances), with one undo step.
- Docs `Engine/Nodes/Scene/docs/USDDropToSurface.md`.

**Out:**
- Physics, interpenetration between dropped props: M587 - Physics Drop Layout.
- Dropping native geometry nodes (GeoTransform): no milestone; GeoRay covers points.

**Edge cases:**
- A prim that is a child of another dropped prim: only the topmost matched ancestor is dropped, and descendants follow it.
- Bounds Bottom on a prim with empty bounds: falls back to Pivot.
- Align To Normal on a vertical cliff: the result is allowed, and Align Amount tempers it.
- Instancer edits where the input authors `positions` with time samples: the node authors samples at every frame of `getSampleFrames()`.

## Phase 786.1: Solver and node

- [ ] M786.P1.T1 — Drop solver
  - files: `Engine/Scene/SceneDrop.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/SceneDrop_Test.cpp` (new)
  - approach: Given a `SceneRayCaster`, a list of targets (prim world matrix plus bounds, or instance matrix plus prototype bounds) and the settings above, cast from the contact point (from above the bounds top when Search From Above is on) along the direction. Return the new world matrices, applying Offset and the Align To Normal shortest-arc rotation blended by Align Amount. Exclude each target from its own hits.
  - verify: gtests. A cube above a tilted plane lands with its bounds bottom on the plane. With Align on it is tilted to the plane normal, and with Align Amount 0.5 halfway. A miss beyond Max Distance returns unchanged. A sunk cube with Search From Above rises to the surface.
  - size: M
- [ ] M786.P1.T2 — USDDropToSurface node
  - files: `Engine/Nodes/Scene/USDDropToSurface.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDDropToSurface.md` (new), `Engine/CMakeLists.txt`, `Tests/USDDropToSurface_Test.cpp` (new)
  - approach: Knobs as listed under In, with labels matching script names. Match prims and instances, gather targets, run the solver per sample frame, and author Replace-form matrices on prims and `positions`/`orientations` on instancers. Miss Action is handled, and the memo is keyed on the result digest.
  - verify: gtests on in-memory stages. Ten cubes and a 100-instance instancer above a displaced grid all end on it. Moving the grid upstream re-drops them. A static input authors no time samples. Miss Action Hide authors invisibility, or `invisibleIds` for instances.
  - size: L
- [ ] M786.P1.T3 — Drop Selection viewer command
  - files: `Gui/SceneViewport.cpp`, `Gui/SceneSelectionActions.{h,cpp}`, `Gui/ActionShortcuts.{h,cpp}`, `Tests/gui/m786_drop_to_surface.py` (new)
  - approach: Add the command with the End shortcut and a toolbar menu entry. It runs `SceneDrop` on the selection against the displayed stage and writes the result through the same knob path the M603 handle drag uses (USDEditTransform). For instance selections it writes into M788 - Modify Point Instances' uniform values when that node is current, and otherwise reports that a Modify Point Instances node is needed. One undo step.
  - verify: Xvfb script. Select two floating cubes over a ground mesh, press End: both rest on the ground, and one Ctrl+Z restores them.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m786_drop_to_surface.py`. `SceneDrop_Test` and `USDDropToSurface_Test` pass. A before/after screenshot is shared and collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — A live node plus a viewer command, not a one-shot command only (user, grill).
- 2026-12-05 — The node also drops point instances (user, grill).
