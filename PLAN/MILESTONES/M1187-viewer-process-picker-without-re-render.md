# M1187 - Viewer Process Picker Without Re-Render

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Follow-up from the PR #907 review of M1017 - Viewer Process Node (findings 0, 3 and 8 there). The colour picker shows values from before the viewer process (user decision, 2026-12-23). `ViewerInstance::fetchPreProcessImage` (Engine/ViewerInstance.cpp ~913) gets that image through `EffectInstance::renderInputOrTakeFromStore`. The frame's image store erases the input image as soon as `ViewerProcessInput` releases it, before the viewer reads it, so a pick usually misses the store and calls `input->renderRoI`: a second render of the input, done on the CPU even when the viewer path ran on the GPU. A lookup-only fetch would always miss and show post-process values, so the fix is for the scheduler to count the viewer as a consumer of that image, or to add a cache-only lookup. Two smaller gaps belong with it. `ThePickerReadsTheImageBeforeTheProcess` (Tests/ViewerProcess_Test.cpp ~356) sets the pre-process image by hand rather than going through the real picker path, which needs a fake viewer UI harness like `ViewerUiContextLoss_Test`. And `getPreProcessImage` / `isViewerProcessApplied` re-run `ViewerProcess::resolve()` plus a full upstream `canProcess` walk on every pick and gain change; caching that needs invalidation on connections, disables, the enable knob and edits inside the group, so it should be measured with a bench first.

Blocked on: M1017 - Viewer Process Node merging, since this changes code that lands there.

Acceptance sketch:
- A pick with a viewer process active and the pre-process image no longer in the frame store returns pre-process values without rendering the input again (CPU or GPU).
- A gtest drives the real picker path, with a process that changes the value, and asserts the pre-process value.
- The resolve/applied check is no longer a full walk per pick, or a bench shows it doesn't matter.
