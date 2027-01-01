"""The Creative group of ZDefocus on a traced lens in the running GUI: its knobs exist and are enabled,
each Creative Look sets its values and renders (one screenshot per look), and a user edit sets Custom.

CREATIVE_GUI_SECTIONS selects sections, comma-separated, from ALL_SECTIONS.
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
# A viewer change that triggers no render (a cached frame) is current once this passes without a stale transition.
NO_RENDER_GRACE_S = 10.0
STABLE_S = 3.0
GRAB_INTERVAL_S = 0.4
ALL_SECTIONS = ("knobs", "looks", "user-edit")

PLUGIN_CHECKER = "CheckerBoard"
PLUGIN_MERGE = "Merge"
PLUGIN_RAMP = "Ramp"
PLUGIN_RECTANGLE = "Rectangle"
PLUGIN_SHUFFLE_COPY = "ShuffleCopy"
PLUGIN_VIEWER = "Viewer"
PLUGIN_ZDEFOCUS = "ZDefocus"

LENS_ID = "Classic Designs/dgauss50"
LIGHTS_X = 16
LIGHTS_Y = 10
FORMAT_NAME = "m474creative"
FORMAT_SIZE = (640, 360)
LIGHT_WIDTH = 4.0
LIGHT_VALUE = 10.0
PIXEL_DIFF_MIN = 12
# Metres, with the focus well in front of the lights: a circle of confusion far past Max Size, so the
# blur is capped at MAX_SIZE pixels and the capped slices keep the true shape of the creative look.
DEPTH_M = 8.0
FOCUS_M = 1.0
MAX_SIZE = 24.0
# The look screenshots: a sparse 5x3 grid of square highlights on black, each defocused into a disc about
# 92 pixels across. The circle of confusion is f^2 / N / (1 - f / s) * (1 / s - 1 / d) * W / film back in pixels
# (50 mm, f/1.4, focus s = 0.4 m, depth d = 8 m, W = 640 px, 36 mm film back): 2040.8 * 2.375 / 1000 mm = 4.85 mm
# = 86 pixels, under Max Size, which is a diameter, so the discs are uncapped. A highlight of LOOK_LIGHT_SIZE
# pixels at LOOK_LIGHT_VALUE spreads to a mean of about 0.75 over the disc: the rim and the interior stay visible.
LOOK_LIGHTS_X = 5
LOOK_LIGHTS_Y = 3
LOOK_LIGHT_SIZE = 10.0
LOOK_LIGHT_VALUE = 50.0
LOOK_FOCUS_M = 0.4
LOOK_FOCAL_LENGTH = 50.0
LOOK_F_STOP = 1.4
LOOK_MAX_SIZE = 100.0
LOOK_CHANGED_FRACTION_MIN = 0.002

CREATIVE_KNOBS = ("creativeLook", "impression", "impressionPower", "coma", "astigmatism", "fieldCurvature",
                  "zonalRipple", "rippleRings", "lobes", "lobeCount", "lobePower", "lobeAngle",
                  "lobesFaceCenter", "caGreenMagenta", "caRedBlue", "flipInternals")
NEUTRAL = {"impression": 0.0, "impressionPower": 1.0, "coma": 0.0, "astigmatism": 0.0, "fieldCurvature": 0.0,
           "zonalRipple": 0.0, "rippleRings": 3, "lobes": 0.0, "lobeCount": 3, "lobePower": 3.0,
           "lobeAngle": 0.0, "lobesFaceCenter": False, "caGreenMagenta": 0.0, "caRedBlue": 0.0,
           "flipInternals": False}
LOOKS = (
    ("swirlEdges", {"coma": 0.6, "astigmatism": 0.8}),
    ("soapBubble", {"impression": -0.6, "impressionPower": 3.0}),
    ("creamy", {"impression": 0.8, "impressionPower": 1.0}),
    ("trefoil", {"lobes": 0.8, "lobeCount": 3, "lobePower": 3.0}),
    ("onionRings", {"zonalRipple": 0.1, "rippleRings": 4}),
    ("vintageFringe", {"caGreenMagenta": 0.5, "caRedBlue": 0.25}),
    ("smearedEdges", {"astigmatism": 0.5, "fieldCurvature": 0.4}),
)
EDITED_KNOB = "coma"
EDITED_TOOLTIP = "tail away from the centre"
EDITED_VALUE = 0.01
VALUE_TOLERANCE = 1e-9

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, Qt
    from PySide6.QtGui import QGuiApplication, QKeyEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QTabWidget

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    wanted = os.environ.get("CREATIVE_GUI_SECTIONS", "").strip()
    SECTIONS = [s.strip() for s in wanted.split(",") if s.strip()] if wanted else list(ALL_SECTIONS)
    for _s in SECTIONS:
        if _s not in ALL_SECTIONS:
            raise RuntimeError("unknown section %r in CREATIVE_GUI_SECTIONS; known: %s" % (_s, ", ".join(ALL_SECTIONS)))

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

    def frame_size():
        probe = create(PLUGIN_CHECKER, -400, 0)
        try:
            rod = probe.getRegionOfDefinition(1, 0)
            w, h = rod.x2 - rod.x1, rod.y2 - rod.y1
        except Exception:
            w, h = float(FORMAT_SIZE[0]), float(FORMAT_SIZE[1])
        if not (w > 0 and h > 0):
            w, h = float(FORMAT_SIZE[0]), float(FORMAT_SIZE[1])
        probe.destroy(False)
        return w, h

    def make_lights(line_width, lights_x=LIGHTS_X, lights_y=LIGHTS_Y):
        w, h = frame_size()
        rows = line_checker(-200, 0, 4.0 * w, h / lights_y, line_width)
        columns = line_checker(0, 0, w / lights_x, 4.0 * h, line_width)
        lights = create(PLUGIN_MERGE, -100, 150)
        set_choice(lights, "operation", "multiply")
        connect(lights, 0, columns)
        connect(lights, 1, rows)
        plate, plate_nodes = make_plate(lights, w, h)
        return plate, plate_nodes + [lights, columns, rows]

    def make_look_lights():
        """A grid of square highlights on pure black: one Rectangle per highlight, joined by Max merges."""
        w, h = frame_size()
        nodes = []
        merged = None
        for j in range(LOOK_LIGHTS_Y):
            for i in range(LOOK_LIGHTS_X):
                cx = (i + 0.5) * w / LOOK_LIGHTS_X
                cy = (j + 0.5) * h / LOOK_LIGHTS_Y
                light = create(PLUGIN_RECTANGLE, -300 + 60 * i, -200 + 60 * j)
                param(light, "bottomLeft").set(cx - LOOK_LIGHT_SIZE / 2.0, cy - LOOK_LIGHT_SIZE / 2.0)
                param(light, "size").set(LOOK_LIGHT_SIZE, LOOK_LIGHT_SIZE)
                param(light, "softness").set(0.0)
                param(light, "color1").set(LOOK_LIGHT_VALUE, LOOK_LIGHT_VALUE, LOOK_LIGHT_VALUE, 1.0)
                param(light, "color0").set(0.0, 0.0, 0.0, 1.0)
                nodes.append(light)
                if merged is None:
                    merged = light
                    continue
                union = create(PLUGIN_MERGE, -300 + 60 * i, -100 + 60 * j)
                set_choice(union, "operation", "max")
                connect(union, 0, merged)
                connect(union, 1, light)
                nodes.append(union)
                merged = union
        plate, plate_nodes = make_plate(merged, w, h)
        return plate, plate_nodes + nodes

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

    def setup(look_view=False):
        """The lights, a ZDefocus in Lens mode with the Double-Gauss, and the viewer."""
        viewer = viewer_node()
        lights, nodes = make_look_lights() if look_view else make_lights(LIGHT_WIDTH)
        node = create(PLUGIN_ZDEFOCUS, 0, 450)
        connect(node, 0, lights)
        param(node, "depth").set("rgba.A")
        set_choice(node, "depthUnits", "distance")
        param(node, "focalPlane").set(LOOK_FOCUS_M if look_view else FOCUS_M)
        param(node, "maxSize").set(LOOK_MAX_SIZE if look_view else MAX_SIZE)
        set_choice(node, "mode", "lens")
        set_choice(node, "lensModel", "database")
        param(node, "lens").set(LENS_ID)
        check(param(node, "lens").get() == LENS_ID, "the lens is " + LENS_ID)
        param(node, "focalLength").set(LOOK_FOCAL_LENGTH)
        param(node, "fStop").set(LOOK_F_STOP if look_view else 2.0)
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


    def values_match(node, expected, label):
        """Every creative value equals NEUTRAL overridden by expected."""
        wanted_values = dict(NEUTRAL)
        wanted_values.update(expected)
        ok = True
        for name, want in wanted_values.items():
            got = param(node, name).get()
            if isinstance(want, bool):
                good = bool(got) == want
            else:
                good = abs(float(got) - float(want)) < VALUE_TOLERANCE
            if not good:
                check(False, "%s: %s is %r, wanted %r" % (label, name, got, want))
                ok = False
        return check(ok, "%s sets every Creative value" % label)

    def section_knobs():
        gt.section("knobs")
        viewer, node, nodes = yield from setup()
        param(node, "creative")
        for name in CREATIVE_KNOBS:
            check(enabled(node, name) is True, "%s is enabled for a traced lens" % name)
        check(param(node, "creativeLook").get() == 0, "Creative Look starts on Custom")
        values_match(node, {}, "the defaults")
        set_choice(node, "lensModel", "procedural")
        for name in CREATIVE_KNOBS:
            check(enabled(node, name) is False, "%s is disabled without a traced lens" % name)
        set_choice(node, "lensModel", "database")
        for name in CREATIVE_KNOBS:
            check(enabled(node, name) is True, "%s is enabled again with the traced lens" % name)
        yield from teardown(viewer, nodes)

    def section_looks():
        gt.section("looks")
        viewer, node, nodes = yield from setup(look_view=True)
        param(node, "creative").setOpened(True)
        yield from show(viewer, node)
        neutral = viewer_grab()
        gt.shot("m474-look-custom.png")
        for look_id, values in LOOKS:
            before = stale_transitions()
            set_choice(node, "creativeLook", look_id)
            values_match(node, values, "the look " + look_id)
            ok, rendered = yield from wait_finished(before, "the look " + look_id, need_render=True)
            check(rendered, "choosing %s starts a viewer render" % look_id)
            frame_all()
            yield ("sleep", SETTLE_MS)
            img = viewer_grab()
            gt.shot("m474-look-%s.png" % look_id)
            moved, total = changed_pixels(neutral, img)
            need = int(total * LOOK_CHANGED_FRACTION_MIN)
            check(moved >= 0 and moved >= need,
                  "%s renders differently from Custom (%d of %d sampled pixels differ, need %d)" % (look_id, moved, total, need))
        yield from teardown(viewer, nodes)

    def spin_box(panel, tooltip_part):
        for w in panel.findChildren(QLineEdit):
            try:
                if gt.class_name(w) == "SpinBox" and tooltip_part in w.toolTip():
                    return w
            except RuntimeError:
                continue
        return None

    def show_page_with(panel, widget):
        """Makes the tab page holding widget the current one."""
        parent = widget.parentWidget()
        while parent is not None:
            holder = parent.parentWidget()
            if holder is not None and holder.inherits("QStackedWidget"):
                tabs = holder.parentWidget()
                if tabs is not None and isinstance(tabs, QTabWidget):
                    tabs.setCurrentIndex(tabs.indexOf(parent))
                    QApplication.processEvents()
                    return
            parent = holder

    def section_user_edit():
        gt.section("user-edit")
        viewer, node, nodes = yield from setup()
        param(node, "creative").setOpened(True)
        set_choice(node, "creativeLook", "swirlEdges")
        check(param(node, "creativeLook").get() == 1, "the menu is on Swirl Edges")
        ok = yield from open_panel(node)
        check(ok, "the panel opens")
        panel = node_panel(node)
        require(panel is not None, "the settings panel is found")
        box = spin_box(panel, EDITED_TOOLTIP)
        require(box is not None, "the panel has a spin box for %s" % EDITED_KNOB)
        show_page_with(panel, box)
        yield ("sleep", SETTLE_MS)
        box.setFocus()
        box.setText(str(EDITED_VALUE))
        QApplication.sendEvent(box, QKeyEvent(QEvent.KeyPress, Qt.Key_Return, Qt.NoModifier))
        QApplication.sendEvent(box, QKeyEvent(QEvent.KeyRelease, Qt.Key_Return, Qt.NoModifier))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check(abs(param(node, EDITED_KNOB).get() - EDITED_VALUE) < VALUE_TOLERANCE,
              "the edit set Coma to %s (%r)" % (EDITED_VALUE, param(node, EDITED_KNOB).get()))
        check(param(node, "creativeLook").get() == 0, "a user edit sets Creative Look to Custom (%r)" % (param(node, "creativeLook").get(),))
        check(abs(param(node, "astigmatism").get() - 0.8) < VALUE_TOLERANCE, "the other values of the look stay")
        gt.shot("m474-user-edit.png")
        gt.close_all_panels()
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
            "knobs": section_knobs,
            "looks": section_looks,
            "user-edit": section_user_edit,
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

