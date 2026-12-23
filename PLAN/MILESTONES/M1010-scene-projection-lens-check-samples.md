# M1010 - Scene Projection Lens Check Samples

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Fix the `Tests/gui/scene_projection_delegates.py` timing flake "Lens None shows the lens-free picture again in Cycles" (M501 - Lens Maps In The Scene gate 3 run 50867385007, fast, 8561b71714: 93 of 94; passed on rerun 50874825835). The check exists only on `feature/f34-scene-lens-distortion`, so it was split out of M906 - Gate Flakes Round 2 (its P10.T3), which works on main. Suspected, not confirmed: the check compares two progressive Cycles pictures saved at different sample counts (the lens picture at 7 of 1024), so the noise exceeds the allowed 12 changed cells of about 13,700. Approach: log the sample count each picture is saved at and the changed-cell count; before saving, wait until the scene view reports the same final sample count (`natronSceneRefineConverged`, `natronSceneDrawnSamples`, `natronSceneSamples` are exposed to Python), with `POLL_TIMEOUT_S` as guard; keep the 12-cell limit. Cells over the limit at equal sample counts are a product bug (lens path left on after Lens None): report it with the pictures.

Blocked on: whether it ships on F34 - Scene Lens Distortion's branch (the check only exists there) — needs the `Feature` tag from /cat-plan.

Acceptance sketch:
- 10 consecutive passes in remote GUI gates (fast), each printing equal sample counts for the two pictures, zero FAIL lines.
