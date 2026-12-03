"""Checks ZDefocus's lens camera and focus controls in the running GUI and takes the screenshots for the gate.

ZDefocus is put in Lens mode with a traced Petzval lens (Classic Designs/petzval100) over a grid of
point lights. Sections (all by default; CAMFOCUS_GUI_SECTIONS selects some, comma-separated):
    film-format   Super 35 4-perf sets Film Back Width to the table's width and disables it; Custom enables it
    focus-method  Filmback Offset disables Focal Plane and enables Filmback Offset; Focal Plane reverses it
    coverage      Lens Coverage 0 and 2 render differently, one screenshot of each
    panel         every new knob has a visible widget once the scrolling panel is scrolled to it, screenshotted

The project format is a small FORMAT_SIZE and the lens is traced at Draft quality so traced CPU renders finish
in seconds. A render counts as finished once the GL viewer's natronViewerStale property is false after a stale
transition (natronViewerStaleTransitions grew), the stale cue is hidden and the grab holds still for STABLE_S.
Only differences between renders are checked, never absolute brightness. Results and screenshots go
where Tests/gui/run-gui-test.sh puts them; see guitest.py. Remote: build.sh --gui "Tests/gui/m473_camera_focus.py".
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
# A viewer change that triggers no render (a cached frame) is current once this passes without a stale transition.
NO_RENDER_GRACE_S = 10.0
STABLE_S = 3.0
GRAB_INTERVAL_S = 0.4
ALL_SECTIONS = ("film-format", "focus-method", "coverage", "panel")

PLUGIN_CHECKER = "CheckerBoard"
PLUGIN_MERGE = "Merge"
PLUGIN_RAMP = "Ramp"
PLUGIN_SHUFFLE_COPY = "ShuffleCopy"
PLUGIN_VIEWER = "Viewer"
PLUGIN_ZDEFOCUS = "ZDefocus"

LENS_ID = "Classic Designs/petzval100"
FORMAT_LABEL = "Super 35 4-perf"
FORMAT_IDS = ("super354perf", "super354-perf", "super35 4-perf")
FORMAT_WIDTH_MM = 24.92
FALLBACK_WIDTH_MM = 36.0

LIGHTS_X = 16
LIGHTS_Y = 10
FORMAT_NAME = "m473camfocus"
FORMAT_SIZE = (640, 360)
LIGHT_WIDTH = 4.0
LIGHT_VALUE = 10.0
PIXEL_DIFF_MIN = 12
COVERAGE_LIGHT_WIDTH = 4.0
# Metres, with the focus well in front of the lights: a circle of confusion far past Max Size, so the
# blur is capped at COVERAGE_MAX_SIZE pixels and every light is a wide disc.
DEPTH_M = 8.0
FOCUS_M = 1.0
COVERAGE_MAX_SIZE = 24.0
DEFOCUSED_FRACTION_MIN = 0.05
BRIGHT_MIN = 64
BRIGHT_KEPT_FRACTION_MIN = 0.5
COVERAGE_FSTOP = 1.2
COVERAGE_CHANGED_FRACTION_MIN = 0.004
NOISE_MARGIN = 8
NEW_KNOB_LABELS = ("Film Format", "Focus Method", "Filmback Offset", "Depth Gain", "Depth Bias", "Size Scale",
                   "Lens Coverage", "Highlight Gamma", "Highlight Rolloff")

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

    wanted = os.environ.get("CAMFOCUS_GUI_SECTIONS", "").strip()
    SECTIONS = [s.strip() for s in wanted.split(",") if s.strip()] if wanted else list(ALL_SECTIONS)
    for _s in SECTIONS:
        if _s not in ALL_SECTIONS:
            raise RuntimeError("unknown section %r in CAMFOCUS_GUI_SECTIONS; known: %s" % (_s, ", ".join(ALL_SECTIONS)))

    # Wrappers of widgets looked up in a panel die with a temporary wrapper of the panel.
    _held = []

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

    def table_width_mm():
        """The Super 35 4-perf width from the node's own Film Format entry is not readable from Python, so
        the table's value is pinned here; a changed table fails this script on purpose."""
        return FORMAT_WIDTH_MM

    def line_checker(x, y, box_w, box_h, line_width):
        checker = create(PLUGIN_CHECKER, x, y)
        param(checker, "boxSize").set(box_w, box_h)
        for k in range(4):
            param(checker, "color%d" % k).set(0.0, 0.0, 0.0, 1.0)
        param(checker, "lineColor").set(LIGHT_VALUE, LIGHT_VALUE, LIGHT_VALUE, 1.0)
        param(checker, "lineWidth").set(line_width)
        param(checker, "centerlineWidth").set(0.0)
        return checker

    def make_plate(lights, w, h):
        """The lights with a constant depth of DEPTH_M metres copied into their alpha."""
        ramp = create(PLUGIN_RAMP, 200, 150)
        param(ramp, "point0").set(w / 2.0, 0.0)
        param(ramp, "point1").set(w / 2.0, h)
        param(ramp, "color0").set(DEPTH_M, DEPTH_M, DEPTH_M, DEPTH_M)
        param(ramp, "color1").set(DEPTH_M, DEPTH_M, DEPTH_M, DEPTH_M)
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

    def make_lights(line_width):
        probe = create(PLUGIN_CHECKER, -400, 0)
        try:
            rod = probe.getRegionOfDefinition(1, 0)
            w, h = rod.x2 - rod.x1, rod.y2 - rod.y1
        except Exception:
            w, h = float(FORMAT_SIZE[0]), float(FORMAT_SIZE[1])
        if not (w > 0 and h > 0):
            w, h = float(FORMAT_SIZE[0]), float(FORMAT_SIZE[1])
        probe.destroy(False)
        rows = line_checker(-200, 0, 4.0 * w, h / LIGHTS_Y, line_width)
        columns = line_checker(0, 0, w / LIGHTS_X, 4.0 * h, line_width)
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

    def bright_pixels(img, stride=2):
        if img is None:
            return 0
        count = 0
        for y in range(0, img.height(), stride):
            for x in range(0, img.width(), stride):
                c = img.pixelColor(x, y)
                if max(c.red(), c.green(), c.blue()) > BRIGHT_MIN:
                    count += 1
        return count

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

    def use_small_format():
        app.addFormat("%s %dx%d" % ((FORMAT_NAME,) + FORMAT_SIZE))
        project_format = app.getProjectParam("outputFormat")
        require(project_format is not None, "the project has an outputFormat parameter")
        options = [str(o) for o in project_format.getOptions()]
        index = next((i for i, o in enumerate(options) if FORMAT_NAME in o), -1)
        require(index >= 0, "the project format %s is listed (%r)" % (FORMAT_NAME, options))
        project_format.setValue(index)
        check(project_format.get() == index, "the project format is %s %dx%d" % ((FORMAT_NAME,) + FORMAT_SIZE))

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

    def panel_knobs(node, name):
        """Opens node's scrolling panel, scrolls to each new knob and checks its widget is visible, then screenshots."""
        ok = yield from open_panel(node)
        check(ok, "%s's panel opens" % node.getLabel())
        param(node, "lensAberrations").setOpened(True)
        yield ("sleep", SETTLE_MS)
        panel = node_panel(node)
        if panel is not None:
            for label in NEW_KNOB_LABELS:
                widget = knob_widget(panel, label)
                if widget is None:
                    check(False, "%s's panel has a widget labelled %r" % (node.getLabel(), label))
                    continue
                area = scroll_area_of(widget)
                if area is not None:
                    area.ensureWidgetVisible(widget, 50, 50)
                    QApplication.processEvents()
                    yield ("sleep", 100)
                    shown = visible_in_scroll_area(widget, area)
                else:
                    shown = widget.isVisible()
                check(shown, "%r has a visible widget after scrolling the panel to it" % label)
        gt.shot(name)
        gt.close_all_panels()
        yield ("sleep", 300)

    def setup(line_width=LIGHT_WIDTH, f_stop=2.0):
        """The lights, a ZDefocus in Lens mode with the Petzval lens, and the viewer."""
        viewer = viewer_node()
        lights, nodes = make_lights(line_width)
        node = create(PLUGIN_ZDEFOCUS, 0, 450)
        connect(node, 0, lights)
        param(node, "depth").set("rgba.A")
        set_choice(node, "depthUnits", "distance")
        param(node, "focalPlane").set(FOCUS_M)
        param(node, "maxSize").set(COVERAGE_MAX_SIZE)
        set_choice(node, "mode", "lens")
        set_choice(node, "lensModel", "database")
        param(node, "lens").set(LENS_ID)
        check(param(node, "lens").get() == LENS_ID, "the lens is " + LENS_ID)
        param(node, "fStop").set(f_stop)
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

    def section_film_format():
        gt.section("film-format")
        viewer, node, nodes = yield from setup()
        check(enabled(node, "filmBackWidth") is False,
              "Film Back Width is disabled under the default Film Format")
        check(abs(param(node, "filmBackWidth").get() - FALLBACK_WIDTH_MM) < 1e-6,
              "the default Full Frame 3:2 sets Film Back Width to 36 (%r)" % (param(node, "filmBackWidth").get(),))
        set_choice(node, "filmFormat", *FORMAT_IDS)
        width = param(node, "filmBackWidth").get()
        check(abs(width - table_width_mm()) < 1e-6, "Super 35 4-perf sets Film Back Width to %s (%r)" % (table_width_mm(), width))
        check(enabled(node, "filmBackWidth") is False, "Film Back Width is disabled under Super 35 4-perf")
        set_choice(node, "filmFormat", "custom")
        check(enabled(node, "filmBackWidth") is True, "Film Back Width is enabled under Custom")
        set_choice(node, "filmFormat", *FORMAT_IDS)
        check(abs(param(node, "filmBackWidth").get() - table_width_mm()) < 1e-6, "Super 35 4-perf sets the width again")
        yield from teardown(viewer, nodes)

    def section_focus_method():
        gt.section("focus-method")
        viewer, node, nodes = yield from setup()
        check(enabled(node, "focalPlane") is True, "Focal Plane is enabled under the Focal Plane method")
        check(enabled(node, "filmbackOffset") is False, "Filmback Offset is disabled under the Focal Plane method")
        set_choice(node, "focusMethod", "filmbackOffset", "filmback offset")
        check(enabled(node, "focalPlane") is False, "Focal Plane is disabled under the Filmback Offset method")
        check(enabled(node, "filmbackOffset") is True, "Filmback Offset is enabled under the Filmback Offset method")
        set_choice(node, "focusMethod", "focalPlane", "focal plane")
        check(enabled(node, "focalPlane") is True, "Focal Plane is enabled again under the Focal Plane method")
        check(enabled(node, "filmbackOffset") is False, "Filmback Offset is disabled again")
        yield from teardown(viewer, nodes)

    def section_coverage():
        gt.section("coverage")
        viewer, node, nodes = yield from setup(COVERAGE_LIGHT_WIDTH, COVERAGE_FSTOP)
        set_choice(node, "filmFormat", *FORMAT_IDS)
        param(node, "lensAberrations").setOpened(True)
        param(node, "lensCoverage").set(0.0)
        check(param(node, "lensCoverage").get() == 0.0, "Lens Coverage is 0")
        check(param(node, "depth").get() == "rgba.A", "ZDefocus reads depth from rgba.A (%r)" % (param(node, "depth").get(),))
        yield from show(viewer, nodes[1])
        sharp = viewer_grab()
        yield from show(viewer, node)
        flat = viewer_grab()
        gt.shot("m473-coverage-0.png")
        yield ("sleep", SETTLE_MS)
        flat_again = viewer_grab()
        noise, _ = changed_pixels(flat, flat_again)
        blurred, total = changed_pixels(sharp, flat)
        check(blurred >= int(total * DEFOCUSED_FRACTION_MIN),
              "the lights are defocused: ZDefocus differs from its source in %d of %d sampled pixels, need %d" % (
                  blurred, total, int(total * DEFOCUSED_FRACTION_MIN)))
        flat_bright = bright_pixels(flat)
        check(flat_bright > bright_pixels(sharp),
              "defocus spreads the lights: %d bright sampled pixels against %d in the source" % (flat_bright, bright_pixels(sharp)))

        before = stale_transitions()
        param(node, "lensCoverage").set(2.0)
        check(param(node, "lensCoverage").get() == 2.0, "Lens Coverage is 2")
        ok, rendered = yield from wait_finished(before, "Lens Coverage 2", need_render=True)
        check(rendered, "changing Lens Coverage starts a viewer render")
        wide = viewer_grab()
        gt.shot("m473-coverage-2.png")
        wide_bright = bright_pixels(wide)
        check(wide_bright >= int(flat_bright * BRIGHT_KEPT_FRACTION_MIN),
              "the Lens Coverage 2 render still shows the lights: %d bright sampled pixels against %d at 0" % (wide_bright, flat_bright))
        moved, total = changed_pixels(flat, wide)
        need = max(int(total * COVERAGE_CHANGED_FRACTION_MIN), (noise + 1) * NOISE_MARGIN)
        check(moved >= 0 and moved >= need,
              "Lens Coverage 2 renders differently from 0 (%d of %d sampled pixels differ, %d between two identical renders, need %d)" % (
                  moved, total, noise, need))
        yield from teardown(viewer, nodes)

    def section_panel():
        gt.section("panel")
        viewer, node, nodes = yield from setup()
        yield from show(viewer, node)
        yield from panel_knobs(node, "m473-zdefocus-panel.png")
        yield from teardown(viewer, nodes)

    def steps():
        viewer_node()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "viewer widget is up")
        gt.close_all_panels()
        yield ("sleep", 1000)
        gt.close_all_panels()
        use_small_format()

        runners = {
            "film-format": section_film_format,
            "focus-method": section_focus_method,
            "coverage": section_coverage,
            "panel": section_panel,
        }
        for name in SECTIONS:
            report("NOTE running section " + name)
            try:
                yield from runners[name]()
            except SystemExit:
                raise
            except Exception:
                check(False, "section %s raised: %s" % (name, traceback.format_exc()))
                gt.shot("error-%s.png" % name)
            gt.close_all_panels()
            yield ("sleep", 500)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
