# M1212 - Roto Paint Tree Nodes In Deactivated Layers

Goal: `RotoContext::getRotoPaintTreeNodes` (called from `Engine/ParallelRenderArgs.cpp` and `Engine/Node.cpp` ~4073) lists the internal nodes of every drawable in the paint tree, but its walk (`getCurvesByRenderOrder` → `appendToSelectedCurvesRecursively`) skips items inside deactivated layers even though those items' internal nodes stay wired into the Merge chain until the next tree refresh. Render setup may then miss nodes that are in the graph. Make it walk every wired item, deactivated layers included, as M812 - Roto Shape Insert Engine Cost did for hash marking (`appendDrawablesIncludingDeactivatedLayers` in `Engine/RotoContext.cpp`), and add a test that deactivates a layer and checks the listed nodes and the render.

Found during M812 (2027-01-01); predates it.

Blocked on: nothing; elaborate at claim.
