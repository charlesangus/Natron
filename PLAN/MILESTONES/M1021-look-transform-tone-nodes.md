# M1021 - Look Transform Tone Nodes

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

The look-transforms tone tools as native nodes: LinearGrade, ZoneGrade, ZoneExposureHigh, ZoneExposureLow, HighlightContrast, MidtoneContrast, ShadowContrast and XLog. Each tool is checked for scene-linear operation first (never port display-referred nodes). The Nuke group is the control reference where both exist; the DCTL is used for DCTL-only tools.

Source: jedypod/open-display-transform (GPL-3.0, may be integrated; pin a commit, `main` was d6e81ea69be2 on 2026-12-23; OpenDRT's latest release is v1.1.0). Upstream ships Nuke `.nk` groups and Resolve `.dctl` only, no C++. Ported nodes take every control and default of the upstream node (a port means every control), and every node name carries a prefix (user, 2026-12-23).

Blocked on: M1017 - Viewer Process Node landing on main, then a re-evaluation with the user of how OpenDRT is implemented and reaches the viewer and exports (user, 2026-12-23). Elaborate only after that re-evaluation is recorded in `DECISIONS/2026-12-23-open-display-transform-integration.md` or a successor.

Acceptance sketch:
- Every listed tool is a prefixed native node with all upstream controls, or is reported as display-referred and dropped.
- Each matches its reference within tolerance on CPU and GPU.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
