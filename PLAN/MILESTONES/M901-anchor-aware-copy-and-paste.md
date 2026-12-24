# M901 - Anchor-Aware Copy And Paste

E31 - Anchors And Links. Today paste restores inputs only between pasted nodes: `restoreConnections` (`Gui/NodeGraphPrivate10.cpp` ~:324-345) maps each saved input through `oldNewScriptNamesMap`, so an input whose source lies outside the selection is dropped. Pasted Links and Local Links from M900 - Anchor And Link Nodes must find their source again:
- A Link resolves by the anchor's stable `anchorId`, falling back to its name.
- A Local Link resolves by its source within the same project.
- Pasting anchors alone makes links to them.

## Scope

**In:**
- A pasted Link whose anchor is not in the clipboard reconnects, in this order:
  1. to the Anchor at the destination level whose `anchorId` matches;
  2. else to the one Anchor there whose name matches its `anchorName` (cross-project paste);
  3. else it stays disconnected with M900's missing-anchor warning.
- A pasted Local Link whose source is not in the clipboard reconnects to that source by script name, within the same project and level only. Otherwise it stays disconnected and warns.
- Pasted or duplicated Anchors get a fresh `anchorId`. A cut-and-paste keeps the original's.
- A clipboard of anchors only, copied rather than cut, pastes as one Link per anchor, connected to the original.
- Cutting and pasting anchors moves them, and their links stay connected through the kept `anchorId`.
- A GUI test script.

**Out:**
- Re-piping ordinary nodes' outside-selection inputs: none.
- Python `app.paste` API changes beyond what falls out of the shared paste path.

**Edge cases:**
- Anchor plus its links copied together: the pasted links connect to the pasted anchor (ordinary in-selection mapping) and take its new `anchorId`.
- A name fallback is ambiguous: names are unique per level (M900), so it can only fail by not finding a match.
- Pasting into a Group: lookups stay within that Group's level, since M900 refuses cross-level links.
- Paste Multiple and duplicate share the paste path and follow the same rules.
- A cut anchor pasted into another project: it keeps its `anchorId`, and that project's orphaned links with the same name re-adopt it through M900's rule.


## Decisions

- 2026-12-24 — A copy-paste or duplicate always gives each Anchor a fresh ID. M900's "fresh only when a live anchor holds it" rule stays as a uniqueness backstop, for example when a cut is pasted twice. Orphan adoption matches by anchorId as well as by name. The clipboard carries `cut` and `sourceGroup` in its YAML, because paste re-reads the system clipboard. A Local Link reconnects by script name only in the project and group it was copied from; otherwise it warns "Source X no longer exists".
- 2026-12-24 — Duplicating a selection of only Anchors creates Links, since duplicate follows the paste rules. Inline Group is exempt and keeps anchors. Anchors-only pastes skip the paste-onto-selection splice.
- 2026-12-24 — Review round 1 (Claude: 0 high, 2 medium, 6 low). Six fixed. Group From Selection now keeps anchor IDs through a three-way paste ID mode (Fresh / Keep / Replace) and `kCreateNodeArgsPropReplacedNode`. Two declined: a Link matches an anchor by name at any group level, the same rule as M900 adoption, with cross-project paste only the motivating case; and labels are script names in this fork.

## Phase 901.1: Paste rules

- [x] M901.P1.T1 — Pasted links find their source (23fa7777d7)
  - files: `Gui/NodeGraphPrivate10.cpp` (`pasteNodesInternal`, `restoreConnections`), `Gui/NodeGraphPrivate.h`
  - approach:
    - After the existing mapping, take each pasted Link whose input was not mapped. Resolve it against the destination group's Anchors by `anchorId`, then by `anchorName`.
    - Take each pasted LocalLink whose input was not mapped. Resolve its saved input script name in the destination group, only when pasting into the project it was copied from.
    - Connect through the paste's undoable connect. Anything unresolved stays unconnected, and M900's warning shows.
  - verify: syntax-check. Covered by P2.T1.
  - size: M

- [x] M901.P1.T2 — Anchor identity on paste, and anchors-only paste makes links (23fa7777d7)
  - files: `Gui/NodeGraphPrivate10.cpp`, `Gui/NodeClipBoard.h`, `Gui/NodeGraph40.cpp` (`copySelectedNodes`/`cutSelectedNodes`)
  - approach:
    - Record in the clipboard whether it came from a cut.
    - A copy-paste or duplicate gives every pasted Anchor a fresh `anchorId`. A cut-paste keeps it.
    - If every clipboard node is an Anchor and it was a copy, create one Link per anchor at the paste position (side by side), connected to the original and resolved as in P1.T1, instead of duplicating the anchors.
    - One undo step.
  - verify: syntax-check. Covered by P2.T1.
  - size: M

## Phase 901.2: GUI check

- [x] M901.P2.T1 — GUI script for anchor paste rules (3ecfe36325)
  - files: `Tests/gui/m901_anchor_paste.py`
  - approach: Cover each case with a screenshot:
    - A Link copied and pasted alone connects to the original anchor.
    - An anchor copied alone and pasted produces a new Link to it, not a second anchor.
    - A cut and pasted anchor moves, keeps its `anchorId`, and its links stay connected.
    - An anchor plus link copied and pasted: the new link connects to the new anchor, whose `anchorId` differs.
    - A LocalLink copied alone and pasted reconnects to its source.
    - A Link pasted into a new project holding an anchor with the same name connects by name.
  - verify: passes in the remote GUI gate (`build.sh --gui Tests/gui/m901_anchor_paste.py`).
  - size: M

**Verification gate:** ctest green. The remote GUI gate passes with `Tests/gui/m901_anchor_paste.py` and M900's script. User acceptance happens at F53 - Anchors And Links' UAT.
- 2026-12-24 — Gate: build and ctest green on d5694f079d (run 51629804460). The GUI script needed three fixes: the Dot and Group plugin IDs, and the undo check scoped to the grouped anchor's links. With them, `m901_anchor_paste.py` passes 114/114 (run 51664069390, 30596734bb). Review replies are posted on PR #798.
