# M980 - Cancel Loads In Inspector Compare Mode

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

In the Scene Graph panel's inspector compare mode (M578 - Scene Diff Inspector And Writer), the compared node's stage (B) follows the shown stage's (A) payload loads through its own `SceneNodeStageSource` in `Gui/SceneGraphPanel.cpp`. Cancel Loads cancels A's pending loads but not B's. Cancelling B's naively leaves the panel's B load-tracking state waiting on batches that never answer, so it needs that state reworked.

Blocked on: M578 - Scene Diff Inspector And Writer reaching main with F38 - Scene Authoring And Lighting; the B-side load-tracking rework is designed at claim time.

Acceptance sketch:
- Cancel Loads stops pending payload loads on both sides, quickly, and B's load set ends equal to A's.
- The compare view stays usable afterwards: loading again on A loads on B.
- A GUI script checks both.
