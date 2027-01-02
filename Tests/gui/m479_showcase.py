"""A showcase of ZDefocus's lens features in the running GUI, one screenshot per feature.

The scene is a sparse 5x3 grid of square highlights on black over a vertical depth ramp (nearest at the
bottom), with a dim foreground card close to the camera over the lower left of the frame. The card's
right edge runs through the middle of a column of highlights, so their bokeh is eclipsed by the
defocused card. The focus is in front of the highlights, so every highlight is a wide disc, and the card,
nearer still, is defocused too. Every render is at Draft lens quality.

Sections (all by default; SHOWCASE_GUI_SECTIONS selects some, comma-separated, from ALL_SECTIONS):
    procedural  cat-eye at the frame corners on the procedural lens, against the plain disc
    vintage     the Petzval lens's swirl, its cross-section panel, and its own cat-eye at the corners
                with Lens Coverage 2
    creative    each creative term on the Double-Gauss, against the neutral Double-Gauss or, for a term
                that shapes another, against that other term
    looks       each Creative Look, against the neutral Double-Gauss
    filters     an RGB aperture map, a dirt front filter, a square mattebox and Pupil Phase
    anamorphic  an anamorphic lens on a desqueezed plate: its central disc is taller than wide
    eclipse     the card removed and put back: the card cuts the highlights' bokeh

Each render must show the highlights and differ from its reference render.
A render counts as finished only after the GL viewer's natronViewerStale went true and back to false
(natronViewerStaleTransitions grew): reading the viewer before that grabs the previous frame.

Shots: m479-plain-disc.png, m479-cateye-corners.png, m479-swirl-petzval.png, m479-cross-section.png,
m479-cateye-traced.png, m479-traced-neutral.png, m479-term-<knob>.png per creative term,
m479-look-<id>.png per look, m479-rgb-aperture.png, m479-dirt-filter.png, m479-square-mattebox.png,
m479-pupil-phase.png, m479-anamorphic-desqueezed.png, m479-eclipse-no-card.png and m479-eclipse.png.
Results and screenshots go where Tests/gui/run-gui-test.sh puts them; see guitest.py.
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
# The diagram counts as drawn once its grab holds still this many polls and is inked.
DIAGRAM_STABLE_POLLS = 6
DIAGRAM_INKED_MIN = 200
ALL_SECTIONS = ("procedural", "vintage", "creative", "looks", "filters", "anamorphic", "eclipse")

PLUGIN_CHECKER = "CheckerBoard"
PLUGIN_COLOR_WHEEL = "ColorWheel"
PLUGIN_MERGE = "Merge"
PLUGIN_NOISE = "Noise"
PLUGIN_RAMP = "Ramp"
PLUGIN_RECTANGLE = "Rectangle"
PLUGIN_SHUFFLE_COPY = "ShuffleCopy"
PLUGIN_VIEWER = "Viewer"
PLUGIN_ZDEFOCUS = "ZDefocus"

FORMAT_NAME = "m479showcase"
FORMAT_SIZE = (640, 360)
PIXEL_DIFF_MIN = 12
CHANGED_FRACTION_MIN = 0.002
BRIGHT_MIN = 64
BRIGHT_PIXELS_MIN = 200

LIGHTS_X = 5
LIGHTS_Y = 3
LIGHT_SIZE = 10.0
LIGHT_VALUE = 50.0
DEPTH_NEAR_M = 6.0
DEPTH_FAR_M = 10.0
# Fractions of the frame. The right edge sits just left of the second column of highlights (at 0.3 of the
# width), so the sharp card hides none of them and only its defocused edge can cut their bokeh.
CARD_RIGHT = 0.27
LIT_COLUMN = 0.3
# The eclipse is measured right of the card's edge, below its top, up to this fraction of the width: past the
# bokeh of the column at LIT_COLUMN and short of the next column's at 0.5.
ECLIPSE_WINDOW_RIGHT = 0.4
ECLIPSE_LIT_MIN = 50
CARD_TOP = 0.6
CARD_VALUE = 0.02
CARD_DEPTH_M = 0.2
# The card's depth Rectangle is this far outside the card, so a Min merge with the ramp keeps the ramp there.
FAR_FILL_M = 1000.0
MAX_SIZE = 100.0

# The circle of confusion is f^2 / N / (1 - f / s) * (1 / s - 1 / d) * W / film back in pixels. At 50 mm,
# f/1.4, s = 0.4 m and d = 8 m it is about 86 pixels on a 640 pixel wide frame and a 36 mm film back; the
# Petzval at 100 mm and f/2.8 needs s = 0.8 m for about the same. The card at 0.2 m is about 91 pixels on the
# 50 mm set-ups, within Max Size, and about 272 on the Petzval, where Max Size caps it.
PROCEDURAL = {"model": "procedural", "focalLength": 50.0, "fStop": 1.4, "focalPlane": 0.4}
VINTAGE = {"model": "database", "lens": "Classic Designs/petzval100", "focalLength": 100.0, "fStop": 2.8,
           "focalPlane": 0.8}
TRACED = {"model": "database", "lens": "Classic Designs/dgauss50", "focalLength": 50.0, "fStop": 1.4,
          "focalPlane": 0.4}
ANAMORPHIC_LENS_FILE = os.path.join(ROOT, "Tests", "fixtures", "optics", "anamorphic_2x.zmx")
# The fixture's front cylinders are designed for 5 m; focused at 2 m its front group moves so the x and y foci
# still meet, and a highlight behind focus is clearly taller than wide. This section puts every highlight at
# one depth, so the measured disc is the one at ANAMORPHIC_DEPTH_M.
ANAMORPHIC = {"model": "fromFile", "lensFile": ANAMORPHIC_LENS_FILE, "focalLength": 50.0, "fStop": 1.4,
              "focalPlane": 2.0, "plate": "desqueezed"}
ANAMORPHIC_DEPTH_M = 8.0
# The fixture's stop holds it near f/2.8, so the measured disc is only about 1.5 by 4.5 pixels, and a 10 pixel
# light rounds it to about 1.25 high over wide. The measured light alone is this size during the section.
ANAMORPHIC_LIGHT_SIZE = 4.0

CAT_EYE = 1.0
CAT_EYE_COVERAGE = 2.0

NEUTRAL = (("impression", 0.0), ("impressionPower", 1.0), ("coma", 0.0), ("astigmatism", 0.0),
           ("fieldCurvature", 0.0), ("zonalRipple", 0.0), ("rippleRings", 3), ("lobes", 0.0), ("lobeCount", 3),
           ("lobePower", 3.0), ("lobeAngle", 0.0), ("lobesFaceCenter", False), ("caGreenMagenta", 0.0),
           ("caRedBlue", 0.0), ("flipInternals", False))
# (knob, values, the term rendered earlier that this one is compared with, or None for the neutral lens).
# A term that only shapes another one changes nothing on its own, so it is shown on top of that one.
TERMS = (
    ("impression", {"impression": 0.8}, None),
    ("impressionPower", {"impression": 0.8, "impressionPower": 6.0}, "impression"),
    ("coma", {"coma": 0.6}, None),
    ("astigmatism", {"astigmatism": 0.8}, None),
    ("fieldCurvature", {"fieldCurvature": 0.8}, None),
    ("zonalRipple", {"zonalRipple": 0.1, "rippleRings": 4}, None),
    ("rippleRings", {"zonalRipple": 0.1, "rippleRings": 8}, "zonalRipple"),
    ("lobes", {"lobes": 0.8}, None),
    ("lobeCount", {"lobes": 0.8, "lobeCount": 5}, "lobes"),
    ("lobePower", {"lobes": 0.8, "lobePower": 1.0}, "lobes"),
    ("lobeAngle", {"lobes": 0.8, "lobeAngle": 60.0}, "lobes"),
    ("lobesFaceCenter", {"lobes": 0.8, "lobesFaceCenter": True}, "lobes"),
    ("caGreenMagenta", {"caGreenMagenta": 0.5}, None),
    ("caRedBlue", {"caRedBlue": 0.5}, None),
    ("flipInternals", {"coma": 0.6, "flipInternals": True}, "coma"),
)
LOOKS = ("swirlEdges", "soapBubble", "creamy", "trefoil", "onionRings", "vintageFringe", "smearedEdges")

INPUT_APERTURE = 3
INPUT_FRONT_FILTER = 4
PHASE_STRENGTH = 1.0
PHASE_STRENGTH_DEFAULT = 0.2
MATTEBOX_SIZE = 0.5
MATTEBOX_PARALLAX = 1.0

# The anamorphic disc is measured in a window around the frame's centre, where the middle highlight is.
# The window's half size is this fraction of the displayed frame height: wide enough for a disc capped at
# Max Size, short of the neighbouring discs a third of the height away.
DISC_WINDOW_FRACTION = 0.16
# centerViewer fits the format with this margin on every side, as a fraction of its size.
FIT_MARGIN = 0.02
DISC_THRESHOLD = 0.3
DISC_PEAK_MIN = 30
ORIENTATION_MIN = 1.2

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

    wanted = os.environ.get("SHOWCASE_GUI_SECTIONS", "").strip()
    SECTIONS = [s.strip() for s in wanted.split(",") if s.strip()] if wanted else list(ALL_SECTIONS)
    for _s in SECTIONS:
        if _s not in ALL_SECTIONS:
            raise RuntimeError("unknown section %r in SHOWCASE_GUI_SECTIONS; known: %s" % (_s, ", ".join(ALL_SECTIONS)))

    # Wrappers of widgets looked up in a panel die with a temporary wrapper of the panel.
    _held = []
    _images = {}
    _scene = {}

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

    def disconnect(node, input_nb):
        if node.getInput(input_nb) is not None:
            node.disconnectInput(input_nb)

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

    def choose(node, name, *names):
        choice = param(node, name)
        index = find_option(choice, *names)
        require(index >= 0, "%s.%s has the entry %r (%r)" % (node.getLabel(), name, names[0], [str(o) for o in choice.getOptions()]))
        choice.setValue(index)
        return index

    def set_choice(node, name, *names):
        index = choose(node, name, *names)
        return check(param(node, name).get() == index, "%s.%s is %r" % (node.getLabel(), name, names[0]))

    def enabled(node, name):
        return bool(param(node, name).getIsEnabled())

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

    def rectangle(x, y, bottom_left, size, inside, outside):
        rect = create(PLUGIN_RECTANGLE, x, y)
        param(rect, "bottomLeft").set(bottom_left[0], bottom_left[1])
        param(rect, "size").set(size[0], size[1])
        param(rect, "softness").set(0.0)
        param(rect, "color1").set(*inside)
        param(rect, "color0").set(*outside)
        return rect

    def merge(operation, x, y, b, a):
        node = create(PLUGIN_MERGE, x, y)
        choose(node, "operation", operation)
        connect(node, 0, b)
        connect(node, 1, a)
        return node

    def make_scene():
        """The highlights with the card over them, and their depth with the card's depth, as one plate:
        the colour in RGB and the depth in metres in alpha."""
        w, h = frame_size()
        nodes = []
        lights = None
        for j in range(LIGHTS_Y):
            for i in range(LIGHTS_X):
                cx = (i + 0.5) * w / LIGHTS_X
                cy = (j + 0.5) * h / LIGHTS_Y
                light = rectangle(-300 + 60 * i, -200 + 60 * j, (cx - LIGHT_SIZE / 2.0, cy - LIGHT_SIZE / 2.0),
                                  (LIGHT_SIZE, LIGHT_SIZE), (LIGHT_VALUE, LIGHT_VALUE, LIGHT_VALUE, 1.0),
                                  (0.0, 0.0, 0.0, 1.0))
                nodes.append(light)
                if i == LIGHTS_X // 2 and j == LIGHTS_Y // 2:
                    _scene["centre_light"] = (light, cx, cy)
                if lights is None:
                    lights = light
                    continue
                lights = merge("max", -300 + 60 * i, -100 + 60 * j, lights, light)
                nodes.append(lights)

        card_corner = (-0.1 * w, -0.1 * h)
        card_size = ((CARD_RIGHT + 0.1) * w, (CARD_TOP + 0.1) * h)
        card = rectangle(-500, 150, card_corner, card_size, (CARD_VALUE, CARD_VALUE, CARD_VALUE, 1.0),
                         (0.0, 0.0, 0.0, 0.0))
        colour = merge("over", -300, 250, lights, card)

        ramp = create(PLUGIN_RAMP, 200, 150)
        param(ramp, "point0").set(w / 2.0, 0.0)
        param(ramp, "point1").set(w / 2.0, h)
        param(ramp, "color0").set(DEPTH_NEAR_M, DEPTH_NEAR_M, DEPTH_NEAR_M, DEPTH_NEAR_M)
        param(ramp, "color1").set(DEPTH_FAR_M, DEPTH_FAR_M, DEPTH_FAR_M, DEPTH_FAR_M)
        card_depth = rectangle(400, 150, card_corner, card_size, (CARD_DEPTH_M,) * 4, (FAR_FILL_M,) * 4)
        depth = merge("min", 300, 250, ramp, card_depth)

        plate = create(PLUGIN_SHUFFLE_COPY, 100, 300)
        # ShuffleCopy's in2 reads input 0, its main input, and in1 reads input 1.
        connect(plate, 0, colour)
        connect(plate, 1, depth)
        mapping = param(plate, "mapping")
        for c in range(3):
            mapping.connect("in2.#%d" % c, "out1.#%d" % c)
        mapping.connect("in1.#0", "out1.#3")
        param(plate, "bbox").set("2")
        _scene.update({"card": card, "card_depth": card_depth, "colour": colour, "depth": depth, "ramp": ramp})
        return plate, nodes + [card, colour, ramp, card_depth, depth, plate]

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

    def frame_window(img, x0, y0, x1, y1):
        """The part of a viewer grab showing the frame rectangle (x0, y0)-(x1, y1), in fractions of the
        frame with y up, as framed by centerViewer, or None."""
        if img is None:
            return None
        fw, fh = FORMAT_SIZE
        scale = min(img.width() / (fw * (1.0 + 2.0 * FIT_MARGIN)), img.height() / (fh * (1.0 + 2.0 * FIT_MARGIN)))
        left = img.width() / 2.0 + (x0 - 0.5) * fw * scale
        right = img.width() / 2.0 + (x1 - 0.5) * fw * scale
        top = img.height() / 2.0 - (y1 - 0.5) * fh * scale
        bottom = img.height() / 2.0 - (y0 - 0.5) * fh * scale
        return img.copy(int(left), int(top), max(1, int(right - left)), max(1, int(bottom - top)))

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

    def scroll_area_of(widget):
        area = widget.parentWidget()
        while area is not None and not area.inherits("QScrollArea"):
            area = area.parentWidget()
        return area if isinstance(area, QScrollArea) else None

    def diagram_widget():
        for w in QApplication.allWidgets():
            try:
                if w.objectName().startswith("LensDiagram_") and w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def grab_diagram():
        w = diagram_widget()
        return w.grab().toImage() if w is not None else None

    def diagram_settled():
        """True once the diagram is drawn and holds still."""
        state = {"last": None, "still": 0}

        def poll():
            image = grab_diagram()
            if image is None or image.isNull():
                return False
            if state["last"] is not None and image == state["last"]:
                state["still"] += 1
            else:
                state["last"] = image
                state["still"] = 0
            return state["still"] >= DIAGRAM_STABLE_POLLS

        return poll

    def inked(image):
        """How many pixels differ from the top-left corner's colour: the lens drawn, not the background."""
        background = image.pixel(0, 0)
        count = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                if image.pixel(x, y) != background:
                    count += 1
        return count

    def central_disc(image):
        """(width, height) in widget pixels of the bright blob around the image's centre, or None. Pixels
        dimmer than DISC_THRESHOLD of the window's peak are ignored."""
        if image is None:
            return None
        cx, cy = image.width() // 2, image.height() // 2
        shown_h = min(image.height(), image.width() * FORMAT_SIZE[1] // FORMAT_SIZE[0])
        half = max(4, int(shown_h * DISC_WINDOW_FRACTION))
        luma = {}
        peak = 0
        for y in range(max(0, cy - half), min(image.height(), cy + half)):
            for x in range(max(0, cx - half), min(image.width(), cx + half)):
                c = image.pixelColor(x, y)
                v = max(c.red(), c.green(), c.blue())
                luma[(x, y)] = v
                peak = max(peak, v)
        if peak < DISC_PEAK_MIN:
            return None
        lit = [p for p, v in luma.items() if v >= DISC_THRESHOLD * peak]
        xs = [p[0] for p in lit]
        ys = [p[1] for p in lit]
        return max(xs) - min(xs) + 1, max(ys) - min(ys) + 1

    def reset_creative(node):
        choose(node, "creativeLook", "custom")
        for name, value in NEUTRAL:
            param(node, name).set(value)

    def reset_filters(node):
        disconnect(node, INPUT_APERTURE)
        disconnect(node, INPUT_FRONT_FILTER)
        choose(node, "frontFilterShape", "off")
        choose(node, "frontFilterMode", "transmission")
        param(node, "frontFilterSize").set(1.0)
        param(node, "frontFilterParallax").set(0.5)
        param(node, "phaseStrength").set(PHASE_STRENGTH_DEFAULT)

    def configure(node, cfg):
        """Puts the node in one of the lens set-ups, every other feature back to its neutral value."""
        choose(node, "lensModel", cfg["model"])
        if "lens" in cfg:
            param(node, "lens").set(cfg["lens"])
        if "lensFile" in cfg:
            param(node, "lensFile").set(cfg["lensFile"])
        if "focalLength" in cfg:
            param(node, "focalLength").set(cfg["focalLength"])
        param(node, "fStop").set(cfg["fStop"])
        param(node, "focalPlane").set(cfg["focalPlane"])
        choose(node, "anamorphicPlate", cfg.get("plate", "auto"))
        choose(node, "kernelType", "disc")
        param(node, "lensCoverage").set(1.0)
        param(node, "catEye").set(0.0)
        param(node, "catEyeStart").set(0.0)
        reset_creative(node)
        reset_filters(node)

    def shoot(what, shot_name, apply, need_render=True):
        """Applies a change, waits for its render and saves the screen; returns the viewer's image."""
        before = stale_transitions()
        apply()
        ok, rendered = yield from wait_finished(before, what, need_render)
        if need_render:
            check(rendered, "%s starts a viewer render" % what)
        frame_all()
        yield ("sleep", SETTLE_MS)
        img = viewer_grab()
        gt.shot(shot_name)
        lit = bright_pixels(img)
        check(lit >= BRIGHT_PIXELS_MIN, "%s shows the highlights (%d bright sampled pixels, need %d)" % (
            what, lit, BRIGHT_PIXELS_MIN))
        return img

    def differs(img, reference, what, against):
        moved, total = changed_pixels(reference, img)
        need = int(total * CHANGED_FRACTION_MIN)
        return check(moved >= 0 and moved >= need, "%s renders differently from %s (%d of %d sampled pixels differ, need %d)" % (
            what, against, moved, total, need))

    def baseline(node, name):
        """The render of one of the lens set-ups with nothing else on, rendered once."""
        if name not in _images:
            cfg, shot_name = {"plain": (PROCEDURAL, "m479-plain-disc.png"),
                              "vintage": (VINTAGE, "m479-swirl-petzval.png"),
                              "traced": (TRACED, "m479-traced-neutral.png")}[name]
            _images[name] = yield from shoot("the %s lens" % name, shot_name, lambda: configure(node, cfg),
                                             need_render=False)
        return _images[name]

    def section_procedural(node):
        gt.section("procedural")
        plain = yield from baseline(node, "plain")

        def cat_eye():
            configure(node, PROCEDURAL)
            param(node, "catEye").set(CAT_EYE)

        img = yield from shoot("cat-eye at the corners", "m479-cateye-corners.png", cat_eye)
        check(enabled(node, "catEye"), "Cat Eye is enabled on the procedural lens")
        differs(img, plain, "cat-eye at the corners", "the plain disc")

    def section_vintage(node):
        gt.section("vintage")
        plain = yield from baseline(node, "plain")
        swirl = yield from baseline(node, "vintage")
        check(param(node, "lens").get() == VINTAGE["lens"], "the lens is " + VINTAGE["lens"])
        differs(swirl, plain, "the Petzval lens", "the plain disc")

        ok = yield from open_panel(node)
        check(ok, "the ZDefocus panel opens")
        ok = yield ("until", lambda: diagram_widget() is not None, POLL_TIMEOUT_S)
        check(ok, "the panel shows the lens cross-section for the Petzval lens")
        if ok:
            widget = diagram_widget()
            area = scroll_area_of(widget) if widget is not None else None
            if area is not None:
                area.ensureWidgetVisible(widget, 50, 50)
                QApplication.processEvents()
            ok = yield ("until", diagram_settled(), POLL_TIMEOUT_S)
            drawn = grab_diagram()
            ink = inked(drawn) if drawn is not None and not drawn.isNull() else 0
            check(ok and ink > DIAGRAM_INKED_MIN, "the cross-section draws the Petzval lens (%d marked pixels, need %d)" % (
                ink, DIAGRAM_INKED_MIN))
        gt.shot("m479-cross-section.png")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        def coverage():
            configure(node, VINTAGE)
            param(node, "lensCoverage").set(CAT_EYE_COVERAGE)

        img = yield from shoot("the Petzval's cat-eye at Lens Coverage %g" % CAT_EYE_COVERAGE, "m479-cateye-traced.png",
                               coverage)
        differs(img, swirl, "the Petzval at Lens Coverage %g" % CAT_EYE_COVERAGE, "Lens Coverage 1")

    def section_creative(node):
        gt.section("creative")
        neutral = yield from baseline(node, "traced")
        rendered = {}
        for knob, values, reference in TERMS:
            def term(values=values):
                configure(node, TRACED)
                for name, value in values.items():
                    param(node, name).set(value)

            img = yield from shoot("the term " + knob, "m479-term-%s.png" % knob, term)
            check(enabled(node, knob), "%s is enabled on the traced lens" % knob)
            rendered[knob] = img
            if reference is None:
                differs(img, neutral, "the term " + knob, "the neutral lens")
            else:
                differs(img, rendered.get(reference), "the term " + knob, "the term " + reference)

    def section_looks(node):
        gt.section("looks")
        neutral = yield from baseline(node, "traced")
        for look_id in LOOKS:
            def look(look_id=look_id):
                configure(node, TRACED)
                choose(node, "creativeLook", look_id)

            img = yield from shoot("the look " + look_id, "m479-look-%s.png" % look_id, look)
            differs(img, neutral, "the look " + look_id, "the neutral lens")

    def section_filters(node, extra):
        gt.section("filters")
        neutral = yield from baseline(node, "traced")
        w, h = frame_size()

        def added(source, input_nb):
            extra.append(source)
            connect(node, input_nb, source)

        def aperture():
            configure(node, TRACED)
            added(create(PLUGIN_COLOR_WHEEL, -500, 450), INPUT_APERTURE)

        def dirt():
            configure(node, TRACED)
            choose(node, "frontFilterShape", "image")
            noise = create(PLUGIN_NOISE, 500, 450)
            size = noise.getParam("noiseSize")
            if size is not None:
                size.set(60.0, 60.0)
            added(noise, INPUT_FRONT_FILTER)

        def mattebox():
            configure(node, TRACED)
            choose(node, "frontFilterShape", "square")
            param(node, "frontFilterSize").set(MATTEBOX_SIZE)
            param(node, "frontFilterParallax").set(MATTEBOX_PARALLAX)

        def phase():
            configure(node, TRACED)
            choose(node, "frontFilterShape", "image")
            choose(node, "frontFilterMode", "pupilPhase")
            param(node, "phaseStrength").set(PHASE_STRENGTH)
            ramp = create(PLUGIN_RAMP, 600, 450)
            param(ramp, "point0").set(0.0, h / 2.0)
            param(ramp, "point1").set(w, h / 2.0)
            param(ramp, "color0").set(0.0, 0.0, 0.0, 1.0)
            param(ramp, "color1").set(1.0, 1.0, 1.0, 1.0)
            added(ramp, INPUT_FRONT_FILTER)

        for case_id, apply in (("rgb-aperture", aperture), ("dirt-filter", dirt), ("square-mattebox", mattebox),
                               ("pupil-phase", phase)):
            img = yield from shoot(case_id, "m479-%s.png" % case_id, apply)
            differs(img, neutral, case_id, "the neutral lens")

    def section_anamorphic(node):
        gt.section("anamorphic")
        ramp = _scene["ramp"]

        def set_depth(near, far):
            param(ramp, "color0").set(near, near, near, near)
            param(ramp, "color1").set(far, far, far, far)

        light, cx, cy = _scene["centre_light"]

        def set_light_size(size):
            param(light, "bottomLeft").set(cx - size / 2.0, cy - size / 2.0)
            param(light, "size").set(size, size)

        def anamorphic():
            configure(node, ANAMORPHIC)
            set_depth(ANAMORPHIC_DEPTH_M, ANAMORPHIC_DEPTH_M)
            set_light_size(ANAMORPHIC_LIGHT_SIZE)

        try:
            img = yield from shoot("the anamorphic lens desqueezed", "m479-anamorphic-desqueezed.png", anamorphic)
        finally:
            set_depth(DEPTH_NEAR_M, DEPTH_FAR_M)
            set_light_size(LIGHT_SIZE)
        check(param(node, "lensFile").get() == ANAMORPHIC_LENS_FILE, "the lens file is the 2x anamorphic fixture")
        check(param(node, "anamorphicPlate").get() == find_option(param(node, "anamorphicPlate"), "desqueezed"),
              "Anamorphic Plate is Desqueezed")
        disc = central_disc(img)
        check(disc is not None, "a bokeh disc is found at the centre of the desqueezed plate")
        if disc is not None:
            width, height = disc
            check(height >= ORIENTATION_MIN * width,
                  "the desqueezed bokeh is taller than wide: %d wide, %d tall, need height >= %.1f x width" % (
                      width, height, ORIENTATION_MIN))

    def section_eclipse(node):
        gt.section("eclipse")
        yield from baseline(node, "traced")
        colour, depth = _scene["colour"], _scene["depth"]

        def remove_card():
            configure(node, TRACED)
            disconnect(colour, 1)
            disconnect(depth, 1)

        def restore_card():
            connect(colour, 1, _scene["card"])
            connect(depth, 1, _scene["card_depth"])

        try:
            bare = yield from shoot("the highlights without the card", "m479-eclipse-no-card.png", remove_card)
        except BaseException:
            restore_card()
            raise
        eclipsed = yield from shoot("the highlights behind the card", "m479-eclipse.png", restore_card, need_render=False)
        window = (CARD_RIGHT, 0.0, ECLIPSE_WINDOW_RIGHT, CARD_TOP)
        bare_window, eclipsed_window = frame_window(bare, *window), frame_window(eclipsed, *window)
        lit_bare, lit_eclipsed = bright_pixels(bare_window), bright_pixels(eclipsed_window)
        check(lit_bare >= ECLIPSE_LIT_MIN, "the bokeh of the highlights at %g of the width spills right of the card's edge "
              "(%d bright sampled pixels, need %d)" % (LIT_COLUMN, lit_bare, ECLIPSE_LIT_MIN))
        differs(eclipsed_window, bare_window, "right of the card's edge, the defocused card", "the highlights alone")
        check(lit_eclipsed < lit_bare, "right of the card's edge, the defocused card cuts the bokeh behind it "
              "(%d bright sampled pixels, %d without the card)" % (lit_eclipsed, lit_bare))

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

    def steps():
        viewer = viewer_node()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "viewer widget is up")
        gt.close_all_panels()
        yield ("sleep", 1000)
        gt.close_all_panels()
        use_small_format()

        plate, nodes = make_scene()
        node = create(PLUGIN_ZDEFOCUS, 0, 450)
        connect(node, 0, plate)
        param(node, "depth").set("rgba.A")
        set_choice(node, "depthUnits", "distance")
        param(node, "maxSize").set(MAX_SIZE)
        set_choice(node, "mode", "lens")
        set_choice(node, "lensQuality", "draft")
        configure(node, PROCEDURAL)
        yield ("sleep", 200)
        yield from show(viewer, node)
        extra = []

        runners = {
            "procedural": lambda: section_procedural(node),
            "vintage": lambda: section_vintage(node),
            "creative": lambda: section_creative(node),
            "looks": lambda: section_looks(node),
            "filters": lambda: section_filters(node, extra),
            "anamorphic": lambda: section_anamorphic(node),
            "eclipse": lambda: section_eclipse(node),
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
        yield from teardown(viewer, [node] + nodes + extra)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
