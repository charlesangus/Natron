# M723 - Viewer Pipe Insert Allowed

Reverses M277.P2.T1 (user, 2026-12-02): dropping a node on a Viewer pipe is allowed again. Dragging a Blur over a Read-to-Viewer pipe highlights it with no modifier, and dropping gives Read to Blur to Viewer, as M55 - Node Graph Polish first specified. The exclusion is at `Gui/NodeGraph20.cpp:329`.

## Scope

**In:**
- Viewer pipes are insert candidates for hover highlight and drop.

**Out:**
- Roto-brush input exclusion and the other eligibility rules, unchanged.

## Phase 723.1: Allow it

- [x] M723.P1.T1 — Let drag insertion target Viewer pipes
  - files: Gui/NodeGraph20.cpp (the isEffectViewer skip ~329), the splice tests and GUI scripts that assert the exclusion (grep Tests for the M277 viewer-pipe check)
  - approach: Remove the Viewer skip so a Viewer pipe is highlighted and spliced like any other; keep the Viewer-active-input and undo behaviour of an ordinary splice. Update the tests that asserted exclusion to assert insertion.
  - verify: Under Xvfb, dropping a Blur on a Read-to-Viewer pipe gives Read to Blur to Viewer and undoes as one step; the pipe highlights on hover.
  - size: M

## Decisions

- 2026-12-02 — viewer-pipes-insertable: M277.P2.T1 excluded Viewer pipes from drag insertion; the user changed their mind.
**Verification gate:** the updated splice tests and GUI script pass in a remote gate with `--gui`; PR CI green.
- 2026-12-03 (user) — Approved from the viewer-pipe screenshot. (PM) Merged as PR #504 (1b37cce35e) after two green PR CI attempts on run 47088315152.
