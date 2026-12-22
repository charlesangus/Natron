# M524 - Vertical Node Style

Add a third node draw style, Vertical, in the manner of Houdini's SOP networks: a compact body with the name beside it, inputs entering from the top, output leaving from the bottom, and chains growing downward. It joins Classic (M351 - Shader Graph Presentation's `RadialLayout`, today's look) and Ports (M351's `PortListLayout`/`PortNodeGui`, inputs left, named outputs right). It is a new `ConnectorLayout` (`VerticalLayout`) plus a `VerticalNodeGui`, so the one `Edge` class keeps taking endpoints and tangents from each end's layout (`PLAN/DECISIONS/2026-11-17-generic-port-networks.md`). The style is chosen per node family in preferences — Image, USD and Geometry — with Geometry defaulting to Vertical; port networks inside builders stay Ports only. Depends on M351 - Shader Graph Presentation (F2 - Native Shader Networks) and M522 - Geometry Toolbar Category (F15 - Native Geometry), so both Features land first; the user chose to wait for them rather than split the connector refactor out (2026-11-22). Houdini's network docs are in `.local/docs/houdini/network/` (`flags.md`, `wire.md`, `organize.md`, `options.md`); never mention Houdini in code, docs or tooltips.

## Scope

**In:**
- `VerticalLayout`: inputs as connectors along the top edge in input order; mask inputs enter from the right edge; output(s) along the bottom; body widens to fit connectors at a minimum spacing; variadic nodes always show one spare connector at the end.
- `VerticalNodeGui`: compact rounded body (about 80x24) with the plugin icon inside; name and the one-line info label to the right of the body; error and warning text beside the body under the name/label; today's state indicators (disabled, rendering, preview…) on the body as in Classic.
- Connector names shown on hover and while dragging a pipe near a connector.
- Node Graph preference `pipeShape` ("Pipe Shape": Straight / Bezier, default Bezier) for pipes touching a non-Classic node; bezier tangents from each end's layout. Classic↔Classic pipes stay straight.
- Preferences `imageNodeStyle` ("Image Node Style"), `usdNodeStyle` ("USD Node Style"), `geometryNodeStyle` ("Geometry Node Style"), each Classic / Ports / Vertical; defaults Classic, Classic, Vertical. Family from the node's domain category (`eNodeCategoryUsd3D` → USD, `eNodeCategoryNative3D` → Geometry, the rest → Image).
- Classic families in Ports style: a `PortListLayout` built from the node's inputs and its single output.
- Changing a style preference restyles every open graph live; node positions are untouched; style is not saved in projects.
- All main-graph gestures on Vertical and Ports nodes and on mixed pipes: drag-connect, kiss connect, shake disconnect, insert and splice by dropping on a pipe, Dots, bend points, selection, copy and paste.
- Auto-placement: a new node in Vertical style goes below its input, and downstream nodes below it.

**Out:**
- Vertical style for port networks inside builders: none; they stay Ports (user, 2026-11-22).
- Clickable side flags (bypass/display strips): none; existing indicators are reused (user, 2026-11-22).
- Per-node style overrides and a global default style: none (user, 2026-11-22: per family only).
- Re-spacing node positions when the style changes: none.
- Pipe width and stub lengths: M521 - Easier Pipe Grabbing (honoured here, not changed).
- Port groups and folding: M516 - Port Groups And Folding, Ports nodes in builders only.

**Edge cases:**
- Mixed pipes (Classic → Vertical, Vertical → Ports): each end uses its own layout's anchor and tangent; a Classic end's tangent is its radial direction.
- Bend points on a bezier pipe: the pipe is drawn as one bezier per segment through the bend points, tangents continuous at each bend.
- Unconnected inputs and outputs on a Vertical node: no pipe is drawn, the connector stands for it (user, 2026-12-21).
- Inspector-style nodes (Viewer, Switch) in Vertical: all inputs on top, widened; no unfold.
- Dots and Backdrops: never restyled.
- Long names: the name beside the body is not truncated; it may overlap neighbours, as in Classic.
- A graph saved while laid out for Classic opens in Vertical with the same positions; overlap is expected.

**Assumptions:**
- M351's `PortNodeGui` can be fed a descriptor list built from a classic node's inputs; if not, Ports for classic families needs an adapter class.
- Unconfirmed: Ports-style auto-placement puts new downstream nodes to the right of their input.

## Phase 524.1: Vertical Node

- [x] M524.P1.T1 — Add VerticalLayout
  - files: `Gui/VerticalLayout.{h,cpp}`, `Gui/CMakeLists.txt`, `Tests/VerticalLayout_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: a `ConnectorLayout` subclass (M351.P4.T2's interface: `inputAnchor(i)`, `outputAnchor(name)`, approach direction, hit test). Keep the geometry in a pure function taking body size, input count, which inputs are masks, whether the node is variadic, and output names, returning anchors, tangents and the widened body width, so it is unit-testable. Inputs spaced at a minimum spacing across the top (tangent up), masks down the right edge (tangent right), outputs across the bottom (tangent down), one spare connector after variadic inputs.
  - verify: gtest — 1, 2 and 10 inputs give evenly spaced top anchors and a body width that grows past the default at 10; a mask lands on the right edge; a variadic node gets one extra anchor; hit test finds the nearest connector and nothing outside its radius.
  - size: M

- [x] M524.P1.T2 — Draw VerticalNodeGui
  - files: `Gui/VerticalNodeGui.{h,cpp}`, `Gui/NodeGraph.cpp` (`createNodeGUI` dispatch, ~line 659), `Gui/NodeGui.{h,cpp}`, `Gui/CMakeLists.txt`, `Tests/gui/vertical_node_style.py`
  - approach: a `NodeGui` subclass using `VerticalLayout`: compact rounded body with the plugin icon, name and info label to the right, error/warning text below them (reusing the text F29 - UI Polish Batch's node error display produces), Classic state indicators on the body, connector dots on the body edges with the input name as a hover tooltip-style label (also shown while a pipe is dragged near). Dispatch picks it when the node's family style is Vertical (a temporary hardcoded Geometry → Vertical until P3.T1 adds the preferences).
  - verify: an Xvfb script at 1920x1080 creates GeoTransform and GeoMerge (3 inputs), asserts the item type, body width growth with inputs, and the hover label text; screenshots of each node, plain and in error, go to the user, one file each.
  - size: L

## Phase 524.2: Pipes

- [x] M524.P2.T1 — Bezier or straight pipes from layout tangents
  - files: `Engine/Settings.{h,cpp}`, `Gui/Edge.{h,cpp}`, `Gui/VerticalLayout.cpp`, `Tests/gui/vertical_node_pipes.py`
  - approach: add the `pipeShape` preference. When either end's layout is not a `RadialLayout`, `Edge` draws a cubic bezier from each end's anchor along its tangent (Bezier) or a straight line (Straight); with bend points, one bezier per segment, tangents continuous through each bend. Unconnected Vertical stubs follow the Edge cases, using M521's length and width preferences. Classic↔Classic pipes are untouched.
  - verify: the Xvfb script connects Classic → Vertical, Vertical → Vertical and a mask, toggles Pipe Shape, adds a bend point, and asserts each edge's path endpoints sit on the expected anchors; M351's `graph_connector_goldens.py` still passes; screenshots (Bezier and Straight) go to the user.
  - size: L

## Phase 524.3: Styles And Gestures

- [x] M524.P3.T1 — Per-family style preferences with live restyle
  - files: `Engine/Settings.{h,cpp}`, `Gui/NodeGraph.cpp`, `Gui/NodeGui.cpp`, `Tests/gui/node_style_prefs.py`
  - approach: add the three style `KnobChoice`s on the Nodegraph page with the In defaults; a single function maps a node to its family and style (port networks inside a `NetworkBuilder` always Ports; Dots and Backdrops never restyled) and replaces P1.T2's hardcoded rule. On a change, rebuild the affected node items in every open graph keeping positions, selection and connections.
  - verify: the Xvfb script builds a graph with an image node, a USD node and a geometry node, switches each preference through all three styles, and asserts the item types, unchanged positions and intact connections after each switch; nothing changes in a builder's graph.
  - size: M

- [x] M524.P3.T2 — Ports style for classic families
  - files: `Gui/PortNodeGui.cpp`, `Gui/PortListLayout.cpp`, `Gui/NodeGraph.cpp`, `Tests/gui/node_style_prefs.py`
  - approach: build the port list for a non-network node from its inputs (labels, mask flag) and its single output, and draw it with M351's `PortNodeGui` without port-type colours (one neutral colour) or promotion controls.
  - verify: the Xvfb script sets Image Node Style to Ports, asserts a Merge shows A, B and Mask ports with the right labels and its connections are drawn and editable; a screenshot goes to the user.
  - size: M

- [x] M524.P3.T3 — Main-graph gestures on Vertical and Ports nodes
  - files: `Gui/NodeGraph10.cpp`, `Gui/NodeGraph*.cpp` (kiss, shake, insert/splice, Dot insertion), `Gui/Edge.cpp`, `Tests/gui/vertical_node_gestures.py`
  - approach: route every gesture's hit tests and drop targets through the nodes' `ConnectorLayout`s (M351.P4.T2 moved the classic ones there); make kiss connect pick the nearest top connector of a Vertical node, insert/splice and Dot insertion work on bezier pipes (hit test against the curve), and shake disconnect behave as on Classic nodes.
  - verify: the Xvfb script performs kiss connect, shake disconnect, drop-to-insert on a bezier pipe, Dot insertion, adding a bend point, and copy/paste on Vertical and mixed graphs, asserting the resulting connections; existing `m118_click_after_reset.py`, `m121_routing_mix.py` and `m159_group_kinds.py` still pass.
  - size: L

- [x] M524.P3.T4 — Place Vertical nodes below their input
  - files: `Gui/NodeGraph*.cpp` (auto-placement on creation), `Tests/gui/vertical_node_gestures.py`
  - approach: when a node created connected to a selected node (toolbar, Tab, shortcut) is in Vertical style, place it below the upstream node's body plus its name/label height and the stub length; Ports style places it to the right; Classic is unchanged.
  - verify: the Xvfb script selects a GeoPrimitive, creates GeoTransform and GeoNormals from Tab, and asserts each lands below the previous with no overlap; a Classic image chain places as before.
  - size: M

## Phase 524.4: Screenshot Feedback Round 1

- [x] M524.P4.T1 — Vertical connector look and body fit
  - files: `Gui/VerticalLayout.{h,cpp}`, `Gui/VerticalNodeGui.{h,cpp}`, `Gui/Edge.cpp`, `Gui/NodeGraph*.cpp` (hover), `Tests/VerticalLayout_Test.cpp`, `Tests/gui/vertical_node_*.py`
  - approach: draw no disconnected input or output pipe on a Vertical node: the connector stands for it, and grabbing it still starts a pipe. Hovering a connector shows its name beside it. Connectors are slightly larger, have no white ring, and are filled with the edge colour of the data type they accept (outputs: the type they carry). The top and bottom rows keep clear of the body's rounded corners, and the body is slightly taller so connectors do not overlap the icon.
  - verify: gtest for the corner inset and row clearance; the Xvfb scripts assert no dangling pipe is drawn, the hover name, and each connector's colour against its type's edge colour.
  - size: L

- [x] M524.P4.T2 — Custom label screenshots in Ports and Vertical
  - files: `Tests/gui/node_style_prefs.py`, `Tests/gui/vertical_node_style.py`
  - approach: set a node's custom label and capture it in Ports and in Vertical style, one file each.
  - verify: the scripts assert the label text is drawn and not clipped; new screenshots go to the user.
  - size: M

## Phase 524.5: Screenshot Feedback Round 2

- [x] M524.P5.T1 — Badges and preset icon attached to the vertical node
  - files: `Gui/VerticalNodeGui.{h,cpp}`, `Gui/NodeGui.{h,cpp}`, `Tests/gui/vertical_node_style.py`
  - approach: the preset icon goes inside the body, left of the plugin icon. Only badges that are shown take room: the first straddles the body's left edge and any others follow outwards without gaps for hidden ones, laid out again whenever one turns on or off.
  - verify: the Xvfb script asserts the preset icon is inside the body, the nearest shown badge touches the body, hidden badges leave no gap, and nothing covers a connector, the name, the plugin icon or another badge.
  - size: L

## Phase 524.6: UAT Round 1

- [x] M524.P6.T1 — Bigger, easier-to-click vertical connectors
  - files: `Gui/VerticalLayout.{h,cpp}`, `Gui/VerticalNodeGui.{h,cpp}`, `Tests/gui/vertical_node_style.py`, `Tests/gui/vertical_node_gestures.py`, `Tests/VerticalLayout_Test.cpp`
  - approach: enlarge the drawn connectors on Vertical nodes and give them a hit area noticeably larger than the drawn shape, keeping the minimum connector spacing in step so neighbours don't overlap; drag-connect, hover names and kiss connect use the larger hit area.
  - verify: the unit test asserts the new connector size and spacing; the Xvfb scripts click and drag-connect from a point just outside the drawn connector and the connection lands.
  - size: M

- [x] M524.P6.T2 — Vertical nodes with many inputs grow on demand
  - files: `Gui/VerticalLayout.{h,cpp}`, `Gui/VerticalNodeGui.{h,cpp}`, `Tests/VerticalLayout_Test.cpp`, `Tests/gui/vertical_node_style.py`
  - approach: on nodes with many inputs (Viewer, Roto, Switch and other nodes whose input count passes a threshold), show only the connected inputs plus one spare after the last connected one, in input order, like the variadic spare. Connecting the spare reveals the next; disconnecting hides the trailing unconnected ones again. Mask inputs stay on the right edge. The body width follows the shown connectors.
  - verify: the unit test lays out a 10-input node with 0, 1 and 3 connected inputs and asserts the shown connectors; the Xvfb script connects a Viewer's inputs one by one and checks the next spare appears and the body widens, then disconnects and checks it shrinks.
  - size: L

- [x] M524.P6.T3 — Ports style off the main-graph preferences
  - files: `Engine/Settings.{h,cpp}`, `Gui/NodeGraph.cpp`, `Gui/NodeGui.cpp`, `Gui/PortNodeGui.cpp`, `Gui/PortListLayout.cpp`, `Tests/gui/node_style_prefs.py`
  - approach: the three node-style preferences offer Classic and Vertical only (defaults unchanged); Ports stays only for the port networks inside builders, as before this milestone. Remove the classic-family Ports path added by M524.P3.T2 and anything only it used.
  - verify: the Xvfb script asserts each style preference offers exactly Classic and Vertical and that a builder's port network still draws Ports.
  - size: M

- [x] M524.P6.T4 — Group the node-style preferences and say what Pipe Shape covers
  - files: `Engine/Settings.{h,cpp}`, `Tests/gui/node_style_prefs.py`
  - approach: put the three style preferences and Pipe Shape together under one group/separator on the Node Graph page. Label and tooltip Pipe Shape so its scope is clear: it applies to pipes touching a Vertical (or builder Ports) node, and Classic-to-Classic pipes stay straight. The label stays the readable script name.
  - verify: the Xvfb script asserts the four preferences are adjacent in one group and reads Pipe Shape's label and tooltip.
  - size: M

## Phase 524.7: UAT Round 2

- [x] M524.P7.T1 — Every native geometry node counts as Geometry
  - files: `Gui/NodeGui.cpp` or wherever the node→family mapping lives, `Tests/gui/node_style_prefs.py`
  - approach: VDB/volume nodes, geometry loop nodes, the particle solver and any other native 3D node (pyro when it lands) belong to the Geometry family. Classify by a general rule from the plug-in's grouping or category (whatever already marks them as native 3D/volume/simulation), not by a list of plug-in IDs, so new native geometry nodes fall in without edits.
  - verify: the Xvfb script creates a VDB node, a geometry loop node and the particle solver and asserts each follows Geometry Node Style.
  - size: M

- [x] M524.P7.T2 — Bezier while dragging
  - files: `Gui/Edge.cpp`, `Gui/NodeGraph10.cpp`/`NodeGraph15.cpp` (drag-connect), `Tests/gui/vertical_node_pipes.py`
  - approach: a pipe being dragged from or to a connector draws with the shape it will have once connected: bezier with Pipe Shape = Bezier when the fixed end (or the hovered target) is a Vertical or builder-port node, using that end's tangent and a free-end tangent pointing toward the cursor; straight otherwise.
  - verify: the Xvfb script starts dragging a pipe from a Vertical node's connector and asserts the drag edge's path is a curve under Bezier and straight under Straight.
  - size: M

- [x] M524.P7.T3 — USD and Geometry default to Vertical
  - files: `Engine/Settings.cpp`, `Tests/gui/node_style_prefs.py`
  - approach: default `usdNodeStyle` and `geometryNodeStyle` to Vertical; Image stays Classic.
  - verify: the Xvfb script asserts the defaults.
  - size: S

- [x] M524.P7.T4 — Call the style "Flow"
  - files: `Engine/Settings.cpp`, node docs/tooltips that name the style, `Tests/gui/node_style_prefs.py` and other scripts that select the choice by its label
  - approach: the user-facing name of the Vertical style becomes "Flow" in the three style preferences' choices, their tooltips and any docs. Internal class and file names (VerticalLayout, VerticalNodeGui, vertical_node_*.py) stay.
  - verify: the Xvfb script asserts each style preference offers exactly Classic and Flow.
  - size: S

**Verification gate:** release gate green per `.local/build-mode`; `VerticalLayout_Test` passes; every `Tests/gui/vertical_node_*.py` and `node_style_prefs.py` pass under Xvfb at 1920x1080; M351 - Shader Graph Presentation's `graph_connector_goldens.py` passes unchanged; GUI bench rule (`tools/bench/gui/run.sh --xvfb` vs `baselines/xvfb.jsonl`) with no regression, recorded in `## Decisions`; the user OKs each screenshot.
- 2026-12-22 — **UAT round 1 (user, 2026-12-22):** vertical connectors are too small and hard to click (M524.P6.T1). Nodes with many inputs, e.g. Viewer and Roto, should show only some by default and grow (M524.P6.T2); this replaces the "all inputs on top, no unfold" edge case for inspector-style nodes. Remove the Ports option for the main-graph families: Ports stays only for the graph types that used it before this milestone (M524.P6.T3, reverting M524.P3.T2's classic-family Ports). Pipe Shape should make its scope clear, and the related preferences should be grouped (M524.P6.T4).
- 2026-12-22 — **UAT round 1 fixes (M524.P6.T1–T4, cf048f6312):** connectors are drawn at radius 7 and take presses within 12, at 24 px spacing, on a 38 px body. Nodes fold when they have 5 or more non-mask inputs, or when they are Viewer, Switch, Dissolve, Roto or the native Merge. A folded node shows its inputs up to the last connected one, plus one spare. Masks always show and don't count towards the 5. The three style preferences offer Classic and Vertical, and PortNodeGui/PortListLayout are back to their pre-milestone versions. A "Node Styles" separator groups Pipe Shape with the style preferences. main was merged in (36c6c73ab6); the KnobLabelExemptions conflict was resolved by keeping both sides.
- 2026-12-22 — **Connector goldens re-recorded (314260c70a):** gate run 51054072518 failed 11 cases of `graph_connector_goldens.py`. In each, the only difference is the pass-through "P" badge, which is now flat blue under the user's "make the classic style badges flat too" (2026-12-21). The fix was in 2e5a2928d0, and no gate had run the goldens since. The new goldens are copies of the gate's captures. Nothing else in the M351 - Shader Graph Presentation goldens changed.
- 2026-12-22 — **UAT round 2 (user, 2026-12-22):** VDB nodes, geometry loop nodes, the particle solver and the like (pyro once it lands) count as native geometry (M524.P7.T1). A pipe that will be a bezier should be drawn as one while it is dragged (M524.P7.T2). USD and Geometry should default to Vertical (M524.P7.T3; replaces the In default of Classic for USD). The user wants alternative names for "Vertical"; candidates were offered.
- 2026-12-22 — **Style name (user, 2026-12-22):** the user picked "Flow" over Top-Down, Compact and Cascade (M524.P7.T4). Only the user-facing name changes; code names stay Vertical.
- 2026-12-22 — **Phase 7 shipped:** 806553c392, 96dd093e4b, test fixes 5658c82d82 (m277 pins Classic USD for its stub-fan checks; m55_input_pipes keeps the root graph in front — that script was already failing on main). Gate 51117057990 + re-gate 51136782512 green, PR CI 51136621190 green. No round-3 UAT (user). Squash-merged as PR #738 (7200f2a4ae).
- 2026-12-22 — **No more UAT (user, 2026-12-22):** "No further uat needed on m524. Make those changes and merge." Once Phase 7 is done and the gate and PR CI are green, it merges with no UAT round 3.

## Decisions

- 2026-11-22 — **Wait for M351 (user):** the vertical style depends on M351 - Shader Graph Presentation's `ConnectorLayout` rather than splitting Phase 351.4 into its own milestone.
- 2026-11-22 — **Per-family style only (user):** Image, USD and Geometry preferences; no global default, no per-node override; Geometry defaults to Vertical.
- 2026-11-22 — **Look (user, grilling):** compact body with name beside; existing state indicators, with error/warning text beside the body under the name/label; masks enter from the right; connector names on hover; body widens for many inputs with a spare variadic connector.
- 2026-11-22 — **Pipe shape is a preference (user):** one Pipe Shape preference, Bezier by default, for pipes touching non-Classic nodes.
- 2026-11-22 — **All gestures, live restyle, placement below (user):** every main-graph gesture works on Vertical; style changes restyle open graphs keeping positions; Vertical nodes auto-place below their input.
- 2026-11-22 — **Port networks stay Ports (user):** no Vertical inside builders.
- 2026-12-20 — **Phase 1 extras:** `ConnectorLayout` gains hooks to hide an input and to re-lay out on connection changes. Hover labels are driven from `NodeGraph::mouseMoveEvent` (the graph does not forward hover to node items). GeoTransform has no scriptable error state, so the error shots use a GeoMerge warning and a GeoWrangle compile error. Code: 2d92cb9e9f on milestone/m524-vertical-node-style (not yet gated).
- 2026-12-20 — **Restyle mechanics:** style and Pipe Shape changes apply when settings are saved (Preferences OK or `saveSettings()`), the same as colour changes. A restyle rebuilds the node item and keeps its position, selection, panel and viewer overlay. Undo entries that hold a restyled node's old item are dropped. `graph_connector_goldens.py`'s geometry case pins Geometry Node Style to Classic, so its golden stays valid. Code: 8ebc0e16c6 (pipes), ae5064fae1 (styles, Ports for classic nodes).
- 2026-12-20 — **Gestures:** a press on a Vertical connector starts a pipe drag. A connected non-Classic node hides its output stub, which is shown only while a pipe is dragged from it. Ports nodes in the main graph cannot yet start a pipe from their output or take a press on an unconnected input: their connectors are hidden there. Code: 32c7d5f068.
- 2026-12-20 — **Gate:** run 50607428596 on 1b722bb398 passed: ctest 1510/1510 (two timeouts passed on retry); all eight GUI scripts green, including graph_connector_goldens, m118, m121 and m159. The GUI bench rule could not run because this host has no Docker; it is left for the GPU host. Badges on Vertical nodes sit left of the body; on Ports-style classic nodes, icons sit at the right of the header and badges in a row above it.
- 2026-12-21 — **Screenshot feedback (user):** connectors replace disconnected pipes, so the dangling input and output stubs in Scope are dropped for Vertical nodes; hovering a connector shows its name; connectors stay clear of the rounded corners; slightly taller body and slightly larger connectors; custom-label screenshots wanted in Ports and Vertical. To try: connectors coloured with the edge colour of the type they accept, and no white ring. Phase 524.4.
- 2026-12-21 — **Port look, round 1 (written, gate 50841613629 running):** body 34 high, port radius 5, spacing 18, rows inset 11 from the body's edges. Image ports are black with a grey outline because image pipes have no tint; an unconnected input uses its declared type. Clicking a free port still picks up its pipe to carry. Code: 79dd34ef2a on milestone/m524-vertical-node-style.
- 2026-12-21 — **Gate, round 1 feedback:** run 50841613629 (79dd34ef2a) ctest green on both shards, 11 of 13 GUI scripts green; the other two were test-script faults, fixed in b3c0721255 and green in GUI re-run 50854967544. `shader_graph_drag.py` now expects the drop halo that M491 keeps for cycling a connection.
- 2026-12-21 — **Round 2 feedback (user, 2026-12-21):** in `vertical_ports_colours.png` the Merge node's preset icon and "P" badge sit in empty space left of the node. Cause of the badge's distance: fixed slots that reserve room for badges that are not shown. Fixed in M524.P5.T1. The user then said "Otherwise looks good I think", so the rest is accepted, and the ports keep their pipe colours with no ring.
- 2026-12-21 — **Badges and preset icon (M524.P5.T1):** the preset icon fits inside the body at up to 17 px, and only shown badges take room, starting on the left edge. Code: 80abb91949. Run 50890507995: vertical_node_style 447/0, vertical_node_gestures 427/0, vertical_node_pipes 142/0, node_style_prefs 273/0, m55_node_graph 242/0, m400_pointer_badges 227/0. `m92_linked_nodes` (8 failures: finds no badge item) and `m452_node_error_display` (1 failure: caption pixels when zoomed out) failed, though their pictures look right; they fail the same way on the build from before the badge change (run 50841613629), and `m452` also on a build without M524 (run 50876848907); filed in the inbox as outdated scripts.
- 2026-12-21 — **Badge shots accepted (user):** "just flat colour for the badges please, otherwise good, no further checks needed until uat". Vertical-style badges drop the radial gradient for a flat fill; no more screenshot rounds before UAT.
- 2026-12-21 — **Classic badges too (user):** "make the classic style badges flat too". Every badge, in both styles, uses one flat fill.
