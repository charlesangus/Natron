# M900 - Anchor And Link Nodes

First milestone of E31 - Anchors And Links, requested by the user on 2026-12-18. It takes the ideas of their Nuke plugin `charlesangus/anchors` and redesigns them natively rather than porting the plugin's compromises (user, 2026-12-18). That plugin fakes anchors with NoOps and links with hidden-input PostageStamps/NoOps/Dots, tied together by node names in user knobs. It has no callbacks, so labels go stale and links need Reconnect buttons. Natively, anchors and links are node types:
- A link's input is a real connection to its anchor, so its edge can be hidden while the graph still renders through it.
- A link tracks its anchor by a stable anchor ID rather than a node name.
- The link's name and colour follow the anchor live.
- A **Local Link**, the plugin's "Local Dot", is a core part: a hidden-edge link to any node at its level, for tidying long edges.

Existing pieces:
- `Engine/Dot.h`: a `NoOpBase` builtin registered in `AppManager::loadBuiltinNodePlugins`, `Engine/AppManager.cpp` ~:2202-2227.
- `Gui/DotGui.cpp`: the Dot's label item.
- The node-wide `hideInputs` knob, applied in `Edge::isVisible` (`Gui/Edge.cpp` ~:386-404).
- `Node` emits `scriptNameChanged`/`labelChanged` (`Engine/NodeName.cpp` ~:515).
- Colour is set by `Node::setColor` and `NodeGui::setCurrentColor`.

## Scope

**In:**
- An **Anchor** node: a pass-through with one input.
  - It has a name: its label, unique within its graph level.
  - It has a colour.
  - It has a hidden, persistent `anchorId` (a UUID made at creation).
  - It draws as a wide tile with its name in a large font.
- A **Link** node: a pass-through whose one input only an Anchor can feed.
  - It stores the anchor's `anchorId` and `anchorName`.
  - Its tile shows `→ <anchor name>` in the anchor's colour, following renames and recolours live.
- A **Local Link** node: a pass-through whose one input may be any node at its level. Its tile is burnt orange and labelled `Local: <source label>`, following renames live.
- Link and Local Link input edges are hidden unless the link or its source is selected. They are then drawn dashed (in the anchor's colour for a Link).
- Orphaned Links re-adopt by name: creating or renaming an anchor to the `anchorName` an orphaned Link at that level carries reconnects that link and takes over its `anchorId`.
- Graph commands with default shortcuts:
  - "Create Anchor" works from the selected node. It also creates one Link under the anchor, behind the Preferences bool `createLinkWithAnchor` ("Create Link With Anchor"), default on.
  - "Create Link" works from the selected anchor.
  - "Create Local Link" works from any selected node.
- An anchor name suggestion from the input: the Read file's stem without its version, frame tokens and extension, prefixed with the smallest containing Backdrop's label, and made unique at the level.

**Out:**
- Copy and paste rules (M901 - Anchor-Aware Copy And Paste).
- Pickers, jumping and history (M902 - Anchor Navigation And History).
- An anchors panel (M903 - Anchors Panel).
- Setting node inputs from anchors, and cross-Group links (M904 - Inputs From Anchors).
- An anchor flag on Dots or other nodes: none, the Anchor node is the only anchor (user, 2026-12-18).
- A spatial map of anchors: unplanned.
- Migrating Nuke-plugin knobs or `.nk` scripts: none.

**Edge cases:**
- Deleting an anchor:
  - Its links disconnect, keep `anchorId` and `anchorName`, draw greyed and warn ("Anchor <name> no longer exists").
  - Undoing the delete reconnects them through ordinary undo.
  - A new or renamed anchor later given that name at that level re-adopts them (user, 2026-12-18).
- Renaming an anchor to a name taken at its level: refused with a message, and the name is unchanged.
- Renaming an anchor: links follow by `anchorId`, so their `anchorName` and tile text update in the same undo step as the rename.
- Connecting a Link to a non-Anchor by drag or Python: refused through the input-connect check.
- Connecting a Link or Local Link to a node at another graph level: refused. Cross-level links are M904.
- Deleting a Local Link's source: the local link disconnects and warns. There is no re-adoption, since a local link is tied to one node.
- An anchor with no input: legal. Its links render nothing and nothing warns, the same as a disconnected Dot.
- Dozens of links on one anchor: the edges stay hidden until the anchor is selected, which shows them all dashed.

**Assumptions:**
- A node-type rule in `Edge::isVisible` is enough to hide one edge without a new edge kind.
- Engine-side colour changes are observable (a signal on `Node`, or the `NodeGui` colour path). If neither exists, P1.T2 adds a signal.

## Phase 900.1: Engine

- [x] M900.P1.T1 — Anchor, Link and Local Link builtin nodes
  - files: `Engine/Anchor.h`, `Engine/Anchor.cpp`, `Engine/Link.h`, `Engine/Link.cpp`, `Engine/AppManager.cpp` (`loadBuiltinNodePlugins`), `Engine/CMakeLists.txt` (or the source list Dot is in), `Engine/NodeInputs.cpp` (`canConnectInput`), `Tests/Engine/AnchorLink_Test.cpp`, `Tests/CMakeLists.txt`
  - approach:
    - Mirror `Dot`: `NoOpBase` subclasses with one input each, registered beside Dot.
      - `PLUGINID_NATRON_ANCHOR` (`fr.inria.built-in.Anchor`).
      - `PLUGINID_NATRON_LINK` (`.Link`).
      - `PLUGINID_NATRON_LOCALLINK` (`.LocalLink`). Link and LocalLink can share `Link.h/.cpp` with a mode flag.
    - Anchor has a hidden, persistent, non-hashed string knob `anchorId`. It gets a fresh UUID on creation and is never regenerated by load or undo.
    - Link has hidden, persistent `anchorId` and `anchorName` string knobs, written whenever its input connects.
    - `canConnectInput` refuses a Link's input from anything but an Anchor, and a Link's or LocalLink's input from another graph level.
  - verify: gtest:
    - All three nodes create.
    - Read → Anchor → Link and Read → LocalLink both render the Read's image unchanged.
    - A Link fed by a Constant is refused, while a LocalLink fed by a Constant is accepted.
    - A link to an Anchor inside a Group, made from root, is refused.
    - The Link's `anchorId` equals the anchor's after connecting.
    - `anchorId` survives a project save/load round trip.
  - size: M

- [x] M900.P1.T2 — Links follow their anchor and source
  - files: `Engine/Link.cpp`, `Engine/Link.h`, `Engine/Anchor.cpp`, `Engine/Node.h`/`Engine/Node.cpp` (only if a colour-changed signal must be added), `Tests/Engine/AnchorLink_Test.cpp`
  - approach:
    - A Link listens to its connected anchor's `labelChanged` and colour change. On each it updates `anchorName`, its label (`→ <name>`) and its colour, with no undo entry of its own, so the anchor's undo reverts both.
    - A LocalLink listens to its source's `labelChanged` and updates `Local: <label>`.
    - When the input is lost because the source was deleted, set the warning persistent message from Scope. A reconnect clears it.
  - verify: gtest:
    - Renaming and recolouring the anchor update the link's label, `anchorName` and colour.
    - Renaming a LocalLink's source updates its label.
    - Deleting the anchor leaves the link warned, with its `anchorId` and `anchorName` kept.
    - Undoing the delete reconnects the link and clears the warning.
  - size: M

- [x] M900.P1.T3 — Unique anchor names and re-adoption by name
  - files: `Engine/Anchor.cpp`, `Engine/Anchor.h`, `Engine/NodeName.cpp` (rename validation hook, if renames are validated there), `Tests/Engine/AnchorLink_Test.cpp`
  - approach:
    - Refuse an Anchor label already used by another Anchor in the same group, through the same path that refuses invalid names, with a message.
    - When an Anchor is created, or renamed to a name, scan its group for disconnected Links whose `anchorName` matches. Connect each one and set its `anchorId` to the anchor's, in the same undo step.
  - verify: gtest:
    - A duplicate rename is refused and the name is unchanged.
    - Delete anchor A, create a new anchor named A: the orphaned links reconnect and carry the new `anchorId`.
    - Undo the creation: they are orphaned again.
    - An anchor with the same name in another Group adopts nothing.
  - size: M

- [x] M900.P1.T4 — Anchor name suggestion
  - files: `Engine/Anchor.h`, `Engine/Anchor.cpp`, `Tests/Engine/AnchorLink_Test.cpp`
  - approach:
    - Add a static `Anchor::suggestName(const NodePtr& source)`.
    - Take the source's `filename` knob if it has one, else its label.
    - Take the file's base name and strip a trailing `_v\d+` / `.v\d+` version, frame tokens (`####`, `%0Nd`, `$F`, a trailing `.\d+`) and the extension.
    - Prefix it with the label of the smallest Backdrop containing the source node, as `<backdrop>_<stem>`.
    - Make the result a valid label, unique among the level's anchors (`_2`, `_3`, and so on).
  - verify: gtest for each stripping rule, the Backdrop prefix (nested Backdrops pick the smallest), the no-file fallback, and uniqueness.
  - size: M

## Phase 900.2: Node graph

- [x] M900.P2.T1 — Hidden link edges
  - files: `Gui/Edge.cpp`, `Gui/Edge.h`
  - approach:
    - In `Edge::isVisible`, hide the input edge of a Link or LocalLink unless it or its source is selected. When shown for that reason, draw it with a dashed pen: the anchor's colour for a Link, burnt orange for a LocalLink.
    - Make a source's selection change refresh its links' edges, the same way `onHideInputsKnobValueChanged` refreshes.
    - Output edges and other nodes are unaffected.
  - verify: syntax-check. Behaviour is covered by P3.T1's GUI script.
  - size: M

- [x] M900.P2.T2 — Anchor, Link and Local Link tiles
  - files: `Gui/AnchorGui.h`, `Gui/AnchorGui.cpp`, `Gui/LinkGui.h`, `Gui/LinkGui.cpp`, `Gui/NodeGraph*.cpp` (where `DotGui` is chosen for a Dot), `Gui/CMakeLists.txt`
  - approach:
    - `NodeGui` subclasses, created where `DotGui` is chosen.
    - AnchorGui is a wide tile with the name at about 2× the default label size, in the node's colour (default purple `#6f3399`).
    - LinkGui draws a normal-height tile:
      - A Link shows `→ <anchor name>` in the anchor's colour.
      - A LocalLink shows `Local: <source>` in burnt orange.
      - Either is greyed, with M452's warning badge, when its source is missing.
    - Readable at default zoom, and fits the 1920x1080 layout.
  - verify: syntax-check. Screenshots in P3.T1.
  - size: M

- [x] M900.P2.T3 — Create Anchor, Create Link and Create Local Link commands
  - files: `Gui/ActionShortcuts.h`, `Gui/ActionShortcuts.cpp`, `Gui/NodeGraph35.cpp` (action wiring), `Gui/NodeGraph45.cpp` (or wherever the graph's node actions live), the node graph right-click menu, `Engine/Settings.h`, `Engine/Settings.cpp` (`createLinkWithAnchor`)
  - approach:
    - "Create Anchor" with one non-anchor node selected opens a small dialog with the name, prefilled from `Anchor::suggestName`, and a colour, defaulting to the containing Backdrop's colour, else the source's tile colour, else purple. It inserts an Anchor below the node, wired to it, and, when `createLinkWithAnchor` is on, one Link under the anchor. With an anchor selected, the same command opens the dialog to rename or recolour it, with duplicate names refused inline.
    - "Create Link" with an anchor selected places a connected Link a node-height below and to the right, and selects it.
    - "Create Local Link" with any node selected does the same with a LocalLink.
    - Pick free default shortcuts (check every graph and global shortcut for collisions) and record them under `## Decisions`.
    - Each command is one undo step.
  - verify: syntax-check. Behaviour is in P3.T1.
  - size: M
- 2026-12-24 — Deleting a node that feeds a Link or Local Link disconnects the link instead of bridging it to the deleted node's input (`Node::deactivate`, mirrored in `ProjectMerge::removeAddedOperations`), so the link warns and can be re-adopted; undo restores the connection.

## Phase 900.3: GUI check

- [x] M900.P3.T1 — GUI script for anchors and links
  - files: `Tests/gui/m900_anchor_link_nodes.py`
  - approach:
    1. On a Read of a plate inside a labelled Backdrop, run Create Anchor and accept the suggestion. Check the name, the anchor and its auto link.
    2. Check the link's input edge is hidden with nothing selected and shown when the anchor is selected.
    3. Rename and recolour the anchor; check the link follows.
    4. Renaming a second anchor to the first's name is refused.
    5. Delete the anchor and check the link's warning. Undo and check it's restored.
    6. Delete the anchor again, create a new anchor with the same name, and check the link re-adopts it.
    7. Create Local Link from a Grade. Check its edge is hidden and its label follows the Grade's rename.
    8. A viewer on the link shows the plate.

    Save one screenshot per step.
  - verify: passes in the remote GUI gate (`build.sh --gui Tests/gui/m900_anchor_link_nodes.py`).
  - size: M

**Verification gate:** ctest green, including `AnchorLink_Test`. The remote GUI gate passes with `Tests/gui/m900_anchor_link_nodes.py`. Node graph screenshots (anchor, link, local link, hidden and shown edge, missing-anchor link) are shared with the user, one file each, and OK'd. User acceptance happens at F53 - Anchors And Links' UAT.

## Decisions

- 2026-12-18 — The anchor is its own node type, not a flag on Dots or other nodes: it is unambiguous to find, list and draw (user).
- 2026-12-18 — Links source only Anchors, and a separate Local Link node sources any node at its level: the local-dot workflow is core, but anchor links must stay auditable (user).
- 2026-12-18 — Links track anchors by a stable `anchorId`, not the node name: a native rebuild should be less fragile than the plugin's name-based links (user).
- 2026-12-18 — Orphaned links re-adopt an anchor later given their stored name at the same level (user).
- 2026-12-18 — Anchor names are unique per graph level (user).
- 2026-12-18 — Create Anchor adds one Link by default, behind the `createLinkWithAnchor` preference (user).
- 2026-12-18 — Link edges show only while the link or its source is selected, drawn dashed (user).
- 2026-12-23 — Links follow `Node::scriptNameChanged` (Node has no `labelChanged`; a node label is its script name) and a new `Node::userColorChanged`; the tile text is written to the node's Label knob for now, and a deliberate disconnect warns "is disconnected", distinct from a deleted source.
- 2026-12-23 — Duplicate anchor names are refused by the existing per-group script-name check; re-adoption runs in `Anchor::onEffectCreated` and `onScriptNameChanged`. The engine has no undo grouping, so "same undo step" is the GUI command's job (P2.T3) and the engine test checks deactivation instead.
- 2026-12-23 — Default shortcuts: Create Anchor Alt+A, Create Link Alt+L, Create Local Link Alt+Shift+L (action IDs `createAnchor`, `createAnchorLink`, `createLocalLink`; none collide in the node-graph, global or nodes groups). The commands also sit in the graph's Edit menu.
- 2026-12-24 — Review round 1 (PR #789), anchor IDs: a new anchor gets a fresh anchorId whenever another live anchor holds its ID, except during a project load. Paste and duplicate get fresh IDs; cut-then-paste and undoing a delete keep the original. Links pasted with their anchor follow the copy. A link pasted alone reconnects to the live anchor in its group holding its ID, or stays orphaned with the warning. M901's copy/paste rules build on this.
- 2026-12-24 — A link with a stored anchor name and no input warns "Anchor X no longer exists" from creation, so orphans survive save/load and paste. Loaded and pasted links follow later renames and recolours. Undoing a rename that adopted orphans orphans them again. Only `.digits` counts as a frame-number suffix in name suggestion, so `shot_010` keeps its number.
