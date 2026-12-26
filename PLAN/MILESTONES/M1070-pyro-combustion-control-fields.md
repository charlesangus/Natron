# M1070 - Pyro Combustion Control Fields

Stub. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

Blocked on: elaboration against the current microsolver code at claim time (the audit names the controls, not their semantics in the input-chain shape).

## Goal
Give PyroSolver's Combustion page a control-field set for each of Smoke, Temperature and Expansion, as the reference solver has: Use Control Field, Control Field, Control Range, Remap Control Field and Control Field Ramp. Today the Combustion page (`Engine/Nodes/Pyro/PyroSolver.cpp` ~1419-1478) has only the flame remap. Reuse the existing remap/control-field knob helpers the microsolvers use.

Gate: ctest green; GUI check for the new controls under Xvfb; docs pages updated; labels equal readable script names.
