# Edit Scope

An Edit Scope is a group node marked as the place where interactive edits land. A gizmo drag, a prim inspector edit or a Scene Graph panel toggle then creates or updates ordinary nodes inside the scope, so the edit can be diffed, merged, shared in a live session and undone like any other graph edit. This document audits what the interactive paths do today, studies prior art, and proposes the node model, the rules and the open forks.

## Edit paths today

Every path below either writes knobs of a node, creates a node, or changes viewer-only state that never reaches the graph. Names are verified against the current code; line numbers are left out because they drift.

### Summary

| Path | Entry point | Writes | Creates nodes | Undo |
| --- | --- | --- | --- | --- |
| Transform drag, policy Owner | `SceneTransformPolicyTarget::commit` | knobs of the prim's owner node, or of an existing USDEditTransform | USDEditTransform for prims with no owner that the open one does not already move | one step, `Move <prim>` |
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

## Proposed model

The scope is a Group whose children are ordinary scene nodes. Every interactive edit made "into the scope" finds or creates one of those nodes (a processor) and writes its knobs. The scope has no state of its own beyond its children, so everything below follows from the nodes inside it. Where a rule depends on a fork in "Open questions" (questions 1 to 4: one scope or several, how the current scope is chosen, a scope not upstream of the viewed node, replace or join the transform-target preference), the rule is written against "the scope the edit goes to" and holds whichever way the fork is decided. Questions 5 and 6 differ: question 5 changes the transform find rule and the per-prim keying and reset rules, and question 6 changes where a reactivate gesture starts.

### The scope node

A Group with Input and Output passes scene data unchanged: `NodeGroup::getOutputDataKind` and `getInputDataKind` return `eDataKindPolymorphic`, so the scope needs no new graph machinery. Two ways to mark a Group as a scope:

| | Group subclass (own plugin ID, like `NetworkBuilder` or `TrackerNode`) | Plain Group with a marker knob |
| --- | --- | --- |
| Serialization | The plugin ID says what it is; children serialize as for any Group. | A bool knob saved with the Group. Either it is added to every Group, or it is a user knob that a user can delete or rename. |
| Python | Created by plugin ID; scripts reach the children through the Group API like any NodeGroup subclass. | Any Group, including one built by a script, becomes a scope by setting a knob. |
| Group UI | Its own menu entry, icon and colour, and room for scope actions (list or clear edits, orphan list) as knobs. | Looks like any Group unless the node graph reads the knob. Scope actions sit on every Group or nowhere. |
| Kind-agnostic | The same: both are Groups with polymorphic data kinds. | The same. |
| Finding it | `dynamic_cast` on a node's containing group. | A knob lookup on a node's containing group. |
| Diff | A scope appears as a node type (`+ EditScope1`). | A scope appears as a knob change on a Group. |
| PyPlug instances | Not a scope by construction. | Must refuse the marker: a PyPlug update would overwrite edits. |

Proposed: the subclass. No backward compatibility means there is no existing Group to convert, and an explicit type keeps the scope visible in the graph, in diffs and in Python.

Finding a scope in the graph needs care. Upstream walks that use `Node::getInput` go through groups transparently: `applyNodeRedirectionsUpstream` jumps from a pass-through Group to its Output's input and from an Input to the Group's outer input, so the Group node itself is never visited, and an empty scope (Input wired straight to Output) is not seen at all. A search for "scopes upstream of the viewed node" therefore walks with `getRealInput` and descends through Group nodes, or tests each visited node's containing group. Either way it reads only connections, no scene data, so it runs on the UI thread.

### Processors per edit kind

The processors are existing nodes in `Engine/Nodes/Scene/`:

- **Transform drag: USDEditTransform** in Append mode. It has a Prim Pattern (`primPattern`), Mode (`mode`: Append, Replace), the translate, rotate, scale and uniform scale knobs and Pivot (`pivot`). Append keeps every upstream op, including animated ones, and adds one op after them.
- **Inspector value: USDSetAttribute.** It has Prim Pattern, Attribute Name (`attributeName`), Value Type (`valueType`, from `USDSetAttributeLookup::getValueTypes`), Primvar (`primvar`) and a value knob built for the type. It takes any attribute name, custom or schema, and any type in its list. USDEditPrim is the other candidate and is not proposed: it needs a schema chosen per node, its attribute knobs depend on that schema (an attribute with no schema has none), and one node covers many attributes, so it is a coarser unit than one cell. Values outside USDSetAttribute's types (arrays, matrices) and relationships are not editable in place; the inspector says why. USDEditPrim's relationship modes can take relationships later.
- **Visibility toggle: USDPrune in Hide mode** (`mode` = `hide`, Prune Unselected off) for hide. For unhide of a prim hidden upstream of the scope: **USDSetAttribute** on `visibility`, type `token`, value `inherited`.
- **Active toggle: USDPrune in Deactivate mode** (`mode` = `deactivate`) for deactivate. USDSetAttribute cannot reactivate: active is prim metadata, not an attribute. Reactivation of a prim deactivated upstream of the scope uses **USDConfigurePrim** with its Active knob (`active`) authored on and set on; its tooltip states that a Prim Pattern of plain paths reaches an inactive prim. Neither the Scene Graph panel (`childPredicate` keeps only active prims) nor the viewer shows an inactive prim, so a reactivate gesture has no row or pick to start from; where it starts is question 6.

All processors created by the scope hold plain absolute prim paths, never wildcards. A plain path means the same thing whatever the viewer has loaded, and it can be matched as text without evaluating anything.

### Find-or-create rules

**Which path.** The viewer and the inspector work on the viewed node's stage. Between the viewed node and the scope, a re-parenting node can change a prim's path. The edit's path is mapped back to the scope's output with `SceneReparentNode::mapToInputPath`, the walk `findOwner` already does. A prim that has no path at the scope (made downstream of it) cannot be edited there; the edit is refused with a message saying so.

**Matching.** Find walks the scope's chain from the Output upward, following each node's input back to the scope's Input, and reads knob text (not matched prims), so it never evaluates or loads anything. It counts only nodes on that chain; a node inside the scope that is not connected into it is not found, because it contributes nothing to the scope's output and is not an edit that is in effect:

- transform: an enabled USDEditTransform in Append mode whose pattern is exactly the prim's path. A Replace-mode node is not matched even with the exact path: it discards upstream ops, so it is not the processor the model describes, and a new Append processor goes after it;
- inspector value: an enabled USDSetAttribute whose pattern is exactly the path, whose attribute name and Primvar match, and whose attribute name is not `visibility`. An inspector edit of `visibility` is a toggle: `invisible` runs the hide rule and `inherited` the unhide rule below, so the inspector shapes and the toggle shapes never overlap;
- hide and unhide, deactivate and reactivate: the scope's one enabled node of that shape (USDPrune in Hide mode with Prune Unselected off, USDSetAttribute on `visibility` with `inherited`, USDPrune in Deactivate mode with Prune Unselected off, USDConfigurePrim with only Active authored), whose Prim Pattern is made only of plain absolute paths. A node with Prune Unselected on keeps the listed prims rather than hiding them, and a pattern with a wildcard or a predicate cannot be grown or shrunk as text, so such a node is skipped and a new one is created.

Disabled nodes are skipped: a disabled edit was turned off on purpose, and a new gesture makes a new edit. When several nodes match (a user duplicated one, or two live-session peers created one each), the one met first on the walk from the Output (the last in the chain) wins, because it is the strongest. Nodes the user placed by hand count when they are on the chain and have the shape; nothing marks a node as made by the scope.

**Pattern growth or one node per prim.** The choice depends on the kind:

- *Transforms: one USDEditTransform per prim* (question 5 asks the user to confirm). A USDEditTransform applies one transform to every prim it matches, each in its own frame (`editExistingNode` solves the delta in the last prim's op space). Prims whose frames differ would not move by the same world delta, and dragging one prim later would move the others too. One node per prim keeps each prim exact, keyable on its own and merged on its own. A drag of several prims finds or creates one processor per prim, all in the gesture's one undo step. The cost is many nodes for large selections.
- *Inspector values: one USDSetAttribute per prim and attribute.* The value belongs to one cell.
- *Toggles: one growing node per kind per scope.* A toggle carries no per-prim value, and bulk toggles from the Scene Graph panel can touch hundreds of rows; hundreds of nodes would clutter the scope and lengthen every upstream walk. Paths are written space-separated, sorted, so the string handling of the planned graph diff and merge (on its own feature branch today) treats the list as one string value per node. A newline is not a separator today: the text after it is ignored without an error.

**Toggle rules.** The hide and unhide lists stay disjoint, as do the deactivate and reactivate lists, so their order in the chain does not matter:

- hide: remove the path from the unhide list if it is there; otherwise add it to the Hide list if the prim is visible;
- unhide: remove the path from the Hide list if it is there; otherwise add it to the unhide list. If an ancestor is invisible, unhiding the prim shows nothing, so the edit is refused with a message naming the ancestor;
- deactivate and reactivate follow the same pattern with the Deactivate and reactivate lists;
- a list left empty deletes its node in the same step, which needs the graph-free undo command to delete and reconnect as well as create (see "Writing an edit").

The visible, invisible-ancestor and active checks read stage state, which find never does. They run like the override check: a worker job reads the viewed node's stage under the stage lock, off the UI thread, and the write then runs on the UI thread as the gesture's one step. A prim on the viewed stage always has its ancestors on it, so their state is known; a prim inside an unloaded payload cannot be picked. The one unknown case is a viewed stage that is not evaluated (pending or failed); the gesture is then refused with a message, and nothing is loaded or evaluated to find out.

**Chain order.** A new processor goes between the Output and its current input, at the end of the chain, so the newest edit is the strongest. A processor that is found is edited in place and does not move. If the Output has no input, the new node connects the Input to the Output.

**A processor whose prim disappears** (renamed, removed or deactivated upstream) stays. It matches nothing and warns. It is never deleted automatically: an upstream change must not destroy edits or make diff noise. The Orphaned Edit Retarget And Clear follow-up adds retarget and clear to the scope's panel. A prim under an unloaded payload has not disappeared: when the nearest existing ancestor holds an unloaded payload, the state is unknown and is not reported as missing, and nothing is loaded to find out.

### Writing an edit

**One undo step per gesture.** Today the paths mix stacks. `createEditNode` pushes its `ReconnectInputsCommand` through the node graph's `pushUndoCommand` inside the history step `commit` opens. The knob prim tools' `writePrimText` pushes a `KnobUndoCommand` on the knob's own stack while `setOnCurrentNode` pushes a `SetPrimKnobCommand` through the history. Draw-state edits push nothing. Every scope write instead runs inside one `UndoHistory::openStep` / `closeStep`: node creation, the reconnect, pattern edits (`applySceneStringEdit`) and value edits (`SceneKnobEdit` through `applySceneKnobEdits`), labelled by the gesture (`Move <prim>`, `Hide <prim>`, `Set <attribute> on <prim>`). One undo removes the values and any nodes the gesture created, provided node creation, node deletion and the reconnect are undoable without the node graph; today they are not (see "Prototype findings"), so the scope needs a graph-free undo command that creates or deletes a node and reconnects around it. Processors are created with their plain defaults and the values are then written as edits in the same step, rather than seeded as creation defaults the way `createEditNode` does it, so Reset on a knob means "no edit".

**Keying at the current frame.** The rule is the one `applySceneKnobEdits` already applies: a dimension that is animated gets a key at the current frame (`SceneKnobEdit::animated`, and `hadKey` so undo removes a key it added); a static dimension is written as a value. A new processor starts static. Key Transform (`keyTransforms`) and pivot edits (`commitPivot`) find placers and never create; with a scope they also find its processor for the prim. Toggles cannot animate: USDPrune's mode and every Prim Pattern are not animatable, nor is USDConfigurePrim's Active. A static USDSetAttribute value over an attribute that is time-sampled upstream replaces the animation, and the inspector says so when the edit is made.

**New-processor transform space.** `editExistingNode` solves a drag in the space of the processor's op as composed on the viewed stage, which is exact. A new processor has no op on that stage yet, so `createEditNode` assumes its op goes last in the prim's world frame. That holds unless a node between the scope and the viewed node transforms the prim or an ancestor; then the first drag of a new processor lands off by that transform, and later drags are exact. Not covered by the prototype; to check in the implementation.

### Serialization, graph diff and live sessions

- **Serialization:** nodes only. The scope saves as a Group with its children; there is no index from prim to processor, because find rebuilds it from the knobs each time.
- **Graph diff and merge** (planned, on its own feature branch today, not on this branch): processors are ordinary nodes inside a Group, which that merge is planned to recurse into. One node per prim for transforms and values means two artists editing different prims merge cleanly as node additions. Two sides editing the same toggle list conflict as one string value. A set-merge handler for path-list knobs, if the merge lets native nodes register their own handlers as planned, would remove that conflict; it is a candidate follow-up. Processors get readable names from kind and prim leaf (`Move_Box1`, `Hide1`) so the readable diff says what each edit is.
- **Live sessions:** scope edits are graph operations like any other. Two peers may find nothing and each create a processor for the same prim; both nodes survive, the later one in the chain wins, and find keeps choosing it, so nothing is lost and a duplicate can be deleted by hand. One step per gesture is one entry on the peer's own undo stack.

### Overridden-downstream warning

After a gesture, a worker job reads the viewed node's stage under the stage lock (as the inspector does) and calls `SceneOps::getPropertyOpinions` for the edited property at the current frame. For active, which is metadata, `getPrimOpinions` is not enough: it returns every prim spec, strongest first, with no field information, and the strongest spec may author only a kind or a transform. Active needs a field-aware variant that keeps only the prim specs holding the active field (`SdfPrimSpec::HasActive`). Each `SceneOpinion` names its `owner` node. If the strongest opinion for the property, or for active the strongest spec holding it, is owned by a node downstream of the scope, the edit is overridden: the viewer and the inspector name that node. For a transform the property is `xformOpOrder`: the edit is overridden when a downstream node authored an order that drops the processor's op, as a Replace-mode USDEditTransform does. The check never blocks the UI thread and never loads a payload; an unloaded branch gives "unknown", not "overridden".

### Instances and unloaded payloads

- **No authoring inside instance proxies.** The transform widget already drops instance proxies and prims in prototypes (`SceneTransformWidget.cpp`, `IsInstanceProxy`, `IsInPrototype`). Inspector edits and toggles on such a prim are refused with a message naming the instance root. The instance root itself is an ordinary prim and can be moved, hidden or deactivated. Making it non-instanceable is a separate, explicit act (USDConfigurePrim's Instanceable).
- **Never load a payload to make an edit.** Plain paths author without loading. Prims inside an unloaded payload are not on the viewer stage, so they cannot be picked; the payload's own prim can be edited. The orphan and override checks treat unloaded branches as unknown.

### Handle drags outside the policy, and the open node

- `commitOpHandleDrag` edits the USDEditTransform whose panel is open, and `writeGeoDrag` edits the geometry node whose handles are drawn. Both target a node the user chose explicitly, so they keep doing so with a scope current. A scope processor whose panel is open is edited by its own handles like any USDEditTransform. The one creating branch, `geoDragCreates` with `createGeoTransformAfter`, works on the geometry chain, which a scene scope does not sit on. Moving it into a scope is out of scope for this design and for every follow-up below; geometry-chain scopes would need their own design.
- `createEditNode` opens the new node's settings panel (`openSettingsPanel`) so that the next drag finds it as the open node. Scope find-or-create matches by prim and does not need the panel; a drag of several prims would open one panel per prim. Scope creations therefore do not open panels. How this sits beside the Open Edit policy depends on question 4 in "Open questions".

### Summary per edit kind

| Edit kind | Processor | Find-or-create rule | Undo |
| --- | --- | --- | --- |
| Transform drag | USDEditTransform, Append mode, one plain path | The enabled Append-mode USDEditTransform in the scope whose pattern is exactly the mapped path, else a new one before the Output. One per prim; a drag of several prims acquires one each. | One step `Move <prim>`: creations, reconnects and knob edits; keys at the frame only for animated dimensions. |
| Inspector value | USDSetAttribute, one plain path, the attribute's name and type | The enabled USDSetAttribute with that exact path, attribute name and Primvar flag, else a new one before the Output. `visibility` goes through the visibility toggle rules. Types outside its list and relationships are refused. | One step `Set <attribute> on <prim>`: creation and the value (keyed if the value knob is animated). |
| Visibility toggle | USDPrune Hide (hide); USDSetAttribute `visibility` = `inherited` (unhide of a prim hidden upstream) | One growing node of each per scope (Prune Unselected off, plain absolute paths only), one sorted, space-separated path list. Hide removes the path from the unhide list or adds it to the Hide list; unhide does the reverse. A list left empty deletes its node. Unhide under an invisible ancestor is refused. | One step `Hide <prim>` / `Unhide <prim>`, including a node created or deleted. Not animatable. |
| Active toggle | USDPrune Deactivate (deactivate); USDConfigurePrim Active on (reactivate of a prim deactivated upstream) | Same as visibility with the Deactivate and reactivate lists. Where a reactivate starts is question 6. | One step `Deactivate <prim>` / `Activate <prim>`. Not animatable. |

## Open questions

None of these is decided. Every rule in "Proposed model" takes the scope as an input (`acquire...(scope, path, ...)`), so the answers to questions 1 to 4 change how the scope is picked and what happens around it, not the find-or-create rules. Question 5 does change the transform find rule and the per-prim keying and reset rules, and question 6 changes where a reactivate gesture starts. Where the model's own reasoning points one way, a "Leaning" line says so; it is for the user to confirm or reject. The examples use a script with a Stage branch (`USDRead1` → `EditScope1` → `USDRender1`) and a Lookdev branch (`USDRead2` → `EditScope2` → `USDLight1`).

### 1. One scope per script, or several with a current one

**A. One scope per script.** Creating a second one is refused with a message naming the existing scope, in the node graph and in Python. Ignoring the second silently is not offered: the user would see a scope that takes no edits and get no reason.

- You see: one `EditScope1` in the graph. Every hide, drag and inspector edit lands there; there is nothing to choose.
- Pros: nothing to choose and no chooser UI; the scope is the single record of interactive edits for the script.
- Cons: a script with two branches can have the scope on only one of them, so every edit viewed on the other branch hits question 3. A scope cannot be kept per shot, per asset or per artist.
- Implications: code needs a creation check (in the node and in Python) and a lookup "the script's scope". Question 2 reduces to on or off. The follow-up chooser milestone shrinks to a toggle. Users who want separate edit records split them by hand afterwards.

**B. Several scopes, one current.**

- You see: `EditScope1` on the Stage branch and `EditScope2` on the Lookdev branch; edits go to whichever is current (question 2).
- Pros: each branch, shot or artist keeps its own edits, which also keeps merges and live-session edits apart. Matches the reference's proven shape.
- Cons: the user has to know which scope is current; an edit can land in the "wrong" one.
- Implications: needs question 2 answered and a visible indicator of the current scope. The chooser becomes its own follow-up milestone. The upstream search (connections only, see "The scope node") lists candidates.

### 2. How the current scope is chosen

Only matters under 1B. Options can be combined; the reference combines B (a default) with A (a per-viewer override), and lists only scopes upstream of the viewed node.

**A. A per-viewer chooser.** A menu in each viewer's toolbar: the scopes upstream of the viewed node, plus None.

- You see: `Scope: EditScope1 ▾` in the viewer's toolbar. A second viewer on the Lookdev branch shows `Scope: EditScope2 ▾`.
- Pros: explicit and always visible where the edit is made; two viewers on two branches each edit their own scope; None is an obvious way out.
- Cons: one more control per viewer; a new viewer starts at None (or a default) until set. The Scene Graph panel and the inspector must follow the scope of the viewer they track.
- Implications: per-viewer state in `ViewerTab` and the viewer's saved settings (a sub-choice: save it with the project layout or not). When the viewed node changes, a choice that is no longer upstream has to be cleared or shown as unavailable (question 3).

**B. A project-wide setting.** One current scope for the whole project, set from a menu or a project knob.

- You see: `Edit > Edit Scope > EditScope1`. Every viewer, panel and inspector edits `EditScope1`.
- Pros: set once; saved with the project, so it is still current on reopen.
- Cons: a viewer on the Lookdev branch still targets `EditScope1`, so it hits question 3 until the user switches. If it is a project knob, changing it shows up in graph diffs and is shared in live sessions, so two peers on different branches keep switching it under each other.
- Implications: either a project knob (diffed, shared, saved) or per-user GUI state (not shared); the live-session behaviour depends on which. Simplest code of the explicit options.

**C. The scope whose settings panel is open.**

- You see: open `EditScope1`'s panel and hide a prim: the Hide node lands in `EditScope1`. Close the panel and the same shortcut goes back to the no-scope behaviour.
- Pros: no new UI; it extends today's Open Edit Node idea (`openEditNode` in the transform context) to the scope.
- Cons: implicit; closing a panel or opening another Group's panel silently changes where edits go. Opening a processor's panel inside the scope (to tweak it) must still count as "scope open", or the scope switches off mid-task.
- Implications: reads the open panel on each gesture; nothing saved. The per-gesture feedback (which scope took the edit) matters more here than in A or B.

**D. The nearest scope upstream of the viewed node, automatically.**

- You see: view `USDRender1` and edits go to `EditScope1`; view `USDLight1` and they go to `EditScope2`, with no setting touched.
- Pros: zero setup; never targets a scope off the viewed branch, so question 3 cannot arise.
- Cons: adding or rewiring a scope silently changes where edits go; a scope farther upstream (for example a shared asset scope before a shot scope) cannot be chosen; opting out needs a separate None switch.
- Implications: one connection walk per gesture (cheap, UI thread). Fits well as the default under A ("follow nearest" until the user picks one).

### 3. When the current scope is not upstream of the viewed node

Arises under 1A, 2A when the viewed node changes, 2B and 2C; not under 2D, nor under a chooser that only lists upstream scopes and clears a stale choice. The edit's prim path cannot be mapped to the scope (see "Find-or-create rules"), because the viewed node's history does not contain it.

**A. Refuse with a message.**

- You see: hiding `/World/Box` while viewing `USDLight1` with `EditScope1` current: nothing changes, and the viewer says "EditScope1 is not upstream of USDLight1: pick a scope on this branch or set the scope to None."
- Pros: no edit lands where it cannot be seen or checked; the override warning always has a history to read. Same rule the model already uses for a prim made downstream of the scope.
- Cons: blocks the gesture; switching branches means switching scopes first.
- Implications: needs a message surface in the viewer, the Scene Graph panel and the inspector (shared by every refusal in the model). The chooser shows the scope as unavailable.

**B. Fall back to the transform-target preference.**

- You see: dragging `/World/Box` while viewing `USDLight1` edits as today (Owner, Else Edit Node), and the viewer notes "Scope not upstream: using the preference."
- Pros: transform drags never block; the behaviour off-branch is the one users already know.
- Cons: only transform drags have a preference. Hide, active and inspector edits have no non-scope path, so they still need A or C. The scope stops being the full record of the user's edits without the user acting.
- Implications: keeps `SceneTransformPolicyTarget::commit` as the off-branch path; the follow-up toggles and inspector milestones still need their own answer. Ties into question 4.

**C. Edit anyway, unseen.**

- You see: hiding `/World/Box` while viewing `USDLight1` adds `/World/Box` to `EditScope1`'s Hide node; the Lookdev viewer does not change. Viewing `USDRender1` later shows it hidden.
- Pros: lets an artist author into a scope that feeds another output, for example preparing the Stage branch while looking at Lookdev.
- Cons: the user sees nothing happen; the path is written unmapped, so if the branches name the prim differently the wrong prim (or none) is edited; the override warning cannot run.
- Implications: the processor rules run on an unmapped path and skip the override check. Needs a message anyway ("edited EditScope1, not visible here"), which is close to A's cost.

Leaning: A. The model already refuses edits it cannot map or verify, and an unseen edit conflicts with the override warning's purpose. For the user to confirm or reject.

### 4. Whether the scope replaces or joins the transform-target preference

Today `Settings::Viewer3DTransformTargetEnum` (Preferences > Viewer > Viewer 3D Transform Target, an app-wide user setting, not a project one) picks Owner, Else Edit Node; Open Edit Node; or Always Edit Node. It governs transform drags only. In every option below, handles of a node whose panel is open (`commitOpHandleDrag`) and geometry handles (`writeGeoDrag`) keep editing that node, as in "Handle drags outside the policy, and the open node".

**A. Replace while a scope is current.** With a scope current, every drag goes to scope processors; the preference applies only when the scope is None.

- You see: with `EditScope1` current, dragging the camera made by `USDCamera1` creates `Move_camera` in the scope instead of changing `USDCamera1`'s Translate.
- Pros: one rule: with a scope current, the scope holds every interactive edit. Easy to explain and to diff.
- Cons: dragging no longer adjusts the node that made a prim while a scope is current; an animated camera gets an Append op on top instead of a new key on its own curve.
- Implications: a new `SceneTransformTarget` for the scope, chosen by `ViewerTab`; `commit` unchanged. The preference stays as it is for None. The chooser follow-up must make None quick to reach.

**B. Join as a fourth preference value, "Edit Scope".**

- You see: the preference menu lists Owner, Else Edit Node / Open Edit Node / Always Edit Node / Edit Scope.
- Pros: one setting for where drags go; familiar place.
- Cons: the preference is per user and app-wide, while the current scope is per viewer or per project, so the two must agree before drags go into the scope. Hide, active and inspector edits are not governed by the preference, so they follow the scope while drags may not: one gesture lands in the scope and the next does not.
- Implications: the enum grows one value and `commit` gets a branch for it. Question 3's fallback (B) has no meaning when the preference itself is "Edit Scope".

**C. Owner first, scope for the rest.** A prim with an owner node in the viewed branch is edited on that node's knobs; prims without one get scope processors instead of the new USDEditTransform `createEditNode` inserts after the viewed node today.

- You see: dragging the camera edits `USDCamera1`'s Translate (with a key if it is animated); dragging a prim from a referenced asset creates `Move_Box1` in `EditScope1`.
- Pros: keeps direct editing of nodes the user built; no stray USDEditTransform after the viewed node; the scope collects only edits that had no other home.
- Cons: a mixed selection splits across owner nodes and the scope in one drag; the scope is not the full record of drags, so a diff of the scope does not show every interactive change.
- Implications: the scope replaces `createEditNode` as Owner's fallback; Open Edit Node and Always Edit Node need their own answer (A or B for them). The owner search is unchanged.

### 5. Transforms of several prims: one processor per prim, or one per selection

The model proposes one USDEditTransform per prim (see "Pattern growth or one node per prim"). Toggles stay one growing node per kind either way.

**A. One processor per prim.**

- You see: dragging 3 selected prims adds `Move_Box1`, `Move_Box2`, `Move_Box3` to the scope.
- Pros: each prim moves exactly by the drag in its own frame; each can be keyed, reset or merged on its own; a later drag of one prim touches only its node.
- Cons: a drag of 200 prims adds 200 nodes, cluttering the scope and lengthening upstream walks.
- Implications: the find rule is exact text match on one path; a test-only prototype showed a second prim gets its own processor.

**B. One processor per selection**, reused while the same set is dragged (as Always Edit Node does with `matchesExactly`).

- You see: dragging the 3 prims adds one `Move_Box1` whose pattern lists all three.
- Pros: one node per gesture group, few nodes for large selections; moving the group again edits the same node.
- Cons: the delta is solved in one prim's op space, so prims whose frames differ do not move by the same world delta; dragging one of the three later must add a second node on top, so edits stack and are harder to read and merge.
- Implications: find matches a whole path set; the per-prim keying and reset rules no longer hold per prim.

Leaning: A, for the exactness reasons the model gives. For the user to confirm or reject.

### 6. Where a reactivate gesture starts

A deactivated prim has no row in the Scene Graph panel (`childPredicate` keeps only active prims) and is not drawn, so it cannot be picked. That holds for a prim in the scope's own Deactivate list and for one deactivated upstream. The Scene Graph filter can already match inactive prims (`{active:false}`, panel filter only) and selects the matches, but they have no rows to show the selection on. Options can be combined.

**A. A panel option to show inactive prims.** A Scene Graph panel toggle lists inactive prims as greyed rows; their row menu offers Activate.

- You see: turn on Show Inactive, `/World/Box` appears greyed; right-click, Activate.
- Pros: reactivate starts where deactivate did; reaches prims deactivated upstream as well as in the scope; the user sees what is inactive.
- Cons: an inactive prim composes no children, so it shows as a leaf; a selected inactive row has nothing to highlight in the viewer.
- Implications: a second predicate beside `childPredicate`, used by the panel only (the breadcrumb bar, the prim list popup and `SceneViewport` also call `childPredicate` and keep it); viewer selection sync must accept paths with no drawn prim.

**B. A list of the scope's deactivated paths.** The scope's settings panel lists the paths in its Deactivate list, each with Activate.

- You see: open `EditScope1`'s panel: Deactivated: `/World/Box` [Activate].
- Pros: reads knob text only, no change to the Scene Graph panel; sits with the orphaned-edit list in the scope's panel.
- Cons: reaches only prims deactivated in this scope; a prim deactivated upstream (the USDConfigurePrim case) needs another entry point; away from where the user deactivated.
- Implications: needs the scope's own panel, which favours the Group subclass; a prim deactivated upstream stays unreachable unless combined with A or C.

**C. Reactivate by path.** An Activate bulk button applies to the filter's matches, so `{active:false}` or a typed path reaches the prim.

- You see: type `/World/Box` or `//{active:false}` in the filter, press Activate.
- Pros: reuses the existing filter; reaches upstream deactivations; no new panel mode.
- Cons: hidden; the user acts on matches no row shows; typing paths is slow.
- Implications: the bulk command reads the filter's match list, not the selected rows; the refusal and override messages need a surface without a row.

## Prototype findings

A test-only prototype built a Group as a scope between a camera and a merge, with a find-or-create helper that walks the chain from the Output, and drove it through the same edit and undo-history calls the gizmo path uses. It has been removed; its five cases all passed in a remote run.

**What passed**

- An empty scope (Input wired straight to Output) is skipped by `Node::getInput` and found by `getRealInput` or by the containing-group check, as "The scope node" says.
- Acquiring a processor for a prim moves that prim downstream of the scope. A second acquire for the same prim returns the same node. A second prim gets its own USDEditTransform.
- The scope round-trips through a project save with its processor and its values.
- A space-separated Prim Pattern is a union of its paths.

**What it found**

- **(a) A newline in a prim pattern ends it silently.** The text after the newline is ignored without an error. Paths are therefore written space-separated (see "Pattern growth or one node per prim"). The newline behaviour is tracked separately and is not part of this design.
- **(b) One undo cannot remove a node a gesture created without the node graph.** The existing node creation and reconnect undo commands need the GUI node graph. In a history without it, undo resets the knob values but leaves the created node wired in, and the next gesture then creates a second processor. The scope needs a graph-free undo command that records a created or deleted node and the connections around it and reverses both. The same command serves scripting and live sessions, which have no node graph either. Without it, "one undo step per gesture" in "Writing an edit" does not hold.
- **(c) Two ways to match processors.** Walking the chain from the Output gives "last wins" directly: the first matching node met is the strongest. Scanning every child of the scope would also count unconnected, hand-placed nodes, which have no effect on the output, and needs a separate rule to order several matches. The model uses the chain walk: "Find-or-create rules" states it, and a node that is not connected into the chain is not an edit in effect and is not found.

## Follow-up milestones

These are text for the user to turn into board rows once the open questions are answered. Question numbers refer to "Open questions". Each entry gives intent, dependencies and the questions it waits on.

1. **Edit Scope Node.** Intent: the Group subclass with its own plugin ID and the acquire functions for transforms (chain walk, find-or-create, the transform acquire rule chosen in question 5, readable names). Dependencies: none on other follow-ups; builds on the existing USDEditTransform and Group machinery. Waits on: question 1 (one scope or several), and question 5 for the transform rule.
2. **Graph-Free Create-Or-Delete-And-Reconnect Undo Command.** Intent: an undo command, usable inside one `UndoHistory` step with no GUI node graph, that creates or deletes a node, reconnects around it and reverses both; deletion serves a toggle list left empty. Dependencies: none. Waits on: none. It can be built first and benefits scripting and live sessions on its own.
3. **Gizmo Drags Into The Scope.** Intent: route `SceneTransformPolicyTarget` commits, Key Transform and pivot edits into scope processors, one undo step per drag. Dependencies: the Edit Scope Node and the graph-free undo command (1, 2). Waits on: questions 1, 3, 4 and 5 (and 2 if the chooser exists).
4. **Scene Graph Visibility And Active Toggles.** Intent: hide, unhide, deactivate and reactivate from the Scene Graph panel as USDPrune, USDSetAttribute and USDConfigurePrim edits in the scope, with the disjoint-list rules and the reactivate entry point. Dependencies: the Edit Scope Node and the graph-free undo command (1, 2); the existing Scene Graph panel row menu. Waits on: questions 1, 3 and 6 (and 2 if the chooser exists).
5. **Inspector Value Edits.** Intent: make inspector cells editable through USDSetAttribute processors in the scope, with refusals for unsupported types, relationships and instance proxies. Dependencies: the Edit Scope Node and the graph-free undo command (1, 2); the existing prim inspector, which is read-only today. Waits on: questions 1 and 3 (and 2 if the chooser exists).
6. **Scope Chooser UI.** Intent: the per-viewer menu of upstream scopes, plus None, and the indication of the current scope. Dependencies: the Edit Scope Node (1); only useful with at least one of 3, 4 or 5. Waits on: questions 1, 2 and 3 (not needed if question 1 is decided as a single scope).
7. **Overridden-Downstream Warning.** Intent: after a scope edit, report when a node downstream of the scope holds a stronger opinion, naming it, without blocking the UI or loading payloads. Dependencies: the Edit Scope Node (1) and at least one edit path (3, 4 or 5) to show it on; the existing `SceneOps::getPropertyOpinions`, and a field-aware variant of `getPrimOpinions` that keeps only prim specs holding the active field (`SdfPrimSpec::HasActive`), which this milestone adds. Waits on: none.
8. **Set-Merge For Path Lists.** Intent: a graph-merge handler (registered by the native nodes) that merges space-separated path-list knobs as sets, so two sides editing the same toggle list do not conflict. Dependencies: the planned graph diff and merge, on its own feature branch today, landing first; it pays off with the toggles milestone (4) but does not require it. Waits on: none.
9. **Orphaned Edit Retarget And Clear.** Intent: list in the scope's panel the processors whose prim no longer exists (unknown under an unloaded payload is not listed), and let the user retarget one to another path or clear it. Dependencies: the Edit Scope Node and the graph-free undo command (1, 2, for clear). Waits on: none.
