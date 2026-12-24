# M1025 - Bake Node Look As OCIO View

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

An in-app action that bakes a DRT node's current look into a new OCIO view and reloads the config, so a finished look becomes a viewer and export view. Depends on the outcome of the M1024 - Picture Formation OCIO Config re-evaluation.

Source: jedypod/open-display-transform (GPL-3.0, may be integrated; pin a commit, `main` was d6e81ea69be2 on 2026-12-23; OpenDRT's latest release is v1.1.0). Upstream ships Nuke `.nk` groups and Resolve `.dctl` only, no C++. Ported nodes take every control and default of the upstream node (a port means every control), and every node name carries a prefix (user, 2026-12-23).

Blocked on: M1017 - Viewer Process Node landing on main, then a re-evaluation with the user of how OpenDRT is implemented and reaches the viewer and exports (user, 2026-12-23). Elaborate only after that re-evaluation is recorded in `DECISIONS/2026-12-23-open-display-transform-integration.md` or a successor.

Acceptance sketch:
- Baking a tweaked OpenDRT node adds a view that matches the node within the LUT error.
- The baked view travels with the project.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
