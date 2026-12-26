# M1075 - Pyro Stencil Fields And Filter Visualization

Stub. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

Blocked on: elaboration against the current microsolver code at claim time (the audit names the controls, not their semantics in the input-chain shape).

## Goal
(1) Stencil Field on the microsolvers that have no Control Field: PyroBuoyancy, PyroWind, PyroFieldForce and PyroDiffuse (the others cover it with their Control Field). (2) Hourglass filter visualisation: Visualize Filter Strength and its plane/mode controls, so the solver's hourglass filter strength can be viewed (today Export Guide Field covers the shaping nodes only), as a guide field drawn by VolumeVisualize.

Gate: ctest green; GUI check for the new controls under Xvfb; docs pages updated; labels equal readable script names.
- 2026-12-25: ships in one combined PR with M1070-M1075 (one PR CI, merge commit, per-milestone review), user.
