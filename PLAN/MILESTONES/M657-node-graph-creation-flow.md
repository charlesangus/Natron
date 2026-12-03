# M657 - Node Graph Creation Flow

Three node-graph interaction fixes (user, 2026-11-29):

- Creating a node leaves keyboard focus in the node graph, so the next Tab opens the Tab menu again.
- Shift-dropping a dragged pipe on empty space opens the Tab menu with no text prefilled. The node it
  creates is wired to that pipe.
- **E** selects every node upstream of the selection, not following hidden inputs (user, 2026-11-29).

Code (origin/main, 2026-11-29):
- Creation goes through `NodeGraph::createNodeGui` (`Gui/NodeGraph.cpp` ~700-725) and then
  `Gui::addVisibleDockablePanel` (`Gui/Gui15.cpp` ~639-730). No explicit `setFocus` call was found, so the
  panel's first knob or the Tab menu's close probably takes focus.
- Pipe release is the `eEventStateDraggingArrow` branch of `NodeGraph::mouseReleaseEvent`
  (`Gui/NodeGraph15.cpp` ~402-434). On empty space it disconnects the input and ignores modifiers.
- The Tab menu launches through `TabMenuBridge::launch(graph, LaunchContext)` (`Gui/TabMenuBridge.h:99`),
  and the `created` callback pattern is at `Gui/SceneSelectionActions.cpp` ~1728-1746.
- The Python side, `Gui/Resources/TabTabTab/tabtabtab_nuke_core.py` ~1033, has a `_take_pending_text`.
- Hidden inputs: `Node::isInputVisible(int)` and the `hideInputs` knob (`Engine/Node.cpp` ~4087).
- The one-hop upstream select is `kShortcutIDActionGraphSelectUp` (`Gui/NodeGraph25.cpp` ~513). Plain E is
  unbound in the Node Graph group (Shift+E is Show Link Lines).

## Scope

**In:**
- Focus stays in the node graph after any creation from the Tab menu, the toolbar or the node menu, and
  after a shift-drop creation.
- Shift-release of a dragged pipe end on empty graph space:
  - It opens the Tab menu, empty and filtered by the pipe's data kind.
  - The new node is placed at the drop point and connected. A dragged input end connects the new node's
    output to that input. A dragged output end connects the source to the new node's preferred input.
  - Escape cancels and leaves the pipe as it was before the drag.
- **E** selects every node reachable upstream through visible inputs, adding to the selection. It skips an
  input with `isInputVisible()` false, and every input of a node whose Hide Inputs knob is on.

**Out:**
- Smarter input choice by data kind: M662 - Type-Aware Input Wiring. This milestone uses the existing
  preferred-input rule, and it picks up M662's rule automatically if M662 lands first.
- Plain release without Shift keeps today's disconnect.

**Edge cases:**
- Shift-drop while the Tab menu is unavailable (Python failed to load): fall back to the plain release
  behaviour, and log once.
- **E** on a node inside a Group follows only inputs within that graph. It does not descend into Group
  internals and does not cross the Group's Input nodes.
- Upstream cycles (expression links aren't edges): the walk keeps a visited set.

## Phase 657.1: Focus

- [x] M657.P1.T1 — Keep focus in the node graph after creation
  - files: `Gui/TabMenuBridge.cpp`, `Gui/NodeGraph.cpp`, `Gui/Gui15.cpp`
  - approach: first find who takes focus: log `QApplication::focusChanged` while creating a Blur from the
    Tab menu under Xvfb. Then, after the panel is added and the Tab menu has closed, return focus to the
    graph that created the node (`graph->setFocus(Qt::OtherFocusReason)`), deferred with
    `QTimer::singleShot(0)` so it runs after Qt's own focus handling. Do it in the one creation path every
    entry point shares, `NodeGraph::createNodeGui` when `kCreateNodeArgsPropSettingsOpened` is set, not per
    caller. Never steal focus from a floating panel the user has clicked into since.
  - verify: a GUI script, `Tests/gui/graph_focus_after_create.py`, run under Xvfb, creates nodes from the
    Tab menu and from the toolbar menu, then checks that `QApplication.focusWidget()` is the NodeGraph and
    that a synthesized Tab key opens the Tab menu a second time.
  - size: M

## Phase 657.2: Shift-drop

- [x] M657.P2.T1 — Prefill control in the Tab menu launch
  - files: `Gui/TabMenuBridge.h`, `Gui/TabMenuBridge.cpp`, `Gui/Resources/TabTabTab/tabtabtab_natron.py`,
    `Gui/Resources/TabTabTab/tabtabtab_nuke_core.py`
  - approach: add `std::optional<std::string> initialText` to `LaunchContext`. An engaged empty string
    clears any pending or remembered text. Pass it through to `tabtabtab_natron.launch` as a keyword
    argument and apply it in place of `_take_pending_text` when given. The default (disengaged) keeps
    today's behaviour.
  - verify: extend the existing TabTabTab Python test (find it under `Tests/` by grepping
    `tabtabtab_natron`) with a case where the last search was "blur" and a launch with `initial_text=""`
    shows an empty field.
  - size: M

- [x] M657.P2.T2 — Shift-release of a pipe opens the Tab menu
  - files: `Gui/NodeGraph15.cpp`, `Gui/NodeGraph.h`, `Gui/NodeGraphPrivate.h`
  - approach: in the `eEventStateDraggingArrow` release branch, before the disconnect, if Shift is held
    and nothing is nearby: record the edge's fixed node, the dragged end (input or output), the input index
    and the scene drop position. Restore the edge to its pre-drag state. Then call
    `TabMenuBridge::launch(this, ctx)` with `initialText = ""`, the pipe's data kind as the filter, and a
    `created` callback. The callback moves the node to the drop point and makes the connection as one undo
    step (an `UndoCommand` macro around node creation and `ConnectCommand`). For an input end it connects
    the new node's output to the recorded input. For an output end it connects the recorded source to
    `newNode->getPreferredInputForConnection()`.
  - verify: a GUI script, `Tests/gui/pipe_shift_drop_create.py`, run under Xvfb, drags a Read→Blur input
    pipe to empty space with Shift, checks the Tab menu is open with an empty field, triggers "Grade", and
    checks Read→Grade→Blur. One undo restores Read→Blur. An unshifted drop still disconnects.
  - size: M

## Phase 657.3: Select upstream

- [x] M657.P3.T1 — E selects all visible upstream nodes
  - files: `Gui/ActionShortcuts.h`, `Gui/GuiApplicationManager10.cpp`, `Gui/NodeGraph25.cpp`,
    `Gui/NodeGraph.h`
  - approach: register `kShortcutIDActionGraphSelectAllUpstream` ("selAllUpstream", "Select All Upstream",
    E) in the Node Graph group. The handler does a breadth-first walk from every selected node over
    `Node::getInput(i)`. It skips `i` when `!node->isInputVisible(i)`, skips all inputs when
    `node->getHideInputsKnobValue()` is on, and keeps a visited set. It adds the found nodes to the
    selection through the graph's normal selection API, so the properties panel and viewer follow as with a
    click selection.
  - verify: a GUI script, `Tests/gui/select_all_upstream.py`, run under Xvfb, builds a chain with a merge,
    a hidden input and a node with Hide Inputs on, presses E, and checks the exact selected set.
  - size: M

**Verification gate:** the build passes, and `graph_focus_after_create.py`, `pipe_shift_drop_create.py`,
`select_all_upstream.py` and the extended TabTabTab test pass under Xvfb. The existing node-graph GUI
scripts still pass.
- 2026-12-03 — **Shift-drop on a connected input inserts (PM):** the new node goes between the old source and the input (InsertNodeCommand), matching the verify (Read→Grade→Blur); an unconnected input gets only the new node output.
