# M1076 - Anchor UAT Round 1 Fixes

Member of F53 - Anchors And Links (E31 - Anchors And Links). Fixes from the user's first UAT of the F53 AppImage on 2026-12-26. Work lands on `feature/f53-anchors-and-links` through this milestone's branch. The node shape item from the same UAT is M1077 - Node Shape System, which runs after this one.

Reference: the user's plugin `charlesangus/anchors` (`menu.py`, `anchor.py`, `anchors.py`, `labels.py`, `colors.py`; read with `gh api repos/charlesangus/anchors/contents/<file>`). Match its behaviour natively; never mention Nuke in code, docs or tooltips.

## Scope

**In**
- Default shortcuts taken from the plugin (see T1).
- Anchors created inside a coloured Backdrop take its exact colour.
- N renames an anchor.
- Link and Local Link inputs locked to their source everywhere: graph gestures and Python.
- Find and Link To Anchor use the Tab menu machinery: single click or Enter acts and closes.
- Alt+H toggles input visibility; on a connected Dot it turns the Dot into a Local Link, as the plugin does.
- Shift+M / Shift+N / Shift+B label tools (large/medium/small) and Ctrl+M append label, matching the plugin, including its behaviour of turning a labelled Dot into a dot anchor.

**Out**
- The node shape system and anchor/link tile drawing (M1077 - Node Shape System).
- Shift+A leader key (M904), spatial-view variants, old copy/paste commands.

**Edge cases**
- A source that only overlaps a Backdrop's edge; a source outside a Backdrop with the anchor placed inside.
- Renaming an anchor to a name an orphaned link carries (re-adoption); duplicate names.
- Undo of every locked-input refusal adds no undo entry.
- Alt+H on a Dot with no input, or on several selected nodes.

## Phase 1076.1: Fixes

- [x] M1076.P1.T1 — Plugin shortcuts and the smart Anchor command
  - size: M
  - files: `Gui/GuiApplicationManager10.cpp` (defaults ~1083-1127), `Gui/ActionShortcuts.h`, `Gui/NodeGraph25.cpp`, `Gui/NodeGraphAnchors.cpp`
  - approach: new "Anchor" action on plain A in the node-graph group: a node selected creates an anchor, an anchor selected opens Edit Anchor (rename/recolour), nothing selected opens Link To Anchor; a lone Backdrop gives a short refusal message (Backdrop setup is out of scope). Rebind: Find Anchor Alt+A, Jump To Anchor Alt+J, Cycle Anchor Links Alt+L, Anchor Back Alt+Z (Forward stays Alt+Shift+Z), Hide Inputs Alt+H, Link To Anchor Alt+Shift+A. Create Link and Create Anchor get no default key of their own (A covers them; both stay in the Edit menu). Create Local Link keeps Alt+Shift+L. Never take a key from an existing node-graph action: on a collision leave the anchor action unbound and record it.
  - verify: GUI script presses each key in all three selection states and checks the action ran; shortcut collision check over the node-graph and global groups.
- [x] M1076.P1.T2 — Anchor takes the Backdrop's exact colour
  - size: M
  - files: `Engine/Anchor.h`, `Engine/Anchor.cpp` (~84-175), `Gui/NodeGraphAnchors.cpp` (~86-96), `Tests/Engine/AnchorLink_Test.cpp`
  - approach: reproduce first in the GUI script. Containment uses the anchor's planned rect (falling back to the source's) and the smallest Backdrop containing that rect's centre, not the whole node rect. Colour is the Backdrop's exact colour (user, 2026-12-26).
  - verify: gtest on the containment rule; GUI script with a coloured Backdrop: source inside; source overlapping the edge; source outside with the anchor placed inside.
- [x] M1076.P1.T3 — N renames anchors
  - size: M
  - files: `Gui/NodeGraph25.cpp` (~686), `Gui/NodeGraph45.cpp` (~235-273, ~527-580), `Gui/NodeGraphAnchors.cpp`, new `Tests/gui/f53_rename_anchor.py`
  - approach: the script presses N on a Grade and on an Anchor and records where it fails (dialog closed on deactivation, refusal, key swallowed). N on an Anchor opens the Edit Anchor dialog (as A does). Fix the generic rename dialog too if it is the cause.
  - verify: the script; links follow the rename; undo restores the old name and links.
- [x] M1076.P1.T4 — Lock link inputs everywhere
  - size: M
  - files: `Engine/Node.h`, `Engine/NodeInputs.cpp` (~1046), `Gui/NodeGraph10.cpp` (~886-912, ~1155), `Gui/NodeGraph15.cpp` (~1907-1970), cut-line and splice code, `Gui/Edge.cpp`, the Python `connectInput`/`disconnectInput` bindings path
  - approach: `Node::isInputLocked(int)` true for a Link's and a Local Link's input 0 (user: lock everywhere, 2026-12-26). Graph drags, drops, cut line, splice, and Python connect/disconnect on a locked input are refused with a clear message. Only anchor commands (create, re-adopt, paste, undo, source deletion) change it, through an internal path that bypasses the lock.
  - verify: GUI script drags the link pipe, drops another output on the link input, cuts and splices, and calls connectInput/disconnectInput from Python; input unchanged, no undo entry; anchor commands still work.
- [x] M1076.P1.T5 — Find and Link To Anchor use the Tab menu
  - size: M
  - files: `Gui/Resources/TabTabTab/tabtabtab_natron.py`, `Gui/Resources/TabTabTab/tabtabtab_nuke_core.py` (plugin API ~44-95), `Gui/TabMenuBridge.h/.cpp`, `Gui/NodeGraph45.cpp`; delete `Gui/AnchorPicker.*`, `Gui/AnchorPickerMatch.h`, `Tests/AnchorPickerMatch_Test.cpp` and their CMake entries
  - approach: an anchors item source for the Tab menu core (its own weights file): items `Anchors/<name>`, plus `Backdrops/<label>` in Find mode, coloured by the anchor swatch; invoke jumps to the node or creates a link. Click and Enter act and close exactly as the Tab menu does. Ranking becomes the Tab menu's.
  - verify: `Tests/gui/m902_anchor_navigation.py` updated: single click and Enter both act and close, in Find and Link modes.
- [x] M1076.P1.T6 — Alt+H on a Dot makes a Local Link
  - size: M
  - files: `Gui/NodeGraph*.cpp` (hideInputs action), `Gui/NodeGraphAnchors.cpp`, `Engine/Anchor.cpp`
  - approach: follow the plugin's `anchors.toggle_input_visibility()`: Alt+H toggles hidden inputs; on a Dot with a connected input it replaces the Dot in place with a Local Link to the Dot's source, keeping position and downstream connections, as one undo step.
  - verify: GUI script: Alt+H on a Grade toggles its input edges; on a wired Dot it becomes a Local Link with the same source and outputs; undo restores the Dot.
- [x] M1076.P1.T7 — Label tools, dot anchors and Alt+H back to a Dot
  - size: L
  - files: `Gui/NodeGraphAnchors.cpp` or a new `Gui/NodeGraphLabels.cpp`, `Gui/GuiApplicationManager10.cpp`, `Engine/Anchor.*`, `Engine/Dot*`
  - approach: port `labels.py`: Shift+M / Shift+N / Shift+B create a large/medium/small label (on the selected Dot or Backdrop, or a new labelled Dot), Ctrl+M appends to a label. Match the plugin's dot-anchor behaviour (a labelled Dot becomes a dot anchor that links can target; see the plugin's README "dot anchors" and `docs/img/dot_anchors.png`). Check key collisions as in T1; record what a dot anchor is in Decisions before implementing.
  - verify: GUI script: each label key on a Dot and with nothing selected; a labelled Dot appears in Link To Anchor and a link to it follows renames.

**Verification gate:** fast build with ctest; `Tests/gui/m900_anchor_link_nodes.py`, `m901_anchor_copy_paste.py`, `m902_anchor_navigation.py`, `f53_rename_anchor.py` and the new scripts under Xvfb 1920x1080.

## Decisions

- 2026-12-26 (user, UAT round 1): shortcuts follow the plugin; Create Link has no key of its own (A with nothing selected).
- 2026-12-26 (user): an anchor inside a Backdrop takes the Backdrop's exact colour, no contrast shift.
- 2026-12-26 (user): Alt+H on a wired Dot turns it into a Local Link, as the plugin does; Shift+B/N/M label tools and dot anchors match the plugin.
- 2026-12-26 (user): link and Local Link inputs are locked everywhere, Python included.
- 2026-12-26 (natron-executor-2): T1-T6 in c3467c4a08 (milestone/m1076-anchor-uat-round-1-fixes), one opus unit, unbuilt until the gate; syntax-checked in natron-dev. Implementer calls: N's root cause not confirmed by reading (likely the frameless rename dialog never activated, so keys fell through to graph shortcuts and it self-closed); the dialog now activates and selects its text, and N on an anchor opens Edit Anchor. Cut line, splice and kiss skip a locked pipe silently. A Dot fed by an anchor becomes a Link (not a Local Link) on Alt+H, as the plugin does; a downstream Local Link on a replaced Dot is moved onto the new link. Extract keybind now goes through extractSelectedNode so the lock applies.
- 2026-12-26 (natron-executor-2): showing a link's input again turns it back into a plain Dot, as the plugin does (user asked to match the plugin's Alt+H behaviour); added to T7.
- 2026-12-26 (natron-executor-2): T7 in b7c9ad6c96. Plugin behaviour matched: label commands act on the first selected node (Backdrops included) and do nothing with nothing selected; Large = Dot 111 pt / other 33, Medium and Small change only Dots (66, 33); any sized label promotes a Dot to a dot anchor (hidden dotAnchor knob + anchor ID; name = label plain text; uncoloured Dots turn anchor purple). Links connect to dot anchors, follow relabel and recolour, and orphans re-adopt. No Anchor_Dot_ rename, since the name comes from the label. Paste-as-links not extended to dot anchors. Alt+H on a Link or Local Link turns it back into a plain Dot; a dot anchor is never replaced. Shift+M (Merge) and Shift+B (Blur) collide with node shortcuts, so Label Large and Label Small are unbound pending the user; Shift+N and Ctrl+M bound.
- 2026-12-26 (user): Label Large/Small take Shift+M/Shift+B (Merge and Blur lose those keys); with nothing selected the label keys create a new labelled Dot (a dot anchor).
- 2026-12-26 (natron-executor-2): gate2 (a5e53ffcfc) ctest green, 7 GUI scripts failed; fixed locally against the gate AppImage in 4bbdb5654b. Root causes: run-gui-test.sh bundled QtTest only when the script itself named it (imported helper did) so five scripts hung; anchor menu QActions were never added to the menu (Find listed nothing); EditNodeNameDialog: Enter -> accept() hides -> deactivation -> reject() inside accept(), dropping the rename. That last one is the likely cause of the user's "N doesn't rename" report, and it affects every node, not just anchors. Five scripts pass locally; m902, f53_label_dot_anchor, f53_rename_anchor need the app fixes. Next gate is combined with M1077 - Node Shape System (stacked; batched PR).
- 2026-12-27 (natron-executor-2): merged into feature/f53-anchors-and-links via batched PR #842 (merge commit 0c5d56bbd5) after the combined gate, reviews and green PR CI.
