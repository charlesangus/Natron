# M1159 - Curve Kernel Rename

Rename F32 - Curve Networks' `curve_Wrangle` node to a kernel node, as M1067 - Kernel Node Naming And Creation Fixes did for every other wrangle node on main (12c743c17a). All paths are on `feature/f32-channel-networks`.

## Scope

**In:**
- Plug-in ID `curve_Wrangle` → `curve_Kernel`, label "Curve Kernel", class and files `CurveNetWrangle` → `CurveNetKernel`, macros, docs, icon, tests and GUI scripts.
- "wrangle" as a hidden search alias, so typing the old name still finds the node.

**Out:**
- Loading projects saved with the old ID (no backward compatibility in this fork).
- `CurveKernelGraph` and any behaviour change.

**Edge cases:**
- The new name must stay distinct from `CurveKernelGraph` in the Tab menu and docs, as GeoKernel is from GeoKernelGraph.

## Phase 1159.1: Rename

- [x] M1159.P1.T1 — Rename the node, its files and its registration
  - files: `Engine/Nodes/Network/CurveNet/CurveNetWrangle.{h,cpp}`, `Engine/Nodes/Network/CurveNet/docs/CurveNetWrangle.md`, `Engine/CMakeLists.txt` (275, 383), `Engine/AppManager.cpp` (215, 2471), `Gui/Resources/Images/NativeNodes/CurveNetWrangle.png` and its resource entry, `tools/icons/src/CurveNetWrangle.svg`
  - approach: `git mv` each file and rename `PLUGINID_CURVE_WRANGLE`, `kCurveNetWrangleParam*`, `registerCurveNetWranglePlugin`, the doc alias and the text. Put the old names in `layout.searchAliases`, modelled on `kGeoKernelSearchAliases` (`Engine/Nodes/Geometry/GeoKernel.h`).
  - verify: `git grep -i wrangle -- Engine/Nodes/Network Engine/AppManager.cpp Engine/CMakeLists.txt tools/icons` shows only the search aliases.
  - size: M
- [x] M1159.P1.T2 — Tests and GUI scripts follow the rename
  - files: `Tests/Network/CurveNetWrangle_Test.cpp` (renamed `CurveNetKernel_Test.cpp`), `Tests/Network/{CurveKernelGraph,CurveNetDocs,CurveNetExpression}_Test.cpp`, `Tests/CMakeLists.txt`, `Tests/gui/{curve_kernel_graph_workflow,curve_network_toolbar,node_icons_present}.py`
  - approach: rename IDs, includes, fixtures and check texts; add a check that the "wrangle" alias resolves to `curve_Kernel` and adds no menu entry, following M1067's test.
  - verify: the gate.
  - size: M
  - depends: M1159.P1.T1

**Verification gate:** `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/curve_kernel_graph_workflow.py Tests/gui/curve_network_toolbar.py Tests/gui/node_icons_present.py"` green on top of `feature/f32-channel-networks`. May share one gate with M1160 - Curve Cook Test Flakes. No UAT of its own.

**Shipped:** 2026-12-30 — PR #887 (squash d1907913c2) into `feature/f32-channel-networks`, together with M1160 - Curve Cook Test Flakes. Gate 7: ctest 1942/0, CurveNetCookSchedulerTest 40/40; gate 6b: CurveNetImageSample 40/40; PR CI 52741759270 green.
