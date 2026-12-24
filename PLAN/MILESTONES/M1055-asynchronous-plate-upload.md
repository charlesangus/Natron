# M1055 - Asynchronous Plate Upload

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Follow-up from M739 - Look-Through Plate Background (review of PR #785, finding 6, deferred). The look-through plate uploads its whole RGBA32F buffer with one synchronous `glTexImage2D`, inside whichever draw comes first after a new plate image arrives (`SceneViewportRenderer::uploadPlate`, `Gui/SceneViewport.cpp`). For a 4K plate that's about 130 MB per new frame, which can hitch the viewer during playback. Move the upload off the draw path: a PBO streamed across the shared contexts, or an upload on the render thread with the previous texture kept until it's ready. Also cover the remaining gap from the same review: an override source that isn't upstream of the viewer doesn't refresh when it's edited and no fetch is running, because `Node` has no hash-changed signal. And from round 2 of that review: renaming the node holding the plate override leaves the Plate button tooltip (`Gui/ViewerTab.cpp`, set on `plateOverrideChanged`) showing the old name until the override ends.

Blocked on: M739 - Look-Through Plate Background merging into F47 - Geometry Pin Alignment's branch, which this builds on.

Acceptance sketch:
- Playing back a 4K plate in look-through shows no draw-time upload hitch; the previous plate stays up until the new one is ready.
- Editing an override source that isn't upstream of the viewer refreshes the plate.
- Renaming the override owner updates the Plate button tooltip.
