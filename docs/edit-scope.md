# Edit Scope

An Edit Scope is a group node marked as the place where interactive edits land. A gizmo drag, a prim inspector edit or a Scene Graph panel toggle then creates or updates ordinary nodes inside the scope, so the edit can be diffed, merged, shared in a live session and undone like any other graph edit. This document audits what the interactive paths do today, studies prior art, and proposes the node model, the rules and the open forks.

## Edit paths today

Every path below either writes knobs of a node, creates a node, or changes viewer-only state that never reaches the graph. Names are verified against the current code; line numbers are left out because they drift.

### Summary

| Path | Entry point | Writes | Creates nodes | Undo |
| --- | --- | --- | --- | --- |
| Transform drag, policy Owner | `SceneTransformPolicyTarget::commit` | knobs of the prim's owner node, or of an existing USDEditTransform | USDEditTransform if no owner and none open | one step, `Move <prim>` |
| Transform drag, policy Open Edit | `SceneTransformPolicyTarget::commit` | the USDEditTransform whose panel is open | USDEditTransform if none open | one step |
| Transform drag, policy Always Edit | `SceneTransformPolicyTarget::commit` | a USDEditTransform that already moves exactly these prims | a new USDEditTransform per edit otherwise | one step |
| Pivot drag, Key Transform | `commitPivot`, `keyTransforms` | knobs of the same placers | none | one step each |
| Op handle drag on a USDEditTransform | `SceneViewport::commitOpHandleDrag` | knobs of the node being edited | none | one command |
| Geometry handle drag | `SceneViewport::writeGeoDrag` | knobs of the viewed node | a GeoTransform when the viewed chain has none for the selection | one step |
| Component group field | `SceneViewport` (`applySceneStringEdit`) | a string knob of the node | none | one command |
| Create node from selection | `SceneSelectionActions::createFromSelection`, `createFromComponents` | prim path or group knob of the new node | the chosen node, wired after the viewed node | node add plus reconnect, and a knob command |
| Bake to node | `SceneSelectionActions::bakeToNode` | rules of a USDExpandHierarchy | USDExpandHierarchy if none follows the viewed node | one step |
| Knob prim tools | `KnobGuiString`, `SceneSelectionActions::setOnCurrentNode`, `applyPatternToCurrentNode` | a prim path or pattern string knob | none | one command |
| Scene Graph panel row menu | `SceneGraphPanel::showRowMenu` | viewer state only (load set, draw states), except the actions above | none, except Create Node and Bake | none for load and draw state |
| Prim inspector | `ScenePrimInspector` | nothing | none | not applicable |

### Transform drags: `SceneTransformPolicyTarget`

The 3D viewer's transform widget hands a `SceneTransformDrag` (the dragged prims, their world matrices and the ops that place them, the delta, the pivot, the frame) to the `SceneTransformTarget` set on the viewport. `ViewerTab` installs a `SceneTransformPolicyTarget` whose context supplies the viewed node, the evaluation context, the node whose settings panel is open (`openEditNode`) and the undo history. `SceneViewport` calls `commit` at the end of a drag, `commitPivot` when the widget is in pivot mode, and `keyTransforms` for the Key Transform action.

`commit` opens one undo step labelled `Move <last prim path>`, applies the policy chosen by `Settings::Viewer3DTransformTargetEnum` (read with `Settings::getViewer3DTransformTarget`), then closes the step. Whatever the policy leaves unwritten (`rest`) goes to `createEditNode`, so node creation, connection and the knob writes share the step.

| Policy (`Settings` value) | Where the drag goes | Fallback |
| --- | --- | --- |
| Owner (`eViewer3DTransformTargetOwner`, the default value 0) | For each prim, `findSceneTransformOwner` walks upstream from the viewed node and returns the node whose transform knobs place the prim: a node with translate, rotate, scale, uniform scale and rotate order knobs whose Prim Path is the prim's, followed through re-parenting nodes, or an enabled Replace-mode USDEditTransform whose pattern names the prim (it discards everything upstream, so it is the owner). A knob owner gets `makeOpEdits` through `applySceneKnobEdits`; a Replace-mode USDEditTransform owner goes through `editExistingNode`. | Prims with no owner go to the open USDEditTransform if its pattern already matches them (`getMatchedPrims`), else to a new one. |
| Open Edit (`eViewer3DTransformTargetOpenEdit`) | The USDEditTransform whose panel is open, through `editExistingNode`, adding unmatched prims to its pattern. | A new USDEditTransform when none is open. |
| Always Edit (`eViewer3DTransformTargetAlwaysEdit`) | Reuses the open or the viewed node only when it moves exactly the dragged prims (`matchesExactly`). | A new USDEditTransform per distinct selection. |

The pieces:

- `findSceneTransformOwner(viewed, primPath, context)` is a read-only search (`findOwner` with a visited set). It skips disabled nodes and asks each input in the context its evaluation stored its result under.
- `editExistingNode` computes the delta in the space of the node's own op, writes the transform knobs, and appends missing prim paths to the node's pattern with a string edit. Knob and string edits share one `SceneKnobEditCommand`.
- `createEditNode` creates a USDEditTransform through `app->createNode`, with its pattern and transform seeded as creation defaults (the initial values are the drag, decomposed by `decomposeTransform`). It is inserted after the viewed node, taking the viewed node's place in every input it fed, with a `ReconnectInputsCommand` whose first redo does nothing. It then opens the node's settings panel (`openSettingsPanel`) so that the next drag finds it as the open node.
- `applySceneKnobEdits` (in `applyEdits`) writes the edits first, then pushes a `SceneKnobEditCommand` holding old and new values. For an animated dimension it writes at the current frame and the command remembers `hadKey`, so undo removes a key it added. Without a history it only writes.
- `commitPivot` and `keyTransforms` do not pick a policy. They use `findPlacers`, the existing nodes `commit` would write, and never create. `keyTransforms` writes each animated transform dimension at the current frame to its current value.

Callers of `applySceneKnobEdits` outside tests are the three in `SceneTransformTarget.cpp` (`commit`, `commitPivot`, `keyTransforms`) and the two methods in `SceneViewport.cpp` below.

### Handle drags that skip the policy: `SceneViewport`

- `commitOpHandleDrag` handles the handles drawn for a USDEditTransform whose panel is open. It edits that node's own knobs, either as a world delta through `makeSceneOpEdits` or as one axis of translate, rotate or scale. It never consults the transform-target preference. One `SceneKnobEditCommand`.
- `writeGeoDrag` handles the handles of a geometry node (`getGeoNodeHandles`). During a drag it writes knobs without a history (`applySceneKnobEdits` with a null history, restored by `restoreSceneKnobEdits` when the drag is cancelled). On commit it writes with the history. When the viewed chain has no matching GeoTransform (`geoDragCreates`), it creates one on release with `createGeoTransformAfter` (which uses `findGeoHandleOwner` first, then `SceneSelectionActions::insertNodeAfter`), seeds its group from the component selection, then writes the drag, all in one step. This path has no policy either.
- The component group field edit calls `applySceneStringEdit`, a string-knob variant of the same command.

### Create node from selection: `SceneSelectionActions`

All three actions that create a node go through the viewer's selection actions (`ViewerTab` shortcuts and the Scene Graph panel row menu or its Create button).

- `createFromSelection(gui, viewed, paths)` launches the node chooser (`TabMenuBridge::launch`, input kind scene, needs a prim path knob). A decorator turns auto-connect off and seeds the initial prims (`addInitialPrims`); the `created` callback wires the node after the viewed node with `insertAfterViewed` (one output only) and sets the prim path knob with `pushSet`, which pushes a `SetPrimKnobCommand`. The node itself is added by the chooser's own add command.
- `createFromComponents(gui, viewed, detail, selection)` does the same for geometry, wiring with every output, and sets the group field with `setGroupFromComponents`. `setGroupFromViewerSelection` does the group step alone for a node created elsewhere (called from `GuiApplicationManager`); it creates nothing.
- `bakeToNode(gui, viewer)` turns the viewer's draw states (`SetDrawStates`) into `USDExpandHierarchy` rules. It reuses the viewed node if it is one, else the one directly below it (`expandHierarchyBelow`), else creates one with `createExpandHierarchyAfter`. Everything sits in one `StepScope`, including `BakeDrawStatesCommand`, which clears the draw states and restores them on undo.
- `insertAfterViewed` (public as `insertNodeAfter`) is the shared rewiring: connect the input first, move every output that can read the new node, place it below, push a `ReconnectInputsCommand`.

### Knob prim tools

A string knob that takes prim paths shows tools (`KnobGuiString`). Replace, Add and Remove with Selection and Pick in Viewer (`armPick`) write the knob through `writePrimText`, which pushes a `KnobUndoCommand<std::string>` on the knob's own undo stack. Set Selection on Current Node (`setOnCurrentNode`) and the Scene Graph filter's apply (`applyPatternToCurrentNode`) push a `SetPrimKnobCommand` through `Gui::getUndoHistory`. Select Matches (`selectMatches`) only selects in the viewer. These edit a knob of a node the user already chose; they never pick a node.

### Scene Graph panel row menu and bulk commands

`SceneGraphPanel::showRowMenu` and the bulk buttons (`runBulk`) offer:

| Action | Effect | Stored in graph |
| --- | --- | --- |
| Copy Path, Unfold, Fold | clipboard and tree expansion | no |
| Load, Unload (selected, below, to kind) | the viewer's load set: `SceneViewport::loadRows`, `unloadRows`, `requestLoad` | no, viewer-only |
| Draw State (BBox, Pass Through, Geometry, Hide; set, clear below, reset, below, to kind) | `SceneViewport::setDrawStateOnRows`, `setDrawStateOnRowsScoped`, `clearDrawStatesBelowRows`, `resetDrawStatesToGraphOnRows`, all through `editDrawStateRows` into `SceneDrawStates` | no, viewer-only |
| Set Selection on Node | `setOnCurrentNode`, a knob edit with undo | yes |
| Create Node from Selection | `createFromSelection` or `createFromComponents` | yes |
| Bake to Node (button) | `bakeToNode` | yes |

Load state and draw states, Hide included, are viewer-only: they change what the viewport loads and draws and are not nodes, so they are not diffed, merged or shared. `editDrawStates` pushes no undo command; only Bake pushes one, to put the states back. The panel lists only active prims (`childPredicate`), and today has no active or visibility toggle that writes to a layer.

### Prim inspector

`ScenePrimInspector` is read-only. Its tabs (attributes, relationships, metadata, composition, opinions, layer, time samples, spreadsheet, volume) read the composed stage on a worker under the stage lock. The Opinions tab calls `SceneOps::getPropertyOpinions`. It has no write path, no undo and no node creation.

### Which paths a scope has to take over

- Transform drags and the geometry handle drag are the only paths that write transform values, and they split in three: the policy (`commit`), the open-node handles (`commitOpHandleDrag`) and the geometry handles (`writeGeoDrag`).
- Prim inspector edits and active or visibility toggles do not exist yet, so they are new paths.
- Hide and the other draw states are viewer-only; an "authored" hide is a new feature, distinct from the draw state, which Bake already converts to rules.

## Reference behaviours

Two existing designs inform this. They are described here by behaviour only.

### One design: a container node as the edit target

- The scope is an ordinary container with a scene in and out; interactive tools create ordinary nodes in it as needed. It has no hidden state of its own.
- Several scopes can exist in a graph. Each editor and viewer has a "current scope" menu; a global default can be set once and editors follow it unless overridden, and an editor can also be set to "none", which blocks edits into any scope. A "source" target (edit the node that produces the value) sits beside the scopes.
- The menu lists only scopes upstream of the node being viewed. A scope on another branch cannot be chosen, so there is no edit-anyway path.
- Viewer shortcuts prune, hide and unhide the selection "from the current scope"; inspector edits are made in place and create or update a node in the scope. Edits can be disabled or removed, and an edit can be refused with a stated reason.
- A scope upstream of the node that creates a value can still be edited, but the cell is marked as overridden downstream. Edits that a downstream node overrides are shown as such, not silently lost.
- Created edits use create-if-missing semantics, and undoing the creation of an edit needed explicit care.
- Not established by the reference: whether transform handles follow the current scope.

### A second design: session-layer overrides

- Viewer-only edits (active, visible, draw mode, selectable, solo) live in a layer on the viewer's own copy of the displayed node's data. They are stronger than anything the graph authors, are never in the node network, and are not saved with the scene.
- Because they attach to the displayed node, branch placement does not matter; they cannot be diffed, merged or shared as graph edits.
- Authored edits (transforms) are nodes. An edit tool creates a node for the selection, or enters an existing selected one. Edits are listed per prim, can be cleared, and edits whose prim no longer exists can be removed or retargeted.
- A user-facing target layer exists only as a node that mimics editing a lower layer; there is no edit-target chooser.

### What transfers to Natron

- Scope as a Group, edits as ordinary nodes: matches the milestone's aim (diff, merge, undo, live sessions) and needs no new graph machinery.
- A per-viewer current scope with a project default, listing only scopes upstream of the viewed node, is a proven chooser shape. It also answers the "not upstream" case by construction, at the cost of hiding the scope.
- Downstream-override marking maps to the inspector's opinion provenance (`SceneOps::getPropertyOpinions`).
- Per-prim retarget or clear for orphaned edits maps to the processor-whose-prim-disappears rule.
- "None" as an explicit choice maps to keeping today's transform-target preference.

### What does not transfer

- The session-layer design splits viewer-only overrides from authored edits. Natron's draw states are already viewer-only (see above); making an authored hide is a different, deliberate act.
- The reference leaves transform-handle targeting unspecified, so the relation to the transform-target preference is a Natron decision.
- Neither reference covers keying at the current frame, instance proxies, unloaded payloads or live sessions.
