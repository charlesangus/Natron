# M922 - NetworkBuilder Panels Open On Controls

Nodes built from a network of other nodes (`NetworkBuilder` subclasses, for example USDMaterialBuilder) open their properties panel on the Node tab, because their own knobs are created after the Node page (inbox 2026-12-14T23:30:00Z, natron-executor-2, found in M482 - Geometry VOP Node). `Node::initializeKnobs` (`Engine/Node.cpp` ~5279-5314) deliberately declares a group's plugin knobs after the node knobs, because `NodeGroup::initializeKnobs` adds to the Node page; the panel opens on the first page. M482 fixed it for GeoKernelGraph only, by moving its Controls page to index 0 (`removeKnobFromList` then `insertKnob(0, page)` in `GeoKernelGraph::initializeKnobs`, branch `m482-geometry-vop-node`). This milestone fixes it once, in the core, so every `NetworkBuilder` opens on its own pages.

## Scope

**In:**
- In `Node::initializeKnobs`, for an effect that is a `NetworkBuilder`, after its `initializeKnobsPublic()` has run, move the Node page (`NATRON_PARAMETER_PAGE_NAME_EXTRA`, `_imp->nodeSettingsPage`) after the pages the builder created, so the first page in the list is the builder's. Pages made by `initializeDefaultKnobs` (Info and the like) keep their order relative to the Node page.
- Remove the GeoKernelGraph special case (`removeKnobFromList` / `insertKnob(0, page)` and its comment) once the core fix covers it, and check KernelGroup (`Engine/Nodes/Network/Kernel/KernelGroup.h`) and every other `NetworkBuilder` subclass (`git grep -n "public NetworkBuilder"`) for the same workaround.
- USDMaterialBuilder opens on Controls (`USDMaterialBuilder::initializeKnobs`, `Engine/Nodes/Scene/USDMaterialBuilder.cpp` ~97).

**Out:**
- Plain Group nodes, TrackerNode and `NetworkNode` (its plugin knobs already come before the Node page): unchanged.
- Page order in saved projects: knob order is fixed at creation, and project load builds the knobs the same way, so no change to the serialisation format is made (and none is needed; the fork keeps no backward compatibility).

**Edge cases:**
- A builder with no pages of its own: the Node page stays first.
- A builder that adds knobs to the Node page, as `NodeGroup` does (Export as PyPlug, Convert to Group): they stay on the Node page wherever it moves.
- `getKnobByName(NATRON_PARAMETER_PAGE_NAME_EXTRA)` lookups are by name and unaffected by order.
- Python `getParam`/page listings change order only for builders.

**Assumptions:**
- The panel (`Gui/DockablePanel.cpp` / `NodeSettingsPanel`) opens on the first page in knob order, and no code assumes the Node page is index 0 for a group. P1.T1 greps `NATRON_PARAMETER_PAGE_NAME_EXTRA` and the page-index users before moving anything. If a hard dependency is found, fall back to the per-node fix (move each builder's page to index 0, as M482 did), and say so in the PR.

## Phase 922.1: Fix once in the core

- [x] M922.P1.T1 — Move the Node page after a NetworkBuilder's own pages (ce1a35d7a1)
  - files: `Engine/Node.cpp` (`initializeKnobs` ~5279, `initializeDefaultKnobs` ~5113), `Engine/Nodes/Geometry/GeoKernelGraph.cpp` (`initializeKnobs` ~208, on the M482 branch), `Engine/Nodes/Network/Kernel/KernelGroup.cpp` if it has the workaround
  - approach: after the `effectIsGroup` plugin-knob call, if the effect is a `NetworkBuilder`, move the Node page's entry in the knob list to follow the last page the builder created, using the same knob-list calls GeoKernelGraph uses. Drop GeoKernelGraph's special case in the same change (once M482 is merged, or in the M482 branch if it is still open; coordinate through the plan, not by editing that branch here).
  - verify: new gtest in `Tests/Scene/USDMaterialBuilder_Test.cpp`: creating a USDMaterialBuilder, the first knob in its list is its Controls page (`getKnobs()` order, first `KnobPage`), and the Node page is still present with its Export as PyPlug button. A second case with a generic NetworkBuilder test double if one exists. The bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M

- [x] M922.P1.T2 — GUI check: builder panels open on Controls (ce1a35d7a1)
  - files: new `Tests/gui/m922_networkbuilder_panel_page.py`
  - approach: create a USDMaterialBuilder (and a GeoKernelGraph once M482 is in), open each panel, and check that the current tab is Controls by reading the tab widget's current index through the panel's Python-visible page list or the test harness helper that other scripts use. Take one Xvfb screenshot per node for the user (share each as its own file).
  - verify: passes under Xvfb locally or through a remote `--gui` gate run.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests --gui Tests/gui/m922_networkbuilder_panel_page.py`, covering `ctest -R 'USDMaterialBuilder|KernelGraph|Group'`.

## Decisions

- 2026-12-14 — Planner default: fix once in `Node::initializeKnobs` (the inbox offered "apply the same to USDMaterialBuilder (or fix it once in Node::initializeKnobs)"); fall back to per-node only if P1.T1 finds a hard dependency on the Node page being first.
- 2026-12-24 — PR #800 review round 1 (Claude; Codex quota spent): 3 findings (1 minor, 2 nits), all fixed in 80965c9ab7 on milestone/m922-networkbuilder-panels-open-on-controls. The Node page is now appended last, a test covers a builder with no pages of its own, and the page-label loop is a shared test helper.
