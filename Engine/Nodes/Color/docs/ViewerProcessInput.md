# ViewerProcessInput

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| ViewerProcessInput | exact | none | copy, or a multiply by the viewer gain |

The image a viewer shows, inside a group used as a Viewer Process (`docs/design/viewer-process.md`). It reads the node named by the render context's `viewerProcess.input` and outputs it unchanged, multiplied in colour by `viewerProcess.gain` when the viewer's Gain Order is Before Process. Alpha is never scaled. The GPU path copies; a gain other than 1 renders on the CPU.

With no input named, as when the group is rendered outside a viewer, it outputs black over the project format and shows a warning, which clears once a render names an input. Its own group's Output, or a node inside that group, is never read as the input, as that would render the node again.

Covered by `Tests/Native/ViewerProcessInput_Test.cpp`.
