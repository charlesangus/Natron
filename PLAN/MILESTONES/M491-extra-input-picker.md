# M491 - Extra Input Picker

Make every input of a node reachable without moving other arrows. Today `NodeGui::initializeInputs` (`Gui/NodeGui.cpp`) stacks later inputs, such as RotoPaint's Vectors, on other arrows (user, F8 - Motion Vectors UAT, 2026-11-17). M550 - Classic Graph Shift-Drop Creation added `ConnectorCycle` (`Gui/ConnectorCycle.{h,cpp}`): after a Shift-drop or Tab creation, the plain wheel or Up/Down moves the new connection among the node's inputs, re-pointing one undo entry in place. This milestone makes that the only mechanism. After any pipe connect, Shift+scroll or Up/Down cycles the connection through the node's inputs, or through a port node's inputs or outputs on whichever end was connected. The cycle lasts until the next click, selection change, pipe drag or node move. Plain scroll goes back to navigating. There is no picker popup and no context-menu entry.

## Scope

**In:**
- One post-connect cycle (`ConnectorCycle`) for every connect gesture: an output stub dropped or picked up onto a node body, an arrowhead moved to another node, Shift-drop creation, Tab creation below a selection, and port-graph drops on a port or picks from the port body-drop list.
- The port graph's body-drop list (`openPortAttributeList`) lists only hidden attributes; a shown attribute is connected by dropping on its port (user, 2026-12-18).
- Gesture: Shift+wheel steps (either wheel axis, since X11 may report Shift+wheel as horizontal), Up/Down step, Enter keeps, Escape reverts the whole gesture. A plain wheel zooms and leaves the cycle live.
- End conditions: a mouse press, any other key, a selection change made after the cycle began, a pipe drag, a node move, or a new undo entry.
- Undo: the gesture is one undo entry, re-pointed in place on each step. One undo after any number of steps restores the state from before the gesture, and redo replays the final connection.

**Out:**
- The Ctrl+drop picker and the right-click "Connect Input" menu: not built (user, 2026-12-18). Branch `milestone/m491-extra-input-picker` is not carried.
- Arrow layout or drawing changes; the existing connector highlights show the candidates.
- Connections made by moving a node (kiss, splice insert), viewer number keys, paste and Python: no cycle.

**Edge cases:**
- Candidates are the input the gesture connected plus the free inputs that accept the source (`classicInputsTaking` order). Occupied inputs are skipped, so other arrows never move. Stepping away from an input the drop replaced gives its old source back.
- Fewer than two candidates: no cycle and no highlights.
- An input end dropped on a classic node connects that node's single output: nothing to cycle.
- Selection changes caused by the gesture itself (for example, the created node getting selected) do not end the cycle. `selectionChanged` is deferred (`Gui/NodeGraph.h:190`).
- A candidate refused at step time (cycle or kind check): skipped, as `ConnectorCycle::step` already does.

**Assumptions:**
- "Port node" means `PortNodeGui` (network nodes with input rows and named outputs). Classic GroupInput/GroupOutput nodes have one connector on each side, so nothing cycles there.

## Phase 491.1: One cycle, Shift+scroll

- [x] M491.P1.T1 — Generalise ConnectorCycle and move its gesture to Shift+wheel
  - files: `Gui/ConnectorCycle.{h,cpp}`, `Gui/NodeGraph30.cpp` (`wheelEvent` ~388), `Gui/NodeGraph25.cpp` (ShortcutOverride ~262, keyPress ~507), `Gui/NodeGraph10.cpp` (~811), `Gui/NodeGraph.cpp` (signal hookups), `Tests/gui/classic_graph_shift_drop.py`, `Tests/gui/classic_tab_cycle.py`, `Tests/gui/shader_graph_shift_drop.py`
  - approach: rename `created` to the connected node and reword the docs so the cycle no longer assumes a creation. `handleWheel` takes the event only when Shift is held, using `angleDelta().y()` or `.x()`, whichever is non-zero; otherwise it returns false and `wheelEvent` zooms as before. End with keep on `selectionChanged` when the selection differs from the one snapshotted at `begin()`, and on the start of a pipe drag or node move (the press path already ends it). Escape keeps `end(false)`: undo and discard. `disconnectLifted` runs only for creations. Update the wheel helpers in M550's tests to send `Qt.ShiftModifier`, and add one check that a plain wheel during a cycle zooms and leaves the connection and highlights in place.
  - verify: the three updated GUI scripts pass under Xvfb at 1920x1080, with keys sent to the graph widget; `classic_tab_cycle.py` asserts that a plain wheel no longer steps.
  - size: M

## Phase 491.2: Every connect starts the cycle

- [x] M491.P2.T1 — Classic drops start a cycle
  - files: `Gui/NodeGraphUndoRedo.{h,cpp}` (`ClassicWireCommand`), `Gui/NodeGraph15.cpp` (`connectSourceToPreferredInput` ~230, `moveInputArrowDestinationToNode` ~193, the release branch ~1636, pick-up connect ~770), `Tests/gui/connection_cycle.py` (new)
  - approach: `ClassicWireCommand` accepts an occupied input. It records the old source and restores it on undo or on `setInput` away. Both helpers push it (the move nests it under "Move pipe" after the disconnect child). Collect candidates before connecting, then `prepare()`, push, and `begin()` with the reused `ClassicWireRewire`. `TabCreationRewire` stays as it is.
  - verify: new script: Constant → RotoPaint (Bg). Drop a second Constant's stub on RotoPaint's body, then Shift+wheel to Vectors (11): Bg and Source are unchanged. Down/Up wrap. One undo restores the pre-drop graph, and redo gives Vectors. Escape reverts. A click ends the cycle, after which Shift+wheel does nothing. An arrowhead move cycles too. Screenshot mid-cycle.
  - size: L

- [x] M491.P2.T2 — Port-graph drops start a cycle
  - files: `Gui/NodeGraph15.cpp` (`dropPortPipe` ~1232-1335, `openPortAttributeList` ~1339, `PortWireRewire` ~999), `Gui/NodeGraphUndoRedo.{h,cpp}` if `PortWireCommand` needs an occupied-port case, `Tests/gui/connection_cycle.py`
  - approach: replace the plain `PortConnectCommand` push with a `PortWireCommand` (keeping the "Move connection" parent when a lifted input is disconnected). Candidates are `connectorsTakingPipe` on the connected end: inputs when an output was dropped on an input, outputs when an input was dropped on an output. A pick from the drop list prepares the same cycle once its port exists. `openPortAttributeList` lists only hidden attributes (shown ones are reached by dropping on their port); with no hidden attribute a body drop opens no list.
  - verify: the script builds BSDF and Math nodes in a shader graph, drops an output on a port and Shift+wheels through inputs, then drops an input end on a multi-output node and cycles outputs. A body drop lists only hidden attributes. One undo each. Screenshot.
  - size: M

**Verification gate:** release gate green per `.local/build-mode`; `connection_cycle.py`, `classic_graph_shift_drop.py`, `classic_tab_cycle.py` and `shader_graph_shift_drop.py` pass under Xvfb at 1920x1080; the GUI bench rule (board Context) is run and recorded, since the diff touches `Gui/NodeGraph*`; the user OKs the screenshots; a UAT AppImage and its steps .md are staged in build/appimages.

## Decisions

- 2026-12-18 — **Cycle details (user):** occupied inputs are skipped; Escape reverts the whole connect; "port nodes" are the shader-graph `PortNodeGui` nodes; the port body-drop list shows only hidden attributes, and a shown attribute is connected by dropping on its port. PM default: a one-line status-bar hint ("Shift+scroll or Up/Down: move connection") when a cycle with two or more candidates begins.

- 2026-12-18 — **UAT redesign (user):** replace the picker with one mechanism: after any pipe connect, and until any other click, selection, pipe or node move, shift-scroll (and Up/Down) cycles the connection through the node's inputs; on a port node it cycles inputs or outputs, whichever end of the pipe was connected. Remove the Ctrl+drop popup and the right-click "Connect Input" menu; there must not be two systems.
- 2026-12-18 — **Fold in M550's cycle (user):** M550 - Classic Graph Shift-Drop Creation's `ConnectorCycle` (scroll or Up/Down after a shift-drop creation) becomes this same post-connect cycle, and its gesture becomes shift-scroll everywhere, so plain scroll goes back to navigating. M550 is further along, so M491 waits for it to merge and then is re-elaborated on top of its code (status `blocked`).

- 2026-11-17 — **Picker only, opened by Ctrl+drop and right-click (user):** chosen over side stubs and a layout change, and over opening the list on every drop, so the common drop is unchanged.
- 2026-12-17 (user): wants to try the picker hands-on before sign-off. UAT AppImage plus steps .md after P1.T2 (context menu) lands.
- 2026-12-17: P1.T2 is done (7eca41ab20). Gate 2 (run 50172702164) passed ctest 1429/1429 and GUI 39/0. The UAT AppImage `Natron-m491-extra-input-picker` and its steps .md are staged in build/appimages. Docs are in `docs/node-graph-input-picker.md`, because the repo has no `Documentation/` node graph page.
- 2026-12-18: M550 merged (#697, a076088166); unblocked. Re-elaborating on main's `ConnectorCycle`: the picker branch is discarded and the milestone restarts from main.
- 2026-12-18: all four tasks done (09d3975b10, 732ed3ea3c, eb35f82996). The phase-1 gate was cancelled while queued; gate 1 covers the whole milestone with six GUI scripts. Nothing compiled locally (Docker down).
- 2026-12-18: gate 1 (run 50430366020) ctest 1453/1453 (NatronUtilityRasterPart4 retry flake), five GUI scripts green; connection_cycle needed two test-only fixes (f112268624, d1db50865b) and passed 133/0 in gate 3. Screenshots sent to the user. UAT round 2 staged: build/appimages/Natron-m491-extra-input-picker.{AppImage,md}. GUI bench still owed (Docker down after the reboot).
- 2026-12-19: UAT round 2 approved (user). Remaining: GUI bench, review round, main merge, PR CI, merge.
- 2026-12-19: GUI bench (gate rule), A/B on this host's Xvfb (N100) — main AppImage (de1ec8f51d, gate run 50488061187) vs M491 gate 4 AppImage (977f2b2f1c), preset gate, results in .local/tmp/m491-bench/. First pass flagged select_all@300 (+105%) and drag_move_1@300 (+27%); a 9-rep rerun of both flipped them to improvements (-34%, -26%) and flagged drag_move_1@3000 on one 292 ms stall that the first pass did not show. Read as noise: no regression. paste_1000@3000 is over budget on main and branch alike.
- 2026-12-19: merged main (M482 - Geometry VOP Node: port paths use getRealInput) b17ea9e7b5; gate 6 (run 50557293549) 1501/1501 + 5 GUI scripts green; PR CI green. Merged as PR #703 (72d3367cd3).
