"""Traced lenses in the running GUI: ZDefocus renders a grid of point lights over a depth ramp through
each Classic Designs lens, Defocus's sizeFromLens disables its size knobs, and the lens browser
opened from ZDefocus's Browse button traces a Bokeh preview for each of two lenses it selects.

The source is the grid of point lights of m133_lens_aberrations.py, with a vertical Ramp copied into
its alpha as the depth in metres, nearest at the bottom. The focus is nearer than the whole ramp, so
the centre and the corners are all out of focus. Every render is at Draft lens quality.

Sections (all by default; TRACED_LENS_GUI_SECTIONS selects some, comma-separated):
    lenses       each built-in lens renders without an error, differs from the procedural bokeh in
                 the corner, and disables the procedural aberrations
    size-knobs   Defocus's sizeFromLens disables size, focusSide and relativeDefocus, and off again
                 enables them
    browser      the Bokeh preview tab reaches ready for each of two selected lenses, with no error,
                 and the two previews differ

Shots: m292-lens-<id>.png per lens (the centre and the bottom-left corner of the render side by side,
enlarged) and m292-browser-bokeh-<id>.png per previewed lens.
Results and screenshots go where Tests/gui/run-gui-test.sh puts them; see guitest.py.
"""
import os
import sys
import time
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

WATCHDOG_S = 1200
SETTLE_MS = 1000
RENDER_TIMEOUT_S = 120.0
PREVIEW_TIMEOUT_S = 180.0
BROWSER_TIMEOUT_S = 30.0
# A render has landed once the viewer differs from the previous one and holds still this long.
STABLE_S = 2.5
GRAB_INTERVAL_S = 0.3
FALLBACK_SIZE = (1920.0, 1080.0)
ALL_SECTIONS = ("lenses", "size-knobs", "browser")

PLUGIN_CHECKER = "CheckerBoard"
PLUGIN_RECTANGLE = "Rectangle"
PLUGIN_MERGE = "Merge"
PLUGIN_RAMP = "Ramp"
PLUGIN_SHUFFLE_COPY = "ShuffleCopy"
PLUGIN_VIEWER = "Viewer"
PLUGIN_DEFOCUS = "Defocus"
PLUGIN_ZDEFOCUS = "ZDefocus"

LENSES = ("dgauss50", "wide22", "tele250", "fisheye10", "triplet50", "tessar50", "sonnar50", "petzval100",
          "planar50")
BROWSER_LENSES = ("dgauss50", "petzval100")
VENDOR = "Classic Designs/"

LIGHTS_X = 16
LIGHTS_Y = 10
LIGHT_WIDTH = 4.0
LIGHT_VALUE = 10.0

# Metres, with the focus in front of the whole ramp: blur diameters of about 20 to 50 pixels on an
# HD frame at 50 mm, f/2 and a 36 mm film back.
DEPTH_NEAR = 2.0
DEPTH_FAR = 10.0
FOCUS = 1.2
FOCAL_LENGTH = 50.0
F_STOP = 2.0
FILM_BACK = 36.0
MAX_SIZE = 64.0

PROCEDURAL_ONLY = ("catEye", "catEyeStart", "catEyeOrientation", "chromaticAberration", "chromaticOffset",
                   "sphericalAberration")
SIZE_KNOBS = ("size", "focusSide", "relativeDefocus")

PIXEL_DIFF_MIN = 40
CHANGED_PIXELS_MIN = 40
SHOT_SCALE = 2

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtGui import QColor, QGuiApplication, QImage, QPainter
    from PySide6.QtWidgets import QApplication, QDialogButtonBox, QLabel, QTableView, QTabWidget

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    wanted = os.environ.get("TRACED_LENS_GUI_SECTIONS", "").strip()
    SECTIONS = [s.strip() for s in wanted.split(",") if s.strip()] if wanted else list(ALL_SECTIONS)
    for _s in SECTIONS:
        if _s not in ALL_SECTIONS:
            raise RuntimeError("unknown section %r in TRACED_LENS_GUI_SECTIONS; known: %s" % (_s, ", ".join(ALL_SECTIONS)))

    # ---- graph helpers -------------------------------------------------------------------

    def create(plugin_id, x=0, y=0, panel=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a parameter %r" % (node.getPluginID(), name))
        return p

    def connect(node, input_nb, source):
        if node.getInput(input_nb) is not None:
            node.disconnectInput(input_nb)
        return require(node.connectInput(input_nb, source),
                       "connect %s input %d to %s" % (node.getLabel(), input_nb, source.getLabel()))

    def destroy_all(nodes):
        for n in nodes:
            try:
                n.destroy(False)
            except Exception:
                report("NOTE could not destroy %r: %s" % (n, traceback.format_exc().splitlines()[-1]))
        QApplication.processEvents()

    def set_choice(node, name, option):
        choice = param(node, name)
        choice.set(option)
        options = list(choice.getOptions())
        return check(option in options and choice.get() == options.index(option),
                     "%s.%s is %r (index %s of %r)" % (node.getLabel(), name, option, choice.get(), options))

    def format_size():
        probe = create(PLUGIN_CHECKER, -400, 0)
        size = FALLBACK_SIZE
        try:
            rod = probe.getRegionOfDefinition(1, 0)
            if rod.x2 > rod.x1 and rod.y2 > rod.y1:
                size = (rod.x2 - rod.x1, rod.y2 - rod.y1)
        except Exception:
            report("NOTE no region of definition; assuming %dx%d" % FALLBACK_SIZE)
        destroy_all([probe])
        return size

    def line_checker(x, y, box_w, box_h):
        checker = create(PLUGIN_CHECKER, x, y)
        param(checker, "boxSize").set(box_w, box_h)
        for k in range(4):
            param(checker, "color%d" % k).set(0.0, 0.0, 0.0, 1.0)
        param(checker, "lineColor").set(LIGHT_VALUE, LIGHT_VALUE, LIGHT_VALUE, 1.0)
        param(checker, "lineWidth").set(LIGHT_WIDTH)
        param(checker, "centerlineWidth").set(0.0)
        return checker

    def make_plate():
        """The point lights with the depth ramp in their alpha: returns (lights, plate, nodes, size)."""
        w, h = format_size()
        box_w, box_h = w / LIGHTS_X, h / LIGHTS_Y
        rows = line_checker(-200, 0, 4.0 * w, box_h)
        columns = line_checker(0, 0, box_w, 4.0 * h)
        grid = create(PLUGIN_MERGE, -100, 150)
        set_choice(grid, "operation", "multiply")
        connect(grid, 0, columns)
        connect(grid, 1, rows)
        inset = create(PLUGIN_RECTANGLE, 200, 0)
        param(inset, "bottomLeft").set(box_w / 2.0, box_h / 2.0)
        param(inset, "size").set(w - box_w, h - box_h)
        param(inset, "softness").set(0.0)
        param(inset, "color1").set(1.0, 1.0, 1.0, 1.0)
        param(inset, "color0").set(0.0, 0.0, 0.0, 1.0)
        lights = create(PLUGIN_MERGE, 0, 300)
        set_choice(lights, "operation", "multiply")
        connect(lights, 0, grid)
        connect(lights, 1, inset)

        ramp = create(PLUGIN_RAMP, 400, 150)
        param(ramp, "point0").set(w / 2.0, 0.0)
        param(ramp, "point1").set(w / 2.0, h)
        param(ramp, "color0").set(DEPTH_NEAR, DEPTH_NEAR, DEPTH_NEAR, 1.0)
        param(ramp, "color1").set(DEPTH_FAR, DEPTH_FAR, DEPTH_FAR, 1.0)
        plate = create(PLUGIN_SHUFFLE_COPY, 200, 450)
        # ShuffleCopy's in2 reads input 0, its main input, and in1 reads input 1.
        connect(plate, 0, lights)
        connect(plate, 1, ramp)
        mapping = param(plate, "mapping")
        for c in range(3):
            mapping.connect("in2.#%d" % c, "out1.#%d" % c)
        mapping.connect("in1.#0", "out1.#3")
        param(plate, "bbox").set("2")
        return lights, plate, [plate, ramp, lights, inset, grid, columns, rows], (w, h)

    def make_zdefocus(plate):
        zd = create(PLUGIN_ZDEFOCUS, 200, 600)
        connect(zd, 0, plate)
        param(zd, "depth").set("rgba.A")
        set_choice_id(zd, "depthUnits", "distance")
        set_choice_id(zd, "mode", "lens")
        param(zd, "focalPlane").set(FOCUS)
        param(zd, "focalLength").set(FOCAL_LENGTH)
        param(zd, "fStop").set(F_STOP)
        param(zd, "filmBackWidth").set(FILM_BACK)
        param(zd, "maxSize").set(MAX_SIZE)
        set_choice_id(zd, "lensQuality", "draft")
        return zd

    def set_choice_id(node, name, option_id):
        choice = param(node, name)
        before = choice.get()
        choice.set(option_id)
        report("NOTE %s.%s set to %r: index %s (was %s)" % (node.getLabel(), name, option_id, choice.get(), before))

    def viewer_node():
        v = app.getNode("Viewer1")
        if v is None:
            v = create(PLUGIN_VIEWER, 0, 800)
        return v

    # ---- viewer pixels -------------------------------------------------------------------

    def visible_viewer():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return found[0] if found else None

    def frame_all():
        for tab in gt.widgets_of("ViewerTab"):
            try:
                if tab.isVisible() and tab.metaObject().indexOfMethod("centerViewer()") >= 0:
                    QMetaObject.invokeMethod(tab, "centerViewer")
                    QApplication.processEvents()
                    return
            except RuntimeError:
                continue
        report("NOTE could not frame the viewer: no centerViewer slot found")

    def viewer_grab():
        widget = visible_viewer()
        if widget is None:
            return None
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        QApplication.processEvents()
        img = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return img.copy(top_left.x(), top_left.y(), widget.width(), widget.height())

    def image_rect(img, stride=2):
        """(x, y, w, h) on screen of the pixels that differ from the viewer's background."""
        if img is None or img.width() < 2 or img.height() < 2:
            return None
        bg = img.pixelColor(0, 0)
        xs, ys = [], []
        for y in range(0, img.height(), stride):
            for x in range(0, img.width(), stride):
                c = img.pixelColor(x, y)
                if abs(c.red() - bg.red()) + abs(c.green() - bg.green()) + abs(c.blue() - bg.blue()) > PIXEL_DIFF_MIN:
                    xs.append(x)
                    ys.append(y)
        if not xs:
            return None
        return min(xs), min(ys), max(xs) - min(xs) + 1, max(ys) - min(ys) + 1

    def centre_square(rect):
        x, y, w, h = rect
        side = max(16, min(w, h) // 3)
        return x + (w - side) // 2, y + (h - side) // 2, side, side

    def corner_square(rect):
        """The bottom-left corner of the lights, where the depth is nearest and the field widest."""
        x, y, w, h = rect
        side = max(16, min(w, h) // 3)
        return x, y + h - side, side, side

    def changed_pixels(a, b):
        if a is None or b is None or a.size() != b.size():
            return -1
        count = 0
        for y in range(a.height()):
            for x in range(a.width()):
                ca, cb = a.pixelColor(x, y), b.pixelColor(x, y)
                if abs(ca.red() - cb.red()) + abs(ca.green() - cb.green()) + abs(ca.blue() - cb.blue()) > PIXEL_DIFF_MIN:
                    count += 1
        return count

    def settled(previous, area=None):
        """A predicate true once the viewer differs from previous and has held still for STABLE_S,
        both judged on area (x, y, w, h) when given, else on the whole viewer."""
        state = {"last": None, "since": 0.0, "next": 0.0}
        # The viewer's overlays, such as the bounding-box labels, can change before the render
        # lands; a frame still rendering would then pass for a settled one.
        if area is not None and previous is not None:
            previous = previous.copy(*area)

        def predicate():
            now = time.time()
            if now < state["next"]:
                return False
            state["next"] = now + GRAB_INTERVAL_S
            img = viewer_grab()
            if img is not None and area is not None:
                img = img.copy(*area)
            if img is None or (previous is not None and img == previous):
                state["last"] = None
                return False
            if state["last"] is not None and img == state["last"]:
                return now - state["since"] >= STABLE_S
            state["last"] = img
            state["since"] = now
            return False

        return predicate

    def combined_shot(name, img, rect, title):
        """The centre and corner squares of img side by side, enlarged, captioned, in one file."""
        centre = img.copy(*centre_square(rect))
        corner = img.copy(*corner_square(rect))
        side = centre.width() * SHOT_SCALE
        caption = 24
        out = QImage(2 * side + 12, side + caption, QImage.Format_RGB32)
        out.fill(QColor(16, 16, 16))
        painter = QPainter(out)
        painter.setPen(QColor(220, 220, 220))
        painter.drawText(4, 17, "%s  centre" % title)
        painter.drawText(side + 16, 17, "corner")
        painter.drawImage(0, caption, centre.scaled(side, side, Qt.IgnoreAspectRatio, Qt.FastTransformation))
        painter.drawImage(side + 12, caption,
                          corner.scaled(side, side, Qt.IgnoreAspectRatio, Qt.FastTransformation))
        painter.end()
        path = os.path.join(gt.OUT, name)
        if out.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    # ---- sections ------------------------------------------------------------------------

    def lenses_section():
        gt.section("lenses")
        viewer = viewer_node()
        lights, plate, nodes, _size = make_plate()
        zd = make_zdefocus(plate)
        nodes = [zd] + nodes
        gt.close_all_panels()

        connect(viewer, 0, lights)
        yield ("sleep", SETTLE_MS)
        frame_all()
        yield ("sleep", SETTLE_MS)
        rect = image_rect(viewer_grab())
        require(rect is not None, "the point lights can be located in the viewer")

        before = viewer_grab()
        connect(viewer, 0, zd)
        ok = yield ("until", settled(before), RENDER_TIMEOUT_S)
        check(ok, "the procedural ZDefocus render lands in the viewer")
        procedural = viewer_grab()
        procedural_corner = procedural.copy(*corner_square(rect)) if procedural is not None else None
        combined_shot("m292-lens-procedural.png", procedural, rect, "procedural")

        model = param(zd, "lensModel")
        lens = param(zd, "lens")
        model.set("database")
        yield ("sleep", SETTLE_MS)
        for name in PROCEDURAL_ONLY:
            knob = zd.getParam(name)
            if check(knob is not None, "ZDefocus has %s" % name):
                check(not knob.getIsEnabled(0), "%s is disabled with a traced lens" % name)

        previous = procedural
        for lens_id in LENSES:
            gt.section("lens " + lens_id)
            lens.set(VENDOR + lens_id)
            ok = yield ("until", settled(previous, rect), RENDER_TIMEOUT_S)
            check(ok, "%s: the traced render lands in the viewer" % lens_id)
            messages = gt.viewer_messages()
            check(not messages, "%s: the viewer shows no error: %r" % (lens_id, messages))
            img = viewer_grab()
            if img is None:
                check(False, "%s: the viewer can be grabbed" % lens_id)
                continue
            changed = changed_pixels(img.copy(*corner_square(rect)), procedural_corner)
            check(changed >= CHANGED_PIXELS_MIN,
                  "%s: the corner differs from the procedural bokeh in %d pixels (at least %d)" %
                  (lens_id, changed, CHANGED_PIXELS_MIN))
            combined_shot("m292-lens-%s.png" % lens_id, img, rect, lens_id)
            previous = img

        model.set("procedural")
        yield ("sleep", SETTLE_MS)
        for name in PROCEDURAL_ONLY:
            knob = zd.getParam(name)
            if knob is not None:
                check(knob.getIsEnabled(0), "%s is enabled again under Procedural" % name)
        destroy_all(nodes)

    def size_knobs_section():
        gt.section("size-knobs")
        defocus = create(PLUGIN_DEFOCUS, 600, 600)
        from_lens = param(defocus, "sizeFromLens")
        knobs = [param(defocus, n) for n in SIZE_KNOBS]
        check(all(k.getIsEnabled(0) for k in knobs), "size, focusSide and relativeDefocus are enabled by default")
        from_lens.set(True)
        yield ("sleep", SETTLE_MS)
        for name, knob in zip(SIZE_KNOBS, knobs):
            check(not knob.getIsEnabled(0), "%s is disabled with sizeFromLens on" % name)
        from_lens.set(False)
        yield ("sleep", SETTLE_MS)
        check(param(defocus, "size").getIsEnabled(0), "size is enabled again with sizeFromLens off")
        destroy_all([defocus])

    def browser():
        shown = [w for w in gt.widgets_of("LensBrowser") if w.isVisible()]
        return shown[0] if shown else None

    def child(dialog, kind, name):
        found = dialog.findChild(kind, name)
        require(found is not None, "the browser has its %s widget" % name)
        return found

    def browser_section():
        gt.section("browser")
        zd = create(PLUGIN_ZDEFOCUS, 800, 600)
        param(zd, "fStop").set(F_STOP)
        set_choice_id(zd, "lensQuality", "draft")
        param(zd, "lensModel").set("database")
        yield ("sleep", SETTLE_MS)
        param(zd, "lensBrowse").trigger()
        ok = yield ("until", lambda: browser() is not None, BROWSER_TIMEOUT_S)
        require(ok, "the lens browser opens from ZDefocus's Browse button")
        dialog = browser()
        dialog.raise_()
        dialog.activateWindow()
        table = child(dialog, QTableView, "lensTable")
        tabs = child(dialog, QTabWidget, "lensPreviews")
        bokeh = child(dialog, QLabel, "lensPreviewBokeh")
        tabs.setCurrentWidget(bokeh)
        model = table.model()
        ids = [str(model.index(r, 0).data(Qt.UserRole)) for r in range(model.rowCount())]

        previews = {}
        for lens_id in BROWSER_LENSES:
            full = VENDOR + lens_id
            if not check(full in ids, "the browser lists %s" % full):
                continue
            table.selectRow(ids.index(full))
            QApplication.processEvents()

            def ready(full=full):
                return (str(bokeh.property("lensId") or "") == full and
                        str(bokeh.property("previewState") or "") == "ready")

            ok = yield ("until", ready, PREVIEW_TIMEOUT_S)
            check(ok, "%s: the Bokeh preview is ready (state %r, lens %r)" %
                  (lens_id, bokeh.property("previewState"), bokeh.property("lensId")))
            error = str(bokeh.property("previewError") or "")
            check(error == "", "%s: the Bokeh preview has no error: %r" % (lens_id, error))
            yield ("sleep", SETTLE_MS)
            gt.shot("m292-browser-bokeh-%s.png" % lens_id)
            pixmap = bokeh.pixmap()
            previews[lens_id] = pixmap.toImage() if pixmap is not None and not pixmap.isNull() else None
            check(previews[lens_id] is not None, "%s: the Bokeh preview shows an image" % lens_id)

        images = [previews.get(k) for k in BROWSER_LENSES]
        if all(img is not None for img in images):
            check(images[0] != images[1], "the %s and %s Bokeh previews differ" % BROWSER_LENSES)
        buttons = dialog.findChild(QDialogButtonBox)
        if buttons is not None:
            buttons.button(QDialogButtonBox.Cancel).click()
        else:
            dialog.close()
        yield ("until", lambda: browser() is None, BROWSER_TIMEOUT_S)
        destroy_all([zd])

    def steps():
        if "lenses" in SECTIONS:
            yield from lenses_section()
        if "size-knobs" in SECTIONS:
            yield from size_knobs_section()
        if "browser" in SECTIONS:
            yield from browser_section()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
