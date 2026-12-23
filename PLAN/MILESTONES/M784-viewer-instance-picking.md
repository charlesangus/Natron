# M784 - Viewer Instance Picking

Member of F50 - Set Dressing Tools. You can click, Shift-click and marquee-select single PointInstancer instances in the 3D viewer. A selection shows as `/instancer[i]`, drives the instance-selection knob of the current node (M576 - Point Instance Extract And Prune's `InstanceSelector`) and appears as instance rows in the Scene Graph.

Code (origin/main, 2026-12-05):
- Picking: `SceneViewportRenderer::pickRect` (`Gui/SceneViewport.cpp` ~:9647) runs `HdxPickTask` with `resolveNearestToCenter` / `resolveUnique` and keeps only `hitPrimPath` (~:9729). `pickComponents` (~:9844) is the point/edge/face variant. `HdxPickHit` also carries `instancerId` and `instanceIndex`, which are dropped today.
- Selection: `std::vector<std::string>` prim paths in the viewer, and `Gui/SceneSelectionActions.{h,cpp}` / `SceneSelectionTasks.{h,cpp}` for selection-to-knob (M334).
- Scene Graph: `Gui/SceneGraphModel.{h,cpp}`, `SceneGraphPanel.{h,cpp}`.
- Instance draw mask: `SceneDrawFilter::withMask` already honours `invisibleIds`.

## Scope

**In:**
- A selection-level toggle in the 3D viewer's top toolbar (`Gui/SceneToolBar.cpp`): Prims / Instances. It is saved as a viewer setting. In Instances mode:
  - A click selects the instance under the cursor, and Shift adds or toggles.
  - A marquee selects every instance whose pick hits lie inside the box (`resolveUnique` with instance indices).
  - Nested instancers resolve to the innermost instance.
- Selected instances are highlighted with the viewer's selection colour (Hydra selection with instance indices, `HdSelection::AddInstance`).
- Selection-to-knob: when the current node has an `InstanceSelector` knob (USDPrune, USDExtractInstances and later M788 - Modify Point Instances, M790 - Assign Prototypes, M791 - Retime Instances), picking writes the compact `/path[i j a-b]` form into it, with one undo step. Prims mode keeps today's behaviour.
- Scene Graph rows:
  - Each PointInstancer row gets an "Instances" child group, with one row per instance labelled `[i] <prototype name>`.
  - The rows are fetched lazily in pages (`canFetchMore`/`fetchMore`) so a million-instance instancer expands without stalling the UI.
  - Selecting rows there selects the same instances in the viewer, and the other way round.
- Index means position in `protoIndices` (M576's rule). When `ids` is authored, the knob writes indices and the node translates them.

**Out:**
- Transforming picked instances: M788 - Modify Point Instances.
- Picking native (instanceable) prims as instances: they are already ordinary prims in the selection.

**Edge cases:**
- The instancer changes upstream so the index no longer exists: the knob keeps the entry, and the node reports a warning for out-of-range indices (M576's behaviour).
- Hidden or inactive instances (`invisibleIds`, `inactiveIds`) cannot be picked.
- Prims mode with a click on an instance selects the outermost PointInstancer prim (before this milestone it returned the prototype gprim).
- An empty marquee clears the selection, as in Prims mode.

**Assumptions:**
- Unconfirmed: Storm's pick buffer returns `instanceIndex` for PointInstancer rprims under the viewer's polygon budgets (M481). Budget fraction drawing may skip instances, which is acceptable because only drawn instances can be picked.

## Phase 784.1: Picking and selection

- [ ] M784.P1.T1 — Instance hits from the pick task
  - files: `Gui/SceneViewport.{h,cpp}` (`pickRect`, selection storage, highlight), `Tests/SceneViewportPick_Test.cpp` (new or the existing pick test)
  - approach: Keep `instancerId` and `instanceIndex` from `HdxPickHit`. Map the Hydra instancer id back to the USD instancer path (the scene delegate's `GetScenePrimPath` with the instance index). Add Prims / Instances selection levels, store selected instances as `/path[i]` strings in the existing selection vector, and highlight with `HdSelection::AddInstance`.
  - verify: gtest on an offscreen Storm render of a 3×3 grid of cube instances. A pick at the centre pixel of cell 4 returns `/inst[4]`. A marquee over the top row returns `[0 1 2]`.
  - size: L
- [ ] M784.P1.T2 — Toolbar toggle and selection-to-knob
  - files: `Gui/SceneToolBar.cpp`, `Gui/SceneSelectionActions.{h,cpp}`, `Gui/SceneSelectionTasks.{h,cpp}`, `Engine/Settings.{h,cpp}`, `Gui/Resources/Images/` (two icons), `Tests/gui/m784_instance_picking.py` (new)
  - approach: Add the Prims / Instances toggle (setting-backed). Extend selection-to-knob so that a node exposing an `InstanceSelector` knob receives the compact `/path[...]` string (merging ranges), with one undo step per pick.
  - verify: Xvfb script. Read a USD file with a PointInstancer, add USDPrune, switch to Instances, click two instances: the Prim Pattern reads `/inst[3 7]` and the render hides those two. Screenshot of the toolbar.
  - size: M

## Phase 784.2: Scene Graph instance rows

- [ ] M784.P2.T1 — Lazy instance rows
  - files: `Gui/SceneGraphModel.{h,cpp}`, `Gui/SceneGraphPanel.{h,cpp}`, `Tests/SceneGraphModel_Test.cpp`
  - approach: Give PointInstancer rows an "Instances" child whose children come from `protoIndices` in pages of 1000 through `canFetchMore`/`fetchMore`. Each row is labelled `[i] <prototype leaf name>`. Sync row selection with the viewer's instance selection in both directions.
  - verify: gtest. A model over a 1M-instance in-memory instancer expands in under 50 ms and reports 1000 rows, then 2000 after one `fetchMore`. Selecting row `[5]` puts `/inst[5]` in the selection.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m784_instance_picking.py`. Screenshots of an instance selection in the viewer and the Scene Graph instance rows are shared and collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — A Prims / Instances toolbar toggle, as in Solaris (user, grill).
- 2026-12-05 — Picks feed the selection-to-knob path and Scene Graph instance rows (user, grill).
- 2026-12-23 — Instance entries use M576's `/path<i>` syntax (square brackets are a USD pattern character class). Prims mode now resolves a point-instance hit to the outermost PointInstancer; previously it returned the prototype gprim. Instance picking is Storm-only.
- 2026-12-23 — Review round 1 (PR #769, b332eb7d28): viewer picks, highlight, Scene Graph rows and knob writes all number instances by protoIndices position at the selector's index frame (project first frame, or Frame with Freeze Extraction), mapped from the shown frame by instance id (`InstanceSelector::mapPositions`). A pick edits only the entries of the instancers it hit; a click on empty space leaves the knob alone; unparsable knob text is left unchanged with a warning.
- 2026-12-23 — (user) Screenshots approved: instance highlight, Scene Graph instance rows with the written Prim Pattern, Prims/Instances tool bar toggle, post-prune view. Collected for F50 - Set Dressing Tools' UAT.
