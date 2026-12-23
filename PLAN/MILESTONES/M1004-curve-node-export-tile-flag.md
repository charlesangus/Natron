# M1004 - Curve Node Export Tile Flag

A clickable export flag on a curve node's tile in the node graph: it toggles the node's Export knob and shows at a glance whether the node exports its curves to knobs. F32 - Curve Networks keeps M487 - Curve Export And curveNet() to the Export and Export Prefix knobs on the Curve page (user, 2026-12-22); the tile flag is the follow-up. From natron-executor-5's inbox entry of 2026-12-22. It touches `Gui/NodeGui*`, so the node-graph GUI bench applies, and it is user-visible, so it needs screenshots.

## Scope

**In:**
- A badge on the tile of every curve node (`curve_*` plugin ids, `CurveNetNode` subclasses) that is lit when `export` is on, dimmed when off, and toggles the knob on click (one undo step).
- A tooltip giving the state and the Export Prefix target.
- Placement beside the other badges in both node layouts (`NodeGui`, `VerticalNodeGui`), with `curve_Output` and `curve_Export` showing none (M487.P2.T5 hides the knobs there).

**Out:**
- New export semantics, the binding rule or conflict warnings: M487.
- A badge for other node families.
- Changes to node-graph hit testing other than the badge's own hit area.

**Edge cases:**
- Export Prefix empty or unresolved while on: the badge is lit with a warning colour and tooltip, as the knob's own warning says.
- Several nodes selected: a click toggles only the node whose badge was hit.
- A locked or read-only project: the click does nothing and the tooltip says so, as the knob would refuse.
- Badge hit area tiny at low zoom: hit-test in node coordinates as the other badges do (the decorations item already has `collidesWithPath`).

**Assumptions:**
- Depends on M487.P2.T5 (the `export` and `exportPrefix` knobs). Neither exists on `origin/feature/f32-channel-networks` (head e923ff8d99, M486) or main yet: the names are from M487's plan (`export`, `exportPrefix`; plugin ids `curve_*`); recheck the constants when M487 merges.
- Confirmed on main: node badges are drawn, hit-tested and given tooltips by `NodeGuiDecorations` (`Gui/NodeGui.h:127-204`), created through `NodeGuiIndicator`, placed by `NodeGui::badgeCenter` (`Gui/NodeGui.cpp` ~2800) with the kinds listed in `NodeBadgeEnum` (`NodeGui.h:763`). No badge handles a click today: `NodeGraph::mousePressEvent` (`Gui/NodeGraph10.cpp:939`) never asks the decorations; the badge click is new.
- Curve nodes use the generic `NodeGui` (or `VerticalNodeGui`); no `CurveNetNodeGui` subclass exists on the feature branch (`git ls-tree` of `Gui/` found none).

## Phase 1004.1: The flag

- [ ] M1004.P1.T1 — Add the badge and its state
  - files: `Gui/NodeGui.{h,cpp}` (`NodeBadgeEnum` 763, `badgeDiameter`/`badgeCenter`/`badgeIndicator`/`isBadgeShown` ~2780-2880, the `NodeGuiIndicator` members ~1326-1345, the knob-change refresh near 4110), `Gui/VerticalNodeGui.{h,cpp}` (`kBadgeOrder` 112, `badgeCenter` 99), a vector icon in the style of the other badges
  - approach: Add `eNodeBadgeExport`. Create the indicator for nodes whose plugin id starts with `curve_` and that have the `export` knob; set it active when the knob is on and refresh it from the node's knob-changed path, as `eNodeBadgeExpression` is refreshed. Make a distinct on/off look (lit fill on, dim outline off). Tooltip from the knobs. Fits the vertical layout order.
  - verify: `GuiTests` `NodeGuiExportBadge.ShowsKnobState` (badge active follows the knob through set and undo), `.NoBadgeOnOtherNodes`, `.NoBadgeOnOutputOrExportNode`.
  - size: M

- [ ] M1004.P1.T2 — Click toggles the knob
  - files: `Gui/NodeGraph10.cpp` (`mousePressEvent` ~939), `Gui/NodeGuiDecorations` in `Gui/NodeGui.{h,cpp}` (add `badgeAt(const QPointF&)`), `Gui/NodeGraph.h` if a state is needed
  - approach: On a plain left press, before the node-drag path starts, ask the item under the cursor: if it is a `NodeGuiDecorations` whose hit badge is the export badge, toggle the node's `export` knob through the knob's undoable value-change path (the same call a panel click makes), accept the event and start no drag or selection. Other badges and other mouse buttons are unchanged.
  - verify: `GuiTests` `NodeGraphExportBadge.ClickTogglesExportOnce` (one press and release flips the knob, one undo restores it), `.ClickDoesNotDragOrSelectOtherNodes`, `.OtherBadgesStillOnlyShowTooltips`; `Tests/gui/curve_export_tile_flag.py` below.
  - size: M

- [ ] M1004.P1.T3 — GUI script and screenshots
  - files: new `Tests/gui/curve_export_tile_flag.py`
  - approach: At 1920x1080 under the harness: a curve network with a Wave node and a Transform target; click the tile flag, check the Transform's driven knob value and the Export knob state, take a shot of the lit tile, click again, take a shot of the off tile. Check that the flag is on tiles in the horizontal and vertical layouts. One screenshot per state; send each to the user separately.
  - verify: script passes in the gate with explicit `--gui Tests/gui/curve_export_tile_flag.py`; screenshots shared and the user OKs them before the milestone is checked off.
  - size: M

**Verification gate:** remote `tools/ci/remote/build.sh fast --tests --gui Tests/gui/curve_export_tile_flag.py`, PR CI green. The diff touches `Gui/NodeGui*`, so run the node-graph GUI bench: `tools/bench/gui/run.sh --xvfb` then `compare.py` against the gate baseline (a fresh main AppImage as the comparison, the committed baseline is stale). Needs Xvfb screenshots for the user. Starts after M487 is merged into F32's feature branch.
