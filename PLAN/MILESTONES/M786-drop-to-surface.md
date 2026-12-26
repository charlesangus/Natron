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

- [x] M786.P1.T1 — Drop solver
  - files: `Engine/Nodes/Scene/SceneDrop.{h,cpp}` (new; Engine sources are globbed, `Engine/CMakeLists.txt:45`), `Tests/Scene/SceneDrop_Test.cpp` (new; tests globbed, `Tests/CMakeLists.txt:419`)
  - approach: Take a `std::shared_ptr<const SceneRayCaster>` from `SceneRayCaster::get(stage, time, SceneCollisionPurposeEnum)` (`SceneRayCaster.h:~147`; the enum maps one to one to Collision Purpose). For each target (prim world matrix plus bounds, or instance matrix plus prototype bounds) cast from the contact point (from above the bounds top when Search From Above is on) along the direction with `intersect(Ray{origin, direction, maxDistance}, Filter)`: exclude a prim target with `Filter.exclude = {path}`, an instancer's own instances with `Filter.skipInstancesOf`, and narrow the ground with Collision Pattern in `Filter.include`. Return the new world matrices, applying Offset along the hit normal and the Align To Normal shortest-arc rotation (`Hit::geometricNormal`) blended by Align Amount.
  - verify: gtests. A cube above a tilted plane lands with its bounds bottom on the plane. With Align on it is tilted to the plane normal, and with Align Amount 0.5 halfway. A miss beyond Max Distance returns unchanged. A sunk cube with Search From Above rises to the surface.
  - size: M
- [x] M786.P1.T2 — USDDropToSurface node: prims
  - files: `Engine/Nodes/Scene/USDDropToSurface.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDDropToSurface.md` (new), `Engine/CMakeLists.txt` (docs list ~:301), `Tests/gui/usd_toolbar_menu.py:35` (Edit list, between USDAssignPrototypes and USDEditPrim), `Tests/Scene/USDDropToSurface_Test.cpp` (new)
  - approach: Knobs as listed under In, labels matching script names. Copy `USDEditTransform::renderScene` (`USDEditTransform.cpp:691`): `SceneNodeAuthoring::matchPattern` (:716), `getFreeOpName` (:59, file-local: hoist into SceneNodeAuthoring or copy), `reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts` (:816) with `reads.factsDigest` = the result digest (`SceneLayerMemo.h:70`, pattern `USDInstanceOverlap.cpp:1242`), `SceneNodeAuthoring::authorValue` over `getSampleFrames`, `emitSceneLayer` (:876). Split `primPattern` with `InstanceSelector::split` (`InstanceSelector.h:89`). Prims get USDEditTransform's own Replace form: an `xformOp:transform:<name>` Matrix4d holding the world matrix with `resetXformStack` in front of it (`USDEditTransform.cpp:858-866`). Only the topmost matched ancestor drops. Miss Action: Hide authors visibility, Deactivate authors active.
  - verify: gtests on in-memory stages. Ten cubes above a displaced grid all end on it. Moving the grid upstream re-drops them. A static input authors no time samples. Miss Action Hide authors invisibility. An upstream edit that moves nothing keeps the layer (memo).
  - size: M
- [x] M786.P1.T4 — USDDropToSurface node: point instances
  - files: `Engine/Nodes/Scene/USDDropToSurface.{h,cpp}`, `Engine/Nodes/Scene/docs/USDDropToSurface.md`, `Tests/Scene/USDDropToSurface_Test.cpp`
  - approach: Resolve `/instancer[...]` entries with `InstanceSelector::resolve`/`resolveOverTime` (`InstanceSelector.h:136/:169`); read with `PointInstanceEdit::read`, take each instance's world matrix with `getTransform`, write with `setTransforms` (and `setHidden` for Hide), collecting per frame with `EditCollector::add`/`finish`, then `PointInstanceEdit::author` and `computeDigest` (`PointInstanceEdit.h:~240-300`). Deactivate has no per-instance form: it hides (`invisibleIds`), documented.
  - verify: gtests. A 100-instance instancer above a displaced grid ends on it; time-sampled input `positions` author samples at every `getSampleFrames()` frame; Hide authors `invisibleIds`.
  - size: M
- [x] M786.P1.T5 — Per-prim transforms in USDEditTransform
  - files: `Engine/Nodes/Scene/USDEditTransform.{h,cpp}`, `Engine/Nodes/Scene/docs/USDEditTransform.md`, `Gui/SceneTransformTarget.{h,cpp}`, `Tests/Scene/USDEditTransform_Test.cpp` (or the existing USDEditTransform test file), a GuiTests test beside the SceneTransformTarget tests
  - approach: One USDEditTransform can hold a different transform for each prim it matches. A per-prim table (a saved knob, keyed by prim path, one world-space or parent-space matrix per prim, animatable per frame like the TRS knobs) is authored as each prim's own op; prims without an entry use the node's shared TRS as now. `SceneTransformTarget::commit` with differing `primDeltas` (and the policy target's create/edit paths, `SceneTransformTarget.cpp` ~:486, ~:530, ~:860-950) writes those prims' entries into one node in one undo step instead of collapsing to the last prim's delta. A handle drag on such a node edits each dragged prim's entry. Renames of matched prims are out of scope (entries keyed by path).
  - verify: gtests. One node moves two cubes by different deltas; save/reload keeps them; undo restores both in one step; a node with no table entries behaves exactly as before (existing USDEditTransform and SceneTransformTarget tests pass unchanged); a later shared-TRS drag still applies to prims without entries.
  - size: L

- [x] M786.P1.T3 — Drop Selection viewer command
  - files: `Gui/ActionShortcuts.h` (new `kShortcutIDActionViewer3DDropToSurface` ~:480), `Gui/ActionShortcuts.cpp` (`getViewer3DDefaultKeyBindings()` ~:653, End — free), `Gui/SceneViewport.cpp` (shortcut-override ~:26984, `keyPressEvent` ~:27286, menu action ~:28341), `Gui/SceneSelectionActions.{h,cpp}`, `Tests/gui/m786_drop_to_surface.py` (new)
  - approach: The cast runs on a worker (a first BVH build would stall the viewer; copy the `startSelectionAction`/`SceneMenuJob` pattern, `USDModifyPointInstances.h:286-293`) and the result is applied on the main thread in one undo step. Instances: `USDModifyPointInstances::applyInstanceDeltas(instancer, keys, deltas, undoText)` (`USDModifyPointInstances.h:231`) on the node from `instanceEditNodeProvider` (`SceneViewport.cpp:22083`); none current → report that a Modify Point Instances node is needed. Prims: one `SceneTransformDrag` with per-prim `primDeltas` committed through the transform target, stored in one USDEditTransform via T5's per-prim table.
  - verify: Xvfb script. Select two floating cubes over a ground mesh, press End: both rest on the ground, and one Ctrl+Z restores them.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m786_drop_to_surface.py`. `SceneDrop_Test` and `USDDropToSurface_Test` pass. A before/after screenshot is shared and collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — A live node plus a viewer command, not a one-shot command only (user, grill).
- 2026-12-05 — The node also drops point instances (user, grill).
- 2026-12-25 — Freshness check against F50: M577 is not on F50, so prims use USDEditTransform's own Replace form; paths moved to Engine/Nodes/Scene and Tests/Scene; T2 split into T2 (prims) and T4 (instances); the viewer command uses applyInstanceDeltas, not "uniform values"; T3 waits on the per-prim delta question.
- 2026-12-25 — Viewer commands that move several prims by different amounts store them in one USDEditTransform with a per-prim transform table (user; chosen over one node per prim and a live drop node). Added as T5, before T3; M787 - Align And Distribute uses it too.
- 2026-12-25 — T5 landed in 8b7f570943 (unbuilt): hidden saved text knob primTransforms, one full op matrix per prim (and per key when animated), edits multiply the entry by the drag's change in op space. Any drag with differing per-prim deltas now writes entries, including individual-origin rotate/scale drags, which before applied the last prim's delta to every prim (a fix, kept). Pivot moves and node-handle drags still edit only the shared values.
- 2026-12-25 — A group target drops by its pieces (each gprim/point instancer under it gets 8 corner rays + a middle ray); the group's overall box only sets ray start height and the Align To Normal pivot. Fixes groups sinking where the 9 whole-box rays missed the ground under their pieces. Node and viewer command share SceneDrop::measure (431a028e65).
- 2026-12-25 — Review round 1 (opus, 12 findings, all fixed in d23fa66d43). Trade-offs taken: the viewer drop solves on its own scene snapshot and is cancelled by Escape, a frame change or a new scene (an unrelated re-render mid-drop loses the drop); seeding a per-prim entry from an animated prim keys every frame of the project range so its motion is unchanged (saved text grows with animated prims × range); the first ray-caster build on a dense ground can't be interrupted, cancel lands after it.
- 2026-12-25 — Angled before/after screenshots approved (user).
- 2026-12-25 — Review round 2 (opus, 11 findings, all fixed in 37fa6c19e6). Per-prim entries are now replacing (`=`, stands in for the shared TRS) or relative (`+`, offset applied after the live shared TRS). On an animated node a seeded entry is a static relative identity, so the prim keeps the shared motion and a single-frame edit moves it uniformly (no pop); replaces round 1's per-frame seeding. While any relative entry exists, a viewer drag that would edit shared values gives the dragged prims entries instead. The viewer's instance-drop path has no automated test yet.

**Shipped:** 2026-12-26 — PR #831 squash-merged into feature/f50-set-dressing-tools as f569d85fcf (PR CI 51909597737 green).
