# M957 - Sub-Graphs Open Framed

Kernel graph nodes and material builders (every `NetworkBuilder`: `KernelGroup`, `GeoKernelGraph`, `USDMaterialBuilder`, the MaterialX builders, and the particle kernel graph once M483 - Particle Kernel Graph Node lands) should show all their nodes framed the first time their inner graph tab is opened in a session. Today they often open at an arbitrary zoom/pan. The code already tries: `Gui::createGroupGui` (`Gui/Gui05.cpp` ~222-255) schedules `centerOnAllNodes()` after 25 ms only for a fresh node that is not loaded from a project and not built by Python, then hides the graph; the shift+double-click and "enter group" paths (`Gui/NodeGraph25.cpp` ~187-204, `Gui/DockablePanel.cpp` ~2101-2153) schedule it again, but `centerOnAllNodes()` (`Gui/NodeGraph40.cpp` ~687) frames the selection when there is one, and a 25 ms timer can fire before the tab has its real size. No graph view state is saved in projects, so "first time" means the first time per session.

## Scope

**In:**
- Diagnose why each open path lands unframed for a builder, both freshly created and loaded from a project.
- A per-`NodeGraph` "framed once" flag: the first time a sub-graph's tab becomes visible with a real viewport size, frame all nodes (ignoring selection), then never auto-frame it again in that session.
- Applies to every sub-graph tab (groups as well as builders), since the open path is shared; the root graph is unchanged.
- Remove the now-redundant 25 ms timers on the open paths, keeping the explicit Frame Nodes shortcut/menu behaviour (selection first) unchanged.

**Out:**
- Saving and restoring each graph's zoom/pan in the project.
- Changing `centerOnAllNodes()`'s selection-first behaviour for the shortcut.
- M922 - NetworkBuilder Panels Open On Controls (which page the properties panel opens on).

**Edge cases:**
- An empty sub-graph: no framing, the flag is still set.
- A tab opened while the window is minimised or the pane has zero size: wait for the first show with a non-zero viewport.
- Several sub-graph tabs restored by a layout at project load: each frames when first shown, not at load.
- Scale is capped at 1 as `centerOnAllNodes` does, so a two-node graph does not zoom in huge.

**Assumptions:**
- `NodeGraph` gets a `showEvent`/`resizeEvent` once its tab is actually visible in its pane (true for `QGraphicsView` in a `QTabWidget`).

## Decisions

- 2026-12-20 — "First time" means the first open in each session; no zoom/pan is saved in projects (user, grill).
- 2026-12-20 — Every sub-graph tab frames on first open, plain Groups included, since they share the open path (user, grill).

## Phase 957.1: Diagnose and fix

- [ ] M957.P1.T1 — Reproduce and diagnose unframed builder tabs
  - files: new `Tests/gui/m957_subgraph_framing.py` (reproduction cases only), notes in this milestone's `## Decisions`
  - approach: GUI script modelled on `Tests/gui/shader_graph_*.py`: create a USDMaterialBuilder and a GeoKernelGraph, open each inner graph via shift+double-click and via the panel's enter-group button, and read the view's visible scene rect vs the nodes' bounding rect through the Python-visible graph API (or the harness helper other graph scripts use); repeat after save and reload of the project. Record which paths fail and why (timer before sizing, selection override, hidden at creation, serialization branch) as a milestone decision. The script's assertions for "framed" are expected to fail here; mark them as expected failures in the script (a `KNOWN_UNFRAMED` list) so the task's run passes and P1.T2 removes the list.
  - verify: script runs under local Xvfb (or a remote `--gui` run) and prints, per path, framed or not; the decision is written.
  - size: M

- [ ] M957.P1.T2 — Frame a sub-graph on its first show
  - files: `Gui/NodeGraph.h`, `Gui/NodeGraph40.cpp` (or the NodeGraph file holding events), `Gui/Gui05.cpp`, `Gui/NodeGraph25.cpp`, `Gui/DockablePanel.cpp`, `Tests/gui/m957_subgraph_framing.py`
  - approach: add `frameAllNodesIgnoringSelection()` (the `fitInView` part of `centerOnAllNodes` over all visible nodes, scale capped at 1) and a `_framedOnce` flag set by it; in `showEvent`/`resizeEvent`, for a non-root graph not yet framed and with a non-zero viewport, call it (queued, after layout). Remove the 25 ms `centerOnAllNodes` timers on the three open paths that this replaces. Empty `KNOWN_UNFRAMED` in the script so every path must frame.
  - verify: the GUI script passes for fresh and reloaded builders and a plain Group; a second open after panning keeps the user's pan. One screenshot per builder after first open, shared with the user.
  - size: M

**Verification gate:**
- A remote `build.sh fast --tests --gui Tests/gui/m957_subgraph_framing.py` gate passes, together with the existing `Tests/gui/shader_graph_*.py` and `geo_kernel_graph_workflow.py` scripts.
- The GUI bench rule applies (diff touches `Gui/NodeGraph*`): `tools/bench/gui/run.sh --xvfb` compared against a fresh main AppImage, result recorded in `## Decisions`.
- The user approves the screenshots.
