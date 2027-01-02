# M1232 - Render Output Edge Mode Black

## Goal

A USDRender node's output shows nothing outside its render window in the viewer, instead of the image's edge pixels stretched to the project format.

## Context

- Found during M760 - Utility Renderer Volumes' GUI check: a 320x180 Utility render in an HD project showed a grey column running from the top of the image to the top of the frame, where the light shaft met the image's top edge.
- Cause (pre-existing, not from M760): every node defaults to `EdgeMode::Stretch` (`Engine/NodeMetadata.cpp:87`, `Engine/EffectInstance.cpp:9127-9135`). Under Stretch the viewer draws its quad over the visible area, clipped to the project format (`Gui/ViewerGLPrivate.cpp:361-379`), and `GL_CLAMP_TO_EDGE` smears the edge rows. That drawing came from M136 - Edge Policy Investigation (3bf923b042).
- A render has no data outside its window, so Stretch is wrong for it. Nodes that want black call `metadata.setEdgeMode(EdgeMode::Black)` in their metadata override, e.g. `Engine/Nodes/Transform/LensDistortion.cpp:1394`. Nothing in the USDRender or Hydra render path does.
- Likely fix: set Black in USDRender's metadata override, then check other finite generators (USDRead's 2D outputs, renderer AOVs) for the same gap. Leave the viewer's Stretch behaviour alone; other nodes rely on it.
- Verify in the GUI, not just ctest: a small render in an HD project shows black outside its RoD.
