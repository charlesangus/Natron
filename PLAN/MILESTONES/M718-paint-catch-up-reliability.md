# M718 - Paint Catch-Up Reliability

Two follow-ups from M314 - Paint-Through Inputs: the GUI scripts wait on a heuristic for the paint queue to drain, and a failed or cancelled Direct paint leaves strokes replayed during it waiting for the next significant evaluate.

## Scope

**In:**
- A deterministic paint-idle signal, and the GUI scripts waiting on it.
- Rescheduling the catch-up when a Direct paint fails or is cancelled.

**Out:**
- Changing how strokes bake or replay.

## Phase 718.1: Paint-idle signal

- [ ] M718.P1.T1 — Expose a paint-idle property from USDTexturePaint
  - files: Engine/Nodes/Scene/USDTexturePaint.cpp, its Python binding or viewport property, Tests/Scene
  - approach: Expose a read-only property that is true only when no strokes are pending and no bake is in flight.
  - verify: gtest: false while a stroke is queued or a bake runs, true once both finish.
  - size: M

- [ ] M718.P1.T2 — Switch the paint GUI scripts to wait on the signal
  - files: Tests/gui/m314_paint_through.py, Tests/gui/m53*.py, Tests/gui/m315*.py
  - approach: Replace the bakeGeneration-unchanged-for-5-s wait with a poll on the paint-idle property with a generous timeout.
  - verify: The three scripts pass under Xvfb with the heuristic wait removed.
  - size: M

## Phase 718.2: Catch-up on failure

- [ ] M718.P2.T1 — Reschedule the catch-up when a Direct paint fails or is cancelled
  - files: USDTexturePaint::enqueueDirectPaint in Engine/Nodes/Scene/USDTexturePaint.cpp, Tests/Scene
  - approach: When `ok == false`, reschedule the catch-up as the success path does, so strokes replayed during the failed paint are processed.
  - verify: gtest: a forced-failure Direct paint with strokes replayed during it ends with those strokes applied.
  - size: M

**Verification gate:** the new gtests pass and the three paint GUI scripts pass in a remote gate with `--gui`; PR CI green.
