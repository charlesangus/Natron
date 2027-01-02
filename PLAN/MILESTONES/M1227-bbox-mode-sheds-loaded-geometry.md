# M1227 - BBox Mode Sheds Loaded Geometry

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Tagged by the user's direction (2027-01-02).

Follow-up from M798 - Forest Scale Viewer Benchmark (report `tools/bench/forest/REPORT.md` on branch milestone/m798-forest-scale-viewer-benchmark; VM runs 2 and 3, 2027-01-02, RTX 3090).

- Goal: when USDRead draws bounding boxes on a stage whose payloads are loaded, Storm should neither draw nor cull the loaded geometry, and its GPU cost and VRAM should drop to a boxes-only level. Profile the mode first, with a `--debug-symbols` AppImage. At claim, check whether M1209's collection change already covers it. Hydra reports 1 draw item and no masked instances here, so it may not.
   - Evidence: Island BBox draws take 81.7 ms, cull 12.5 ms, 15.9 fps and 24.1 GB VRAM. Forest BBox (unloaded) takes 0.64-0.67 ms at 114-141 fps.
   - Expected gain: Island BBox orbit from 15.9 fps to well over 60 fps, and VRAM freed for the modes that draw.

Blocked on: nothing; elaborate at claim.
