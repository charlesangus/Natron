# M1027 - Exports Apply Viewer Process

Display-referred photo exports apply the viewer's OCIO display/view (F45 decision, 2026-12-18). Once F45 - Photo Library has landed, they also apply the viewer's process from M1017 - Viewer Process Node, so an export matches what the viewer shows.

## Scope

**In:**
- PhotoExport's display-referred path (JPEG, PNG, 8/16-bit TIFF) inserts the resolved process before its OCIODisplay. Display Encoded skips the view. Gain order and gain follow the viewer.

**Out:**
- Scene-linear EXR: the process is applied only when "bake view" is on.
- Node previews and thumbnails: they never apply the process.

## Phase 1027.1: Export wiring

- [ ] M1027.P1.T1 — Insert the viewer process into display-referred exports
  - files: Engine/Photo/PhotoExport.cpp (the viewTransform override, ~1121 on the F45 branch); Engine/ViewerProcess.{h,cpp}; Tests/PhotoExport_Test.cpp (or the F45 export test that exists)
  - approach:
    - Use `ViewerProcess::resolve` and `buildRenderContext` from M1017 - Viewer Process Node to run the process over the export input before OCIODisplay.
    - Skip OCIODisplay's view when the output is Display Encoded.
    - For EXR, apply the process only when bake view is on.
  - verify: ctest: a JPEG export with a ×2 process matches the viewer's drawn pixel for the same frame; EXR without bake view is unchanged; EXR with bake view includes the process.
  - size: M

**Verification gate:** full ctest green, including the new export cases.
