## Pending

### 2026-12-04T22:00:00Z — change-request — Tablet pen Ctrl+press sets the 3D clone source
- refs: F11
- from: natron-executor-3 (F11 - Texture Painting UAT round 3)

Ctrl+click now sets the clone/reveal source for USDTexturePaint and GeoTexturePaint in the 3D viewer, but only on the mouse path (`SceneViewport::mousePressEvent` offers an exact Ctrl+left press to `USDTexturePaintInteract::setCloneSource` before tumble). The `TabletPress` path is unchanged, so with a pen Ctrl+press still tumbles and there is no way to set the clone source from a tablet. Route Ctrl+pen-press through the same clone-source arbitration (Clone or Reveal tool selected, no stroke open; otherwise navigation as now), and cover it in a GUI check using the `natronScenePaintCloneSource` property. Small, E9.

