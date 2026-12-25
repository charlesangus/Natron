# M932 - Pyro Quick Setups Graph Entry

Follow-up from M548 - Pyro Quick Setups And Checkpoints' review (PR #661, finding 5, deferred), filed 2026-12-14. Belongs to F35 - Pyro, or a small follow-up after it.

The scope edge case "a Quick Setup run with no PyroSolver selected creates one" works only in the engine. `PyroQuickSetupCommand` accepts a null anchor, but the only way to run a setup is the menu on an existing PyroSolver, so nothing in the GUI reaches that path. Add a node-graph entry point that runs a setup with no solver selected, for example a Pyro Quick Setups submenu in the graph's right-click or Tab menu.

Acceptance sketch:
- A Quick Setup can be run from the node graph with no PyroSolver selected, and it creates the solver and its nodes.
- `Engine/Nodes/Pyro/docs/PyroSolver.md` describes only paths the GUI reaches.

## Scope

**In:**
- A graph right-click or Tab menu entry that runs each Quick Setup with a null anchor.
- Fixing the sentence in `Engine/Nodes/Pyro/docs/PyroSolver.md` that describes the unreachable path, if the entry point does not land.

**Assumptions:**
- UI sign-off needs screenshots of the new menu shared with the user.

## Phase 1.1: Close-out audit

- [x] M932.P1.T1 — Audit for leftover Quick Setup references
  - size: S
  - files: whole tree (read-only)
  - approach: `git grep -iE "QuickSetup|quick setup"` on feature/f35-pyro and on milestone/m895-pyro-toolsets.
  - verify: no hits.

## Decisions

- 2026-12-25: Superseded before it started. M881 - Pyro Toolbar Group (#717, cd117ff79d) removed the Quick Setups, `PyroQuickSetupCommand` and their menus and doc sentence; M895 - Pyro Toolsets' toolbar toolsets build a network with no solver selected. Audit: zero references on feature/f35-pyro and on the M895 branch. Closed with no code change and no PR.
