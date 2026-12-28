# M1133 - Anchor UAT Round 2 Fixes

Fixes from the user's second UAT pass on F53 - Anchors And Links (2026-12-27). No further UAT: the user approves the anchor text size and the new anchor badge from screenshots, then F53 ships.

## Scope

**In:**
- The anchor Tab menus (A and Alt+A: Find Anchor / Link To Anchor) open with a blank filter every time, never the previous query or result.
- An anchor created inside a Backdrop prefixes the Backdrop's label (its user-facing label text), not its script name; fall back to the name only when the label is empty.
- Copy/paste of a dot anchor (a Dot made an anchor by the Shift+B/N/M label tools) behaves exactly like an anchor: wherever pasting an anchor would produce a Link, pasting a dot anchor produces a Link too.
- Anchor title text: smaller than now (somewhat larger than a regular node's is fine) and driven by the node's text size knob on the Node tab — the anchor raises that knob's default rather than overriding the drawn size, so the user's value always wins.
- An "anchor" badge on any node that a Local Link points at, drawn with the existing node badge system.

**Out:**
- Any other anchor behaviour change; Find/Link menu content and ranking stay as they are.

**Edge cases:**
- Backdrop label containing HTML/rich text or newlines: use its plain text, first line, trimmed.
- Nested Backdrops: the innermost Backdrop that contains the new anchor wins (same rule as the colour).
- A node targeted by several Local Links shows one badge; the badge disappears when the last Local Link is deleted or re-targeted, and survives save/load.
- Changing the text size knob on an existing anchor resizes its title live.

## Phase 1133.1: Fixes

- [x] M1133.P1.T1 — Anchor Tab menus start blank
  - files: `Gui/NodeGraphAnchors.cpp`, `Gui/AnchorDialog.cpp`/`.h`, the Tab menu widget they reuse
  - approach: clear the filter text and result selection each time the anchor menu opens; don't carry state between opens.
  - verify: GUI script opens Find Anchor, types a query, closes, reopens and checks the filter field is empty (both A and Alt+A paths).
  - size: M
- [x] M1133.P1.T2 — Backdrop label prefix
  - files: `Engine/Anchor.cpp`, `Gui/NodeGraphAnchors.cpp`, `Tests/gui/f53_anchor_backdrop_colour.py` or a new script
  - approach: where the Backdrop name is prefixed onto a new anchor's name, use the Backdrop's label knob plain text (first line, trimmed, sanitised to a valid anchor name), falling back to the script name when empty.
  - verify: GUI/gtest check creating an anchor inside a Backdrop labelled "Plates" named Backdrop1 gives a name starting with "Plates".
  - size: M
- [x] M1133.P1.T3 — Dot anchors paste like anchors
  - files: `Engine/Anchor.cpp`, the anchor-aware copy/paste code (see `Tests/gui/m901_anchor_paste.py`), `Tests/Engine/AnchorLink_Test.cpp`
  - approach: make the paste path's "is this an anchor" test include dot anchors so the anchor→Link substitution applies to them.
  - verify: test copying a dot anchor alone and pasting in the same project yields a Link targeting it, matching the existing anchor case.
  - size: M
- [x] M1133.P1.T4 — Anchor text size follows the Node tab knob
  - files: `Gui/AnchorGui.cpp`/`.h`, `Gui/NodeGui.cpp` (title font), the node text-size knob definition
  - approach: remove the anchor's own title font override; give anchors a larger default for the existing text size knob (modestly above a regular node's) so drawing goes through the normal knob path.
  - verify: GUI script checks the anchor's drawn title font follows the knob (change knob → size changes) and its default exceeds a regular node's by a modest factor; screenshot of an anchor next to a regular node.
  - size: M
- [x] M1133.P1.T5 — Anchor badge on Local Link targets
  - files: `Gui/NodeGui.cpp` badge drawing, `Engine/Anchor.cpp` Local Link target tracking, `Gui/Resources/Icons/natron/layout-anchor.svg`
  - approach: a node that is the target of at least one Local Link shows an anchor badge via the existing badge mechanism; refresh when Local Links are created, deleted, re-targeted or loaded.
  - verify: GUI script makes a Local Link to a Blur, checks the badge shows, deletes the link, checks it goes; screenshot of the badge.
  - size: M

**Verification gate:** ctest green; the F53 GUI scripts plus the new checks green; screenshots of the anchor text size beside a regular node and of the anchor badge approved by the user; PR CI green.

## Decisions

- 2026-12-27 (user): no further UAT for F53 after these fixes; screenshots of the anchor text size and the anchor badge are the sign-off.
- 2026-12-27 (natron-executor-2): implemented in 8dd8c9252d. Anchor label default is <font size="15"> (about 4pt over the 11pt default); the anchor-target badge sits on the top edge just right of the top-left corner (moved from the left edge, which collided with input arrows); Backdrop prefix falls back to body label, then Node tab label, then script name.
- 2026-12-28: merged into F53 as 4115d700c7 (PR #867), PR CI 52305010695 green; screenshots approved by the user.
