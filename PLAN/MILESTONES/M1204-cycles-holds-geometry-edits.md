# M1204 - Cycles Holds Geometry Edits

Since F68 - Geometry USD Bridge Fixes (ee7fac2d3d), a geometry edit made while the 3D view renders with Cycles never reaches the staged natrongeo layer: Cycles keeps showing the old detail until the view goes back to Storm. `Tests/gui/m624_geo_delegate_switch.py` fails on main ("the edit reaches the Cycles layer in place").

Cause: switching to Cycles keeps the Storm engine alive but idle (`Gui/SceneViewport.cpp`, `switchRenderer`). `hydraLagsStage()` doesn't check the active renderer, so the switch's own stage edit leaves it true, and only a Storm render clears it (`noteHydraTookStage`). Every geometry edit is then held while Cycles renders. The hold only protects Storm's scene index, which the editor doesn't have under Cycles.

Found while gating F48 - Scatter Toolkit batch 1; the same fix rides that branch.

## Phase 1204.1: Fix

- [x] M1204.P1.T1 — Only Storm holds edits for the stage
  - files: Gui/SceneViewport.cpp (`hydraLagsStage`)
  - approach: `hydraLagsStage()` also requires `RenderDelegates::isStorm(rendererId)`, the check `noteHydraTookStage` already makes. Returning to Storm still holds edits until Storm renders.
  - verify: `Tests/gui/m624_geo_delegate_switch.py` passes; full ctest green.
  - size: S

**Verification gate:** full ctest green; remote GUI gate with `--gui "Tests/gui/m624_geo_delegate_switch.py"`.

## Decisions

- 2026-12-31 — Follow-up from F48 - Scatter Toolkit's gate 2 diagnosis; shipped to main on its own so main's m624 is fixed without waiting for F48 (PM).
- 2027-01-01 — Shipped: PR #925 merged to main as f6a8eff92b (gate 53002026804 and PR CI green; review clean) (PM).
