# M1074 - Volume Range Analysis And Visualize Divisions

Stub. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

Blocked on: elaboration against the current microsolver code at claim time (the audit names the controls, not their semantics in the input-chain shape).

## Goal
Restore the value-range controls (user, 2026-12-25: "add back the visualize stuff"). (1) Compute Min Max Values: no node reports a volume's value range; VDBAnalysis has gradient, curvature, laplacian, closest point, divergence, curl, magnitude and normalize only. Add a way to compute a grid's min/max (VDBAnalysis operator or a Compute button) that range knobs can use. (2) VolumeVisualize: add Compute Range (fill the range from the field's min/max) and the guide divisions control (knob-map rows 224-225, `computeGuideRange`, `guideDivisions`); today it has a plain Range and no divisions.

Gate: ctest green; GUI check for the new controls under Xvfb; docs pages updated; labels equal readable script names.
