"""Navigating while looking through a camera, unlocked, starts from the camera's view.

Graph: USDRead(scene-reference.usda), a perspective USDCamera (AimCam, at (-6, -1, 7) turned to
look at the red cube from below and the far side) and an orthographic USDCamera (OrthoCam, whose view is
6 scene units tall, aperture set from the project's metres per unit, from (5, 4, 8)) merged into Viewer1. The view draws unshaded, with no grid and no guides.

For each camera and for a pan (Alt+left), a tumble (Ctrl+left) and a fine wheel step, the script
frames the scene with A, so that the free camera sits elsewhere, looks through the camera from the
context menu, grabs the view, makes the smallest move the view takes (a 4-pixel drag, or a tenth
of a wheel notch), and grabs it again. The second image must be the first one moved by a few
pixels at most: the best match over shifts of up to 8 pixels, on images scaled down by 4, differs
by less than MOVE_LIMIT grey levels on average, and their scene footprints (the strongly coloured
pixels, sampled every MASK_STEP pixels) differ over less than SHIFT_LIMIT percent of their union. The
framed free view must differ from the camera's view by more than JUMP_FLOOR percent on the same
footprint measure, so that a snap back to it fails the SHIFT_LIMIT check. After the move the view no longer looks through the camera, and an orthographic camera hands off as an
orthographic view (natronSceneViewMode "orthographic").

Mouse and key events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
SETTLE_MS = 600
STARTUP_TIMEOUT_S = 60.0
# Ctrl+Left drag tumbles and Alt+Left drag pans in the first preset.
NAVIGATION_PRESET_DEFAULT = 0
# The HUD lines at the top and bottom of the view name the camera, so they are left out.
HUD_MARGIN = 28
SCALE_DOWN = 4
MAX_SHIFT = 2
MOVE_LIMIT = 6.0
# Grey levels barely tell the two views apart: both are mostly flat background around a red cube.
MASK_STEP = 4
MASK_SATURATION = 40
JUMP_FLOOR = 25.0
# The smallest moves shift the footprint by under 5 percent; a snap back to the framed view by over 45.
SHIFT_LIMIT = 12.0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QImage, QMouseEvent, QWheelEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import (FIXTURES, OUT, check, finish, menu_of, plugin_problem, report, require, run, section, shot,
                         widgets_of)
    import guitest

    scene_path = os.path.join(FIXTURES, "scene-reference.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(NAVIGATION_PRESET_DEFAULT)

    def require(ok, label, detail=""):
        """A failed require exits the process at once, past any finally, so the preference is put back first."""
        if not ok:
            navigation.setValue(original_navigation)
        guitest.require(ok, label, detail)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    usd = make("USDRead", 0, 0)
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    aim_cam = make("USDCamera", 200, 0)
    aim_cam.setScriptName("AimCam")
    aim_cam.getParam("translate").set(-6.0, -1.0, 7.0)
    aim_cam.getParam("rotate").set(6.0, -41.0, 0.0)
    ortho_cam = make("USDCamera", 400, 0)
    ortho_cam.setScriptName("OrthoCam")
    ortho_cam.getParam("translate").set(5.0, 4.0, 8.0)
    ortho_cam.getParam("rotate").set(-20.0, 30.0, 0.0)
    ortho_cam.getParam("projection").setValue(1)
    mpu = app.getProjectParam("metersPerUnit").getValue()
    # Aperture knobs are millimetres; this gives a view 6 scene units tall.
    aperture = 6.0 * 1000.0 * mpu
    ortho_cam.getParam("horizontalAperture").setValue(aperture)
    ortho_cam.getParam("verticalAperture").setValue(aperture)
    merge = make("USDMerge", 100, 120)
    require(merge.connectInput(0, usd), "connect the USDRead into the merge")
    require(merge.connectInput(1, aim_cam), "connect AimCam into the merge")
    cameras = make("USDMerge", 200, 200)
    require(cameras.connectInput(0, merge), "connect the merge into the second merge")
    require(cameras.connectInput(1, ortho_cam), "connect OrthoCam into the second merge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(200, 320)
    aim_path = aim_cam.getParam("primPath").getValue()
    ortho_path = ortho_cam.getParam("primPath").getValue()
    report("NOTE AimCam %r, OrthoCam %r" % (aim_path, ortho_path))

    L = Qt.LeftButton
    CTRL, ALT, SHIFT, NONE = Qt.ControlModifier, Qt.AltModifier, Qt.ShiftModifier, Qt.NoModifier

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def focus(v):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()

    def key(v, k, modifiers=NONE):
        focus(v)
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def mouse(v, kind, pos, button, buttons, modifiers=NONE):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def nudge(v, modifiers):
        """The shortest drag the view navigates on: below 4 pixels it is a click."""
        start = v.rect().center()
        end = start + QPoint(4, 0)
        mouse(v, QEvent.MouseButtonPress, start, L, L, modifiers)
        mouse(v, QEvent.MouseMove, end, Qt.NoButton, L, modifiers)
        mouse(v, QEvent.MouseButtonRelease, end, L, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def fine_wheel(v):
        centre = QPointF(v.rect().center())
        event = QWheelEvent(centre, QPointF(v.mapToGlobal(v.rect().center())), QPoint(0, 0), QPoint(0, 12),
                            Qt.NoButton, NONE, Qt.NoScrollPhase, False)
        QApplication.sendEvent(v, event)
        QApplication.processEvents()

    MOVES = [
        ("pan", lambda v: nudge(v, ALT)),
        ("tumble", lambda v: nudge(v, CTRL)),
        ("wheel", fine_wheel),
    ]

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def save_view(name):
        shot(name + ".png")
        image = crop()
        if image is not None:
            path = os.path.join(OUT, name + "_view.png")
            image.save(path)
            report("SHOT " + path)
        return image

    def grey(image):
        """The view without its HUD lines, scaled down and grey: (width, height, rows of levels)."""
        body = image.copy(0, HUD_MARGIN, image.width(), image.height() - 2 * HUD_MARGIN)
        small = body.scaled(max(1, body.width() // SCALE_DOWN), max(1, body.height() // SCALE_DOWN),
                            Qt.IgnoreAspectRatio, Qt.SmoothTransformation).convertToFormat(QImage.Format_Grayscale8)
        data = bytes(small.constBits())
        stride = small.bytesPerLine()
        rows = [data[y * stride:y * stride + small.width()] for y in range(small.height())]
        return small.width(), small.height(), rows

    def best_shift_difference(a, b):
        """The mean grey-level difference of b from a, at the shift that matches them best."""
        if a is None or b is None or a.size() != b.size():
            return None
        w, h, ra = grey(a)
        _, _, rb = grey(b)
        best = None
        for dy in range(-MAX_SHIFT, MAX_SHIFT + 1):
            for dx in range(-MAX_SHIFT, MAX_SHIFT + 1):
                total, n = 0, 0
                for y in range(MAX_SHIFT, h - MAX_SHIFT, 2):
                    row_a, row_b = ra[y], rb[y + dy]
                    for x in range(MAX_SHIFT, w - MAX_SHIFT, 2):
                        total += abs(row_a[x] - row_b[x + dx])
                        n += 1
                mean = total / float(max(n, 1))
                best = mean if best is None or mean < best else best
        return best

    def footprint(image):
        """The sampled positions of the scene's coloured pixels; the background and HUD are grey."""
        rgb = image.convertToFormat(QImage.Format_RGB888)
        data = bytes(rgb.constBits())
        stride = rgb.bytesPerLine()
        points = set()
        for y in range(HUD_MARGIN, rgb.height() - HUD_MARGIN, MASK_STEP):
            row = y * stride
            for x in range(0, rgb.width(), MASK_STEP):
                i = row + 3 * x
                c = data[i:i + 3]
                if max(c) - min(c) > MASK_SATURATION:
                    points.add((x, y))
        return points

    def footprint_difference(a, b):
        """The percentage of the union of the two footprints that only one of them covers."""
        if a is None or b is None or a.size() != b.size():
            return None
        fa, fb = footprint(a), footprint(b)
        union = len(fa | fb)
        if union == 0:
            return 0.0
        return 100.0 * (1.0 - len(fa & fb) / float(union))

    def red_pixels(image, step=4):
        count = 0
        for y in range(HUD_MARGIN, image.height() - HUD_MARGIN, step):
            for x in range(0, image.width(), step):
                c = image.pixelColor(x, y)
                if c.red() > c.green() + 40 and c.red() > c.blue() + 40:
                    count += 1
        return count

    # ---- the context menu ----------------------------------------------------------------------
    def open_menu(v):
        state = {}

        def go():
            centre = v.rect().center()
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre), NONE))
            state["closed"] = True

        QTimer.singleShot(0, go)
        return state

    def find_action(menu, text):
        for a in menu.actions():
            if a.text().replace("&", "") == text:
                return a
            sub = menu_of(a)
            if sub is not None:
                found = find_action(sub, text)
                if found is not None:
                    return found
        return None

    def close_menus():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            QTest.keyClick(popup, Qt.Key_Escape)
            QApplication.processEvents()

    def with_menu(v, action_text):
        """Opens the context menu, triggers the action labelled action_text, and closes the menu."""
        state = open_menu(v)
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        if not check(ok, "the context menu opens"):
            return False
        popup = QApplication.activePopupWidget()
        action = find_action(popup, action_text)
        triggered = check(action is not None and action.isEnabled(), "the context menu has an enabled %r" % action_text)
        if triggered:
            action.trigger()
            QApplication.processEvents()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        return triggered

    def look_through(v):
        return str(v.property("natronSceneLookThrough") or "")

    def steps():
        require(viewer.connectInput(0, cameras), "connect the Viewer to the merge")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        # A camera's guide appears once the view stops looking through it, and is not part of the view.
        key(v, Qt.Key_G, CTRL | SHIFT)
        yield settle()
        require(v.property("natronSceneShowGuides") is False, "Ctrl+Shift+G hides the guides")
        key(v, Qt.Key_G, CTRL)
        yield settle()
        require(v.property("natronSceneShowGrid") is False, "Ctrl+G hides the grid")
        # The fixture has no lights, and the default Scene Lights draws a lightless stage black.
        key(v, Qt.Key_6, CTRL)
        yield settle()
        require(v.property("natronSceneDrawMode") == "unshaded", "Ctrl+6 draws unshaded (%r)" % (v.property("natronSceneDrawMode"),))
        check(v.property("natronSceneLockView") is False, "the view starts unlocked")

        for label, path, mode in (("AimCam", aim_path, "perspective"), ("OrthoCam", ortho_path, "orthographic")):
            for move, act in MOVES:
                name = "%s-%s" % (label.lower(), move)
                section("%s %s" % (label, move))
                key(v, Qt.Key_A)
                yield settle()
                yield settle()
                check(look_through(v) == "", "A frames the free camera (%r)" % (look_through(v),))
                free_image = save_view("scene-handoff-%s-free" % name)

                ok = yield from with_menu(v, path)
                require(ok, "look through %s" % path)
                ok = yield ("until", lambda: bool(v.property("natronSceneSynced")) and look_through(v) == path, POLL_TIMEOUT_S)
                require(ok, "the view looks through %s (%r)" % (path, look_through(v)))
                check(v.property("natronSceneLockView") is False, "looking through %s is unlocked" % path)
                yield settle()
                yield settle()
                through_image = save_view("scene-handoff-%s-through" % name)
                if move == "pan":
                    reds = red_pixels(through_image)
                    report("NOTE %s shows %d cube samples" % (label, reds))
                    check(reds > 50, "%s sees the cube (%d samples)" % (label, reds))

                act(v)
                yield settle()
                yield settle()
                after_image = save_view("scene-handoff-%s-after" % name)
                check(look_through(v) == "", "the %s leaves the look-through (%r)" % (move, look_through(v)))
                check(v.property("natronSceneViewMode") == mode,
                      "%s hands off as a %s view (%r)" % (label, mode, v.property("natronSceneViewMode")))

                jump = footprint_difference(through_image, free_image)
                shifted = footprint_difference(through_image, after_image)
                moved = best_shift_difference(through_image, after_image)
                report("NOTE %s %s: footprint difference through vs framed %r, through vs after %r"
                       % (label, move, jump, shifted))
                report("NOTE %s %s: grey difference through vs after %r" % (label, move, moved))
                check(jump is not None and jump > JUMP_FLOOR,
                      "the framed free view differs from %s's (%r), so a snap back would show" % (label, jump))
                check(shifted is not None and shifted < SHIFT_LIMIT,
                      "the %s moves on from %s's view without a jump (footprint %r)" % (move, label, shifted))
                check(moved is not None and moved < MOVE_LIMIT,
                      "the %s keeps %s's image to within a few pixels (grey %r)" % (move, label, moved))

    def restoring(inner):
        try:
            yield from inner
        finally:
            navigation.setValue(original_navigation)

    run(restoring(steps()))
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        if "original_navigation" in globals():
            navigation.setValue(original_navigation)
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
