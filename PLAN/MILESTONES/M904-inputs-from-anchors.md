# M904 - Inputs From Anchors

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

E31 - Anchors And Links. Wire inputs straight from anchors:
- Each node input in the properties panel gets an anchor dropdown that inserts a Link.
- "Set A / Set B / Set Mask / First Free Input" commands use the M902 picker.
- An optional leader-key HUD covers them.
- Links can cross Group levels: a link inside a Group can reference a root anchor, routed natively (for example through an auto-managed Group input) rather than refused as M900 does.

Raised by the user on 2026-12-18 and left out of E31's first cut.

Blocked on:
- the user scheduling it after E31's first cut (user, 2026-12-18);
- M900 - Anchor And Link Nodes settling the link model, since cross-level routing changes M900's same-level rule;
- an unanswered design question on how a cross-level link is represented.

Acceptance sketch:
- Setting node input B from an anchor creates a connected Link in one undo step.
- A link inside a Group renders its root anchor's image, and survives save, load and copy-paste.
