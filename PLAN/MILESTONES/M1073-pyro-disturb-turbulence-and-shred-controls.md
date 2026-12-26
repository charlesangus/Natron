# M1073 - Pyro Disturb, Turbulence And Shred Controls

Stub. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

Blocked on: elaboration against the current microsolver code at claim time (the audit names the controls, not their semantics in the input-chain shape).

## Goal
PyroDisturb gains Rotational Force. PyroTurbulence gains Grain and Attenuation. PyroShred gains the reference microsolver's gradient-stretch model controls (Temperature Threshold, Threshold Width, Squash, Stretch, Clip Gradient, Modify Temperature Through Shredding, Temp Influence Rate); today it ports only the solver-level noise shredding, a design call no decision records. Decide at elaboration whether the gradient-stretch model is a mode of PyroShred or replaces the current model (ask the user).

Gate: ctest green; GUI check for the new controls under Xvfb; docs pages updated; labels equal readable script names.
