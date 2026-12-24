# M1024 - Picture Formation OCIO Config

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Route A as first chosen (user, 2026-12-23, now pending re-evaluation): a bundled OCIO config generated from the native DRTs, with views per preset and per display (shaper plus 3D LUT), selectable in the project's OCIO config knob, so the viewer, exports and other DCCs share the looks. It may be dropped or reshaped by the re-evaluation.

Source: jedypod/open-display-transform (GPL-3.0, may be integrated; pin a commit, `main` was d6e81ea69be2 on 2026-12-23; OpenDRT's latest release is v1.1.0). Upstream ships Nuke `.nk` groups and Resolve `.dctl` only, no C++. Ported nodes take every control and default of the upstream node (a port means every control), and every node name carries a prefix (user, 2026-12-23).

Blocked on: M1017 - Viewer Process Node landing on main, then a re-evaluation with the user of how OpenDRT is implemented and reaches the viewer and exports (user, 2026-12-23). Elaborate only after that re-evaluation is recorded in `DECISIONS/2026-12-23-open-display-transform-integration.md` or a successor.

Acceptance sketch:
- The config loads in OCIO 2.5, and its views match the native nodes within a documented LUT error.
- The viewer and display-referred exports use the views with no new display path.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
