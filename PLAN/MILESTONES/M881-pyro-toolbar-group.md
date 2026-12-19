# M881 - Pyro Toolbar Group

Size M. Deps: none.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds a top-level Pyro toolbar entry with its own icon, replacing the VDB/Pyro submenu, and removes every in-node setup menu. It is first because every later pyro node registers in this group.

## Scope
**In:**
- `PLUGIN_GROUP_PYRO` "Pyro" replacing `PLUGIN_GROUP_VDB_PYRO` (`Global/Macros.h:293`). The five round-1 nodes move to it (`PyroSolver.h:374`, `PyroSourceNode.h:183`, `PyroBakeVolume.h:299`, `PyroPostProcess.h:121`, `VolumeRasterizeAttributes.h:79`).
- A `pyro.svg` icon.
- A third extra root in geometry toolbar mode (`Gui/GuiPrivate.cpp:653` holds two).
- The documentation group.
- Deleting `PyroQuickSetups.{h,cpp}` and every Quick Setup / Initialize menu: PyroSolver `:366-378`, PyroSource Initialize (`PyroSourceNode.cpp:750-760`), and PyroBakeVolume `:1157-1177`.
- PyroSource's default becomes density + temperature.

**Out:**
- Toolsets (M895).
- Microsolver nodes (M882 onwards register into the group).

**Edge cases:**
- Pyro also shows as a top-level entry in universal mode.
- The node-creation tab menu lists "Pyro/…" paths.

## Phase 881.1: Group and menu removal
- [x] M881.P1.T1 — Pyro group, icon and toolbar root
  - files: `Global/Macros.h`, `Gui/GuiApplicationManager.cpp` (~1389, 1421, 1467, 1974), `Gui/GuiPrivate.cpp:653`, `Gui/DocumentationManager.cpp:91,425`, `Gui/Resources/Images/natron/pyro.svg` (new), resource qrc, the five node headers' `.grouping`, `Tests/gui/m881_pyro_toolbar.py` (new)
  - approach: Mirror the Particles top-level wiring and grow the extra-roots array to three. Keep `PLUGIN_GROUP_VDB` for the general volume nodes.
  - verify: under Xvfb, `m881_pyro_toolbar.py` finds the Pyro button with its icon in geometry and universal modes, listing the five nodes, and finds no VDB/Pyro submenu. Screenshots go to the user.
  - size: M
- [x] M881.P1.T2 — Delete in-node setup menus; PyroSource smoke default
  - files: `Engine/Nodes/Pyro/PyroQuickSetups.{h,cpp}` (delete), `PyroSolver.cpp:366-378` and `runQuickSetup` (`:3355`), `PyroSourceNode.cpp` (Initialize menu, `pyroSourcePresetAttributes` `:750`), `PyroBakeVolume.cpp:1157-1177`, `Tests/Native/PyroQuickSetups_Test.cpp` (delete), `Tests/gui/m548_pyro_explosion.py` (delete), CMake lists, `Tests/Native/PyroSourceNode_Test.cpp`
  - approach:
    - Remove the menus, their builders and the `USDLight` include.
    - PyroSource has no Initialize menu. Its default attribute list is density + temperature (temperature 1).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`, compare with `nullptr`.
  - verify: the build compiles with no `PyroQuickSetups` references; `PyroSourceNode_Test` asserts a fresh PyroSource rasterizes both `density` and `temperature`.
  - size: M

**Verification gate:** full ctest green; `Tests/gui/m881_pyro_toolbar.py` passes under Xvfb; screenshots approved by the user.

## Decisions
- 2026-12-18: T1 7308d48949, T2 cd117ff79d, test fix 350c055890 on milestone/m881-pyro-toolbar-group. Gate: fast build + full ctest + AppImage + m881/toolbar_modes/m546/m547 GUI scripts green (runs 50386863715 and GUI re-run 50410536132). Screenshots sent to the user for approval.
- 2026-12-18 (user): toolbar screenshots approved.
- 2026-12-19: merged into feature/f35-pyro via PR #717 (cfdee7b1c3) after green PR CI 50419957417.
