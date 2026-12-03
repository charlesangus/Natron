# M612 - USDGeoModify Node

A scene node that edits USD prims in place with native geometry nodes, modelled on the reference app's SOP Modify:
- **Outside**, it takes a Scene input and a **Primitives** pattern (the existing prim-path picker, `KnobString::setPrimPathHint(Pattern)`), and outputs the input scene with those prims edited.
- **Inside** is a group (M159 - Kind-Agnostic Groups): its input node yields the matched prims as native geometry through USDToGeo with M611 - USDToGeo Source Controls; you add any geometry nodes; its output goes through GeoToUSD with M609 - GeoToUSD Path And Placement and M610 - GeoToUSD Attribute And Material Controls in Overlay mode.
- **On the way out**, the result is authored as overs at the original paths. The prims keep their place in the hierarchy, their parents' xforms, their bindings and every property the edit did not touch. Prims whose geometry was deleted inside are deactivated (toggle, default on). New geometry with a relative path goes beside its source prim, and geometry with no source goes under Path Prefix.
- **While you are inside**, the 3D viewer shows the rest of the stage as context (toggle, default on).

Registered in the `PLUGIN_GROUP_USD_*` Edit submenu (PLAN.md context, M520 - USD Toolbar Category And Submenus). Ships on its own under E9 - USD And 3D.

## Scope

**In:**
- Node USDGeoModify (Edit submenu): input Scene, a dive-in group with fixed Input and Output nodes.
- Outside knobs, labels matching script names:
  - `primitives` (pattern);
  - `unpackToPolygons` (off: packed, so point edits move whole prims, as in the reference);
  - the import options re-exposed from the inner USDToGeo (`importPrimvars`, `importAttributes`, `timeSample`, `applyInverseUsdTransform` on);
  - `topologyAttributes` (default Animated), re-exposed from the inner GeoToUSD;
  - `deactivateRemovedPrimitives` (on);
  - `pathPrefix` (default `/<node name>`);
  - `showStageInGeometry` (on).
- The inner GeoToUSD is fixed to Overlay with Adjust Transforms For Input Hierarchy on. Relative paths resolve against the source prim's parent; absolute paths are used as written.
- Viewer: while a node inside is viewed, the unmatched input stage draws as non-selectable context, cameras stay usable for look-through, and the edited geometry gets the full geometry display (markers, picking).
- Creation from a scene selection fills `primitives` (as M575 - USD Restructure And Graft does for its pattern).
- Docs `Engine/Nodes/Scene/docs/USDGeoModify.md`, gtests, an Xvfb GUI script and a params→knob audit.

**Out:**
- Layer breaks ("Perform Layer Break Before Import"): F27 - USD Layer Authoring owns layer breaks.
- Editing several unrelated stages; one Scene input only; no milestone.

**Edge cases:**
- Pattern matches nothing: the output is the input unchanged, and the node message says no prims matched.
- Topology changed inside with Topology Attributes None: the node warns that the counts don't match (M610's warning).
- A matched prim is an instance proxy: it is read through its prototype and edited as an over on the instance prim when the edit changes nothing but its xform. Other edits warn that instance proxies can't be overridden, and leave the instance untouched.
- New geometry whose relative path collides with an existing sibling: suffixed `_0`, `_1` (M609's rule).
- Deleting every prim's geometry with `deactivateRemovedPrimitives` off: the output equals the input.

**Assumptions:**
- Unconfirmed: a Group subclass whose fixed Input/Output nodes are kind-converting (scene in, geometry inside, scene out) fits M159 - Kind-Agnostic Groups' model without new group plumbing.
- Unconfirmed: "beside its source" is decided from a source-path attribute that survives the geometry ops (M611's `pathAttribute`). Primitives with no source path go under `pathPrefix`.

## Phase 612.1: Node

- [x] M612.P1.T1 — Group node with scene-to-geometry Input and geometry-to-scene Output
  - files: new `Engine/Nodes/Scene/USDGeoModify.{h,cpp,reg.inc}`, `Engine/NodeGroup.{h,cpp}` (only if a hook is missing), `Engine/Nodes/Geometry/USDToGeo.h`, `Engine/Nodes/Geometry/GeoToUSD.h`, `Engine/CMakeLists.txt`, `Tests/Scene/USDGeoModify_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: Subclass the group node, which is kind-agnostic since M159. The inner Input node wraps a USDToGeo on the group's Scene input, with `primPattern` linked to the outer `primitives`. The inner Output wraps a GeoToUSD whose Scene input is the outer Scene input, fixed to Overlay with Adjust Transforms For Input Hierarchy on. The output scene is the input plus GeoToUSD's layer. Re-expose the listed knobs as links on the outer node. Register in the Edit submenu.
  - verify: gtest: a USDGeoModify with no inner nodes outputs a stage equal to its input (round trip, as in `GeoRoundTrip_Test`); with a GeoTransform inside moving +1 in X, the matched prim's points move and its parent xform and material binding are unchanged.
  - size: L
- [x] M612.P1.T2 — Removed prims and new geometry placement
  - files: `Engine/Nodes/Scene/USDGeoModify.cpp`, `Engine/Nodes/Geometry/GeoUsdConvert.cpp`, `Tests/Scene/USDGeoModify_Test.cpp`
  - approach: After the inner cook, compare the matched set with the paths present in the output detail. With `deactivateRemovedPrimitives`, author `active=false` overs on the missing ones. For partitions with relative paths, resolve each against its source prim's parent, taken from the primitive's source-path attribute. With no source, use `pathPrefix`.
  - verify: gtest: GeoDelete of one of two matched prims deactivates it (and leaves it alone with the toggle off); a GeoScatter whose points keep the source path lands beside the source prim; a GeoPrimitive with no path lands under `/<node name>`.
  - size: M
- [x] M612.P1.T3 — Stage context in the viewer while inside
  - files: `Gui/SceneViewport.cpp`, `Gui/GeoDisplay.{h,cpp}`, `Gui/ViewerTab.cpp`, `Engine/Nodes/Scene/USDGeoModify.cpp`
  - approach: When the viewed node is inside a USDGeoModify with `showStageInGeometry` on, the 3D view also loads the group's input stage with the matched prims hidden (a session-layer deactivation in the viewer's private layer). It is non-selectable, drawn as context, and its cameras are offered in Look Through. The geometry display and picking stay on the viewed detail.
  - verify: Xvfb script `Tests/gui/m612_usdgeomodify.py`: dive in, view the inner GeoTransform; the rest of the stage draws, a scene camera is listed in Look Through, and clicking a context prim selects nothing.
  - size: M
- [x] M612.P1.T4 — Create from selection, docs and the params→knob audit
  - files: `Engine/Nodes/Scene/USDGeoModify.cpp`, `Gui/SceneSelectionActions.cpp`, `Engine/Nodes/Scene/docs/USDGeoModify.md`, `Tests/gui/m612_usdgeomodify.py`, this file's `## Decisions`
  - approach: Creating the node with prims selected in the viewer fills `primitives`, using the same hook as USDRestructure (M575). Write the docs without naming other applications. Audit every control of the reference SOP Modify (`.local/docs/houdini/nodes/lop/sopmodify.md`) as In or Out with a reason, and record the audit in `## Decisions`.
  - verify: the GUI script creates the node from a selection, dives in, adds a GeoTransform through the handle, and checks the output prim moved at its original path.
  - size: M

**Verification gate:** CI green; release gate green with `--gui` running `Tests/gui/m612_usdgeomodify.py`; `USDGeoModify_Test` and `GeoRoundTrip_Test` pass; the params→knob audit has no gaps; screenshots of the inside view with stage context are shared one file per screenshot and approved by the user before sign-off.

## Decisions
- 2026-11-25 — A dedicated in-place edit node built on the GeoToUSD/USDToGeo controls, which stay available for manual chains (user, grill).
- 2026-11-25 — Prims whose geometry is removed inside are deactivated, under a toggle that defaults on (user, grill).
- 2026-11-25 — New geometry with a relative or empty path goes beside its source prim, and under Path Prefix when it has no source (user, grill).
- 2026-11-25 — While inside, the rest of the stage shows as non-selectable context, under a toggle that defaults on (user, grill).
- 2026-12-01 — P1.T4 params→knob audit against the reference SOP Modify (`lop/sopmodify.md`), implementer. "Outer" is a knob on USDGeoModify, linked to the inner node's knob. "Inside" is a control left on the fixed inner Input (USDToGeo) or Output (GeoToUSD), reachable by going inside; the outer node re-exposes only the controls this milestone's Scope lists.
  - Primitives — In, outer `primitives` (pattern), linked to Input `primPattern`. Filled by creation from a scene selection through the plugin's prim-path knob.
  - Unpack USD Primitives to Polygons — In, outer `unpackToPolygons`, default off, linked to Input `unpack`.
  - Import Primvars, Import Attributes — In, outer `importPrimvars` (`*`) and `importAttributes` (blank), linked to Input.
  - Time Sample — In, outer `timeSample`, default Animated, linked to Input.
  - Apply Inverse USD Transform to Unpacked Geometry — In, outer `applyInverseUsdTransform`, default on (the Input's own default stays off).
  - Topology Attributes — In, outer `topologyAttributes`, default Animated, linked to Output.
  - Import Path Prefix — In, outer `pathPrefix`, default `/<node name>`, follows renames, linked to Output.
  - Show LOP Stage in SOPs — In, outer `showStageInGeometry`, default on. Its viewer behaviour (P1.T3) is implemented (M612.P1.T3).
  - Deactivate removed prims — In, outer `deactivateRemovedPrimitives`, default on (a user decision above, no reference control).
  - Path Attribute, Name Attribute, Static Import Frame, Traversal, Pivot Location, Purpose, Import Inherited Primvars, Non-transforming Primvars, Translate ST primvar to UV — In, inside on the Input (`pathAttribute`, `nameAttribute`, `importFrame`, `traversal`, `pivotLocation`, `purpose`, `importInheritedPrimvars`, `nonTransformingPrimvars`, `translateStToUv`). Import Frame (animated) is folded into Animated as in M611 - USDToGeo Source Controls.
  - Create Path Attribute, Create Name Attribute (unpack) — Folded into the Input's `pathAttribute`/`nameAttribute`, which apply packed or unpacked.
  - Display As, Transfer Attributes — Out, as in M611 - USDToGeo Source Controls: packed primitives draw from their bounds, and each read is fresh.
  - Perform Layer Break Before Import — Out: F27 - USD Layer Authoring owns layer breaks (milestone Out).
  - Load As Reference, Sublayer Style, Reference Type, Reference Primitive, Reference Primitive Path, Make Instanceable, Bind Materials, Parent Primitive Kind, Parent Primitive Type, Import Group, Import Group Type, Packed USD Primitives, Packed Primitives, Define Only Leaf Primitives, Kind Authoring, Path Attributes, Prefix Absolute Paths, Use XformCommonAPI, Treat Polygons as Subdivision Surfaces, Subdivision Group, Reverse Polygon Vertex Ordering, Set Missing Widths, Author Time Samples, Set Default Primitive, Attributes, Indexed Attributes, Import as Single Element Array, Import as Single Value, Boolean Attributes, Asset Path Attributes, Relationship Attributes, Set Default Values, Subset Attributes, Prefix Subsets with Attribute Name, Subset Groups, USD Custom Attributes, Translate UV Attribute to ST — In, inside on the Output under the GeoToUSD knob of the same name (M609/M610 audits).
  - Other Primitives, Adjust Transforms for Input Hierarchy — In, fixed on the Output to Overlay and on (milestone Scope); left editable inside.
  - Primitive Path — Out: the edit writes at the matched prims' own paths; new geometry goes beside its source or under `pathPrefix`.
  - Layer Save Path — Out: the USD writer decides where layers are saved (as in M609).
  - Unsigned 32-bit Attributes, Unsigned 64-bit Attributes — Out: geometry attributes store only signed integers, floats and strings, so there is nothing to tag as unsigned.
  - Agents, NURBS Curves, NURBS Surfaces, Import HeightFields as Mesh, Capture Weights — Out, as in M609: Natron geometry has no such primitives and no skinning.
  - The per-control Enable toggles — Out, as in M609: knobs can be expression-driven.
- 2026-12-01 — T3 design (user): while inside, the edited geometry replaces the stage prims it came from in place — the viewer stacks the group's input stage under the geometry converted exactly as the inner Output does (overlay, adjust transforms, input stage as input scene), not under a prefix or as a second stage. Evaluated in `ViewerInstance::evaluateGeometryInput`; context prims are unpickable.
- 2026-12-01 — T3 follow-ups (fe36fba82d): context evaluation checks the viewer's abort between composition and capture; context layers are kept while any payload still composes them; held frames carry their whole payload so playback shows a consistent frame; the context stage uses the viewer's recorded load set. Known limit: a context prim in front of an edited prim blocks the click (the pick API returns only the nearest hit; excluding context prims from the pick pass would change the renderer).
- 2026-12-01 — Review round 1 (77b073b721): instance proxies follow the Scope edge case (transform-only overs on the instance, deletes never deactivate an instance, first proxy wins, the instance's own edit wins; warnings name them); placement suffixes and beside-source placement per the 2026-11-25 decision; every context-affecting knob refreshes viewers inside; previewEdit no longer converts twice; the enter-group button shows for any group with a user-visible subgraph. Deferred: driving GeoTransform through its viewer handle in the GUI script — the handle (M604 - GeoTransform Viewer Handles) is on F40, not F42; the script sets translate through the knob until F40 lands.
- 2026-12-01 — Review round 2 + F42 merge (d6d9159083): suffixes check the input stage's existing children; edits target the outermost non-proxy instance; an instance moves only when all its proxies agree; outer Promote Constants control linked to the Input (audit: added); in-place edits write a value that was constant and still uniform back as constant.
- 2026-12-03 — Set aside (user, F42 UAT round 1): "the modify node is confusing … needs a rethink/redesign, let's revisit it if a specific need comes up in real usage". USDGeoModify is removed from F42; shared GeoToUSD/USDToGeo changes stay. No redesign milestone until a concrete need appears.
