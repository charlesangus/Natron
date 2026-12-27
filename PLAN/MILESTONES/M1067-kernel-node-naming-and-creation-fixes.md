# M1067 - Kernel Node Naming And Creation Fixes

Three small fixes the user found during F52 - Geometry Groups And Cleanup's UAT (2026-12-25). They likely predate F52. The user asked for them as one small fix milestone: mechanical changes, verified mechanically, no UAT, merge when ready.

## Scope

**In:**
- Kernel graph nodes (GeoKernelGraph, and every other kernel-graph type node if they share the problem) are created with their input connected to the selected node, like every other node.
- A geometry node created from the node graph gets no group selection. Only a node created from the viewer (Tab over the viewer) has its group field filled from the viewer selection.
- Every "wrangle" node is renamed to "kernel", matching the kernel graph nodes (e.g. GeoWrangle → GeoKernel). Hidden aliases keep the old names creating the new nodes (geowrangle → geokernel), and the kernel graphs get hidden aliases too (e.g. geovop → geokernelgraph).

**Out:**
- Loading projects saved with the old node names (no backward compatibility in this fork); the aliases are for creation by name only.
- Any other renames or behaviour changes in the kernel nodes.

**Edge cases:**
- Nothing selected when a kernel graph is created: no input connected, as for other nodes.
- Tab over the viewer with no viewer selection: the group field stays empty.
- Aliases are hidden: they create the node but never appear in the Tab menu or node menus as separate entries.

## Phase 1067.1: Fixes

- [x] M1067.P1.T1 — Kernel graph nodes connect to the selected node on creation (e819c469c8; unbuilt)
  - files: the kernel-graph node creation path (GeoKernelGraph and the other kernel-graph types; find where creation skips the usual connect-to-selection), plus a test
  - approach: find why kernel-graph nodes are created unconnected (likely a custom creation path that bypasses the normal auto-connect), and route every kernel-graph type through the normal one.
  - verify: a test or GUI-script check that each kernel-graph type created with a node selected has that node on its first input.
  - size: M
- [x] M1067.P1.T2 — Viewer group selection only fills nodes created from the viewer (e819c469c8; unbuilt)
  - files: the code that fills a new geometry node's group field from the viewer selection, plus a test
  - approach: fill the group only when the node is created from the viewer's Tab menu; creation from the node graph leaves it empty.
  - verify: a check that a geo node created from the node graph with a viewer selection active has an empty group field, and one created from the viewer has it filled.
  - size: M
- [x] M1067.P1.T3 — Rename wrangle nodes to kernel, with hidden aliases (e819c469c8; unbuilt)
  - files: every *Wrangle node (plugin IDs, labels, class/file names, docs, tests, GUI scripts, menus), the plugin alias mechanism
  - approach: rename each wrangle node to kernel (IDs, labels, docs); register hidden aliases for the old wrangle names and VOP-style names for the kernel graphs (e.g. geovop → geokernelgraph) that create the new node without a menu entry. If no hidden-alias mechanism exists, add a minimal one.
  - verify: grep shows no remaining user-facing "wrangle" names; a test that creating by each alias yields the new node and the aliases don't appear in the node menus.
  - size: M

**Verification gate:** build and ctest green; affected GUI scripts pass. No UAT (user, 2026-12-25).

## Decisions

- 2026-12-25 — **No UAT (user):** mechanical changes, verified mechanically; merge when ready.
- 2026-12-25 — **Builder auto-connect covers every builder:** the fix calls onGroupCreationFinished for every graph builder, so KernelGroup and USDMaterialBuilder now auto-connect to the selected node too, like plain Groups. **Aliases:** a minimal case-insensitive registry alias (AppManager::registerPluginAlias), used only for creation by name, never when loading a saved node: GeoWrangle, ImageWrangle, VolumeWrangle, ParticleWrangle → the Kernel nodes; geovop → GeoKernelGraph, particlevop → ParticleKernelGraph.
- 2026-12-25 — **Aliases are Tab search aliases (user):** reuse the existing NetworkNodeLayout searchAliases → natronSearchAliases → tabtabtab mechanism, extended to top-level plugins (geowrangle → GeoKernel, geovop → GeoKernelGraph, …). The plug-in ID alias added in e819c469c8 is removed; scripts use the new IDs.
- 2026-12-26 — Merged to main as 12c743c17a (#837). gate4 51952625623 green (1750/1750; GUI 121/88/74/51); review r1 4 findings fixed; PR CI 52000693599 green. No UAT (user).
