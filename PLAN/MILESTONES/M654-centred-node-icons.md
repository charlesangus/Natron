# M654 - Centred Node Icons

Node icons sit off-centre in the left toolbar and the node menus, Blur worst of all (user, 2026-11-29).
`makePluginGroupIcons` (`Gui/GuiApplicationManager.cpp` ~1403-1440) only scales each PNG with
`Qt::KeepAspectRatio`, so the artwork draws wherever its pixels sit. Scouting origin/main on 2026-11-29
measured the alpha bounding boxes of `Gui/Resources/Images/NativeNodes/*.png`, which are all 128x128.
Blur's content centre is about 30 px right of the middle. EdgeDetect is off by -22 px in x, ErodeDilate by
-20 px in x, DirBlur by (-6, +9), Bloom by about 7.5 px in x, and USDLight, USDScopePrim and USDXformPrim by
-6.5 to -8 px in y.

## Scope

**In:**
- Every PNG in `NativeNodes/` re-centred on its alpha bounding box inside its canvas.
- The pixmap builder pads a non-square icon into a centred square, so the toolbar and menus never
  stretch or offset one.
- A test that fails when a committed node icon is off-centre.

**Out:**
- New icons for nodes that have none: M655 - Geometry Submenus And Node Icons.
- Redrawing artwork. Icons are moved, never restyled.
- OFX plugin icons, which ship with their bundles.

**Edge cases:**
- Intentionally asymmetric artwork, such as an arrow: centre its bounding box all the same. The user
  reviews the screenshots.

## Phase 654.1: Centring

- [x] M654.P1.T1 — Re-centre the native node PNGs
  - files: `tools/icons/recentre_icons.py` (new), `Gui/Resources/Images/NativeNodes/*.png`
  - approach: a Python script using Pillow (pip `--user --break-system-packages` if it is missing). For
    each PNG it finds the alpha bounding box (alpha > 8) and pastes the cropped content centred on a
    transparent canvas of the same size. It does not resample, rounding toward the top-left on odd
    offsets. `--check` mode prints each icon more than 1 px off-centre and exits non-zero. Run it once and
    commit the rewritten PNGs. Keep the files small, since they are not LFS.
  - verify: `recentre_icons.py --check Gui/Resources/Images/NativeNodes` exits 0, and Blur, EdgeDetect,
    ErodeDilate, DirBlur, Bloom and USDLight are visibly centred in a contact image the script writes to
    `build/m654/` (not committed).
  - size: M

- [x] M654.P1.T2 — Centre non-square icons in the pixmap builder
  - files: `Gui/GuiApplicationManager.cpp` (`makePluginGroupIcons`)
  - approach: after `scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation)`, paint the result
    centred into a transparent `size x size` QPixmap with the source's device pixel ratio. Apply it on both
    the menu path and the toolbar path. Also set `setIconSize` on the toolbar buttons in
    `GuiPrivate::addToolButton` (`Gui/GuiPrivate.cpp` ~588) to `NATRON_TOOL_BUTTON_ICON_SIZE`, so the style
    default never decides the size.
  - verify: a GUI script, `Tests/gui/node_icon_centring.py`, run under Xvfb at 1920x1080, grabs the
    Filter toolbar button and the Blur menu entry and checks that the opaque-pixel centroid is within 1 px of
    the button centre. Screenshots go to the user.
  - size: M

- [x] M654.P1.T3 — Icon centring check in ctest
  - files: `Tests/CMakeLists.txt`, `tools/icons/recentre_icons.py`
  - approach: register `recentre_icons.py --check Gui/Resources/Images/NativeNodes` as a ctest
    (`NodeIconCentring`), so a future off-centre icon fails CI. Use the Python the other script tests use.
  - verify: `ctest -R NodeIconCentring` passes. It fails on a deliberately shifted copy of Blur.png in a
    temporary directory, which is not committed.
  - size: M

**Verification gate:** ctest `NodeIconCentring` and the GUI script `Tests/gui/node_icon_centring.py` pass
under Xvfb, and the user approves toolbar and menu screenshots of Blur, EdgeDetect, ErodeDilate and the
USD prims.
- 2026-12-04 — **User feedback on screenshots:** toolbar submenu icons look too small and too far from their text; recentring also moved icons that are off-centre by design (e.g. EdgeDetect). Fix the menu sizing/spacing, keep intentionally asymmetric icons as drawn (skip list in the check), user picks from a before/after sheet.
- 2026-12-04 — **Plugin icons are fixed in the plugin forks (user).** Off-centre OFX icons (ChromaBlur, CImg Blur, …) are recentred in one sweep in the openfx-misc fork (and other icon-shipping forks), with the pin bumped here; one cold asset rebuild.
- 2026-12-04 — **Approved (user).** Menu icon spacing and the recentred icons, with EdgeBlur and the Erode pair kept off-centre.
