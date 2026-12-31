# M1200 - GeoAttribFromMap Camera Path Gtest

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Follow-up from the PR #912 review of M794 - Attribute From Map (finding 6). The Camera lookup path (Camera Prim, Fit Mode, Outside Value) is covered only by the GUI script; add a gtest that builds a ScenePayload with a camera and checks projected samples, including points outside the frame.

Blocked on: F48 - Scatter Toolkit batch 1 (PR #912) merging into feature/f48-scatter-toolkit, since this changes code that lands there.
