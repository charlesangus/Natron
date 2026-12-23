"""The native ScreenKeyer, ScreenPlate and ColorDifferenceKeyer work in the app.

A synthetic green screen is built from a Constant backing, a Rectangle foreground merged over it and a
Ramp for the masks. Every probe reads the viewer's drawn alpha (display channels set to Alpha, Un-tone-mapped
view) at a point on the screen, at the foreground and, for the masks, on the ramp.

Sections:
  - panels: each node's properties panel fits 1920x1080 at scale 1 with no scroll bar on a scroll area;
  - screenkeyer: every View (Source through Final Result) at the probes, Unpremultiply Result's
    enabled state per view, ScreenPlate fed into the Screen input, Screen Gain, a spatial step, the
    inside and outside masks on the ramp, the host Mask and Mix;
  - screenplate: the plate's colour and alpha at the probes, Size filling the foreground's hole, Level,
    Erode, Patch Black, Filter, Darks and Lights, the host Mask and Mix;
  - colordifferencekeyer: the Blue, Green and Pick screen types, the plate in the Screen input, screen
    subtraction, luminance match and level, autolevels, the host Mask and Mix.

One screenshot per node and view goes to $NATRON_GUI_TEST_OUT as m317_<node>_<view>.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m317_keyers.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 900
SETTLE_MS = 500
RENDER_MS = 1500
POLL_TIMEOUT_S = 20.0
SCREEN_HEIGHT = 1080
PLUGIN_CONSTANT = "Constant"
PLUGIN_RECTANGLE = "Rectangle"
PLUGIN_RAMP = "Ramp"
PLUGIN_MERGE = "Merge"
PLUGIN_SCREENKEYER = "ScreenKeyer"
PLUGIN_SCREENPLATE = "ScreenPlate"
PLUGIN_CDKEYER = "ColorDifferenceKeyer"
VIEW_NAME = "Un-tone-mapped"
# The Viewer's displayChannels entries for RGB and for the alpha channel.
DISPLAY_RGB = 1
DISPLAY_ALPHA = 5

SCREEN_RGB = (0.1, 0.7, 0.1)
FOREGROUND_RGB = (0.7, 0.4, 0.3)
# Half the foreground's width as a share of the frame width: small enough for the plate to fill its hole.
FOREGROUND_HALF = 0.04
PLATE_SIZE = 100.0

SK_INPUT_SCREEN = 1
SK_INPUT_INSIDE = 2
SK_INPUT_OUTSIDE = 3
SK_INPUT_MASK = 4
SP_INPUT_INSIDE = 1
SP_INPUT_MASK = 2
CD_INPUT_SCREEN = 1
CD_INPUT_MASK = 4

# View name, then the expected alpha at the screen probe and at the foreground probe.
SK_VIEWS = (
    ("Source", 1, 1),
    ("Source Alpha", 1, 1),
    ("Screen Matte", 0, 1),
    ("Inside Mask", 0, 0),
    ("Outside Mask", 0, 0),
    ("Combined Matte", 0, 1),
    ("Status", 0, 1),
    ("Intermediate Result", 0, 1),
    ("Final Result", 0, 1),
)

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QAbstractScrollArea, QApplication, QLabel, QLineEdit

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Wrappers of widgets looked up in a panel die with a temporary wrapper of the panel.
    _held = []
    _viewer = []
    _frame = {}
    _scene = {}

    def main_gui():
        guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            return guis[0]
        return None

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def activate_main_window():
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
            gui.raise_()
        QApplication.processEvents()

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
        return None

    def open_panel(node):
        """Steps that open node's settings panel on its own, retrying once; returns whether it opened.
        showSelectedNodeSettingsPanel does nothing unless node is the only selected node."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            activate_main_window()
            app.selectNode(node, True)
            QApplication.processEvents()
            view = graph_view()
            invoked = view is not None and QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            if not invoked:
                report("NOTE showSelectedNodeSettingsPanel was not invoked (attempt %d)" % (attempt + 1))
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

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

    def set_value(node, name, value):
        p = param(node, name)
        p.setValue(value)
        got = p.get()
        require(abs(float(got) - float(value)) < 1e-4, "%s's %s is %r (read back %r)" % (node.getLabel(), name, value, got))

    def set_pair(node, name, x, y):
        """Two-value knobs are set with set(x, y)."""
        p = param(node, name)
        p.set(x, y)
        got = p.get()
        require(abs(got.x - x) < 1e-3 and abs(got.y - y) < 1e-3, "%s's %s is %r,%r (read back %r,%r)" % (node.getLabel(), name, x, y, got.x, got.y))

    def set_choice(node, name, *names):
        p = param(node, name)
        wanted = [n.lower().replace(" ", "") for n in names]
        options = [str(o).lower().replace(" ", "") for o in p.getOptions()]
        index = -1
        for i, o in enumerate(options):
            if o in wanted:
                index = i
                break
        require(index >= 0, "%s's %s has an entry %r (%r)" % (node.getLabel(), name, names, [str(o) for o in p.getOptions()]))
        p.setValue(index)
        return index

    def connect(node, input_nb, source):
        if node.getInput(input_nb) is not None:
            node.disconnectInput(input_nb)
        require(node.connectInput(input_nb, source), "connect %s input %d to %s" % (node.getLabel(), input_nb, source.getLabel()))

    def disconnect(node, input_nb):
        if node.getInput(input_nb) is not None:
            node.disconnectInput(input_nb)

    def viewer_node():
        if not _viewer:
            _viewer.append(app.getNode("Viewer1") or app.createNode("Viewer"))
            require(_viewer[0] is not None, "the project has a Viewer")
        return _viewer[0]

    def show(node):
        viewer = viewer_node()
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getLabel())

    def display(channels):
        param(viewer_node(), "displayChannels").setValue(channels)

    def visible_viewer():
        views = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return views[0] if views else None

    def choose_view():
        for w in gt.widgets_of("ComboBox"):
            try:
                if not w.isVisible():
                    continue
                items = [str(i) for i in (w.property("natronItems") or [])]
                if VIEW_NAME in items:
                    _held.append(w)
                    QMetaObject.invokeMethod(w, "setCurrentIndex", Q_ARG(int, items.index(VIEW_NAME)))
                    QApplication.processEvents()
                    return str(w.property("natronCurrentText")) == VIEW_NAME
            except RuntimeError:
                continue
        return False

    def viewer_crop():
        widget = visible_viewer()
        if widget is None:
            return None
        QApplication.processEvents()
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        return QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(top_left.x(), top_left.y(), widget.width(), widget.height())

    def measure_frame():
        """Shows a white Constant, finds its frame on screen and records the canonical-to-screen mapping.
        Call again whenever the viewer's size changes (a panel opening or closing)."""
        display(DISPLAY_RGB)
        white = create(PLUGIN_CONSTANT, -300, 0)
        param(white, "color").set(1.0, 1.0, 1.0, 1.0)
        show(white)
        yield ("sleep", RENDER_MS)
        img = viewer_crop()
        xs, ys = [], []
        for y in range(0, img.height(), 2):
            for x in range(0, img.width(), 2):
                c = img.pixelColor(x, y)
                if min(c.red(), c.green(), c.blue()) > 235:
                    xs.append(x)
                    ys.append(y)
        require(bool(xs), "the white frame is on screen in the Un-tone-mapped view")
        rod = white.getRegionOfDefinition(1, 0)
        _frame.update(rod=(rod.x1, rod.y1, rod.x2, rod.y2), span=(min(xs), min(ys), max(xs) + 2, max(ys) + 2))
        report("NOTE frame %r on screen at %r" % (_frame["rod"], _frame["span"]))
        white.destroy()

    def to_screen(cx, cy):
        x1, y1, x2, y2 = _frame["rod"]
        sx0, sy0, sx1, sy1 = _frame["span"]
        return (sx0 + (cx - x1) / float(x2 - x1) * (sx1 - sx0), sy1 - (cy - y1) / float(y2 - y1) * (sy1 - sy0))

    def sample(img, point, r=2):
        """Mean (r, g, b) on the 0..255 screen scale of a small patch at a canonical point."""
        sx, sy = to_screen(point[0], point[1])
        px, py = int(round(sx)), int(round(sy))
        total, n = [0, 0, 0], 0
        for y in range(max(0, py - r), min(img.height(), py + r + 1)):
            for x in range(max(0, px - r), min(img.width(), px + r + 1)):
                c = img.pixelColor(x, y)
                total[0] += c.red()
                total[1] += c.green()
                total[2] += c.blue()
                n += 1
        return tuple(t / float(max(n, 1)) for t in total)

    def level_at(img, point):
        c = sample(img, point)
        return (c[0] + c[1] + c[2]) / 3.0 / 255.0

    def probes():
        x1, y1, x2, y2 = _frame["rod"]
        w = x2 - x1
        cy = 0.5 * (y1 + y2)
        return {
            "screen": (x1 + 0.1 * w, cy),
            "fg": (0.5 * (x1 + x2), cy),
            "low": (x1 + 0.2 * w, cy + 0.3 * (y2 - y1)),
            "high": (x1 + 0.8 * w, cy + 0.3 * (y2 - y1)),
        }

    def matches(value, expected):
        if expected >= 1:
            return value > 0.85
        if expected <= 0:
            return value < 0.15
        return 0.2 < value < 0.8

    def render():
        yield ("sleep", RENDER_MS)
        return viewer_crop()

    def expect(label, img, screen, fg):
        p = probes()
        s, f = level_at(img, p["screen"]), level_at(img, p["fg"])
        check(matches(s, screen) and matches(f, fg), "%s: alpha at the screen %.2f (want %s) and at the foreground %.2f (want %s)" % (label, s, screen, f, fg))

    def no_error(node):
        message = gt.node_error(node)
        check(not message, "%s shows no error (%r)" % (node.getLabel(), message))

    def slug(text):
        return text.lower().replace(" ", "_")

    def shot(node_name, view):
        gt.shot("m317_%s_%s.png" % (node_name, slug(view)))

    def panel_fit(node, name):
        ok = yield from open_panel(node)
        check(ok, "%s's panel opens" % node.getLabel())
        yield ("sleep", SETTLE_MS)
        panel = node_panel(node)
        if panel is not None:
            top = panel.mapToGlobal(panel.rect().topLeft()).y()
            report("NOTE %s panel: height %d, sizeHint height %d, top %d, screen height %d" % (node.getLabel(), panel.height(), panel.sizeHint().height(), top, SCREEN_HEIGHT))
            check(panel.height() <= SCREEN_HEIGHT, "%s's panel (%d px) fits the %d px screen" % (node.getLabel(), panel.height(), SCREEN_HEIGHT))
            scrolling = []
            for area in panel.findChildren(QAbstractScrollArea):
                try:
                    bar = area.verticalScrollBar()
                    if area.isVisible() and bar.isVisible() and bar.maximum() > 0:
                        scrolling.append((area.objectName() or "scroll area", bar.maximum()))
                except RuntimeError:
                    continue
            check(not scrolling, "%s's panel needs no vertical scrolling (%r)" % (node.getLabel(), scrolling))
        gt.shot(name)
        gt.close_all_panels()
        yield ("sleep", 300)

    def build_scene():
        x1, y1, x2, y2 = _frame["rod"]
        w, h = x2 - x1, y2 - y1
        backing = create(PLUGIN_CONSTANT, 0, 0)
        param(backing, "color").set(SCREEN_RGB[0], SCREEN_RGB[1], SCREEN_RGB[2], 1.0)
        rect = create(PLUGIN_RECTANGLE, 200, 0)
        param(rect, "color0").set(0.0, 0.0, 0.0, 0.0)
        param(rect, "color1").set(FOREGROUND_RGB[0], FOREGROUND_RGB[1], FOREGROUND_RGB[2], 1.0)
        set_choice(rect, "extent", "size")
        half = FOREGROUND_HALF * w
        set_pair(rect, "bottomLeft", 0.5 * (x1 + x2) - half, 0.5 * (y1 + y2) - half)
        set_pair(rect, "size", 2 * half, 2 * half)
        set_value(rect, "softness", 0.0)
        merge = create(PLUGIN_MERGE, 100, 100)
        connect(merge, 0, backing)
        connect(merge, 1, rect)
        ramp = create(PLUGIN_RAMP, 400, 0)
        # Alpha follows the ramp too: ScreenPlate reads its Inside Mask from the alpha, the keyers from luminance.
        param(ramp, "color0").set(0.0, 0.0, 0.0, 0.0)
        param(ramp, "color1").set(1.0, 1.0, 1.0, 1.0)
        set_pair(ramp, "point0", x1 + 0.1 * w, 0.5 * (y1 + y2))
        set_pair(ramp, "point1", x1 + 0.9 * w, 0.5 * (y1 + y2))
        plate = create(PLUGIN_SCREENPLATE, 100, 200)
        connect(plate, 0, merge)
        set_choice(plate, "screenType", "green")
        set_value(plate, "size", PLATE_SIZE)
        _scene.update(backing=backing, rect=rect, merge=merge, ramp=ramp, plate=plate)

    def ramp_level(point):
        """The linear Ramp's value at a canonical point, from its two points."""
        ramp = _scene["ramp"]
        x0, x1 = param(ramp, "point0").get().x, param(ramp, "point1").get().x
        return min(1.0, max(0.0, (point[0] - x0) / (x1 - x0)))

    def color_difference_alpha(keyer, fg, screen, channel):
        """The documented colour-difference alpha of fg against screen on channel (1 green, 2 blue),
        with the keyer's current weights."""
        red_weight, bg_weight = param(keyer, "redWeight").get(), param(keyer, "blueGreenWeight").get()
        complement = 3 - channel

        def difference(c):
            return c[channel] - red_weight * c[0] - bg_weight * c[complement]

        if screen[channel] <= 0 or difference(fg) <= 0 or difference(screen) <= 0:
            return 1.0
        return 1.0 - difference(fg) / difference(screen)

    def mask_constant(alpha, x=600, y=0):
        node = create(PLUGIN_CONSTANT, x, y)
        param(node, "color").set(1.0, 1.0, 1.0, alpha)
        return node

    def host_footer(node, name, mask_input, view_setup, screen_alpha, mask_applied_alpha):
        """Mix 0 and a Mask of alpha 0 pass the Source through, so the probe reads the Source's alpha;
        a Mask of alpha 1 and Mix 1 apply the node."""
        view_setup()
        mix = param(node, "mix")
        mix.setValue(0.0)
        img = yield from render()
        s = level_at(img, probes()["screen"])
        check(s > 0.85, "%s: Mix 0 passes the Source through (alpha %.2f at the screen)" % (name, s))
        mix.setValue(1.0)
        mask = mask_constant(0.0)
        connect(node, mask_input, mask)
        ok = yield ("until", lambda: param(node, "enableMask_Mask").getValue(), POLL_TIMEOUT_S)
        check(ok, "%s: connecting the Mask enables it" % name)
        img = yield from render()
        s = level_at(img, probes()["screen"])
        check(s > 0.85, "%s: a Mask of alpha 0 passes the Source through (alpha %.2f at the screen)" % (name, s))
        param(mask, "color").set(1.0, 1.0, 1.0, 1.0)
        img = yield from render()
        s = level_at(img, probes()["screen"])
        check(matches(s, mask_applied_alpha), "%s: a Mask of alpha 1 applies the node (alpha %.2f at the screen, want %s)" % (name, s, mask_applied_alpha))
        shot(slug(name), "host_mask")
        disconnect(node, mask_input)
        mask.destroy()
        yield ("sleep", 300)

    def section_panels():
        gt.section("panels")
        nodes = (
            (create(PLUGIN_SCREENKEYER, 800, 0), "screenkeyer"),
            (create(PLUGIN_SCREENPLATE, 800, 100), "screenplate"),
            (create(PLUGIN_CDKEYER, 800, 200), "colordifferencekeyer"),
        )
        for node, name in nodes:
            yield from panel_fit(node, "m317_%s_panel.png" % name)
        for node, _ in nodes:
            node.destroy()
        yield ("sleep", 300)

    def section_screenkeyer():
        gt.section("screenkeyer")
        keyer = create(PLUGIN_SCREENKEYER, 100, 300)
        connect(keyer, 0, _scene["merge"])
        param(keyer, "screenColor").set(SCREEN_RGB[0], SCREEN_RGB[1], SCREEN_RGB[2], 1.0)
        show(keyer)
        display(DISPLAY_ALPHA)
        unpremult = param(keyer, "unpremultiplyResult")
        for name, screen, fg in SK_VIEWS:
            set_choice(keyer, "view", name)
            img = yield from render()
            expect("ScreenKeyer %s view" % name, img, screen, fg)
            no_error(keyer)
            if hasattr(unpremult, "getIsEnabled"):
                check(unpremult.getIsEnabled() == (name == "Final Result"), "Unpremultiply Result is enabled only in the Final Result view (%s)" % name)
            shot("screenkeyer", name)

        set_choice(keyer, "view", "Final Result")
        connect(keyer, SK_INPUT_SCREEN, _scene["plate"])
        img = yield from render()
        expect("ScreenKeyer with the plate in the Screen input, Final Result", img, 0, 1)
        set_choice(keyer, "view", "Screen Matte")
        param(keyer, "screenColor").set(0.0, 0.0, 0.0, 1.0)
        img = yield from render()
        expect("ScreenKeyer with the plate and a black Screen Color, Screen Matte", img, 0, 1)
        shot("screenkeyer", "plate_screen_matte")
        disconnect(keyer, SK_INPUT_SCREEN)
        img = yield from render()
        expect("ScreenKeyer without a Screen and a black Screen Color keys nothing, Screen Matte", img, 1, 1)
        param(keyer, "screenColor").set(SCREEN_RGB[0], SCREEN_RGB[1], SCREEN_RGB[2], 1.0)

        set_value(keyer, "screenGain", 0.0)
        img = yield from render()
        expect("ScreenKeyer with Screen Gain 0, Screen Matte", img, 1, 1)
        set_value(keyer, "screenGain", 1.0)
        set_value(keyer, "screenSoftness", 20.0)
        img = yield from render()
        expect("ScreenKeyer with Screen Softness 20, Screen Matte", img, 0, 1)
        no_error(keyer)
        shot("screenkeyer", "softness")
        set_value(keyer, "screenSoftness", 0.0)
        set_value(keyer, "clipBlack", 0.2)
        set_value(keyer, "clipWhite", 0.8)
        set_value(keyer, "clipRollback", 3.0)
        img = yield from render()
        expect("ScreenKeyer with a clip and a rollback, Screen Matte", img, 0, 1)
        set_value(keyer, "clipBlack", 0.0)
        set_value(keyer, "clipWhite", 1.0)
        set_value(keyer, "clipRollback", 0.0)

        ramp = _scene["ramp"]
        connect(keyer, SK_INPUT_INSIDE, ramp)
        connect(keyer, SK_INPUT_OUTSIDE, ramp)
        set_choice(keyer, "insideComponent", "luminance")
        set_choice(keyer, "outsideComponent", "inverted luminance")
        p = probes()
        set_choice(keyer, "view", "Inside Mask")
        img = yield from render()
        low, high = level_at(img, p["low"]), level_at(img, p["high"])
        check(low < 0.45 and high > 0.55 and high > low + 0.2, "ScreenKeyer's Inside Mask view follows the ramp (%.2f then %.2f)" % (low, high))
        shot("screenkeyer", "ramp_inside_mask")
        set_choice(keyer, "view", "Outside Mask")
        img = yield from render()
        low, high = level_at(img, p["low"]), level_at(img, p["high"])
        check(low > 0.55 and high < 0.45 and low > high + 0.2, "ScreenKeyer's Outside Mask view follows the inverted ramp (%.2f then %.2f)" % (low, high))
        shot("screenkeyer", "ramp_outside_mask")
        set_choice(keyer, "outsideComponent", "none")
        set_choice(keyer, "view", "Combined Matte")
        img = yield from render()
        low, high = level_at(img, p["low"]), level_at(img, p["high"])
        check(low < 0.45 and high > 0.55, "ScreenKeyer's Combined Matte rises to the inside mask on the screen (%.2f then %.2f)" % (low, high))
        shot("screenkeyer", "ramp_combined_matte")
        set_choice(keyer, "insideComponent", "none")
        disconnect(keyer, SK_INPUT_INSIDE)
        disconnect(keyer, SK_INPUT_OUTSIDE)

        def final_view():
            set_choice(keyer, "view", "Final Result")

        yield from host_footer(keyer, "ScreenKeyer", SK_INPUT_MASK, final_view, 1, 0)
        yield from host_footer(keyer, "ScreenKeyer Combined Matte", SK_INPUT_MASK, lambda: set_choice(keyer, "view", "Combined Matte"), 1, 0)
        no_error(keyer)
        keyer.destroy()
        yield ("sleep", 300)

    def section_screenplate():
        gt.section("screenplate")
        plate = _scene["plate"]
        p = probes()
        show(plate)
        display(DISPLAY_ALPHA)
        img = yield from render()
        s, f = level_at(img, p["screen"]), level_at(img, p["fg"])
        check(s > 0.85 and f < 0.15, "ScreenPlate's alpha is the screen matte (%.2f at the screen, %.2f at the foreground)" % (s, f))
        no_error(plate)
        shot("screenplate", "alpha")
        display(DISPLAY_RGB)
        img = yield from render()
        c = sample(img, p["screen"])
        check(c[1] > c[0] + 60 and c[1] > c[2] + 60, "ScreenPlate's colour at the screen is green (%r)" % (c,))
        c = sample(img, p["fg"])
        check(c[1] > c[0] + 60 and c[1] > c[2] + 60, "ScreenPlate with Size %d fills the foreground's hole with green (%r)" % (PLATE_SIZE, c))
        shot("screenplate", "rgb")
        set_value(plate, "size", 0.0)
        img = yield from render()
        c = sample(img, p["fg"])
        check(max(c) < 40, "ScreenPlate with Size 0 leaves the foreground's hole black (%r)" % (c,))
        shot("screenplate", "size_0")
        set_value(plate, "size", PLATE_SIZE)

        display(DISPLAY_ALPHA)
        set_value(plate, "level", 0.5)
        img = yield from render()
        s = level_at(img, p["screen"])
        check(0.2 < s < 0.8, "ScreenPlate's Level 0.5 halves the alpha (%.2f at the screen)" % s)
        shot("screenplate", "level")
        set_value(plate, "level", 1.0)
        set_value(plate, "erode", 20.0)
        img = yield from render()
        s, f = level_at(img, p["screen"]), level_at(img, p["fg"])
        check(s > 0.85 and f < 0.15, "ScreenPlate with Erode 20 keeps the screen and the hole (%.2f, %.2f)" % (s, f))
        shot("screenplate", "erode")
        set_value(plate, "erode", 0.0)
        set_value(plate, "patchBlack", 1.0)
        set_value(plate, "filter", False)
        img = yield from render()
        check(level_at(img, p["screen"]) > 0.85, "ScreenPlate with Patch Black 1 and Filter off keeps the screen")
        no_error(plate)
        shot("screenplate", "patch_black_filter_off")
        set_value(plate, "patchBlack", 0.0)
        set_value(plate, "filter", True)
        param(plate, "darks").set(0.05, 0.05, 0.05, 1.0)
        param(plate, "lights").set(1.0, 1.0, 1.0, 1.0)
        img = yield from render()
        check(level_at(img, p["screen"]) > 0.85 and level_at(img, p["fg"]) < 0.15, "ScreenPlate with Darks 0.05 keeps the matte")
        shot("screenplate", "darks")
        param(plate, "darks").set(0.0, 0.0, 0.0, 1.0)

        connect(plate, SP_INPUT_INSIDE, _scene["ramp"])
        img = yield from render()
        s_low, s_high = level_at(img, p["low"]), level_at(img, p["high"])
        check(s_low > 0.85 and s_high < 0.45 and s_low > s_high + 0.3, "ScreenPlate's Inside Mask removes the matte where the ramp is bright (%.2f then %.2f)" % (s_low, s_high))
        shot("screenplate", "inside_mask")
        disconnect(plate, SP_INPUT_INSIDE)

        mix = param(plate, "mix")
        mix.setValue(0.0)
        img = yield from render()
        f = level_at(img, p["fg"])
        check(f > 0.85, "ScreenPlate: Mix 0 passes the Source through (alpha %.2f at the foreground)" % f)
        mix.setValue(1.0)
        mask = mask_constant(0.0)
        connect(plate, SP_INPUT_MASK, mask)
        ok = yield ("until", lambda: param(plate, "enableMask_Mask").getValue(), POLL_TIMEOUT_S)
        check(ok, "ScreenPlate: connecting the Mask enables it")
        img = yield from render()
        f = level_at(img, p["fg"])
        check(f > 0.85, "ScreenPlate: a Mask of alpha 0 passes the Source through (alpha %.2f at the foreground)" % f)
        param(mask, "color").set(1.0, 1.0, 1.0, 1.0)
        img = yield from render()
        f = level_at(img, p["fg"])
        check(f < 0.15, "ScreenPlate: a Mask of alpha 1 applies the plate (alpha %.2f at the foreground)" % f)
        shot("screenplate", "host_mask")
        disconnect(plate, SP_INPUT_MASK)
        mask.destroy()
        no_error(plate)
        yield ("sleep", 300)

    def section_cdkeyer():
        gt.section("colordifferencekeyer")
        keyer = create(PLUGIN_CDKEYER, 300, 300)
        connect(keyer, 0, _scene["merge"])
        show(keyer)
        display(DISPLAY_ALPHA)

        set_choice(keyer, "screenType", "green")
        img = yield from render()
        # Green with no Screen input keys against the unit primary, so the backing is only partly keyed.
        green_alpha = color_difference_alpha(keyer, SCREEN_RGB, (0.0, 1.0, 0.0), 1)
        check(0.0 < green_alpha < 1.0, "the backing is a partly saturated green (alpha %.2f against the unit primary)" % green_alpha)
        expect("ColorDifferenceKeyer Green against the unit primary", img, green_alpha, 1)
        shot("colordifferencekeyer", "green")
        set_choice(keyer, "screenType", "blue")
        img = yield from render()
        expect("ColorDifferenceKeyer Blue on a green screen keys nothing", img, 1, 1)
        shot("colordifferencekeyer", "blue")
        set_choice(keyer, "screenType", "pick")
        param(keyer, "screenColor").set(SCREEN_RGB[0], SCREEN_RGB[1], SCREEN_RGB[2], 1.0)
        img = yield from render()
        expect("ColorDifferenceKeyer Pick", img, 0, 1)
        shot("colordifferencekeyer", "pick")

        connect(keyer, CD_INPUT_SCREEN, _scene["plate"])
        param(keyer, "screenColor").set(0.0, 0.0, 1.0, 1.0)
        img = yield from render()
        expect("ColorDifferenceKeyer Pick with the plate in the Screen input", img, 0, 1)
        shot("colordifferencekeyer", "pick_plate")
        set_choice(keyer, "screenType", "green")
        img = yield from render()
        expect("ColorDifferenceKeyer Green with the plate in the Screen input", img, 0, 1)
        shot("colordifferencekeyer", "green_plate")
        disconnect(keyer, CD_INPUT_SCREEN)

        # The rest key against the backing's own colour, so the screen probe reaches alpha 0.
        set_choice(keyer, "screenType", "pick")
        param(keyer, "screenColor").set(SCREEN_RGB[0], SCREEN_RGB[1], SCREEN_RGB[2], 1.0)
        set_value(keyer, "screenSubtraction", False)
        img = yield from render()
        expect("ColorDifferenceKeyer with Screen Subtraction off", img, 0, 1)
        shot("colordifferencekeyer", "subtraction_off")
        set_value(keyer, "screenSubtraction", True)
        set_value(keyer, "luminanceMatch", True)
        set_value(keyer, "screenRange", 0.5)
        img = yield from render()
        expect("ColorDifferenceKeyer with Luminance Match", img, 0, 1)
        shot("colordifferencekeyer", "luminance_match")
        set_value(keyer, "luminanceMatch", False)
        set_value(keyer, "luminanceLevelEnable", True)
        set_value(keyer, "luminanceLevel", 0.5)
        img = yield from render()
        expect("ColorDifferenceKeyer with Luminance Level", img, 0, 1)
        shot("colordifferencekeyer", "luminance_level")
        set_value(keyer, "luminanceLevelEnable", False)
        set_value(keyer, "autolevels", True)
        set_value(keyer, "keepYellow", True)
        set_value(keyer, "keepCyan", True)
        set_value(keyer, "keepMagenta", True)
        img = yield from render()
        expect("ColorDifferenceKeyer with Autolevels", img, 0, 1)
        shot("colordifferencekeyer", "autolevels")
        set_value(keyer, "autolevels", False)
        set_value(keyer, "redWeight", 1.0)
        set_value(keyer, "blueGreenWeight", 0.0)
        img = yield from render()
        s, f = level_at(img, probes()["screen"]), level_at(img, probes()["fg"])
        report("NOTE ColorDifferenceKeyer with Red Weight 1: alpha %.2f at the screen, %.2f at the foreground" % (s, f))
        set_value(keyer, "redWeight", 0.5)
        set_value(keyer, "blueGreenWeight", 0.5)

        p = probes()
        connect(keyer, 2, _scene["ramp"])
        set_choice(keyer, "insideComponent", "luminance")
        img = yield from render()
        low, high = level_at(img, p["low"]), level_at(img, p["high"])
        check(low < 0.45 and high > 0.55 and high > low + 0.2, "ColorDifferenceKeyer's Inside Mask raises the matte along the ramp (%.2f then %.2f)" % (low, high))
        shot("colordifferencekeyer", "inside_mask")
        set_choice(keyer, "insideComponent", "none")
        disconnect(keyer, 2)
        connect(keyer, 3, _scene["ramp"])
        set_choice(keyer, "outsideComponent", "luminance")
        img = yield from render()
        s, f = level_at(img, p["screen"]), level_at(img, p["fg"])
        fg_cap = 1.0 - ramp_level(p["fg"])
        check(s < 0.15 and matches(f, fg_cap), "ColorDifferenceKeyer's Outside Mask caps the foreground at one minus the ramp (%.2f at the screen, %.2f at the foreground, want %.2f)" % (s, f, fg_cap))
        set_choice(keyer, "outsideComponent", "none")
        disconnect(keyer, 3)

        yield from host_footer(keyer, "ColorDifferenceKeyer", CD_INPUT_MASK, lambda: None, 1, 0)
        no_error(keyer)
        keyer.destroy()
        yield ("sleep", 300)

    def steps():
        ok = yield ("until", lambda: graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        viewer_node()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        show(create(PLUGIN_CONSTANT, -300, -200))
        yield ("sleep", RENDER_MS)
        check(choose_view(), "the viewer's View menu is set to " + VIEW_NAME)
        yield from section_panels()
        yield from measure_frame()
        build_scene()
        display(DISPLAY_RGB)
        show(_scene["merge"])
        img = yield from render()
        p = probes()
        c_screen, c_fg = sample(img, p["screen"]), sample(img, p["fg"])
        require(c_screen[1] > c_screen[0] + 60 and c_fg[0] > c_fg[2] + 40, "the scene shows a green screen with a reddish foreground (%r, %r)" % (c_screen, c_fg))
        gt.shot("m317_scene.png")
        yield from section_screenkeyer()
        yield from section_screenplate()
        yield from section_cdkeyer()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
