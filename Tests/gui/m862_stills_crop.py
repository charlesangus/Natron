"""Checks the StillsCrop viewer interact in the running GUI and takes the screenshots for sign-off.

The source is a generated 360x240 landscape PNG of coloured 60-pixel blocks (no greys), read by a
Read node. The viewer shows the StillsCrop output at 100% in the Un-tone-mapped view, with the
node's settings panel open; positions come from the viewer's natronCanonicalToWidget property.
Show Context is off for the sections that read the output's coordinates, and on where named.
Before any section, a take saved with its StillsCrop panel never opened is reopened, and the viewer
must show no node toolbar for it.
Sections (all by default; M862_GUI_SECTIONS selects some, comma-separated):
    edge        Aspect Free: dragging the right edge in grows marginRight and shrinks the format
    square      Aspect 1:1: dragging a corner keeps the crop square
    move        a drag inside the crop moves it and keeps its size
    rotate      a drag outside the crop changes the rotation
    straighten  the Straighten tool: a line drawn at 4 degrees sets the rotation to -4
    swap        X swaps a 3:2 landscape crop to portrait
    guides      Rule Of Thirds draws its lines inside the frame and nothing outside it
    pixels      the viewer shows the node's render exactly, uncropped and cropped
    context     Show Context: the viewer shows the whole picture, darkened outside the crop, while
                the node's format, a Write downstream and the colour picker inside the frame keep the
                crop's; off, or with the panel closed, the viewer shows the crop
    track       a corner dragged a pixel at a time follows the pen and only grows or only shrinks,
                with Show Context on (the picture stays still) and off
Every gesture is undone with one Edit > Undo.

Results and screenshots go where Tests/gui/run-gui-test.sh puts them; see guitest.py. The run fits
in a GUI_TEST_TIMEOUT of 180 seconds on a 1920x1080 screen.
"""
import math
import os
import re
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 10.0
WATCHDOG_S = 170
SETTLE_MS = 700
WINDOW_SIZE = (1920, 1080)
GEOMETRY_POLL_MS = 200
GEOMETRY_STABLE_POLLS = 5
GEOMETRY_TIMEOUT_S = 15.0
ALL_SECTIONS = ("edge", "square", "move", "rotate", "straighten", "swap", "guides", "pixels", "context", "track")

PLUGIN_VIEWER = "Viewer"
PLUGIN_CROP = "StillsCrop"

SOURCE_W, SOURCE_H = 360, 240
BLOCK = 60
# Room the outside drags need around the image, in widget pixels.
OUTSIDE_ROOM = 60
EDGE_DRAG = 72
MARGIN_TOLERANCE = 1.5
STRAIGHTEN_DEGREES = 4.0
STRAIGHTEN_LENGTH = 200.0
ROTATION_TOLERANCE = 0.3
ROTATE_MIN = 5.0
COLOUR_TOLERANCE = 6
GUIDE_DIFF_MIN = 30
GUIDE_NEAR = 3.0
GUIDE_PIXELS_MIN = 40
OUTSIDE_SLACK = 2.0
# The overlay darkens the picture outside the crop to about 40% while Show Context is on.
DIM_LOW, DIM_HIGH = 0.25, 0.55
# Context checks skip blocks whose centre is this close to the crop's edge, where the frame is drawn.
EDGE_SKIP = 15
TRACK_STEPS = 40
TRACK_TOLERANCE = 1.0
PICK_TOLERANCE = 1e-3

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QColor, QGuiApplication, QImage, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    import guitest as gt
    from guitest import check, report

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    wanted = os.environ.get("M862_GUI_SECTIONS", "").strip()
    SECTIONS = [s.strip() for s in wanted.split(",") if s.strip()] if wanted else list(ALL_SECTIONS)
    for _s in SECTIONS:
        if _s not in ALL_SECTIONS:
            raise RuntimeError("unknown section %r in M862_GUI_SECTIONS; known: %s" % (_s, ", ".join(ALL_SECTIONS)))

    # PySide wrappers and nodes used across steps.
    held = {}

    # ---- source ----------------------------------------------------------------------------

    def block_colour(i, j):
        """The colour of block column i, row j (row 0 at the top of the file); saturated, never grey."""
        c = QColor.fromHsv(((i + 6 * j) * 7 % 24) * 15, 220, 230)
        return (c.red(), c.green(), c.blue())

    def write_source():
        path = os.path.join(gt.OUT, "m862-stills-crop-source.png")
        image = QImage(SOURCE_W, SOURCE_H, QImage.Format_RGB32)
        for j in range(SOURCE_H // BLOCK):
            for i in range(SOURCE_W // BLOCK):
                r, g, b = block_colour(i, j)
                colour = QColor(r, g, b)
                for y in range(j * BLOCK, (j + 1) * BLOCK):
                    for x in range(i * BLOCK, (i + 1) * BLOCK):
                        image.setPixelColor(x, y, colour)
        gt.require(image.save(path, "PNG"), "write the source image " + path)
        return path

    def source_colour(x, y):
        """The source colour at canonical (x, y), y up."""
        return block_colour(int(x) // BLOCK, (SOURCE_H - 1 - int(y)) // BLOCK)

    # ---- graph helpers ---------------------------------------------------------------------

    def param(name):
        p = held["crop"].getParam(name)
        gt.require(p is not None, "StillsCrop has a parameter %r" % name)
        return p

    def output_size():
        fmt = held["crop"].getOutputFormat(app.timelineGetTime(), 0)
        return fmt.width(), fmt.height()

    def snapshot():
        names = ("rotation", "marginLeft", "marginRight", "marginTop", "marginBottom")
        values = tuple(round(param(n).get(), 6) for n in names)
        return values + (param("orientation").get(),)

    def show_context(on):
        param("showContext").set(on)
        QApplication.processEvents()

    def reset(aspect, context=False):
        show_context(context)
        param("aspect").set(aspect)
        param("orientation").set("auto")
        param("guides").set("none")
        param("resetCrop").trigger()
        QApplication.processEvents()

    # ---- GUI plumbing ----------------------------------------------------------------------

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    def widget_with_tip(class_name, needle):
        for w in gt.widgets_of(class_name):
            try:
                if w.isVisible() and needle in (w.toolTip() or ""):
                    return w
            except RuntimeError:
                continue
        return None

    def choose(combo, text):
        """Selects the first item containing text (case-insensitive); False if there is none."""
        items = [str(i) for i in (combo.property("natronItems") or [])]
        for index, item in enumerate(items):
            if text.lower() in item.lower():
                QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
                QApplication.processEvents()
                return True
        return False

    def edit_menu_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().replace("&", "").lower().startswith(prefix):
                        return a
        return None

    def tool_action(tool_id):
        """The viewer toolbar's action for tool_id, from the visible tool buttons."""
        for button in gt.widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                for act in button.actions():
                    data = act.data()
                    if data and len(data) > 1 and data[1] == tool_id:
                        return act
            except RuntimeError:
                continue
        return None

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def show_node_graph():
        """A finished Write render raises the Progress panel over the node graph's tab; bring the graph back."""
        view = next(iter(gt.widgets_of("NodeGraph")), None)
        if view is None:
            return
        tabs = view.parentWidget()
        while tabs is not None and gt.class_name(tabs) != "TabWidget":
            tabs = tabs.parentWidget()
        if tabs is None:
            return
        for index in range(8):
            if view.isVisible():
                break
            QMetaObject.invokeMethod(tabs, "makeCurrentTab", Q_ARG(int, index))
            QApplication.processEvents()

    def open_crop_panel():
        """Steps that open the StillsCrop's settings panel again; returns whether its toolbar shows."""
        app.clearSelection()
        app.selectNode(held["crop"], True)
        QApplication.processEvents()
        show_node_graph()
        gv = graph_view()
        if gv is None:
            report("NOTE no node graph on screen to open the StillsCrop panel from")
        else:
            QMetaObject.invokeMethod(gv, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: tool_action("crop") is not None, POLL_TIMEOUT_S)
        return ok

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

    def geometry_key():
        window = gt._find_main_window()
        gl = visible_viewer()
        if window is None or gl is None:
            return None
        g = window.geometry()
        return (g.x(), g.y(), g.width(), g.height(), gl.width(), gl.height())

    def place_main_window():
        """Without a window manager the main window is not maximised: size it to the screen."""
        window = gt._find_main_window()
        if window is None:
            report("NOTE could not find the main window to resize")
            return
        window.showNormal()
        window.setGeometry(0, 0, WINDOW_SIZE[0], WINDOW_SIZE[1])
        QApplication.processEvents()

    def wait_stable_geometry():
        waited = 0
        last, same = None, 0
        while waited < GEOMETRY_TIMEOUT_S * 1000:
            yield ("sleep", GEOMETRY_POLL_MS)
            waited += GEOMETRY_POLL_MS
            QApplication.processEvents()
            now = geometry_key()
            same = same + 1 if (now is not None and now == last) else 0
            last = now
            if same >= GEOMETRY_STABLE_POLLS:
                return
        report("NOTE geometry did not settle within %gs: %r" % (GEOMETRY_TIMEOUT_S, last))

    def mapping():
        """(ox, oy, sx, sy): widget = (ox + sx * x, oy + sy * y) for canonical (x, y), or None."""
        gl = visible_viewer()
        value = gl.property("natronCanonicalToWidget") if gl is not None else None
        if not value or len(value) != 4:
            return None
        m = tuple(float(v) for v in value)
        return m if m[2] != 0. and m[3] != 0. else None

    def to_widget(x, y):
        ox, oy, sx, sy = mapping()
        return QPointF(ox + sx * x, oy + sy * y)

    def to_canonical(wx, wy):
        ox, oy, sx, sy = mapping()
        return (wx - ox) / sx, (wy - oy) / sy

    def viewer_grab():
        widget = visible_viewer()
        if widget is None:
            return None
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        QApplication.processEvents()
        img = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return img.copy(top_left.x(), top_left.y(), widget.width(), widget.height())

    def pixel(img, wx, wy):
        x, y = int(math.floor(wx)), int(math.floor(wy))
        if img is None or not (0 <= x < img.width() and 0 <= y < img.height()):
            return None
        c = img.pixelColor(x, y)
        return (c.red(), c.green(), c.blue())

    def send_mouse(widget, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        glob = QPointF(widget.mapToGlobal(QPoint(int(pos.x()), int(pos.y()))))
        QApplication.sendEvent(widget, QMouseEvent(kind, QPointF(pos), glob, button, buttons, modifiers))
        QApplication.processEvents()

    def drag(start, end, steps=8):
        gl = visible_viewer()
        gt.require(gl is not None, "the viewer is visible")
        send_mouse(gl, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        send_mouse(gl, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            send_mouse(gl, QEvent.MouseMove, start + (end - start) * (i / float(steps)), Qt.NoButton, Qt.LeftButton)
        send_mouse(gl, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)

    def park_mouse():
        """Moves the pointer to a viewer corner, away from the crop's handles."""
        gl = visible_viewer()
        if gl is not None:
            send_mouse(gl, QEvent.MouseMove, QPointF(4, 4), Qt.NoButton, Qt.NoButton)

    def info_rgba():
        """The R G B A the viewer's info bar shows for the last pick, or None."""
        bars = [w for w in gt.widgets_of("InfoViewerWidget") if w.isVisible()]
        if not bars:
            return None
        for label in bars[0].findChildren(QWidget):
            if gt.class_name(label) != "Label" or not label.isVisible():
                continue
            text = label.text()
            if "d93232" not in text:
                continue
            plain = re.sub(r"<[^>]*>", "", text).replace("&nbsp;", " ")
            try:
                return [float(n) for n in re.findall(r"-?\d+\.\d+|-?\d+", plain)]
            except ValueError:
                return None
        return None

    def pick_at(x, y):
        """Ctrl-picks the viewer's image at canonical (x, y) and returns the info bar's values. The
        crop's overlay is hidden for the pick, as it takes a Ctrl press inside the frame as a move."""
        gl = visible_viewer()
        pos = to_widget(x, y)
        QMetaObject.invokeMethod(gl, "toggleOverlays")
        QApplication.processEvents()
        send_mouse(gl, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton, Qt.ControlModifier)
        send_mouse(gl, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, Qt.ControlModifier)
        send_mouse(gl, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS)
        values = info_rgba()
        # A plain click turns the picker off, so its marker leaves the later grabs alone.
        send_mouse(gl, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        send_mouse(gl, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QMetaObject.invokeMethod(gl, "toggleOverlays")
        QApplication.processEvents()
        park_mouse()
        return values

    def written_size():
        """Renders a Write below the StillsCrop to a PNG and returns the file's size, or None."""
        path = os.path.join(gt.OUT, "m862-context-write.png")
        if os.path.exists(path):
            os.remove(path)
        write = held.get("write")
        if write is None:
            write = app.createWriter(path)
            gt.require(write is not None, "create a Write for the crop")
            write.setPosition(200, 400)
            gt.require(write.connectInput(0, held["crop"]), "connect the Write to the StillsCrop")
            held["write"] = write
        frame = int(app.timelineGetTime())
        app.renderBlocking(write, frame, frame)
        image = QImage(path)
        return None if image.isNull() else (image.width(), image.height())

    def send_key(key):
        gl = visible_viewer()
        gt.require(gl is not None, "the viewer is visible")
        QApplication.sendEvent(gl, QKeyEvent(QEvent.KeyPress, key, Qt.NoModifier, "x"))
        QApplication.sendEvent(gl, QKeyEvent(QEvent.KeyRelease, key, Qt.NoModifier, "x"))
        QApplication.processEvents()

    def check_one_undo(before, after, what):
        """One Edit > Undo puts the knobs back from after to before; Redo puts the gesture back."""
        check(after != before, "%s changes the crop (%r -> %r)" % (what, before, after))
        undo = edit_menu_action("undo")
        if not check(undo is not None and undo.isEnabled(), "Edit > Undo is enabled after %s" % what):
            return
        undo.trigger()
        QApplication.processEvents()
        check(snapshot() == before, "one undo takes %s back (%r, want %r)" % (what, snapshot(), before))
        redo = edit_menu_action("redo")
        if check(redo is not None and redo.isEnabled(), "Edit > Redo is enabled after undoing %s" % what):
            redo.trigger()
            QApplication.processEvents()
            check(snapshot() == after, "redo puts %s back (%r, want %r)" % (what, snapshot(), after))

    # ---- setup -----------------------------------------------------------------------------

    def viewer_node():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode(PLUGIN_VIEWER)
            gt.require(viewer is not None, "create a Viewer")
            viewer.setPosition(0, 600)
        return viewer

    def no_node_toolbar():
        if tool_action("crop") is not None or tool_action("straighten") is not None:
            return False
        for button in gt.widgets_of("ViewerToolButton"):
            try:
                if button.isVisible():
                    return False
            except RuntimeError:
                continue
        return True

    def check_loaded_take(source):
        """A saved Read > StillsCrop > Viewer take whose StillsCrop panel was never opened, loaded again."""
        path = os.path.join(gt.OUT, "m862-closed-crop-take.ntpz")
        closed_props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        viewer = viewer_node()
        read = app.createReader(source)
        gt.require(read is not None, "create a Read for the saved take")
        crop = app.createNode(PLUGIN_CROP, -1, None, closed_props)
        gt.require(crop is not None, "create a StillsCrop for the saved take", gt.plugin_problem(PLUGIN_CROP))
        gt.require(crop.connectInput(0, read), "connect the saved take's StillsCrop to its Read")
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.require(viewer.connectInput(0, crop), "connect the viewer to the saved take's StillsCrop")
        crop_name = crop.getScriptName()
        read_name = read.getScriptName()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        gt.require(app.saveProjectAs(path), "save the take to " + path)
        gt.require(app.resetProject(), "reset the project (close it, keep the window)")
        yield ("sleep", SETTLE_MS)
        gt.require(app.loadProject(path) is not None, "reopen " + path)
        ok = yield ("until", lambda: app.getNode(crop_name) is not None and gt.viewer_up(), POLL_TIMEOUT_S)
        gt.require(ok, "the reopened take has its StillsCrop and a viewer")
        yield ("sleep", SETTLE_MS)
        check(not gt.any_panel_open(), "the reopened take opens no settings panel")
        check(no_node_toolbar(), "a reopened take whose StillsCrop panel was never opened shows no viewer toolbar")
        gt.shot("m862-reopened-take-no-toolbar.png")
        for name in (crop_name, read_name):
            node = app.getNode(name)
            if node is not None:
                node.destroy()
        yield ("sleep", SETTLE_MS)

    def setup():
        # Written once: rewriting it would leave the file stamped by the first Read changed on disk,
        # and a Read pinned to that stamp refuses the new file until Reload.
        source = write_source()
        yield from check_loaded_take(source)
        viewer = viewer_node()
        read = app.createReader(source)
        gt.require(read is not None, "create a Read on the generated source")
        gt.close_all_panels()
        closed_props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        probe = app.createNode(PLUGIN_CROP, -1, None, closed_props)
        gt.require(probe is not None, "create a StillsCrop with its panel closed", gt.plugin_problem(PLUGIN_CROP))
        yield ("sleep", SETTLE_MS)
        check(tool_action("crop") is None and tool_action("straighten") is None,
              "a StillsCrop whose panel is closed shows no viewer toolbar")
        probe.destroy()
        yield ("sleep", SETTLE_MS)
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        crop = app.createNode(PLUGIN_CROP, -1, None, props)
        gt.require(crop is not None, "create " + PLUGIN_CROP, gt.plugin_problem(PLUGIN_CROP))
        crop.setPosition(0, 200)
        gt.require(crop.connectInput(0, read), "connect the StillsCrop to the Read")
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.require(viewer.connectInput(0, crop), "connect the viewer to the StillsCrop")
        held["crop"] = crop
        held["read"] = read
        yield ("sleep", SETTLE_MS)
        check(gt.any_panel_open(), "the StillsCrop settings panel is open")
        check(tool_action("crop") is not None, "the StillsCrop viewer toolbar shows while its panel is open")
        check(output_size() == (SOURCE_W, SOURCE_H), "the default crop is the whole %dx%d source (%r)"
              % (SOURCE_W, SOURCE_H, output_size()))

        yield from wait_stable_geometry()
        frame_all()
        yield from wait_stable_geometry()
        view_combo = widget_with_tip("ComboBox", "View:")
        zoom_combo = widget_with_tip("ComboBox", "Zoom:")
        gt.require(view_combo is not None and zoom_combo is not None, "found the viewer's View and Zoom menus")
        check(choose(view_combo, "Un-tone-mapped") or choose(view_combo, "Raw"),
              "the viewer shows the Un-tone-mapped (or Raw) view (items %r)" % (view_combo.property("natronItems"),))
        check(choose(zoom_combo, "100%"), "the viewer zooms to 100%")
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: mapping() is not None, POLL_TIMEOUT_S)
        gt.require(ok, "the viewer publishes natronCanonicalToWidget")
        report("NOTE canonical to widget mapping %r" % (mapping(),))

        gl = visible_viewer()
        low, high = to_widget(0, 0), to_widget(SOURCE_W, SOURCE_H)
        left, right = min(low.x(), high.x()), max(low.x(), high.x())
        top, bottom = min(low.y(), high.y()), max(low.y(), high.y())
        gt.require(left >= OUTSIDE_ROOM and top >= 0 and right + OUTSIDE_ROOM <= gl.width() and bottom <= gl.height(),
                   "the image and room to its right fit in the %dx%d viewer (image at %g,%g to %g,%g)"
                   % (gl.width(), gl.height(), left, top, right, bottom))

    def settle():
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    # ---- sections --------------------------------------------------------------------------

    def section_edge():
        gt.section("edge")
        reset("free")
        yield from settle()
        before = snapshot()
        drag(to_widget(SOURCE_W, SOURCE_H / 2.0), to_widget(SOURCE_W - EDGE_DRAG, SOURCE_H / 2.0))
        yield from settle()
        gt.shot("m862-edge.png")
        after = snapshot()
        right = param("marginRight").get()
        want = 100.0 * EDGE_DRAG / SOURCE_W
        check(abs(right - want) <= MARGIN_TOLERANCE, "dragging the right edge in sets marginRight to about %g (%g)" % (want, right))
        check(param("marginLeft").get() == 0. and param("marginTop").get() == 0. and param("marginBottom").get() == 0.,
              "the right edge drag leaves the other margins at 0 (%r)" % (after,))
        w, h = output_size()
        check(w < SOURCE_W and abs(w - (SOURCE_W - EDGE_DRAG)) <= 2 and h == SOURCE_H,
              "the format shrinks to about %dx%d (%dx%d)" % (SOURCE_W - EDGE_DRAG, SOURCE_H, w, h))
        check_one_undo(before, after, "the edge drag")

    def section_square():
        gt.section("square")
        reset("1:1")
        yield from settle()
        check(output_size() == (SOURCE_H, SOURCE_H), "1:1 crops the landscape source to %dx%d (%r)" % (SOURCE_H, SOURCE_H, output_size()))
        before = snapshot()
        drag(to_widget(SOURCE_H, SOURCE_H), to_widget(SOURCE_H - 40, SOURCE_H - 60))
        yield from settle()
        gt.shot("m862-square.png")
        after = snapshot()
        w, h = output_size()
        check(abs(w - h) <= 1 and w < SOURCE_H, "dragging a corner with 1:1 keeps the crop square and smaller (%dx%d)" % (w, h))
        check_one_undo(before, after, "the 1:1 corner drag")

    def section_move():
        gt.section("move")
        reset("free")
        param("marginLeft").set(20.0)
        param("marginRight").set(20.0)
        param("marginTop").set(20.0)
        param("marginBottom").set(20.0)
        yield from settle()
        size = output_size()
        before = snapshot()
        drag(to_widget(size[0] / 2.0, size[1] / 2.0), to_widget(size[0] / 2.0 + 36, size[1] / 2.0 - 18))
        yield from settle()
        gt.shot("m862-move.png")
        after = snapshot()
        check(output_size() == size, "the inside drag keeps the crop's size (%r, was %r)" % (output_size(), size))
        check(param("marginLeft").get() > 20.0 and param("marginRight").get() < 20.0,
              "the inside drag moves the crop right (left %g, right %g)" % (param("marginLeft").get(), param("marginRight").get()))
        check(param("marginBottom").get() < 20.0 and param("marginTop").get() > 20.0,
              "the inside drag moves the crop down (bottom %g, top %g)" % (param("marginBottom").get(), param("marginTop").get()))
        check(param("rotation").get() == 0., "the inside drag leaves the rotation alone")
        check_one_undo(before, after, "the inside drag")

    def section_rotate():
        gt.section("rotate")
        reset("free")
        yield from settle()
        before = snapshot()
        x = SOURCE_W + OUTSIDE_ROOM / 2.0 / abs(mapping()[2])
        drag(to_widget(x, SOURCE_H / 2.0), to_widget(x, SOURCE_H / 2.0 + 80))
        yield from settle()
        gt.shot("m862-rotate.png")
        after = snapshot()
        rotation = param("rotation").get()
        check(abs(rotation) >= ROTATE_MIN, "a drag outside the crop turns the picture (rotation %g)" % rotation)
        check_one_undo(before, after, "the outside drag")

    def section_straighten():
        gt.section("straighten")
        reset("free")
        yield from settle()
        action = tool_action("straighten")
        gt.require(action is not None, "the viewer toolbar has the Straighten tool")
        action.trigger()
        yield from settle()
        before = snapshot()
        a = math.radians(STRAIGHTEN_DEGREES)
        x0, y0 = 60.0, 60.0
        start = to_widget(x0, y0)
        end = to_widget(x0 + STRAIGHTEN_LENGTH * math.cos(a), y0 + STRAIGHTEN_LENGTH * math.sin(a))
        drag(start, end, steps=10)
        yield from settle()
        gt.shot("m862-straighten.png")
        after = snapshot()
        rotation = param("rotation").get()
        check(abs(rotation + STRAIGHTEN_DEGREES) <= ROTATION_TOLERANCE,
              "a Straighten line at %g degrees sets the rotation to %g (%g)" % (STRAIGHTEN_DEGREES, -STRAIGHTEN_DEGREES, rotation))
        check(param("marginLeft").get() == 0. and param("marginRight").get() == 0.,
              "the Straighten line does not move the margins")
        check_one_undo(before, after, "the Straighten line")
        crop_tool = tool_action("crop")
        if check(crop_tool is not None, "the viewer toolbar has the Crop tool"):
            crop_tool.trigger()
        yield from settle()

    def section_swap():
        gt.section("swap")
        reset("3:2")
        yield from settle()
        w, h = output_size()
        check(w > h, "3:2 on the landscape source is landscape (%dx%d)" % (w, h))
        before = snapshot()
        park_mouse()
        send_key(Qt.Key_X)
        yield from settle()
        gt.shot("m862-swap.png")
        after = snapshot()
        w, h = output_size()
        check(h > w and abs(w / float(h) - 2.0 / 3.0) <= 0.01, "X swaps the 3:2 crop to portrait 2:3 (%dx%d)" % (w, h))
        check_one_undo(before, after, "X")

    def section_guides():
        gt.section("guides")
        reset("free")
        park_mouse()
        yield from settle()
        plain = viewer_grab()
        param("guides").set("ruleOfThirds")
        yield from settle()
        guided = viewer_grab()
        gt.shot("m862-guides.png")
        gt.require(plain is not None and guided is not None and plain.size() == guided.size(), "grab the viewer twice")

        lines_x = (SOURCE_W / 3.0, 2.0 * SOURCE_W / 3.0)
        lines_y = (SOURCE_H / 3.0, 2.0 * SOURCE_H / 3.0)
        near = {("x", v): 0 for v in lines_x}
        near.update({("y", v): 0 for v in lines_y})
        inside_elsewhere = outside = 0
        low, high = to_widget(-40, -40), to_widget(SOURCE_W + 40, SOURCE_H + 40)
        for wy in range(int(min(low.y(), high.y())), int(max(low.y(), high.y())), 1):
            for wx in range(int(min(low.x(), high.x())), int(max(low.x(), high.x())), 2):
                a, b = pixel(plain, wx, wy), pixel(guided, wx, wy)
                if a is None or b is None or sum(abs(p - q) for p, q in zip(a, b)) <= GUIDE_DIFF_MIN:
                    continue
                x, y = to_canonical(wx + 0.5, wy + 0.5)
                if x < -OUTSIDE_SLACK or x > SOURCE_W + OUTSIDE_SLACK or y < -OUTSIDE_SLACK or y > SOURCE_H + OUTSIDE_SLACK:
                    outside += 1
                    continue
                hit = False
                for v in lines_x:
                    if abs(x - v) <= GUIDE_NEAR:
                        near[("x", v)] += 1
                        hit = True
                for v in lines_y:
                    if abs(y - v) <= GUIDE_NEAR:
                        near[("y", v)] += 1
                        hit = True
                if not hit:
                    inside_elsewhere += 1
        report("NOTE thirds pixels per line %r, elsewhere inside %d, outside %d" % (near, inside_elsewhere, outside))
        for (axis, v), n in sorted(near.items()):
            check(n >= GUIDE_PIXELS_MIN, "the thirds line at %s = %.1f is drawn inside the frame (%d pixels)" % (axis, v, n))
        check(inside_elsewhere == 0, "the guides change nothing inside the frame off the thirds lines (%d pixels)" % inside_elsewhere)
        check(outside == 0, "the guides draw nothing outside the frame (%d pixels)" % outside)
        param("guides").set("none")
        yield from settle()

    def matches_source(offset_x, offset_y, size):
        """Mismatches between the viewer and the source at block centres of the output."""
        img = viewer_grab()
        bad = []
        for sy in range(BLOCK // 2, SOURCE_H, BLOCK):
            for sx in range(BLOCK // 2, SOURCE_W, BLOCK):
                x, y = sx - offset_x, sy - offset_y
                if not (BLOCK / 4.0 <= x <= size[0] - BLOCK / 4.0 and BLOCK / 4.0 <= y <= size[1] - BLOCK / 4.0):
                    continue
                p = to_widget(x + 0.5, y + 0.5)
                got, want = pixel(img, p.x(), p.y()), source_colour(sx, sy)
                if got is None or max(abs(g - w) for g, w in zip(got, want)) > COLOUR_TOLERANCE:
                    bad.append(((x, y), got, want))
        return bad

    def section_pixels():
        gt.section("pixels")
        for label, margin_left, margin_bottom in (("uncropped", 0.0, 0.0), ("cropped", 25.0, 25.0)):
            reset("free")
            param("marginLeft").set(margin_left)
            param("marginBottom").set(margin_bottom)
            park_mouse()
            offset = (int(round(SOURCE_W * margin_left / 100.0)), int(round(SOURCE_H * margin_bottom / 100.0)))
            size = (SOURCE_W - offset[0], SOURCE_H - offset[1])
            check(output_size() == size, "the %s format is %dx%d (%r)" % (label, size[0], size[1], output_size()))
            ok = yield ("until", lambda: not matches_source(offset[0], offset[1], size), POLL_TIMEOUT_S)
            gt.shot("m862-pixels-%s.png" % label)
            bad = matches_source(offset[0], offset[1], size)
            check(ok and not bad, "the viewer shows the %s render's pixels unchanged (mismatches %r)" % (label, bad[:4]))

    def context_mismatches(crop_x, crop_y):
        """Blocks the viewer shows wrong for Show Context with the crop's bottom-left at (crop_x,
        crop_y) and its top-right at the source's: the source inside the crop, darkened outside."""
        img = viewer_grab()
        bad = []
        for sy in range(BLOCK // 2, SOURCE_H, BLOCK):
            for sx in range(BLOCK // 2, SOURCE_W, BLOCK):
                inside = sx >= crop_x + EDGE_SKIP and sy >= crop_y + EDGE_SKIP
                outside = sx <= crop_x - EDGE_SKIP or sy <= crop_y - EDGE_SKIP
                if not (inside or outside):
                    continue
                p = to_widget(sx + 0.5, sy + 0.5)
                got, want = pixel(img, p.x(), p.y()), source_colour(sx, sy)
                if got is None:
                    bad.append(((sx, sy), got, want))
                elif inside:
                    if max(abs(g - w) for g, w in zip(got, want)) > COLOUR_TOLERANCE:
                        bad.append(((sx, sy), got, want))
                elif any(g < DIM_LOW * w - COLOUR_TOLERANCE or g > DIM_HIGH * w + COLOUR_TOLERANCE for g, w in zip(got, want)):
                    bad.append(((sx, sy), got, want))
        return bad

    def section_context():
        gt.section("context")
        margin_left, margin_bottom = 25.0, 25.0
        offset = (int(round(SOURCE_W * margin_left / 100.0)), int(round(SOURCE_H * margin_bottom / 100.0)))
        size = (SOURCE_W - offset[0], SOURCE_H - offset[1])
        reset("free")
        param("marginLeft").set(margin_left)
        param("marginBottom").set(margin_bottom)
        park_mouse()
        yield from settle()
        check(output_size() == size, "Show Context off: the format is the %dx%d crop (%r)" % (size[0], size[1], output_size()))
        ok = yield ("until", lambda: not matches_source(offset[0], offset[1], size), POLL_TIMEOUT_S)
        check(ok, "Show Context off: the viewer shows the crop (mismatches %r)" % (matches_source(offset[0], offset[1], size)[:4],))
        gt.shot("m862-context-off.png")
        before = snapshot()
        # A block centre inside the frame, in source coordinates.
        inside = (offset[0] + BLOCK * 1.5, offset[1] + BLOCK * 1.5)
        plain_pick = yield from pick_at(inside[0] - offset[0], inside[1] - offset[1])
        report("NOTE Show Context off: the pick inside the frame reads %r" % (plain_pick,))
        gt.require(plain_pick is not None and len(plain_pick) >= 3, "the info bar shows the picked colour")

        show_context(True)
        ok = yield ("until", lambda: not context_mismatches(offset[0], offset[1]), POLL_TIMEOUT_S)
        gt.shot("m862-context-on.png")
        check(ok, "Show Context on: the source inside the crop, darkened outside it (mismatches %r)"
              % (context_mismatches(offset[0], offset[1])[:4],))
        check(output_size() == size,
              "Show Context on, panel open: the node's format is still the %dx%d crop (%r)" % (size[0], size[1], output_size()))
        check(snapshot() == before, "Show Context leaves the crop's knobs alone (%r, was %r)" % (snapshot(), before))
        context_pick = yield from pick_at(*inside)
        report("NOTE Show Context on: the pick inside the frame reads %r" % (context_pick,))
        check(context_pick is not None and len(context_pick) >= 3
              and all(abs(context_pick[i] - plain_pick[i]) <= PICK_TOLERANCE for i in range(3)),
              "Show Context on: the colour picker inside the frame reads the crop's value %r (%r)"
              % (plain_pick[:3], context_pick))
        written = written_size()
        check(written == size, "Show Context on, panel open: a Write renders the %dx%d crop (%r)" % (size[0], size[1], written))
        ok = yield ("until", lambda: not context_mismatches(offset[0], offset[1]), POLL_TIMEOUT_S)
        check(ok, "after the Write's render the viewer still shows the whole picture (mismatches %r)"
              % (context_mismatches(offset[0], offset[1])[:4],))

        show_context(False)
        check(output_size() == size, "Show Context off again: the format is the crop (%r)" % (output_size(),))
        ok = yield ("until", lambda: not matches_source(offset[0], offset[1], size), POLL_TIMEOUT_S)
        check(ok, "Show Context off again: the viewer shows the crop")

        show_context(True)
        yield from settle()
        gt.close_all_panels()
        yield from settle()
        check(output_size() == size, "panel closed, Show Context on: the node outputs the %dx%d crop (%r)" % (size[0], size[1], output_size()))
        ok = yield ("until", lambda: not matches_source(offset[0], offset[1], size), POLL_TIMEOUT_S)
        gt.shot("m862-context-closed.png")
        check(ok, "panel closed, Show Context on: the viewer shows the crop's render (mismatches %r)"
              % (matches_source(offset[0], offset[1], size)[:4],))
        reopened = yield from open_crop_panel()
        gt.require(reopened, "the StillsCrop panel and its viewer toolbar open again")
        yield from settle()
        ok = yield ("until", lambda: not context_mismatches(offset[0], offset[1]), POLL_TIMEOUT_S)
        check(ok, "panel open again: the viewer shows the whole picture again (mismatches %r)"
              % (context_mismatches(offset[0], offset[1])[:4],))
        check(output_size() == size, "panel open again: the node's format is the crop (%r)" % (output_size(),))

    def drag_by_steps(start, step, count, on_step):
        """Presses at start, moves by step count times, calling on_step(i, pos) after each, releases."""
        gl = visible_viewer()
        gt.require(gl is not None, "the viewer is visible")
        send_mouse(gl, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        send_mouse(gl, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        pos = start
        for i in range(1, count + 1):
            pos = start + step * i
            send_mouse(gl, QEvent.MouseMove, pos, Qt.NoButton, Qt.LeftButton)
            on_step(i, pos)
        send_mouse(gl, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)

    def track_corner(label, corner, step, edges, fixed):
        """Drags corner (canonical) a widget pixel at a time by step. edges(pos) gives the moved
        corner's (x, y) from the knobs and the pen's canonical (x, y); fixed() the fixed margins."""
        start = to_widget(*corner)
        start_mapping = mapping()
        problems = []
        last = [None]

        def on_step(i, pos):
            (cx, cy), (px, py) = edges(pos)
            if abs(cx - px) > TRACK_TOLERANCE or abs(cy - py) > TRACK_TOLERANCE:
                problems.append((i, "off the pen", (cx, cy), (px, py)))
            if last[0] is not None:
                dx, dy = cx - last[0][0], cy - last[0][1]
                if dx * (px - corner[0]) < -1e-6 or dy * (py - corner[1]) < -1e-6:
                    problems.append((i, "went back", last[0], (cx, cy)))
            last[0] = (cx, cy)
            if any(abs(m) > 1e-9 for m in fixed()):
                problems.append((i, "fixed side moved", fixed()))
            if mapping() != start_mapping:
                problems.append((i, "the viewer moved", mapping(), start_mapping))

        before = snapshot()
        drag_by_steps(start, step, TRACK_STEPS, on_step)
        check(not problems, "%s: the corner follows the pen a pixel at a time and never goes back (%r)" % (label, problems[:4]))
        return before

    def section_track():
        gt.section("track")
        reset("free", context=True)
        park_mouse()
        yield from settle()
        gt.require(param("showContext").get(), "Show Context is on")
        probe = (SOURCE_W - BLOCK / 2.0, SOURCE_H - BLOCK / 2.0)
        still = pixel(viewer_grab(), to_widget(*probe).x(), to_widget(*probe).y())

        def context_edges(pos):
            x1 = SOURCE_W * param("marginLeft").get() / 100.0
            y1 = SOURCE_H * param("marginBottom").get() / 100.0
            return (x1, y1), to_canonical(pos.x(), pos.y())

        before = track_corner("Show Context on, bottom-left corner", (0.0, 0.0), QPointF(1.0, -1.0), context_edges,
                              lambda: (param("marginRight").get(), param("marginTop").get()))
        yield from settle()
        gt.shot("m862-track-context.png")
        moved = pixel(viewer_grab(), to_widget(*probe).x(), to_widget(*probe).y())
        check(still is not None and moved is not None and max(abs(a - b) for a, b in zip(still, moved)) <= COLOUR_TOLERANCE,
              "Show Context on: the picture stays where it was under the crop (%r, was %r)" % (moved, still))
        check(param("marginLeft").get() > 0. and param("marginBottom").get() > 0., "the bottom-left drag cropped the picture")
        check_one_undo(before, snapshot(), "the Show Context corner drag")

        reset("free")
        park_mouse()
        yield from settle()

        def output_edges(pos):
            x2 = SOURCE_W * (1.0 - param("marginRight").get() / 100.0)
            y2 = SOURCE_H * (1.0 - param("marginTop").get() / 100.0)
            return (x2, y2), to_canonical(pos.x(), pos.y())

        before = track_corner("Show Context off, top-right corner", (float(SOURCE_W), float(SOURCE_H)), QPointF(-1.0, 1.0),
                              output_edges, lambda: (param("marginLeft").get(), param("marginBottom").get()))
        yield from settle()
        w, h = output_size()
        check(abs(w - (SOURCE_W - TRACK_STEPS / abs(mapping()[2]))) <= 1 and abs(h - (SOURCE_H - TRACK_STEPS / abs(mapping()[3]))) <= 1,
              "Show Context off: the format ends %d widget pixels smaller on each side (%dx%d)" % (TRACK_STEPS, w, h))
        check_one_undo(before, snapshot(), "the corner drag")

    # ---- driver ----------------------------------------------------------------------------

    def steps():
        viewer_node()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        gt.require(ok, "viewer widget is up")
        place_main_window()
        yield from wait_stable_geometry()
        gt.close_all_panels()
        yield from setup()

        runners = {
            "edge": section_edge,
            "square": section_square,
            "move": section_move,
            "rotate": section_rotate,
            "straighten": section_straighten,
            "swap": section_swap,
            "guides": section_guides,
            "pixels": section_pixels,
            "context": section_context,
            "track": section_track,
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
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
