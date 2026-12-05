# M777 - Tablet Pen Clone Source

Ctrl+click sets the clone/reveal source for USDTexturePaint and GeoTexturePaint in the 3D viewer, but only on the mouse path. With a tablet pen, Ctrl+press still tumbles, so there is no way to set the clone source from a pen. From F11 - Texture Painting UAT round 3.

## Scope

**In:**
- Ctrl+pen-press in the 3D viewer sets the clone/reveal source under the same rules as Ctrl+click.
- A GUI check for both paths.

**Out:**
- Changing the 2D roto clone bindings.
- New clone-offset knobs.

## Phase 777.1: Pen clone source

- [ ] M777.P1.T1 — Route Ctrl+pen-press through the clone-source arbitration
  - files: Gui/SceneViewport.cpp (TabletPress handling, mousePressEvent clone block), Engine/Nodes/Scene/USDTexturePaintInteract.cpp
  - approach: Offer an exact Ctrl+pen press to `USDTexturePaintInteract::setCloneSource` exactly as the mouse path does: consumed only when the Clone or Reveal tool is selected and no stroke is open; otherwise the press falls through to navigation as today. Make sure a synthesized mouse press that follows the tablet event can't set it twice or start a stroke.
  - verify: GUI script: with Clone selected, a Ctrl+tablet press sets `natronScenePaintCloneSource`; with another tool it tumbles; plain pen press paints.
  - size: M

- [ ] M777.P1.T2 — GUI check for the 3D clone source
  - files: Tests/gui/m53_usd_texture_paint.py (or a new Tests/gui/m777_pen_clone_source.py)
  - approach: Select the Clone tool, Ctrl+click and Ctrl+tablet-press in the viewport, read `natronScenePaintCloneSource`, then paint a stroke and check the clone offset applies.
  - verify: The script passes in a remote gate with `--gui`.
  - size: M

**Verification gate:** the GUI check passes in a remote gate with `--gui`, plus the texture-paint GUI scripts; PR CI green.

- 2026-12-05 — Filed from F11 round-3 UAT (user asked for a new F11 member). Implemented on the F11 ship branch alongside the UAT fixes. (PM default)
