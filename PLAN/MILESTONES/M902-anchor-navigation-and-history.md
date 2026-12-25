# M902 - Anchor Navigation And History

E31 - Anchors And Links. Moving around a big graph by anchor:
- a fuzzy picker over every anchor and labelled Backdrop;
- jump from a link to its anchor;
- cycle through an anchor's links;
- a real back/forward history of graph views.

The anchors plugin keeps a single slot that one Back consumes; this history is a stack. Picking an anchor in the picker can also create a Link to it at the cursor. Hosts: `NodeGraph::centerOnItem` (`Gui/NodeGraph40.cpp` ~:108), the existing `FindNodeDialog` (`Gui/NodeGraph.h` ~:593, opened in `Gui/NodeGraph45.cpp` ~:192) as the pattern for a graph-owned popup, and `kShortcutGroupNodegraph` shortcuts in `Gui/ActionShortcuts.h`.

## Scope

**In:**
- Per node graph back/forward history of view rects (centre + zoom), up to 50 entries. Every programmatic move pushes the current view first: anchor jumps, link cycles and picker jumps, plus the existing Find Node, Frame All, "show in graph" (scene breadcrumbs) and clicking the navigator (`Gui/NodeGraph15.cpp` ~:324). Manual pan and zoom never push (user, 2026-12-18).
- Actions "Navigate Back" and "Navigate Forward".
- "Jump To Anchor" from a selected Link, and "Cycle Anchor Links" from a selected anchor or link. Repeated presses step through the anchor's links in graph order, then back to the anchor.
- A jump frames the anchor and its upstream tree, or, when the anchor's new `jumpToAnchorOnly` bool is on, centres the anchor at 100% zoom.
- An Anchor Picker popup: a filter field with fuzzy subsequence matching and contiguous matches ranked first, and a list of Anchors (with colour swatch) and labelled Backdrops. Enter jumps to the pick. A second mode, opened by its own action, creates a Link to the picked anchor at the cursor.

**Out:**
- A docked anchors panel (M903 - Anchors Panel).
- Setting a node's inputs from the picker, and the leader-key HUD (M904 - Inputs From Anchors).
- A spatial map beside the picker: unplanned.
- History across Groups: each graph (root or a Group's graph) has its own stack.
- Anchors inside Groups in the picker: the current graph level only (user, 2026-12-18); cross-level work is M904 - Inputs From Anchors.

**Edge cases:**
- Back with an empty stack: no-op. Navigating back and then jumping drops the forward entries, as browsers do.
- A jump target deleted later: its history entry is only a view rect, so Back still works.
- A picked anchor inside a closed Group is not listed. The picker lists the current graph level only, consistent with M900's same-level links.
- An anchor with no links: Cycle Anchor Links is a no-op.
- A cycle position survives selection changes made by the cycle itself, but resets when the user selects something else.

## Phase 902.1: Jumps and history

- [x] M902.P1.T1 — Node graph view history (e30be7d780)
  - files: `Gui/NodeGraph.h`, `Gui/NodeGraphPrivate.h`, `Gui/NodeGraph40.cpp`, `Gui/NodeGraph15.cpp` (navigator press), `Gui/NodeGraph45.cpp` (Find Node), `Gui/SceneBreadcrumbBar.cpp` (show in graph), `Gui/ActionShortcuts.h`, `Gui/ActionShortcuts.cpp`, `Gui/NodeGraph35.cpp`
  - approach:
    - Add to `NodeGraph` a `pushViewHistory()` that stores the visible scene rect and zoom, and `navigateBack()` / `navigateForward()` that restore them, keeping 50 entries per graph.
    - Register "Navigate Back" and "Navigate Forward" in `kShortcutGroupNodegraph` with collision-free defaults, and record them under `## Decisions`.
    - Call `pushViewHistory()` before the existing programmatic moves: Find Node's jump (`FindNodeDialog` result selection), Frame All (`centerOnAllNodes`), the scene breadcrumbs' "show in graph", and a click or drag-start in the navigator (`Gui/NodeGraph15.cpp` ~:324, one push per press, not per drag step).
  - verify: syntax-check. Covered by P3.T1.
  - size: M

- [x] M902.P1.T2 — Jump to anchor and cycle links (c6d097dc5b)
  - files: `Engine/Anchor.h`, `Engine/Anchor.cpp` (the `jumpToAnchorOnly` knob), `Gui/NodeGraph40.cpp`, `Gui/NodeGraph35.cpp`, `Gui/ActionShortcuts.h`, `Gui/ActionShortcuts.cpp`
  - approach:
    - Add `jumpToAnchorOnly`, "Jump To Anchor Only" (default off), to Anchor.
    - Add `NodeGraph::jumpToNode(node)`. It pushes history, then either centres the node at zoom 1, or fits the node plus its upstream tree (walk its inputs; cap the fit rect to the scene rect) via the same fit code as `centerOnAllNodes`, and selects the node.
    - "Jump To Anchor" with a Link selected jumps to its input anchor.
    - "Cycle Anchor Links" with an anchor selected jumps to its first link (graph order: by y then x), then the next on each press, then back to the anchor. It keeps a cursor in `NodeGraphPrivate`.
    - Register both shortcuts.
  - verify: syntax-check. Covered by P3.T1.
  - size: M

## Phase 902.2: Picker

- [x] M902.P2.T1 — Anchor Picker popup (03326139fd)
  - files: `Gui/AnchorPicker.h`, `Gui/AnchorPicker.cpp`, `Gui/CMakeLists.txt`, `Gui/NodeGraph45.cpp`, `Gui/ActionShortcuts.h`, `Gui/ActionShortcuts.cpp`
  - approach:
    - A frameless popup at the cursor, modelled on how `FindNodeDialog` is owned and opened, with a filter `QLineEdit` and a `QListWidget`.
    - Entries are the current graph level's Anchors (colour swatch + label) and Backdrops with a non-empty label (frame icon + first label line).
    - Matching is case-insensitive subsequence. Rank contiguous matches, then prefix, then by gap count.
    - Up/Down moves the selection, Enter accepts, Escape closes.
    - Two modes:
      - "Find Anchor" calls `jumpToNode`.
      - "Link To Anchor" creates a Link at the cursor's scene position, connected to the pick, as one undo step.
    - Register both actions.
  - verify: syntax-check. Covered by P3.T1.
  - size: M

## Phase 902.3: GUI check

- [x] M902.P3.T1 — GUI script for navigation (aad641032d)
  - files: `Tests/gui/m902_anchor_navigation.py`
  - approach: Build a wide graph with three anchors (one in a labelled Backdrop), each with two links placed far apart. Then:
    1. Jump To Anchor from a link: the anchor is in view and selected.
    2. Cycle Anchor Links visits both links, then the anchor.
    3. Navigate Back three times restores each earlier view (compare visible rects), and Forward re-applies them. A navigator click and a Frame All each add one entry, while a manual pan adds none.
    4. The picker filtered with a subsequence finds the right anchor, and Enter jumps.
    5. Link To Anchor creates a connected Link at the cursor.
    6. With `jumpToAnchorOnly` set, a jump leaves zoom at 1.

    Save one screenshot per step.
  - verify: passes in the remote GUI gate (`build.sh --gui Tests/gui/m902_anchor_navigation.py`).
  - size: M

## Phase 902.4: User feedback

- [x] M902.P4.T1 — Back/Forward on Alt+Z / Alt+Shift+Z; distinct Anchor and Link tiles (9c01319a39)
  - files: `Gui/GuiApplicationManager10.cpp`, `Gui/NodeGraph25.cpp`, `Gui/AnchorGui.h`, `Gui/LinkGui.h`, `Gui/NodeGui.cpp`/`.h`, `Tests/gui/m902_anchor_navigation.py`, `Tests/gui/m900_anchor_link_nodes.py`
  - approach: rebind the history shortcuts. Give Anchor, Link and Local Link tiles a shape and style that read as different from regular nodes at a glance, and keep them consistent with each other.
  - verify: the GUI scripts press Alt+Z/Alt+Shift+Z; screenshots of the tiles beside a regular node, shared with the user.
  - size: M

**Verification gate:** ctest green. The remote GUI gate passes with `Tests/gui/m902_anchor_navigation.py` and M900's script. Picker screenshots are shared with the user, one file each, and OK'd. User acceptance happens at F53 - Anchors And Links' UAT.

## Decisions

- 2026-12-18 — Back/Forward history records every programmatic move, including Find Node, Frame All, show in graph and navigator clicks, but never manual pan or zoom (user).
- 2026-12-18 — A jump frames the anchor plus its upstream tree, with a per-anchor Jump To Anchor Only toggle (user).
- 2026-12-18 — The picker lists anchors and labelled Backdrops at the current graph level only (user).
- 2026-12-24 — Back and Forward are Alt+Left and Alt+Right in the node graph group, which has no clash. The scene breadcrumb push was dropped: "Show In Scene Graph" opens the Scene Graph panel and never moves the node graph view, so it has nothing to record. Every `centerOnItem` and `centerOnAllNodes` call pushes, including the load-time frame-all and Find Node steps.
- 2026-12-24 — Jump To Anchor is Alt+J and Cycle Anchor Links is Alt+Shift+J, both also in the Edit menu. The cycle position comes from the selected node's index in [anchor, links sorted by y then x], so no cursor lives in NodeGraphPrivate. A jump to an anchor with Jump To Anchor Only off fits its upstream tree, clamped to zoom 1. Links and other nodes centre at zoom 1. Only regular Links in the same group are cycled.
- 2026-12-24 — Find Anchor is Alt+F and Link To Anchor is Alt+Shift+A. Neither clashes, and the menus have no Alt mnemonics. The picker lists the current graph level only. Link mode lists anchors only, while Find also lists backdrops. Matching is a case-insensitive subsequence match, ranked contiguous, then prefix, then fewer gaps.
- 2026-12-24 — (user) Back and Forward are Alt+Z and Alt+Shift+Z, replacing Alt+Left and Alt+Right.
- 2026-12-24 — (user) Anchor and Link tiles should look more distinct from regular nodes. This is done in this milestone as task P4.T1, since M900 has merged.
- 2026-12-24 — Tile look: Anchor, Link and Local Link are pill-shaped, with a 2 px outline in a tint of the anchor colour (dotted for Local Link) and a dark disc on the left holding an anchor or chain symbol. Edges end on the rounded outline. Orphaned links stay grey, with the symbol dimmed.
- 2026-12-24 — PM reading of "Backdrops with a non-empty label": the picker shows the Backdrop's body text (`Label` knob, rich text converted to plain, first non-empty line). It falls back to the header Name label (`label`, `kUserLabelKnobName`), and Backdrops with both empty are skipped. Fix in faf43c03ee.
- 2026-12-24 — PR #810 review (Claude, opus). Round 1: 10 findings (2 major, 4 minor, 4 nit), all fixed in ff87291117. Cycling on an anchor with no links is a true no-op, the jump framing stops at Link, Local Link and Anchor tiles, picker entries are weak, and the fit code is shared. Round 2: 4 findings, fixed in 5f42eba7d3. The picker drops picks deleted while it is open, and `NodeGraph.h` no longer includes the picker header. One nit (pre-folding labels) declined as negligible.
- 2026-12-24 — Gate8 framing failures came from a Dot reporting a 0x0 size. The test's in-view check could never pass on an empty rect, and `nodeSceneRect` left Dots out of jump and Frame All bounds. Fixed in 82f1de971e: bounds use `bodyRect()`, and the test places Dots so they are only in view when framed. Gate9 green.
