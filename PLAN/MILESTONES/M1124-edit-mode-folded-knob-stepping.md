# M1124 - Edit Mode Folded Knob Stepping

> Stub — elaborate at claim.

Blocked on: F65 - Edit Mode landing.

**Goal:** decide and implement how Edit Mode's Ctrl+Up/Down stepping and the n/N readout treat knobs inside folded groups, consistently with the pie menu and the label selection (which already include them).

**Context (deferred from F65's Feature review, 2026-12-27):** the pie and the label selection now count a knob in a folded group as eligible; stepping and the n/N count still skip it via isSecretRecursive(). Stepping onto a knob the user can't see needs a design call (unfold the group, skip, or show it only in the HUD).

**Verify:** stepping, the n/N readout, the pie and the selection agree on which knobs are eligible in a panel with a folded group.
