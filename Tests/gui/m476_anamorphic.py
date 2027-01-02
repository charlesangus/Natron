"""Anamorphic ZDefocus in the running GUI: the 2x fixture lens traced in Lens mode, rendered on a
squeezed plate (640x360 at pixel aspect 2) and the desqueezed counterpart of the same display width
(1280x360 at pixel aspect 1), one screenshot each. Checks the two renders differ, that Anamorphic Plate
is visible for this lens, and that an isolated bokeh disc on the desqueezed plate is taller than wide.

A render counts as finished only after the GL viewer's natronViewerStale went true and back to false
(natronViewerStaleTransitions grew): reading the viewer before that grabs the previous frame.
"""
import os
import sys
import time
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 860
SETTLE_MS = 500
RENDER_MS = 4000
POLL_TIMEOUT_S = 20.0
RENDER_TIMEOUT_S = 300.0
NO_RENDER_GRACE_S = 10.0
STABLE_S = 3.0
GRAB_INTERVAL_S = 0.4

PLUGIN_CHECKER = "CheckerBoard"
PLUGIN_MERGE = "Merge"
PLUGIN_RECTANGLE = "Rectangle"
PLUGIN_RAMP = "Ramp"
PLUGIN_SHUFFLE_COPY = "ShuffleCopy"
PLUGIN_VIEWER = "Viewer"
PLUGIN_ZDEFOCUS = "ZDefocus"

LENS_FILE = os.path.join(ROOT, "Tests", "fixtures", "optics", "anamorphic_2x.zmx")
PLATE_LABEL = "Anamorphic Plate"
FORMAT_SIZE = (640, 360)
SQUEEZED_FORMAT = ("m476squeezed", 2.0, (640, 360))
DESQUEEZED_FORMAT = ("m476desqueezed", 1.0, (1280, 360))
ISOLATED_DIVISIONS = None
# The disc at this defocus is only a few times the light's size, so a smaller light keeps the light's own
# square from rounding the measured shape.
ISOLATED_LIGHT_SIZE = 4.0
# The fixture's front cylinders are designed for 5 m; focused at 2 m its front group moves so the x and y foci
# still meet, and a light behind focus at 8 m stays clearly taller than wide.
ISOLATED_FOCUS_M = 2.0
ISOLATED_DEPTH_M = 8.0
ISOLATED_MAX_SIZE = 200.0
ISOLATED_WINDOW_HALF = 90
DISC_AREA_MIN_FACTOR = 2.0
ORIENTATION_MIN = 1.3
DISC_THRESHOLD = 0.3
DISC_PEAK_MIN = 30

LIGHTS_X = 16
LIGHTS_Y = 10
LIGHT_WIDTH = 8.0
LIGHT_VALUE = 10.0
PIXEL_DIFF_MIN = 12
DIFFERING_FRACTION_MIN = 0.01
DEPTH_M = 8.0
FOCUS_M = 1.0
MAX_SIZE = 64.0
F_STOP = 1.4
DEFOCUSED_FRACTION_MIN = 0.05
FORMAT_NAME = SQUEEZED_FORMAT[0]

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QScrollArea

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Wrappers of widgets looked up in a panel die with a temporary wrapper of the panel.
    _held = []
    _state = {"size": FORMAT_SIZE}

    def create(plugin_id, x=0, y=0):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a parameter %r" % (node.getLabel(), name))
        return p

    def connect(node, input_nb, source):
        if node.getInput(input_nb) is not None:
            node.disconnectInput(input_nb)
        require(node.connectInput(input_nb, source),
                "connect %s input %d to %s" % (node.getLabel(), input_nb, source.getLabel()))

    def find_option(choice, *names):
        """Index of the menu entry whose label or ID matches one of names (case and spaces ignored), or -1."""
        wanted_names = [n.lower().replace(" ", "") for n in names]
        for i in range(choice.getNumOptions()):
            if choice.getOption(i).lower().replace(" ", "") in wanted_names:
                return i
        options = [str(o).lower().replace(" ", "") for o in choice.getOptions()]
        for i, o in enumerate(options):
            if o in wanted_names:
                return i
        return -1

    def set_choice(node, name, *names):
        choice = param(node, name)
        index = find_option(choice, *names)
        require(index >= 0, "%s.%s has the entry %r (%r)" % (node.getLabel(), name, names[0], [str(o) for o in choice.getOptions()]))
        choice.setValue(index)
        return check(choice.get() == index, "%s.%s is %r" % (node.getLabel(), name, names[0]))

    def enabled(node, name):
        return bool(param(node, name).getIsEnabled())

    def line_checker(x, y, box_w, box_h, line_width):
        checker = create(PLUGIN_CHECKER, x, y)
        param(checker, "boxSize").set(box_w, box_h)
        for k in range(4):
            param(checker, "color%d" % k).set(0.0, 0.0, 0.0, 1.0)
        param(checker, "lineColor").set(LIGHT_VALUE, LIGHT_VALUE, LIGHT_VALUE, 1.0)
        param(checker, "lineWidth").set(line_width)
        param(checker, "centerlineWidth").set(0.0)
        return checker

    def make_plate(lights, w, h, depth=DEPTH_M):
        """The lights with a constant depth in metres copied into their alpha."""
        ramp = create(PLUGIN_RAMP, 200, 150)
        param(ramp, "point0").set(w / 2.0, 0.0)
        param(ramp, "point1").set(w / 2.0, h)
        param(ramp, "color0").set(depth, depth, depth, depth)
        param(ramp, "color1").set(depth, depth, depth, depth)
        plate = create(PLUGIN_SHUFFLE_COPY, 100, 300)
        # ShuffleCopy's in2 reads input 0, its main input, and in1 reads input 1.
        connect(plate, 0, lights)
        connect(plate, 1, ramp)
        mapping = param(plate, "mapping")
        for c in range(3):
            mapping.connect("in2.#%d" % c, "out1.#%d" % c)
        mapping.connect("in1.#0", "out1.#3")
        param(plate, "bbox").set("2")
        return plate, [plate, ramp]

    def make_lights(line_width, divisions=(LIGHTS_X, LIGHTS_Y)):
        probe = create(PLUGIN_CHECKER, -400, 0)
        try:
            rod = probe.getRegionOfDefinition(1, 0)
            w, h = rod.x2 - rod.x1, rod.y2 - rod.y1
        except Exception:
            w, h = float(_state["size"][0]), float(_state["size"][1])
        if not (w > 0 and h > 0):
            w, h = float(_state["size"][0]), float(_state["size"][1])
        probe.destroy(False)
        if divisions is None:
            light = create(PLUGIN_RECTANGLE, -100, 150)
            param(light, "bottomLeft").set((w - ISOLATED_LIGHT_SIZE) / 2.0, (h - ISOLATED_LIGHT_SIZE) / 2.0)
            param(light, "size").set(ISOLATED_LIGHT_SIZE, ISOLATED_LIGHT_SIZE)
            param(light, "softness").set(0.0)
            param(light, "color1").set(LIGHT_VALUE, LIGHT_VALUE, LIGHT_VALUE, 1.0)
            param(light, "color0").set(0.0, 0.0, 0.0, 1.0)
            plate, plate_nodes = make_plate(light, w, h, ISOLATED_DEPTH_M)
            return plate, plate_nodes + [light]
        rows = line_checker(-200, 0, 4.0 * w, h / divisions[1], line_width)
        columns = line_checker(0, 0, w / divisions[0], 4.0 * h, line_width)
        lights = create(PLUGIN_MERGE, -100, 150)
        set_choice(lights, "operation", "multiply")
        connect(lights, 0, columns)
        connect(lights, 1, rows)
        plate, plate_nodes = make_plate(lights, w, h)
        return plate, plate_nodes + [lights, columns, rows]

    def viewer_node():
        v = app.getNode("Viewer1")
        if v is None:
            v = create(PLUGIN_VIEWER, 0, 600)
        return v

    def visible_viewer():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return found[0] if found else None

    def viewer_grab():
        widget = visible_viewer()
        if widget is None:
            return None
        QApplication.processEvents()
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        img = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return img.copy(top_left.x(), top_left.y(), widget.width(), widget.height())

    def viewer_flag(name):
        widget = visible_viewer()
        return widget is not None and bool(widget.property(name))

    def stale_transitions():
        widget = visible_viewer()
        return int(widget.property("natronViewerStaleTransitions") or 0) if widget is not None else 0

    def changed_pixels(a, b, stride=2):
        """(differing sampled pixels, sampled pixels) over the whole image, or (-1, 0) when they cannot be compared."""
        if a is None or b is None or a.size() != b.size():
            return -1, 0
        count = 0
        total = 0
        for y in range(0, a.height(), stride):
            for x in range(0, a.width(), stride):
                total += 1
                ca, cb = a.pixelColor(x, y), b.pixelColor(x, y)
                if abs(ca.red() - cb.red()) + abs(ca.green() - cb.green()) + abs(ca.blue() - cb.blue()) > PIXEL_DIFF_MIN:
                    count += 1
        return count, total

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

    def finished(transitions_before, need_render):
        """(predicate, state): the predicate is true once a render requested after transitions_before was
        counted has been displayed (natronViewerStale false), the stale cue is gone and the grab has held
        still for STABLE_S. Without need_render, NO_RENDER_GRACE_S without any stale transition also counts,
        for a frame the viewer already had. Pixel stillness alone passes while the old image stays up."""
        state = {"start": time.time(), "last": None, "since": 0.0, "next": 0.0, "rendered": False, "elapsed": 0.0}

        def predicate():
            now = time.time()
            if now < state["next"]:
                return False
            state["next"] = now + GRAB_INTERVAL_S
            state["rendered"] = state["rendered"] or stale_transitions() > transitions_before
            waiting = not state["rendered"] and (need_render or now - state["start"] < NO_RENDER_GRACE_S)
            if waiting or viewer_flag("natronViewerStale") or viewer_flag("natronStaleCueVisible"):
                state["last"] = None
                return False
            img = viewer_grab()
            if img is None:
                return False
            if state["last"] is not None and img == state["last"]:
                if now - state["since"] >= STABLE_S:
                    state["elapsed"] = now - state["start"]
                    return True
                return False
            state["last"] = img
            state["since"] = now
            return False

        return predicate, state

    def wait_finished(transitions_before, what, need_render=False):
        predicate, state = finished(transitions_before, need_render)
        ok = yield ("until", predicate, RENDER_TIMEOUT_S)
        check(ok, "the viewer render of %s finishes (stale %r, transitions %d -> %d)" % (
            what, viewer_flag("natronViewerStale"), transitions_before, stale_transitions()))
        if ok:
            report("NOTE the viewer render of %s finished after %.1fs%s" % (
                what, state["elapsed"], "" if state["rendered"] else ", served without a new render"))
        return ok, state["rendered"]

    def show(viewer, node):
        before = stale_transitions()
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getLabel())
        yield ("sleep", RENDER_MS)
        frame_all()
        yield ("sleep", SETTLE_MS)
        yield from wait_finished(before, node.getLabel())

    def main_gui():
        guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            return guis[0]
        return None

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def node_panel(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        _held.append(panel)
                        return panel
                except RuntimeError:
                    continue
            if label in (panel.windowTitle() or ""):
                _held.append(panel)
                return panel
        return None

    def open_panel(node):
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            QApplication.processEvents()
            app.selectNode(node, True)
            QApplication.processEvents()
            view = graph_view()
            if view is not None:
                QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

    def knob_widget(panel, label):
        for w in panel.findChildren(QLabel):
            try:
                if w.text().strip().rstrip(":") == label:
                    return w
            except RuntimeError:
                continue
        return None

    def scroll_area_of(widget):
        area = widget.parentWidget()
        while area is not None and not area.inherits("QScrollArea"):
            area = area.parentWidget()
        return area if isinstance(area, QScrollArea) else None

    def visible_in_scroll_area(widget, area):
        if not widget.isVisible():
            return False
        top_left = widget.mapTo(area.viewport(), widget.rect().topLeft())
        return area.viewport().rect().intersects(widget.rect().translated(top_left))

    def use_format(name, pixel_aspect, size):
        _state["size"] = size
        app.addFormat("%s %dx%d %g" % (name, size[0], size[1], pixel_aspect))
        project_format = app.getProjectParam("outputFormat")
        require(project_format is not None, "the project has an outputFormat parameter")
        options = [str(o) for o in project_format.getOptions()]
        index = next((i for i, o in enumerate(options) if name in o), -1)
        require(index >= 0, "the project format %s is listed (%r)" % (name, options))
        project_format.setValue(index)
        check(project_format.get() == index, "the project format is %s, pixel aspect %g" % (name, pixel_aspect))

    def plate_widget_visible(node):
        """Opens node's panel and reports whether the Anamorphic Plate widget is shown in it."""
        ok = yield from open_panel(node)
        check(ok, "%s's panel opens" % node.getLabel())
        yield ("sleep", SETTLE_MS)
        panel = node_panel(node)
        shown = False
        if panel is not None:
            widget = knob_widget(panel, PLATE_LABEL)
            if widget is not None:
                area = scroll_area_of(widget)
                if area is not None:
                    area.ensureWidgetVisible(widget, 50, 50)
                    QApplication.processEvents()
                    yield ("sleep", 100)
                    shown = visible_in_scroll_area(widget, area)
                else:
                    shown = widget.isVisible()
        gt.close_all_panels()
        yield ("sleep", 300)
        return shown

    def setup(pixel_format, divisions, focus=FOCUS_M, max_size=MAX_SIZE):
        """The lights, and a ZDefocus in Lens mode with the 2x anamorphic fixture as its lens file."""
        use_format(*pixel_format)
        viewer = viewer_node()
        lights, nodes = make_lights(LIGHT_WIDTH, divisions)
        node = create(PLUGIN_ZDEFOCUS, 0, 450)
        connect(node, 0, lights)
        param(node, "depth").set("rgba.A")
        set_choice(node, "depthUnits", "distance")
        param(node, "focalPlane").set(focus)
        param(node, "maxSize").set(max_size)
        set_choice(node, "mode", "lens")
        set_choice(node, "lensModel", "fromFile", "from file")
        param(node, "lensFile").set(LENS_FILE)
        check(param(node, "lensFile").get() == LENS_FILE, "the lens file is the 2x fixture")
        param(node, "fStop").set(F_STOP)
        set_choice(node, "lensQuality", "draft")
        yield ("sleep", 200)
        return viewer, node, [node] + nodes

    def teardown(viewer, nodes):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        for n in nodes:
            try:
                n.destroy(False)
            except Exception:
                report("NOTE could not destroy %r: %s" % (n, traceback.format_exc().splitlines()[-1]))
        QApplication.processEvents()
        yield ("sleep", 200)

    def central_disc(image):
        """(width, height, lit pixel count) in widget pixels of the bright blob around the image's centre,
        or None. Only a window tight around the light is read, so the viewer's dotted RoD overlay and
        the frame edge never count; pixels dimmer than DISC_THRESHOLD of the window's peak are ignored."""
        if image is None:
            return None
        cx, cy = image.width() // 2, image.height() // 2
        half_w = min(image.width() // 4, ISOLATED_WINDOW_HALF)
        half_h = min(image.height() // 4, ISOLATED_WINDOW_HALF)
        luma = {}
        peak = 0
        for y in range(cy - half_h, cy + half_h):
            for x in range(cx - half_w, cx + half_w):
                c = image.pixelColor(x, y)
                v = max(c.red(), c.green(), c.blue())
                luma[(x, y)] = v
                peak = max(peak, v)
        if peak < DISC_PEAK_MIN:
            return None
        lit = [p for p, v in luma.items() if v >= DISC_THRESHOLD * peak]
        xs = [p[0] for p in lit]
        ys = [p[1] for p in lit]
        return max(xs) - min(xs) + 1, max(ys) - min(ys) + 1, len(lit)

    def render_plate(pixel_format, shot_name, divisions=(LIGHTS_X, LIGHTS_Y), focus=FOCUS_M, max_size=MAX_SIZE):
        viewer, node, nodes = yield from setup(pixel_format, divisions, focus, max_size)
        yield from show(viewer, nodes[1])
        sharp = viewer_grab()
        yield from show(viewer, node)
        image = viewer_grab()
        gt.shot(shot_name)
        if divisions is not None:
            blurred, total = changed_pixels(sharp, image)
            check(blurred >= int(total * DEFOCUSED_FRACTION_MIN),
                  "%s is defocused: it differs from its source in %d of %d sampled pixels, need %d" % (
                      pixel_format[0], blurred, total, int(total * DEFOCUSED_FRACTION_MIN)))
        shown = yield from plate_widget_visible(node)
        check(shown, "Anamorphic Plate is visible for the 2x fixture lens on %s" % pixel_format[0])
        yield from teardown(viewer, nodes)
        return image

    def steps():
        viewer_node()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "viewer widget is up")
        gt.close_all_panels()
        yield ("sleep", 1000)
        gt.close_all_panels()

        gt.section("squeezed")
        squeezed = yield from render_plate(SQUEEZED_FORMAT, "m476-squeezed.png")
        gt.section("desqueezed")
        desqueezed = yield from render_plate(DESQUEEZED_FORMAT, "m476-desqueezed.png")
        gt.section("isolated desqueezed")
        isolated = yield from render_plate(DESQUEEZED_FORMAT, "m476-desqueezed-isolated.png", ISOLATED_DIVISIONS,
                                      ISOLATED_FOCUS_M, ISOLATED_MAX_SIZE)
        disc = central_disc(isolated)
        check(disc is not None, "an isolated bokeh disc is found at the centre of the desqueezed plate")
        if disc is not None:
            width, height, area = disc
            check(area >= DISC_AREA_MIN_FACTOR * ISOLATED_LIGHT_SIZE * ISOLATED_LIGHT_SIZE,
                  "the isolated light is defocused into a disc: %d lit pixels, need %d" % (
                      area, int(DISC_AREA_MIN_FACTOR * ISOLATED_LIGHT_SIZE * ISOLATED_LIGHT_SIZE)))
            check(width > 0 and height > 0 and width < isolated.width() // 2 and height < isolated.height() // 2,
                  "the isolated disc is smaller than the frame: %d x %d in a %d x %d view" % (
                      width, height, isolated.width(), isolated.height()))
            check(height >= ORIENTATION_MIN * width,
                  "the desqueezed bokeh is vertically elongated: %d wide, %d tall, need height >= %.1f x width" % (
                      width, height, ORIENTATION_MIN))
        gt.section("compare")
        differing, total = changed_pixels(squeezed, desqueezed)
        check(differing >= 0 and differing >= int(total * DIFFERING_FRACTION_MIN),
              "the squeezed and desqueezed renders differ (%d of %d sampled pixels, need %d)" % (
                  differing, total, int(total * DIFFERING_FRACTION_MIN)))
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
