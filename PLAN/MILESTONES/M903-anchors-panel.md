# M903 - Anchors Panel

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

E31 - Anchors And Links. A dockable panel listing the project's anchors, grouped by Backdrop or colour, with link counts and a filter. Clicking an anchor jumps to it (M902's `jumpToNode` and history). Dragging an anchor onto a node's input in the graph connects a Link there. Raised as a blue-sky idea by the user on 2026-12-18 and left out of E31's first cut.

Blocked on: the user scheduling it after M900 - Anchor And Link Nodes and M902 - Anchor Navigation And History have shipped and been used (user, 2026-12-18). Its layout should build on what the picker shows in practice.

Acceptance sketch:
- The panel lists every anchor at the current graph level, grouped, with counts, and updates live on create, rename and delete.
- Click jumps to the anchor and pushes history. Drag onto a node input creates a connected Link.
- It fits a 1920x1080 layout docked beside the node graph.
