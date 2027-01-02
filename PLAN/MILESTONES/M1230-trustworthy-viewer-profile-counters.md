# M1230 - Trustworthy Viewer Profile Counters

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Tagged by the user's direction (2027-01-02).

Follow-up from M798 - Forest Scale Viewer Benchmark (report `tools/bench/forest/REPORT.md` on branch milestone/m798-forest-scale-viewer-benchmark; VM runs 2 and 3, 2027-01-02, RTX 3090).

- Goal: profile spans and counters that a bench can trust without cross-checking screenshots.
     - The GPU span readback checks query availability and results. It reports a missing or absurd read as such, not as a huge or skipped sample.
     - Storm's per-frame item counters are consistent and never wrap.
     - The budget-box span reads ~0 when no rows are drawn.
     - The viewer exposes one per-frame "Storm frame valid" flag that the bench records.
   - Evidence: `gpuHydraRender` ~1.66×10^13 ms (three forest Full runs). No Hydra timer read in 90 frames in forest nocull Budgeted, and one in 90 in the sampled Full. `count_hydraItemsDrawn` of 2^32 after a failed draw. On Island, `hydraItemsDrawn` is 1-2 while draws take 4.4 s. The budget-box span reads 2.0-9.0 ms with zero rows. The bench's guard had to be added because a recorded 108 fps Full was an empty image, and it still cannot catch run 2's plausible-looking 10.3 ms failure.
   - Expected gain: every bench record's validity is decided by the viewer's own signals. The next profile should also use a `--debug-symbols` AppImage, so that Natron frames are named (this run's were not, and gdb sampled every 5.6 s).

Blocked on: nothing; elaborate at claim.
