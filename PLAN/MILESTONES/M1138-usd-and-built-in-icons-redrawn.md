# M1138 - USD And Built-In Icons Redrawn

Member of F69 - Vector Icons: branches off and merges into `feature/f69-vector-icons` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E10 - UI Polish.

Moves the remaining node icons to SVG: the USD nodes, whose PNGs are already line drawings without a source; the built-in nodes; and every node that still has no icon. Waits for F35 - Pyro and F51 - UI Polish Batch IV to land, because M825 - Icons For Remaining Native Nodes draws many of the missing ones there.

## Scope
**In:**
- SVGs for the USD node PNGs, the built-in nodes, GeoPin, and whatever `KNOWN_MISSING` in `Tests/gui/node_icons_present.py` still lists once both Features have landed.
- Icons added by F35 - Pyro and F51 - UI Polish Batch IV moved to direct SVG use.

**Out:**
- Interface icons: M1145 - Interface Icons As SVG.

**Edge cases:**
- Eleven USD material nodes share one sphere icon today. Each gets its own mark, so they can be told apart.

## Phase 1138.1: Redraw
- [ ] M1138.P1.T1 — USD scene and layer nodes
  - files: `Gui/Resources/Images/NativeNodes/`, `Engine/Nodes/Scene/` for USDCamera, USDCard, USDConfigureLayer, USDCube, USDCylinder, USDEditPrim, USDEditTransform, USDLayerBegin, USDLayerBreak, USDLayerEnd, USDLight, USDMerge, USDPrune, USDReference, USDRender, USDScopePrim, USDSetAttribute, USDSphere, USDVariant, USDVolume, USDWrite, USDXformPrim; `Gui/SceneGraphModel.cpp` (about lines 1878-1883)
  - approach: redraw each PNG as SVG per `tools/icons/STYLE.md`. USDEditPrim, USDEditTransform, USDSetAttribute and USDVariant share one axis icon today; give each its own mark.
  - verify: `node_icons_present.py` and `NodeIconCentring` pass, and the scene graph shows its icons.
  - size: L
- [ ] M1138.P1.T2 — USD material nodes
  - files: the same two places for USDApplyLook, USDAssignMaterial, USDBakeLook, USDBakeTextures, USDComponentGeometry, USDComponentGeometryVariants, USDComponentMaterial, USDComponentOutput, USDEmissiveMaterial, USDOpenPBR, USDPreviewSurface, USDShaderTweak, USDVolumeMaterial; `Engine/AppManager.cpp` (USDMaterialBuilder)
  - approach: one material sphere plus a distinct mark each.
  - verify: as T1, and no two nodes share an identical SVG.
  - size: L
- [ ] M1138.P1.T3 — Built-in nodes
  - files: `Engine/AppManager.cpp` (about lines 2366-2411), `Gui/Resources/Images/{backdrop_icon,output_icon,input_icon,group_icon,dot_icon,diskcache_icon,rotoNodeIcon,precompNodeIcon,trackerNodeIcon,joinViewsNode,oneViewNode,viewer_icon,readImage,writeImage}.*`, `Gui/GuiResources.qrc`, `Gui/ExportGroupTemplateDialog.cpp` (compares against `group_icon.png`, about line 303)
  - approach: some have an old SVG beside the PNG; those predate the style, so redraw them. Update every other user of each file (`git grep` the name).
  - verify: as T1, and exporting a group as a PyPlug still treats the default group icon as none.
  - size: L
- [ ] M1138.P1.T4 — Nodes with no icon
  - files: `Tests/gui/node_icons_present.py` (`KNOWN_MISSING`), `Gui/Resources/Images/NativeNodes/`, the listed nodes' NodeSpecs, `Engine/Nodes/Geometry/GeoPin.h`
  - approach: draw an icon for GeoPin and for every remaining `KNOWN_MISSING` entry, then empty the set. Move the F35 - Pyro and F51 - UI Polish Batch IV sources to direct use as M1135 - Vector Node Icon Drawing did.
  - verify: `KNOWN_MISSING` is empty and the script passes.
  - size: L
- [ ] M1138.P1.T5 — Every node icon is SVG
  - files: `Tests/gui/node_icons_present.py`, `Gui/CMakeLists.txt`, `tools/icons/`
  - approach: remove M1137 - Image Node Icons Redrawn's allow-list, drop the `*.png` glob, and delete any PNG tooling left without a user.
  - verify: `git ls-files Gui/Resources/Images/NativeNodes` lists no PNG and the script passes.
  - size: M

**Verification gate:** full ctest green; `node_icons_present.py` passes with no exceptions; contact sheet checked at 20 px as in M1137 - Image Node Icons Redrawn.
