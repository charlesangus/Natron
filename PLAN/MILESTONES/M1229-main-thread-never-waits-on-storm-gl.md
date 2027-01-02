# M1229 - Main Thread Never Waits On Storm GL

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Tagged by the user's direction (2027-01-02).

Follow-up from M798 - Forest Scale Viewer Benchmark (report `tools/bench/forest/REPORT.md` on branch milestone/m798-forest-scale-viewer-benchmark; VM runs 2 and 3, 2027-01-02, RTX 3090).

- Goal: keep the main thread off the GL driver lock while the render thread draws or uploads. Defer or move its GL calls (context makeCurrent, readbacks) so that no settle poll gap exceeds ~100 ms during loads, switches or slow frames.
   - Evidence: poll gaps of 11.3 s (Island open) and 2.1-3.5 s (every Island switch). Main-thread stacks wait in `pthread_mutex_lock` inside `libnvidia-glcore` under `QOpenGLContext`/`libGLX` while the render thread submits 4.4 s frames.
   - Expected gain: the UI stays responsive during heavy loads and frames, with no more freezes of several seconds.

Blocked on: nothing; elaborate at claim.
