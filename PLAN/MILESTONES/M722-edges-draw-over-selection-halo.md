# M722 - Edges Draw Over Selection Halo

In the node graph, pipes and their arrow nubs draw under a selected node's highlight. They should draw over it. Pipes sit at z 15 and nodes at 20, so the selection halo (`_stateIndicator`, a child of the node at depth - 1) stacks above every pipe. Raising pipes wholesale would draw them over node bodies, so the halo has to move beneath the pipes instead.

## Scope

**In:**
- Pipes and nubs draw over the selection highlight, in both the normal and the low-detail graph layers.

**Out:**
- Pipes over node bodies; they keep drawing under nodes.
- The viewport selection highlight of M278 - Translucent Selection Highlight.

## Phase 722.1: Layer the halo under the pipes

- [x] M722.P1.T1 — Draw the selection halo below the pipe layer
  - files: Gui/NodeGui.cpp (_stateIndicator creation ~1187 and its geometry/visibility update ~2562 and ~3125), Gui/Edge.cpp (z 15), Gui/NodeGraphLowDetailLayer.cpp (pass z 15 and 20)
  - approach: Move the halo out of the node subtree into a graph-level item at a z below the pipes (for example 14), following the node position, size, visibility and selection state; keep the error/warning/GPU indicator colours. Mirror the same order in the low-detail layer.
  - verify: Under Xvfb, a selected node with pipes crossing its halo shows the pipes and arrow nubs above the halo and below the node body, in normal and low-detail drawing; moving and deleting the node moves and removes the halo.
  - size: L

- [x] M722.P1.T2 — Add a GUI script that proves the stacking
  - files: Tests/gui (new m722_halo_stacking.py, modelled on an existing node graph GUI script)
  - approach: Select a node with a pipe through its halo, grab the graph, and assert the pipe colour is present over the halo area and the halo colour over the body edge.
  - verify: The script passes under Xvfb and fails with M722.P1.T1 reverted.
  - size: M

**Verification gate:** the new script and the existing node graph GUI scripts pass in a remote gate with `--gui`; screenshots shared before sign-off; PR CI green.
- 2026-12-03 (PM, from the implementer) — The halo is a sibling of its node at z 14 (pipes 15, bodies 20), kept in step through `itemChange` (position, transform, opacity, visibility, scene membership) and deleted with the node; low-detail drawing paints halos before pipes. Side effects: the halo now sits under every node, and a click in its 5 px ring no longer hits the node. Dots keep their own `ellipseIndicator` (still a Dot child, so over pipes) — not in this brief.
- 2026-12-04 (user) — Approved the node, backdrop and low-detail screenshots.
- 2026-12-04 (PM) — Merged as PR #508 (e407ff1d1f) after the user's OK and two green PR CI attempts on run 47245643289.
