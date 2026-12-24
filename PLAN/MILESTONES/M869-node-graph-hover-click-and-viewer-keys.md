# M869 - Node Graph Hover Click And Viewer Keys

Three node graph interaction fixes from user feedback (2026-12-09): the cursor stays the crosshair when hovering nodes and pipes, a plain click on one node of a multi-selection selects only that node, and the viewer number keys work on a multi-selection by piping the topologically lowest selected node. All three live in the `NodeGraph` mouse and key handlers. Line numbers are from `origin/main` on 2026-12-09 and drift by about 60 in `NodeGraph20.cpp` against older checkouts.

## Scope

**In:**
- Hover cursor over a node, a backdrop frame, an edge bend point and a pipe: `Qt::CrossCursor`.
- A click (press and release, no drag, no modifier) on a node already in a multi-selection selects only that node.
- Viewer input keys (1–0, Shift for B, and the lock variants) with several nodes selected pipe one of them, picked as below.

**Out:**
- Drag and pan cursors: the closed hand while dragging nodes, the 4-way arrow while panning or zooming, the diagonal arrow on a backdrop resize handle and the navigator's hand stay as they are (user, 2026-12-09: hover only).
- Piping several selected nodes to several viewer inputs at once.

**Edge cases:**
- Shift-click on a selected node still removes it from the selection; Ctrl-click still opens the node's panel; a press followed by a drag still moves the whole selection and keeps it selected.
- A click on a backdrop in a multi-selection selects only the backdrop, the same as a node.
- Viewer keys: viewers and nodes that `!canOthersConnectToThisNode()` are dropped from the selection before picking; if none remain, the keys behave as with an empty selection today.
- Picking: among the remaining selected nodes, the candidates are those with no other selected node downstream of them (reachable through outputs, across groups the way the graph shows them). One candidate is picked. Several candidates (a tie, or unconnected nodes) are broken by the vertically lowest position on the graph (greatest scene y), then by the leftmost.

## Decisions

- 2026-12-24 — The hover-cursor choice is a pure helper (`Gui/NodeGraphHoverCursor.h`) tested by gtest; the repo has no QTest harness for a live `NodeGraph`, so the real cursor over a node, a pipe and after a drag is checked by the gate's Xvfb GUI script instead (execution deviation from P1.T1's verify).
- 2026-12-24 — Review round 1 (PR #787): the hover-cursor helper `Gui/NodeGraphHoverCursor.h` and its gtest were dropped. The cursor choice is a one-line ternary in `NodeGraph20.cpp`, and the GUI script checks the real cursor, so this supersedes the decision above. The Phase 869.1 gate now means the `NodeGraph*` tests plus that script.
- 2026-12-24 — A node drag now starts only past the system drag distance, so a click with a slight wobble collapses the selection instead of nudging it. Movement held back before the threshold is applied in one step when the drag starts. This applies to every node drag, including a Dot made from a bend point.

## Phase 869.1: Crosshair on hover

- [x] M869.P1.T1 — Keep the crosshair when hovering nodes, backdrops, bend points and pipes
  - files: `Gui/NodeGraph20.cpp` (`NodeGraph::mouseMoveEvent`, the `eEventStateNone` case ~1205-1230: `eNearbyItemNode`/`eNearbyItemBackdropFrame`/`eNearbyItemEdgeBendPoint` set `Qt::OpenHandCursor` ~1209, `eNearbyItemNodeEdge` calls `unsetCursor()` ~1222), `Gui/NodeGraph15.cpp` (end of `mouseReleaseEvent` ~1597, `cursorSet = false; unsetCursor()`), a new `Tests/NodeGraphHoverCursor_Test.cpp` modelled on `Tests/NodeGraphPickUp_Test.cpp`
  - approach: set `Qt::CrossCursor` for the node, backdrop, bend point and edge hover cases, the same as `eNearbyItemNone`. Keep the backdrop resize handle's `SizeFDiagCursor`, the navigator's hand and every drag-state cursor. Check that the release reset (`unsetCursor()`) does not leave the arrow showing over a node after a drag ends: if the viewport's default cursor is not the crosshair, set the crosshair there instead of unsetting.
  - verify: the new gtest moves the mouse (QTest) over a node, a pipe, a bend point and empty canvas and checks `viewport()->cursor().shape() == Qt::CrossCursor` for each, and over a backdrop resize handle checks `Qt::SizeFDiagCursor`; after a node drag and release over the node it is the crosshair again.
  - size: M

**Phase 869.1 gate:** `NodeGraphHoverCursor*` and the existing `NodeGraph*` tests green.

## Phase 869.2: Click selects one node

- [x] M869.P2.T1 — Collapse a multi-selection to the clicked node on a click without a drag
  - files: `Gui/NodeGraph10.cpp` (`mousePressEvent` ~793, the left-button node/backdrop case ~904-930), `Gui/NodeGraph15.cpp` (`mouseReleaseEvent` ~1455, the `eEventStateDraggingNode` branch and its `!_hasMovedOnce` check ~1530), `Gui/NodeGraphPrivate.h`/`.cpp` (a field for the pressed item), `Gui/NodeGraph30.cpp` (`selectNode` ~564), a new `Tests/NodeGraphClickSelect_Test.cpp` modelled on `Tests/NodeGraphPickUp_Test.cpp`
  - approach: in the press handler, when the pressed node or backdrop is already selected, there is no modifier and the selection holds more than one item, remember it in `NodeGraphPrivate` and keep today's behaviour (the selection stays so a drag moves it all). In the release handler's `eEventStateDraggingNode` branch, when `!_hasMovedOnce` and a remembered item exists, call `selectNode(item, false)`. Clear the field on every release. Leave the Shift and Ctrl paths untouched. Make sure a double-click (press, release, double-click event) still opens the panel of the clicked node.
  - verify: the new gtest selects three nodes, clicks one (press and release at the same point) and checks only it is selected; repeats with a 20 px drag and checks all three moved and stay selected; Shift-click removes one; Ctrl-click keeps the selection; a backdrop click in a selection of a backdrop and two nodes leaves only the backdrop.
  - size: M

**Phase 869.2 gate:** `NodeGraphClickSelect*` and the existing `NodeGraph*` tests green.

## Phase 869.3: Viewer keys on a multi-selection

- [x] M869.P3.T1 — Pick the topologically lowest selected node for the viewer keys
  - files: `Gui/NodeGraph30.cpp` (`getSelectionForViewerInput` ~204-216 returns null unless `_selection.size() == 1`; `connectCurrentViewerToSelection` ~273-296; `pipeViewerInput` ~218-235), `Gui/NodeGraph.h`, a new `Tests/NodeGraphViewerKeyPick_Test.cpp` modelled on `Tests/NodeGraphConnect_Test.cpp`
  - approach: replace the single-selection check with a pick over the selection per this milestone's Scope edge cases: drop viewers and nodes that cannot be connected to; the candidates are the nodes with no other remaining selected node downstream of them (walk outputs with a visited set, as `walkDownstreamUntil` in `Engine/Node.cpp` ~5506 does); break ties by the greatest scene y of the node's graphics item, then the smallest x. Write the pick as a static helper taking the node list and positions so the test can call it without mouse events. `getSelectionForViewerInput` keeps its signature, so the A, B and lock variants all get the pick.
  - verify: the new gtest builds Read → Blur → Grade with a side Constant; selecting all four and pressing `1` pipes Grade to input 1; selecting Read and Constant (unconnected) pipes whichever sits lower on the graph; two equal-y unconnected nodes pick the left one; a selection holding only a viewer does nothing, as today; Shift+2 pipes the pick to B.
  - size: M

- [x] M869.P3.T2 — GUI script for the hover cursor, click-select and viewer keys
  - files: new `Tests/gui/m869_node_graph_hover_click.py`, modelled on an existing node-graph GUI script under `Tests/gui/`
  - approach: in the live GUI, move the mouse over a node, a pipe and empty canvas and check the viewport cursor is the crosshair (and again after dragging a node and releasing over it); select three nodes, click one and check only it stays selected, then drag one and check all three moved and stay selected; select Read → Blur → Grade plus a Constant and press `1`, checking Grade is piped to viewer input 1. Save a screenshot of the crosshair over a node and one over a pipe, one file each.
  - verify: the gate's `--gui Tests/gui/m869_node_graph_hover_click.py` passes and writes the two screenshots.
  - size: M

**Phase 869.3 gate:** `NodeGraphViewerKeyPick*` and `NodeGraphConnect*` green.

**Verification gate:** `NodeGraph*` gtests green on release and debug; an Xvfb GUI check with screenshots shared with the user (`SendUserFile`, one file each) of the crosshair over a node and over a pipe; PR CI green.
