# M1062 - ImageWrangle Code Editor

Give ImageWrangle's snippet knob the kernel code editor that M954 - Kernel Code Editor And Highlighting added for the geometry, volume and particle wrangles and the kernel graph Code node. M954 deferred it (PR #806 review, finding 9) for two reasons. The highlighting catalogue from M952 - Kernel Function Catalogue has no image context, only geometry (particles alias it) and volume. And ImageWrangle has no diagnostic compile entry point for live error marks.

Needs:
- an image context in the kernel function catalogue: image bindables, the functions available to image kernels, and the right attribute sigils;
- a diagnostic compile API on ImageWrangle matching the one M954 added to kernel nodes, run off the GUI thread, with stale results dropped;
- `setAsKernelCode("image")` on ImageWrangle's snippet knob, so it gets the editor, highlighting, error marks, pop-out and editing aids;
- ImageWrangle keeps its own error bookkeeping (time, view, CPU-fallback messages) rather than the GeoWrangle/VolumeWrangle shared helper, unless that helper grows to cover them.

Stub: elaborate at claim time against the code M954 merged into F54 - Kernel Code Editor.
