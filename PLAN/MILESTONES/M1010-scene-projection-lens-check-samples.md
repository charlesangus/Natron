# M1010 - Scene Projection Lens Check Samples

Fix the `Tests/gui/scene_projection_delegates.py` timing flake "Lens None shows the lens-free picture again in Cycles" (M501 - Lens Maps In The Scene gate 3 run 50867385007, fast, 8561b71714: 93 of 94; passed on rerun 50874825835). The check exists only on `feature/f34-scene-lens-distortion`, so it was split out of M906 - Gate Flakes Round 2 (its P10.T3), which works on main. Suspected, not confirmed: the check compares two progressive Cycles pictures saved at different sample counts (the lens picture at 7 of 1024), so the noise exceeds the allowed 12 changed cells of about 13,700. Approach: log the sample count each picture is saved at and the changed-cell count; before saving, wait until the scene view reports the same final sample count (`natronSceneRefineConverged`, `natronSceneDrawnSamples`, `natronSceneSamples` are exposed to Python), with `POLL_TIMEOUT_S` as guard; keep the 12-cell limit. Cells over the limit at equal sample counts are a product bug (lens path left on after Lens None): report it with the pictures.

## Phase 1010.1: Fix

- [x] M1010.P1.T1 — Compare the Lens None pictures at equal final sample counts
  - files: `Tests/gui/scene_projection_delegates.py` (on `feature/f34-scene-lens-distortion`)
  - approach: as above. Log the sample count each of the two pictures is saved at and the changed-cell count. Before saving each, poll until `natronSceneRefineConverged` is true and `natronSceneDrawnSamples` equals `natronSceneSamples`, bounded by `POLL_TIMEOUT_S`. Keep the 12-cell limit. If cells still exceed it at equal sample counts, stop and report it as a product bug with the pictures, rather than loosening the check.
  - verify: 10 consecutive passes of the script in remote GUI gates (fast), each printing equal sample counts for the two pictures, with zero FAIL lines.
  - size: M

**Verification gate:** 10 consecutive green remote GUI runs of `Tests/gui/scene_projection_delegates.py` on the F34 - Scene Lens Distortion branch, sample counts logged equal.

## Decisions

- 2026-12-24 — b925a35709: each compared picture waits for refine convergence (drawn == rendered samples) with the viewer's maxSamples at 16 for the lens section; 12-cell limit unchanged. Gate: GUI-only ×10 on F34 run 51047139916 (run 51630669236): 10/10 pass, 100/0 each; Cycles and MoonRay all three pictures at 16 of 16, 0 cells changed.
- 2026-12-24: review round 1 (PR #805) fixes broke Storm (non-progressive: no samples, no restart count); 35d6c76319 makes a non-progressive picture done once drawn, relying on the cell comparison. GUI-only x3 (run 51655229905) 3/3 PASS. Merged into the F34 branch as a1e3a9806b without PR CI (test-script-only diff; own gate stands in, the Feature PR runs full CI).
