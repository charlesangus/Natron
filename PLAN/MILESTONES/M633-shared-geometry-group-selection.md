# M633 - Shared Geometry Group Selection

Extract the Group / Group Type logic into one shared component that every native geometry node uses, so no node reinvents it or differs from the others in how it presents or applies the rule (user, 2026-11-25, during M600 - Native Geometry UAT Round 2). Today a helper does part of the parsing (`Engine/Geo/GeoOpUtils.cpp:1330`, declared `GeoOpUtils.h:146`), called from `GeoDelete.cpp:76-80`, `GeoDisplace.cpp:274-276`, `GeoToUSD.cpp:755-757` and `GeoTransform.cpp:293-295`. But each node declares its own group knobs, and GeoUVProject only got a Group Type knob in M600. When in doubt, match Houdini's group-parameter behaviour.

## Scope

**In:**
- One component that owns:
  - the Group and Group Type knobs, their labels, tooltips and Guess-from-Group resolution;
  - the rule that a blank group means every element of the class;
  - mapping a point or primitive selection onto points, vertices or primitives;
  - leaving unselected elements untouched.
- Every Geo* node that takes a Group moved onto it, with one shared test.

**Out:**
- The viewer group picker (M608 - Geometry Group Picker), which consumes this component later.

**Edge cases:**
- **Group names a class that differs from Group Type:** convert it the same way in every node (a point group on a primitive op selects the primitives whose points are all in it, matching Houdini's default), and document the rule in the tooltip.
- **Saved projects:** no backward compatibility is needed; knob script names may stay the same where they already agree.

## Phase 633.1: Shared component

- [x] M633.P1.T1 — Audit every Geo* node's group knobs and selection rules
  - files: read-only: `Engine/Geo/*.cpp`, `Engine/Nodes/Geo*` (every node with a group knob, e.g. GeoTransform, GeoUVProject, GeoDisplace, GeoWrangle, GeoDelete, GeoToUSD); `.local/docs` Houdini group docs; table to `build/m633/group-audit.md`
  - approach: per node, list knob script names, labels, defaults, accepted group classes, Guess behaviour and how a selection maps to the element class it modifies. Note where they disagree and what Houdini does.
  - verify: the table covers every Geo* node with a group knob, with file:line
  - size: M
- [x] M633.P1.T2 — Write the shared group component and its test
  - files: new `Engine/Geo/GeoGroupSelection.{h,cpp}` (or extend `GeoOpUtils`), `Engine/CMakeLists.txt`; new `Tests/Native/GeoGroupSelection_Test.cpp`
  - approach: a class that declares the Group/Group Type knobs on a node (labels from script names), resolves Guess from the group's class, and returns a selection for the requested element class (points, vertices, primitives) using T1's agreed rules. Bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: the test covers blank group, each class-to-class mapping, Guess and unselected elements, all green
  - size: L

## Phase 633.2: Move the nodes onto it

- [x] M633.P2.T1 — Move every Geo* node with a group knob onto the shared component
  - files: each node from T1's table (`Engine/Nodes/Geo*` / `Engine/Geo/*`), and their existing node tests
  - approach: replace each node's group knobs and selection code with the component, keeping its script names. Remove the old per-node helpers once unused.
  - verify: every node's existing tests pass; a parametrised test runs the same group cases through each moved node
  - size: L

- [x] M633.P2.T2 — (moved to a follow-up, see Decisions) Move GeoWrangle and GeoKernelGraph onto the shared component
  - files: `Engine/Nodes/Geometry/GeoWrangle.{h,cpp}`, `Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}`, their tests
  - approach: after M483 - Particle Kernel Graph Node merges (it changes these files), replace their single-name group with `GeoGroupKnobs`; Group becomes a pattern and an unknown name selects nothing (user, 2026-12-21).
  - verify: their existing tests pass, updated for the pattern/unknown-name rule
  - size: M

**Verification gate:** full build and ctest green; Xvfb screenshot of two nodes' Group knobs side by side showing identical presentation, sent to the user.

## Decisions

- 2026-12-21 — P1 in 097be2fced: `Engine/Geo/GeoGroupSelection.{h,cpp}` (pure resolver + class conversion) and `Engine/Nodes/Geometry/GeoGroupKnobs.{h,cpp}` (knob declaration, Guess last and default, labels from script names), `Tests/Native/GeoGroupSelection_Test.cpp` (14 cases). Audit rules: point group on a primitive op needs all its points (GeoDelete keeps its own any-point promotion for deletion); per-node Guess fallback; Guess recognises vertex groups; blank = every element; unknown name selects nothing. Gate g1 green (ctest 1509).
- 2026-12-21 — (user) An explicit Group Type with a group of another class converts the group (same rule everywhere, in the tooltip), as this file planned, rather than erroring.
- 2026-12-21 — (user) GeoWrangle and GeoKernelGraph move onto the shared component: Group becomes a pattern and an unknown name selects nothing, like every other node.
- 2026-12-21 — P2.T1 excludes GeoWrangle and GeoKernelGraph: M483 - Particle Kernel Graph Node (doing, earlier row) changes GeoKernelGraph.{h,cpp}, GeoKernelCook.h and GeoWrangle.h on its branch. Split into P2.T2, run after M483 merges.
- 2026-12-21 — P2.T1 in 614137e2b2, f97c960822, 0cacc7cc19 (every Geo node with a group knob except Wrangle/KernelGraph; GeoOpUtils GeoGroupTypeEnum/geoGuessGroupType removed; new GeoGroupNodes_Test parametrised over Transform, AttribCreate, Peak, Delete). Gate g2 (run 50745632540): ctest 1509/1509 (NatronUtilityRasterPart4 retry), geo GUI scripts 6/8; m337_spreadsheet_geo and m600_nodes_selection fail only on the Scene Graph listing, which fails on main too (M907, inbox).
- 2026-12-21 — PM: M633 ships without P2.T2 rather than hold an 85-file branch until M483 - Particle Kernel Graph Node merges. Moving GeoWrangle and GeoKernelGraph onto the shared component (user decision: pattern, unknown name selects nothing) is filed as a follow-up milestone in the inbox. Group-knob screenshot sent (Tests/gui/m633_group_knobs.py, 19/19 locally on the g2 AppImage).
- 2026-12-21 — Review round 1 (Codex: 1 major, 3 minor, 2 nit) addressed in 750ce8a053: Reselect uses each node's own rules, PolyExtrude Split Group goes through the resolver, tooltips list every conversion, blank-means-none coverage for secondary groups; full per-node parametrised coverage deferred to the Wrangle/KernelGraph follow-up. The GUI check is renamed Tests/gui/geo_group_knobs_alike.py. Gate g3 running.
- 2026-12-21 — Gate g3 green on 750ce8a053 (run 50765156411: ctest 1511/1511; geo_group_knobs_alike 19/19, m361_geo_reselect 30/30, m608_group_picker 86/86, m414_advanced_modeling 55/55). Review round 1 closed (5 fixed, 1 deferred). PR #743 ready; PR CI 50789970475.
- 2026-12-21 — PR CI 50789970475 green; merged #743 as 5295b819b7.
