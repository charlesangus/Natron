# M1018 - Camera Colour Library And Converters

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

A shared camera-colour library (gamut primaries with matrices computed from them, and camera log curves), used by the DRT input stages, exposed as native GamutConvert and LogConvert nodes (CPU and Slang GPU). It covers what OCIO's built-in Studio config lacks: FilmLight E-Gamut/E-Gamut2 and T-Log, Fujifilm F-Gamut C, F-Log and F-Log2, Nikon N-Log, Leica L-Log, GoPro Protune, Sony S-Log2, Kodak Cineon, XYZ, and gamut-only or log-only conversion. A DCTL reference harness (the DCTL compiled as C++ through a shim header) that later ODT milestones reuse for parity goldens probably starts here.

Source: jedypod/open-display-transform (GPL-3.0, may be integrated; pin a commit, `main` was d6e81ea69be2 on 2026-12-23; OpenDRT's latest release is v1.1.0). Upstream ships Nuke `.nk` groups and Resolve `.dctl` only, no C++. Ported nodes take every control and default of the upstream node (a port means every control), and every node name carries a prefix (user, 2026-12-23).

Blocked on: nothing. M1017 - Viewer Process Node landed (2642bfb1a7) and the re-evaluation is recorded in `DECISIONS/2026-12-31-opendrt-route-native-nodes.md`.

Acceptance sketch:
- GamutConvert converts between every gamut in upstream GamutConvert/GamutConvertFull, with invert, and matches the DCTL reference.
- LogConvert encodes and decodes every curve in upstream LogConvert, and matches the DCTL reference.
- CPU and GPU agree within the documented tolerance.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
- 2026-12-31 — Route re-evaluated: native nodes, with an OCIO bake generated from them for the 3D viewport and other apps. This milestone starts now, before the other ODT stubs (user; `DECISIONS/2026-12-31-opendrt-route-native-nodes.md`).
