# OpenDRT route: native nodes, OCIO bake for exchange

User, 2026-12-31, the re-evaluation that `2026-12-23-open-display-transform-integration.md` deferred until M1017 - Viewer Process Node landed.

- **Route.** OpenDRT, Tesseract, Chromagnon and the look transforms are native CPU/Slang nodes, exact against the upstream DCTL through the reference harness. The 2D viewer runs them inside a Viewer Process group whose Process Output is Display Encoded. Exports place the same nodes before Write.
- **OCIO bake.** A baked OCIO config generated from the native nodes covers the 3D viewport (which still grades through an OCIO shader) and other applications. It is documented as approximate. There is still one implementation: the bake samples the nodes.
- **Stub consequences.** M1019 - Native OpenDRT Node and M1020 - Tesseract And Chromagnon Nodes stand as written. M1024 - Picture Formation OCIO Config shrinks to exporting the nodes as an OCIO config for the 3D viewport and other apps. M1025 - Bake Node Look As OCIO View becomes optional. Whether Write or Render Output should call `ViewerInstance::getViewerProcessRender`, or a process group is placed before Write by hand, is settled when M1024 or M1032 - Recipe Driven Exports is elaborated.
- **Rejected.** Baked OCIO views only (a shaper plus 3D LUT is not exact, worst in HDR, and every control change needs a rebake). A native display stage in the viewer (a display-only transform outside the graph, with separate implementations needed for exports and the 3D viewport).
- **M1018 - Camera Colour Library And Converters** is needed under every route and starts now (user).
