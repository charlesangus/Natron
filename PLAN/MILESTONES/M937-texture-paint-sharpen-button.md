# M937 - Texture Paint Sharpen Button

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Found in the PR #671 review of M845 - GPU Clone And Smear Brushes (change-request, 2026-12-15, natron-executor-3); also on `ship/f11-texture-painting`.

No viewer toolbar action sets `eRotoToolSharpen` in 3D texture painting, so the user can't pick Sharpen there and the per-brush bench (`Tests/gui/m819_paint_perf.py`) can't cover it. Sharpen's GPU path landed in M845. Add the tool button next to Blur, as the 2D roto toolbar does, then add Sharpen to the bench's brush map and its visibility and zero-fallback checks.

Acceptance sketch:
- Sharpen can be picked from the 3D texture-painting toolbar.
- `Tests/gui/m819_paint_perf.py` covers Sharpen, including its visibility and zero-fallback checks.

## Scope

**In:**
- The toolbar action that sets `eRotoToolSharpen`, next to Blur.
- Sharpen in the bench's brush map and checks.

**Assumptions:**
- UI sign-off needs a screenshot of the toolbar shared with the user.
