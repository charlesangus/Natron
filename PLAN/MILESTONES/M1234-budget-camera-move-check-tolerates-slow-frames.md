# M1234 - Budget Camera-Move Check Tolerates Slow Frames

**Goal:** `Tests/gui/scene_viewer_budget.py`'s "the applied budget holds while the camera moves" section can't flake when one software-GL frame runs longer than the viewer's camera-idle interval.

**Context:** deferred review finding on PR #967 (M1226 - Budget Counts Shown Purposes). M1226 rewrote the section for M679 - Viewer Budget Orbit Performance's camera-idle rule: 21 wheel steps 20 ms apart, asserting no budget request or apply mid-move. The viewer treats the camera as stopped when no camera frame arrives for 2x the average frame gap (clamped 60-250 ms), so a single frame slower than that under Xvfb/llvmpipe ends the move early and fails both checks. It passed 270/270 on remote run 53283566610, where frames took about 28 ms. Options: drive the move from the viewer's own frame cadence (wait for each camera frame before the next step), measure the idle interval the viewer is using and assert against it, or allow a mid-move solve only when a frame gap exceeded the interval. Tune against a real Xvfb run.

Stub: elaborate before starting.
