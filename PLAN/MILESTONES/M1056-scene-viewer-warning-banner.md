# M1056 - Scene Viewer Warning Banner

Blocked on: elaboration at claim time.

**Goal:** the scene (3D) viewer shows upstream node warnings and errors the way the 2D viewer's banner does, including the collapsed one-line summary from M899 - Collapsible Viewer Warning Banner and the `viewerMessagesCollapsed` preference.

**Context:** when a viewer tab shows a scene, `Gui/ViewerTab.cpp` (~1906) hides the `ViewerGL` and shows `SceneViewport`, which draws only its own camera warning. The 2D banner lives in `ViewerGL::drawPersistentMessage` / `updatePersistentMessageToWidth` (`Gui/ViewerGL.cpp`), with the collapse state and click rect in `ViewerGLPrivate`. Found while implementing M899 - Collapsible Viewer Warning Banner (2026-12-24).
