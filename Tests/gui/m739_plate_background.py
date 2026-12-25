"""Look-through plate background (M739 - Look-Through Plate Background): while looking through a
camera the 3D view draws a viewer input's image behind the scene, filling the camera's film window.

Graph: a red Constant (1920x1080) into Viewer1 input 1; a USDCamera and a USDCube (moved in front of
the camera by a USDXformPrim) into a USDMerge into Viewer1 input 2. The script checks the top bar's
plate button, input choice and opacity slider, the plate's pixels in a screen grab, the knob-to-button
binding, the film offset moving the scene and not the plate, the top bar's width, and the plate
following the frame while an animated Constant, through a wide Blur, is stepped through frames
faster than a plate fetch finishes, as playback does. Last, the plate's alpha: the Constant with its
colour's alpha at 0 draws no plate, the same Constant through a RemoveLayers that drops alpha, an
RGB image, draws a fully red plate, and through a RemoveLayers that keeps only alpha, a one-channel
alpha image, shows the background at alpha 0 and covers it in black at alpha 1.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m739-*.png) and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback
sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
SCREEN_WIDTH = 1920
CUBE_DISTANCE = 6.0
FILM_OFFSET_MM = 12.0
MIN_SHIFT_PX = 15
CORNER_INSET = 10
PLAYBACK_FRAMES = (2, 3, 4, 5, 6)
PLAYBACK_STEP_MS = 2
PLATE_BLUR_SIZE = 60.0

try:
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import check, finish, plugin_problem, report, require, run, shot, widgets_of

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a parameter %r" % (node.getPluginID(), name))
        return p

    constant = make("Constant", 0, 0)
    param(constant, "color").set(1.0, 0.0, 0.0, 1.0)
    size = constant.getParam("size")
    if size is not None:
        size.set(1920, 1080)
    camera = make("USDCamera", 300, 0)
    cube = make("USDCube", 500, 0)
    xform = make("USDXformPrim", 500, 100)
    require(xform.connectInput(0, cube), "connect the cube into its USDXformPrim")
    param(xform, "translate").set(0.0, 0.0, -CUBE_DISTANCE)
    merge = make("USDMerge", 400, 200)
    require(merge.connectInput(0, camera), "connect the camera into the merge")
    require(merge.connectInput(1, xform), "connect the cube into the merge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(200, 320)
    _held = [constant, camera, cube, xform, merge, viewer]

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def top_bar():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        top = tabs[0].findChild(QWidget, "sceneTopBar")
        if top is not None:
            _held.append(top)
        return top

    def bar_widget(name):
        top = top_bar()
        if top is None:
            return None
        found = [w for w in top.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def pick(text_or_prefix, prefix=False):
        c = bar_widget("sceneViewControl")
        menu = c.menu() if c is not None else None
        require(menu is not None, "the view control has a menu")
        _held.append(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            text = action.text().replace("&", "")
            if text == text_or_prefix or (prefix and text.startswith(text_or_prefix)):
                _held.append(action)
                action.trigger()
                QApplication.processEvents()
                return text
        require(False, "the view control's menu has %s" % text_or_prefix)

    def key(k, modifiers=Qt.NoModifier):
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            guis[0].activateWindow()
        # With input A freed the scene viewport is hidden, so the key goes to the viewer tab,
        # which receives the input-selection shortcuts either way.
        v = view()
        if v is None:
            tabs = [w for w in widgets_of("ViewerTab") if w.isVisible()]
            require(bool(tabs), "a visible viewer tab receives the key")
            _held.append(tabs[0])
            v = tabs[0]
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def is_red(c, strength=150):
        return c.red() >= strength and c.green() <= 80 and c.blue() <= 80

    def red_box(image):
        """The bounding box of the red pixels, (x1, y1, x2, y2) in image pixels, or None."""
        xs, ys = [], []
        step = 2
        for y in range(0, image.height(), step):
            for x in range(0, image.width(), step):
                c = image.pixelColor(x, y)
                if is_red(c):
                    xs.append(x)
                    ys.append(y)
        if not xs:
            return None
        return min(xs), min(ys), max(xs), max(ys)

    def blob_centre(image, box):
        """The median position of the pixels inside box that are not red: the cube, whose median is
        not pulled by thin lines such as the grid."""
        x1, y1, x2, y2 = box
        xs, ys = [], []
        for y in range(y1 + CORNER_INSET, y2 - CORNER_INSET, 2):
            for x in range(x1 + CORNER_INSET, x2 - CORNER_INSET, 2):
                c = image.pixelColor(x, y)
                if not (c.red() >= 100 and c.green() <= 100 and c.blue() <= 100):
                    xs.append(x)
                    ys.append(y)
        if len(xs) < 50:
            return None
        xs.sort()
        ys.sort()
        return xs[len(xs) // 2], ys[len(ys) // 2]

    def plate_ready():
        w = prop("natronPlateWidth")
        return bool(w) and w > 0 and prop("natronPlateSource") == constant.getScriptName()

    def viewer_ready():
        return gt.viewer_up() or view() is not None

    def camera_listed():
        c = bar_widget("sceneViewControl")
        menu = c.menu() if c is not None else None
        if menu is None:
            return False
        _held.append(menu)
        menu.aboutToShow.emit()
        return any(a.text().replace("&", "").startswith("/") for a in menu.actions())

    def look_through_again(what):
        # Connecting a Viewer input makes it input A, so the image is shown and the scene view,
        # its stage emptied, drops the camera it looked through.
        ok = yield ("until", camera_listed, POLL_TIMEOUT_S)
        require(ok, "the view control lists the camera %s" % what)
        looked = pick("/", prefix=True)
        ok = yield ("until", lambda: bool(prop("natronSceneLookThrough")), POLL_TIMEOUT_S)
        require(ok, "looking through the camera %s (%r)" % (what, looked))

    def steps():
        require(viewer.connectInput(0, constant), "connect the red Constant to Viewer input 1")
        require(viewer.connectInput(1, merge), "connect the scene to Viewer input 2")
        ok = yield ("until", lambda: viewer_ready(), STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view exists")
        key(Qt.Key_2)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        yield settle()

        plate = bar_widget("scenePlate")
        plate_input = bar_widget("scenePlateInput")
        plate_opacity = bar_widget("scenePlateOpacity")
        require(plate is not None, "the top bar has the plate button")
        require(plate_input is not None, "the top bar has the plate input choice")
        require(plate_opacity is not None, "the top bar has the plate opacity slider")

        pick("Free Camera")
        yield settle()
        check(not plate.isEnabled(), "the plate button is disabled outside look-through")

        looked = pick("/", prefix=True)
        ok = yield ("until", lambda: bool(prop("natronSceneLookThrough")), POLL_TIMEOUT_S)
        require(ok, "looking through the camera (%r)" % (looked,))
        yield settle()
        check(plate.isEnabled(), "the plate button is enabled while looking through a camera")
        check(plate.isCheckable(), "the plate button is checkable")

        if plate.isChecked():
            plate.click()
            yield settle()
        plate.click()
        ok = yield ("until", plate_ready, POLL_TIMEOUT_S)
        check(ok, "the plate is fetched from the Constant (%r, %r x %r)"
              % (prop("natronPlateSource"), prop("natronPlateWidth"), prop("natronPlateHeight")))
        check(bool(param(viewer, "plateEnabled").getValue()), "clicking the button sets the plateEnabled knob")
        report("NOTE plate size %r x %r" % (prop("natronPlateWidth"), prop("natronPlateHeight")))
        yield settle()
        yield settle()

        image = crop()
        box = red_box(image) if image is not None else None
        check(box is not None, "the view shows a red plate while looking through")
        if box is not None:
            x1, y1, x2, y2 = box
            report("NOTE red region %r in a %dx%d view" % (box, image.width(), image.height()))
            corner = image.pixelColor(x1 + CORNER_INSET, y1 + CORNER_INSET)
            check(is_red(corner), "a pixel near the film window's corner is red (%d, %d, %d)"
                  % (corner.red(), corner.green(), corner.blue()))
            centre = blob_centre(image, box)
            check(centre is not None, "the cube leaves non-red pixels inside the film window")
            if centre is not None:
                c = image.pixelColor(centre[0], centre[1])
                check(not is_red(c), "the pixel at the cube's centre is not red (%d, %d, %d)"
                      % (c.red(), c.green(), c.blue()))
                report("NOTE cube centre %r in region %r" % (centre, box))
            full_red = corner.red()
            before_centre = centre
            before_box = box
        else:
            full_red = None
            before_centre = None
            before_box = None

        shot("m739-plate-shaded.png")
        key(Qt.Key_4, Qt.ControlModifier)
        ok = yield ("until", lambda: prop("natronSceneDrawMode") == "wireframe", POLL_TIMEOUT_S)
        check(ok, "Ctrl+4 selects the wireframe draw mode (%r)" % (prop("natronSceneDrawMode"),))
        yield settle()
        shot("m739-plate-wireframe.png")
        key(Qt.Key_5, Qt.ControlModifier)
        ok = yield ("until", lambda: prop("natronSceneDrawMode") == "shaded", POLL_TIMEOUT_S)
        check(ok, "Ctrl+5 returns to the shaded draw mode (%r)" % (prop("natronSceneDrawMode"),))
        yield settle()

        plate_opacity.setValue(50)
        QApplication.processEvents()
        ok = yield ("until", lambda: abs(float(prop("natronPlateOpacity") or 0.0) - 0.5) < 0.05, POLL_TIMEOUT_S)
        check(ok, "the opacity slider sets the plate opacity to 0.5 (%r)" % (prop("natronPlateOpacity"),))
        check(abs(float(param(viewer, "plateOpacity").getValue()) - 0.5) < 0.05,
              "the slider writes the plateOpacity knob (%r)" % (param(viewer, "plateOpacity").getValue(),))
        yield settle()
        image = crop()
        if image is not None and before_box is not None and full_red:
            x1, y1, _, _ = before_box
            half = image.pixelColor(x1 + CORNER_INSET, y1 + CORNER_INSET).red()
            check(0.25 * full_red <= half <= 0.75 * full_red,
                  "half opacity roughly halves the corner's red (%d of %d)" % (half, full_red))
        else:
            check(False, "half-opacity corner probe (no full-opacity reference)")
        plate_opacity.setValue(100)
        QApplication.processEvents()
        ok = yield ("until", lambda: abs(float(prop("natronPlateOpacity") or 0.0) - 1.0) < 0.05, POLL_TIMEOUT_S)
        check(ok, "the opacity slider restores full opacity (%r)" % (prop("natronPlateOpacity"),))
        yield settle()

        offset = param(camera, "horizontalApertureOffset")
        offset.setValue(FILM_OFFSET_MM)
        yield settle()
        yield settle()
        image = crop()
        box = red_box(image) if image is not None else None
        check(box is not None, "the plate is still drawn after the film offset changes")
        if box is not None and before_box is not None:
            check(all(abs(a - b) <= 6 for a, b in zip(box, before_box)),
                  "the film offset does not move the plate (%r, was %r)" % (box, before_box))
            centre = blob_centre(image, box)
            check(centre is not None and before_centre is not None, "the cube is still inside the film window")
            if centre is not None and before_centre is not None:
                shift = abs(centre[0] - before_centre[0])
                check(shift >= MIN_SHIFT_PX, "the film offset moves the cube across the plate (%d px: %r to %r)"
                      % (shift, before_centre, centre))
        offset.setValue(0.0)
        yield settle()

        plate_knob = param(viewer, "plateEnabled")
        plate_knob.setValue(False)
        ok = yield ("until", lambda: not plate.isChecked(), POLL_TIMEOUT_S)
        check(ok, "plateEnabled false unchecks the plate button")
        plate_knob.setValue(True)
        ok = yield ("until", lambda: plate.isChecked(), POLL_TIMEOUT_S)
        check(ok, "plateEnabled true checks the plate button")
        yield settle()

        top = top_bar()
        hint = top.sizeHint().width()
        check(hint <= SCREEN_WIDTH, "the scene top bar's size hint fits 1920 px (%d)" % hint)
        check(top.width() <= SCREEN_WIDTH, "the scene top bar is no wider than 1920 px (%d)" % top.width())
        hidden = [w.objectName() or w.metaObject().className() for w in top.findChildren(QWidget)
                  if not w.isVisibleTo(top) and w.objectName().startswith("scenePlate")]
        check(not hidden, "the plate widgets are all visible in the top bar (hidden: %r)" % (hidden,))
        right = max((w.mapTo(top, w.rect().topRight()).x() for w in (plate, plate_input, plate_opacity)), default=0)
        check(right <= SCREEN_WIDTH, "the plate widgets end inside 1920 px (%d)" % right)

        pyviewer = app.getViewer(viewer.getScriptName())
        require(pyviewer is not None, "the viewer has a Python handle")
        _held.append(pyviewer)
        # A wide FIR blur makes every fetch outlast many steps, so each is overtaken by later
        # frames: aborting on a frame change would then show no stepped frame until stepping stops.
        blur = make("Blur", 0, 160)
        _held.append(blur)
        require(blur.connectInput(0, constant), "connect the Constant into a Blur")
        param(blur, "size").set(PLATE_BLUR_SIZE, PLATE_BLUR_SIZE)
        # A connected Viewer input refuses a different node, so it is freed first.
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, blur), "connect the Blur to Viewer input 1")
        key(Qt.Key_2)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene is shown with the Blur plate")
        yield from look_through_again("with the Blur plate")
        pyviewer.seek(1)
        ok = yield ("until", lambda: prop("natronPlateSource") == blur.getScriptName()
                    and abs(float(prop("natronPlateFrame") or 0.0) - 1.0) < 0.5, POLL_TIMEOUT_S)
        check(ok, "the plate is fetched from the Blur at frame 1 (%r, %r)"
              % (prop("natronPlateSource"), prop("natronPlateFrame")))
        color = param(constant, "color")
        color.setValueAtTime(0.0, 1, 1)
        color.setValueAtTime(0.05, PLAYBACK_FRAMES[-1], 1)
        yield settle()
        fetches_before = int(prop("natronPlateFetches") or 0)
        seen = []
        updated_midway = False
        stepped = 0
        started = time.time()
        deadline = started + POLL_TIMEOUT_S
        while time.time() < deadline and not updated_midway:
            for frame in PLAYBACK_FRAMES:
                pyviewer.seek(frame)
                QApplication.processEvents()
                yield ("sleep", PLAYBACK_STEP_MS)
                stepped += 1
                shown = prop("natronPlateFrame")
                seen.append(shown)
                if shown is not None and abs(float(shown) - float(frame)) > 0.5 \
                        and any(abs(float(shown) - float(f)) < 0.5 for f in PLAYBACK_FRAMES):
                    updated_midway = True
                    break
        elapsed_ms = (time.time() - started) * 1000.0
        report("NOTE plate frames seen while stepping: %r (%d steps, %.1f ms a step, %.0f ms in all)"
               % (seen[-20:], stepped, elapsed_ms / max(1, stepped), elapsed_ms))
        check(updated_midway, "the plate updates to an earlier stepped frame while the frame keeps changing")
        pyviewer.seek(PLAYBACK_FRAMES[-1])
        last = float(PLAYBACK_FRAMES[-1])
        ok = yield ("until", lambda: abs(float(prop("natronPlateFrame") or 0.0) - last) < 0.5, POLL_TIMEOUT_S)
        check(ok, "the plate follows the frame of an animated source to %d (%r)" % (PLAYBACK_FRAMES[-1], prop("natronPlateFrame")))
        fetches_after = int(prop("natronPlateFetches") or 0)
        check(fetches_after > fetches_before, "stepping an animated source fetches new plate images (%d to %d)"
              % (fetches_before, fetches_after))
        check(prop("natronPlateSource") == blur.getScriptName(),
              "the plate is still the Blur after stepping (%r)" % (prop("natronPlateSource"),))
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, constant), "reconnect the red Constant to Viewer input 1")
        key(Qt.Key_2)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene is shown with the Constant plate")
        yield from look_through_again("with the Constant plate")
        ok = yield ("until", plate_ready, POLL_TIMEOUT_S)
        check(ok, "the plate is the Constant again (%r)" % (prop("natronPlateSource"),))
        color.removeAnimation(1)
        pyviewer.seek(1)
        yield settle()

        color.set(1.0, 0.0, 0.0, 1.0)
        yield settle()
        check(prop("natronPlateHasAlpha") is True,
              "the RGBA Constant plate is drawn by its alpha (%r)" % (prop("natronPlateHasAlpha"),))
        fetches_before = int(prop("natronPlateFetches") or 0)
        color.set(1.0, 0.0, 0.0, 0.0)
        ok = yield ("until", lambda: int(prop("natronPlateFetches") or 0) > fetches_before, POLL_TIMEOUT_S)
        check(ok, "the plate is fetched again after the Constant's alpha goes to 0")
        yield settle()
        yield settle()
        image = crop()
        box = red_box(image) if image is not None else None
        check(image is not None and box is None,
              "a Constant plate with alpha 0 draws no plate pixels (red region %r)" % (box,))
        bg_corner = None
        if image is not None and before_box is not None:
            bg_corner = image.pixelColor(before_box[0] + CORNER_INSET, before_box[1] + CORNER_INSET)
        shot("m739-plate-alpha-zero.png")

        remove = make("RemoveLayers", 0, 240)
        _held.append(remove)
        layers = param(remove, "layers")
        layers.setLayer("alpha")
        require(remove.connectInput(0, constant), "connect the alpha 0 Constant into a RemoveLayers")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, remove), "connect the RemoveLayers (RGB) to Viewer input 1")
        key(Qt.Key_2)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene is shown with the RGB plate")
        yield from look_through_again("with the RGB plate")
        ok = yield ("until", lambda: prop("natronPlateSource") == remove.getScriptName()
                    and (prop("natronPlateWidth") or 0) > 0, POLL_TIMEOUT_S)
        check(ok, "the plate is fetched from the RemoveLayers (%r)" % (prop("natronPlateSource"),))
        check(prop("natronPlateHasAlpha") is False,
              "a plate without an alpha channel is drawn opaque (%r)" % (prop("natronPlateHasAlpha"),))
        yield settle()
        yield settle()
        image = crop()
        box = red_box(image) if image is not None else None
        check(box is not None, "an RGB plate draws red although its source's alpha was 0")
        if box is not None:
            x1, y1, _, _ = box
            corner = image.pixelColor(x1 + CORNER_INSET, y1 + CORNER_INSET)
            check(is_red(corner) and (not full_red or corner.red() >= 0.85 * full_red),
                  "the RGB plate's corner is fully red (%d, %d, %d; full %r)"
                  % (corner.red(), corner.green(), corner.blue(), full_red))
        shot("m739-plate-rgb.png")

        def alpha_only_corner(alpha, label):
            fetches = int(prop("natronPlateFetches") or 0)
            color.set(1.0, 0.0, 0.0, alpha)
            ok = yield ("until", lambda: int(prop("natronPlateFetches") or 0) > fetches
                        and prop("natronPlateHasAlpha") is True, POLL_TIMEOUT_S)
            check(ok, "the alpha-only plate with alpha %g is fetched and drawn by its alpha (has alpha %r)"
                  % (alpha, prop("natronPlateHasAlpha")))
            yield settle()
            yield settle()
            image = crop()
            shot("m739-plate-alpha-only-%s.png" % label)
            if image is None or before_box is None:
                check(False, "alpha-only plate corner probe (no view or reference box)")
                return None
            return image.pixelColor(before_box[0] + CORNER_INSET, before_box[1] + CORNER_INSET)

        param(remove, "operation").setValue(1)
        fetches_before = int(prop("natronPlateFetches") or 0)
        color.set(1.0, 0.0, 0.0, 1.0)
        ok = yield ("until", lambda: int(prop("natronPlateFetches") or 0) > fetches_before, POLL_TIMEOUT_S)
        check(ok, "the plate is fetched again once the RemoveLayers keeps only alpha")
        c = yield from alpha_only_corner(0.0, "clear")
        if c is not None and bg_corner is not None:
            check(max(abs(c.red() - bg_corner.red()), abs(c.green() - bg_corner.green()),
                      abs(c.blue() - bg_corner.blue())) <= 8,
                  "an alpha-only plate with alpha 0 shows the background (%d, %d, %d; background %d, %d, %d)"
                  % (c.red(), c.green(), c.blue(), bg_corner.red(), bg_corner.green(), bg_corner.blue()))
        c = yield from alpha_only_corner(1.0, "opaque")
        if c is not None:
            check(max(c.red(), c.green(), c.blue()) <= 24,
                  "an alpha-only plate with alpha 1 covers the film window in black (%d, %d, %d)"
                  % (c.red(), c.green(), c.blue()))

        pick("Free Camera")
        ok = yield ("until", lambda: not prop("natronSceneLookThrough"), POLL_TIMEOUT_S)
        check(ok, "Free Camera leaves the look-through")
        yield settle()
        yield settle()
        check(not plate.isEnabled(), "the plate button is disabled again outside look-through")
        image = crop()
        if image is not None and before_box is not None:
            x1, y1, _, _ = before_box
            c = image.pixelColor(x1 + CORNER_INSET, y1 + CORNER_INSET)
            check(not is_red(c), "no plate is drawn at the earlier corner in the free view (%d, %d, %d)"
                  % (c.red(), c.green(), c.blue()))
        else:
            check(False, "free-view corner probe (no reference box)")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
