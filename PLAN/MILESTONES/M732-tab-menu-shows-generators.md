# M732 - Tab Menu Shows Generators

With a node selected, the Tab menu lists only nodes whose inputs accept the selection's output kind, so
generators (nodes with no inputs: Constant, CheckerBoard, Read, USD and geometry primitives) disappear.
This milestone keeps generators in that list (user, 2026-12-03).

Code (origin/main, 2026-12-03):
- The filter is Python: `_accepts_info()` in `Gui/Resources/TabTabTab/tabtabtab_natron.py` (~131-148),
  applied in `get_items()` (~503).
- `Gui/TabMenuBridge.cpp` (~430-446) passes `selectedKind` from `selectedOutputKind()` (~232).
- `Gui/GuiApplicationManager.cpp` (~1872-1885) sets each action's `kNodesMenuPropInputKind` (first
  input's kind, empty when the node has no inputs at all, masks included) and `kNodesMenuPropInputKinds`
  (non-mask kinds only). So `info[0] == ""` on an action with a plugin means a true generator; an empty
  `inputKinds` alone can also mean mask-only.
- Tests: `Tests/python/test_tabtabtab_natron.py` (`selectedKind` launches ~998-1016).

## Scope

**In:**
- Under the `selectedKind` filter, an action backed by a plugin with zero inputs is accepted.
- Generators rank like any other match (fuzzy score and recency); no section or demotion.

**Out:**
- Pipe-drag (`inputKind`) and scene-selection (`needsPrimPathKnob`) launches: unchanged, generators stay
  filtered there, since they can't take the input or the path.
- Tab in the viewer: M733 - Pointer-Routed Shortcuts.

**Edge cases:**
- A mask-only node (first input is a mask): not a generator, still filtered by kind as today.
- A script action with no plugin: the existing no-plugin rule is unchanged.

## Decisions

- 2026-12-03 — Generators bypass only the selection filter (user): pipe-drag and prim-path launches need a
  node that connects there.
- 2026-12-03 — Same ranking as other matches (user).

## Phase 732.1: Filter

- [ ] M732.P1.T1 — Accept generators under the selection filter
  - files: `Gui/Resources/TabTabTab/tabtabtab_natron.py`, `Tests/python/test_tabtabtab_natron.py`
  - approach: in `_accepts_info`, when `selectedKind` is set and the action has a plugin whose first-input
    kind (`info[0]`) is empty, accept it before the `selected not in input_kinds` rejection. Leave the
    `inputKind` and `needsPrimPathKnob` branches untouched. Update the docstring.
  - verify: new Python tests: with `selectedKind` image/scene/deep, a zero-input plugin action is listed; a
    mask-only action of another kind is not; with `inputKind` set, the zero-input action is still rejected.
    The whole `test_tabtabtab_natron.py` passes.
  - size: M

**Verification gate:** `Tests/python/test_tabtabtab_natron.py` passes in the release build's ctest; a
GUI script under Xvfb (`Tests/gui/m732_tab_generators.py`) selects a Blur on a Read, opens the Tab menu,
types "Constant" and finds it listed, then selects a USD node and finds a USD primitive generator listed.
UAT collected at F44 - UI Polish Batch III.
- 2026-12-20 — **Generators also show with a network selected** (user, during the F26 - MaterialX Rendering ship). An older shader-graph check (`m350_shader_tab_menu.py`) expected a selected network to list only nodes that take one. That check now allows zero-input generators, and the generator rule has no exception for network selections.
