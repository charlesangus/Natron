# M1019 - Native OpenDRT Node

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

OpenDRT v1.1.0 as a native node: every module and control (Tonescale, Creative White, Purity, Brilliance, Hue Shift, input gamut and transfer, display gamut, EOTF, surround, clamp, HDR peak and grey boost), the look and tonescale presets, and the tonescale overlay. It needs the M1018 - Camera Colour Library And Converters input stage.

Source: jedypod/open-display-transform (GPL-3.0, may be integrated; pin a commit, `main` was d6e81ea69be2 on 2026-12-23; OpenDRT's latest release is v1.1.0). Upstream ships Nuke `.nk` groups and Resolve `.dctl` only, no C++. Ported nodes take every control and default of the upstream node (a port means every control), and every node name carries a prefix (user, 2026-12-23).

Unblocked 2026-12-31: M1017 - Viewer Process Node landed; route decided in `DECISIONS/2026-12-31-opendrt-route-native-nodes.md` (native nodes + OCIO bake).

Acceptance sketch:
- Every upstream control and preset is present with upstream defaults.
- Output matches the DCTL reference per preset on a synthetic ramp/chart within tolerance, on CPU and GPU.
- The node works as the viewer process from M1017 - Viewer Process Node.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
