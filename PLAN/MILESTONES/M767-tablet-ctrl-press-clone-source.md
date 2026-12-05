# M767 - Tablet Ctrl+Press Clone Source

In the 3D viewer, Ctrl+left-click sets the clone/reveal source for USDTexturePaint and GeoTexturePaint: `SceneViewport::mousePressEvent` offers an exact Ctrl+left press to `USDTexturePaintInteract::setCloneSource` before tumble. The pen path (`SceneViewport::event`, the `QEvent::TabletPress` branch, ~17806 in `Gui/SceneViewport.cpp` on `feature/f11-texture-painting`) doesn't do this, so with a tablet Ctrl+press still tumbles and the clone source can't be set. This milestone routes Ctrl+pen-press through the same arbitration and covers it in a GUI check. Origin: inbox entry 2026-12-04 (natron-executor-3, F11 - Texture Painting UAT round 3).

## Scope

**In:**
- A Ctrl+pen-press on the 3D viewer sets the clone source exactly as a Ctrl+left mouse press does, when the paint node's Clone or Reveal tool is selected and no stroke is open.
- A GUI check that sends a synthetic Ctrl `QTabletEvent` press and reads the `natronScenePaintCloneSource` property.

**Out:**
- Clone source in the 2D viewer (`ViewerGL`) and for other paint nodes.
- Changing which modifier sets the clone source, or making it a shortcut binding.

**Edge cases:**
- With any tool other than Clone or Reveal, or while a stroke is open, Ctrl+pen-press navigates (tumble) exactly as now.
- A pen press that misses the mesh: it falls through as the mouse path does. Match the mouse path, don't invent new behaviour.
- When the press sets the source, the tablet event is accepted so it doesn't also come back as a synthesized mouse press. A second, mouse-path set would be harmless but would push an extra undo step if setting the source is undoable. Check this.

**Assumptions:**
- The mouse-path Ctrl+click fix and the `natronScenePaintCloneSource` property are on `feature/f11-texture-painting` before this milestone starts. They were not on `origin` on 2026-12-05. The claiming PM confirms with `git grep setCloneSource origin/feature/f11-texture-painting -- Gui/SceneViewport.cpp`.

## Phase 767.1: Pen sets the clone source

- [ ] M767.P1.T1 — Route Ctrl+pen-press through the clone-source arbitration
  - files: `Gui/SceneViewport.cpp` (the `TabletPress` branch of `SceneViewport::event`, and `mousePressEvent`'s Ctrl+left clone-source block)
  - approach: move the mouse path's clone-source test (exact Ctrl+left, Clone or Reveal tool selected, no stroke open, offered to `USDTexturePaintInteract::setCloneSource` with the press position) into one private helper taking a position and modifiers, returning whether it consumed the press. Call it from `mousePressEvent` where the block is now. In the `TabletPress` branch, call it before the navigation-binding and paint tests, with `t->position()` and `t->modifiers()`. On consumption, `clearGesture()`, `t->accept()` and return true. Otherwise leave the existing flow untouched. The mouse path's behaviour must not change.
  - verify: builds; a manual pen check is not required here because P1.T2 covers it; the existing F11 GUI checks that touch clone (`grep -l Clone Tests/gui/*.py`) still pass.
  - size: M
- [ ] M767.P1.T2 — GUI check: Ctrl+pen-press sets the clone source
  - files: new `Tests/gui/m767_tablet_clone_source.py`, following the F11 clone-source GUI check that reads `natronScenePaintCloneSource` (find it with `grep -l natronScenePaintCloneSource Tests/gui/*.py`) and `Tests/gui/m315_direct_texel_paint.py` for scene setup
  - approach: set up a mesh with USDTexturePaint, select the Clone tool, then send a `QTabletEvent` (`QEvent.TabletPress` then `TabletRelease`, `Qt.LeftButton`, `Qt.ControlModifier`, pressure 1.0, a pointing device from `QPointingDevice.primaryPointingDevice()` or a stylus device) to the scene viewport with `QApplication.sendEvent`. Assert that `natronScenePaintCloneSource` changed to the pressed point and the camera did not move. Repeat with the Paint tool selected and assert that the source is unchanged (navigation path). Repeat for GeoTexturePaint. Mind PySide wrapper lifetimes: don't call `parentItem()`, keep wrappers alive.
  - verify: the script passes in the Xvfb GUI harness (`build/deeprepro/run-gui.sh`) or a remote `--gui` gate; temporarily reverting P1.T1 makes it fail.
  - size: M

**Verification gate:** build + the F11 clone GUI checks + `m767_tablet_clone_source.py` green on a `--gui` gate; PR CI green; the user confirms with a real pen in F11 - Texture Painting's UAT.
