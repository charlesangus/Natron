"""Painting a native geometry grid through GeoTexturePaint, with the viewer previewing the result.

Graph: GeoPrimitive (grid, 2 x 2, 8 x 8 quads) -> GeoWrangle (point Cd: green where x <= 0, yellow
elsewhere) -> GeoGroup (primitive group "left": the quads with every point at x <= 0) -> GeoUVFlatten
-> GeoTexturePaint, with the Viewer on GeoUVFlatten, the 3D view in the top view (C) and framed (A),
its ground grid hidden (Ctrl+G) so that its red and blue axis lines are not sampled as paint.
Navigation is the preset whose Ctrl+left drag tumbles, so a plain left drag paints. The grid's place
on screen is found from its Cd colours; every check reads the screen.

  - (a) With GeoTexturePaint's panel open, a pure red stroke across the grid is drawn, a Ctrl+left
    tumble closes its session and the hidden bakeGeneration knob counts the bake. Back in the top
    view, the stroke shows red on the grid and a row away from it shows Cd (green and yellow).
  - (b) Group set to "left": the right half loses its paint. A stroke across both halves, closed with
    B (Bake Paint), turns only pixels of the grouped half red.
  - (c) A blue Constant on Base: the unpainted grouped half turns blue, the strokes stay red, the
    ungrouped half keeps Cd.
  - (d) With the panel closed the preview goes: no red or blue on the grid.
  - (e) Viewing GeoTexturePaint, the 3D button shows the grid textured with red and blue, and 2D
    shows Output Tile 1001 with red and blue.
  - (f) A GeoMerge of the grid and packed primitives (GeoCopyToPoints, Pack And Instance) feeds
    GeoTexturePaint with Group blank: the node reports that the selected primitives are not
    polygons and a stroke does not bake.
  - The Scene Graph panel never lists __NatronViewerPreview.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's
widgets under Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt
go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/), one PNG per screenshot. Exit status 0 only
if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
BAKE_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
NO_BAKE_WAIT_MS = 10000
SETTLE_MS = 600
NUKE = 0
GRID = 1
CUBE = 2
PRIMITIVES = 1
BOX = 0
TILE_1K = 0
GRID_SIZE = 2.
GRID_DIVISIONS = 8
CD_SNIPPET = "if (@P.x < 0.001) @Cd = {0, 1, 0}; else @Cd = {1, 1, 0};"
GROUP = "left"
PREVIEW_ROOT = "__NatronViewerPreview"
PATH_ROLE_OFFSET = 1
# Screen sampling: every SAMPLE_STEP pixels over the view, every PATH_STEP pixels along a stroke.
SAMPLE_STEP = 6
PATH_STEP = 8
MIN_GRID_SAMPLES = 200
MIN_COLOUR_SAMPLES = 20
MIN_RED_FRACTION = 0.6
MAX_STRAY_FRACTION = 0.02
IMAGE_SAMPLE_STEP = 3
MIN_IMAGE_PIXELS = 50
MAX_STRAY_SAMPLES = 3
TUMBLE_ATTEMPTS = 2
TUMBLE_STEPS = 30
TUMBLE_TIMEOUT_S = 10.0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QModelIndex, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QTreeView, QWidget

    import guitest
    from guitest import (OUT, check, class_name, close_all_panels, fetch_rows, plugin_problem, report, require, run,
                         section, shot, viewer_messages, viewer_up, widgets_of)

    PATH_ROLE = Qt.UserRole + PATH_ROLE_OFFSET

    work_dir = os.path.join(OUT, "fixtures", "m427")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    end_run = guitest.finish

    def finish_restoring_navigation():
        navigation.setValue(original_navigation)
        end_run()

    # Every end of the run, a failed require() included, goes through finish(), which exits the
    # process at once, so no try/finally in steps() would run on it.
    guitest.finish = finish_restoring_navigation
    finish = finish_restoring_navigation
    navigation.setValue(NUKE)

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    grid = make("GeoPrimitive")
    grid.getParam("type").setValue(GRID)
    grid.getParam("gridSize").set(GRID_SIZE, GRID_SIZE)
    grid.getParam("gridRows").setValue(GRID_DIVISIONS)
    grid.getParam("gridColumns").setValue(GRID_DIVISIONS)
    wrangle = make("GeoWrangle")
    wrangle.getParam("snippet").setValue(CD_SNIPPET)
    group = make("GeoGroup")
    group.getParam("groupName").setValue(GROUP)
    group.getParam("groupType").setValue(PRIMITIVES)
    group.getParam("usePattern").setValue(False)
    group.getParam("useBounding").setValue(True)
    group.getParam("boundingType").setValue(BOX)
    group.getParam("centre").set(-0.25 * GRID_SIZE, 0., 0.)
    group.getParam("size").set(0.5 * GRID_SIZE + 0.02, 1., GRID_SIZE + 0.2)
    flatten = make("GeoUVFlatten")
    paint = make("GeoTexturePaint")
    paint.getParam("tileResolution").setValue(TILE_1K)
    # Buffer, whose unbaked strokes are overlaid until the session's bake lands: what this checks.
    paint.getParam("paintModel").setValue(0)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((grid, wrangle, group, flatten, paint, viewer)):
        node.setPosition(0, 100 * i)

    _held = []
    state = {}

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    # The 3D view

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        return view() is not None and bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) \
            and not prop("natronSceneError")

    def image_shown():
        return view() is None and viewer_up()

    def overlay_count():
        return int(prop("natronScenePaintOverlayCount", 0) or 0)

    def free_camera():
        return list(prop("natronSceneFreeCamera", []) or [])

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def paint_idle():
        """Whether the node has no stroke, paint or bake left to land: its hidden paintIdle knob."""
        knob = paint.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def key(widget, k, modifiers=Qt.NoModifier):
        """A key press on widget, after making its window active: an inactive window drops shortcuts."""
        widget.activateWindow()
        widget.setFocus()
        QApplication.processEvents()
        QTest.keyClick(widget, k, modifiers)
        QApplication.processEvents()

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              modifiers))

    def drag(v, start, end, modifiers=Qt.NoModifier, steps=40):
        v.activateWindow()
        v.setFocus()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, modifiers)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / float(steps)), Qt.NoButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def hide_ground_grid():
        """Hides the view's ground grid (Ctrl+G), whose red and blue axis lines cross the painted grid
        at its centre and would be sampled as paint."""
        if prop("natronSceneShowGrid") is not True:
            return True
        key(view(), Qt.Key_G, Qt.ControlModifier)
        ok = yield ("until", lambda: prop("natronSceneShowGrid") is False, POLL_TIMEOUT_S)
        return ok

    def top_view():
        """Puts the 3D view in the top view and frames everything, so the grid lies flat on screen,
        with the ground grid hidden."""
        v = view()
        if v is None:
            return False
        key(v, Qt.Key_C)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(view(), Qt.Key_A)
        hidden = yield from hide_ground_grid()
        yield settle()
        return ok and hidden

    # Screen colours

    def grab(widget):
        """(image, origin) of widget's area, read from a screen grab: a widget grab of a GL view can
        come out blank under llvmpipe."""
        origin = widget.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(),
                                                            widget.height()).toImage()
        return image.convertToFormat(QImage.Format_RGBA8888)

    def classify(r, g, b):
        """The colour a pixel shows, by which channels dominate, so shading does not matter."""
        if max(r, g, b) < 60:
            return None
        if r > 2 * g and r > 2 * b:
            return "red"
        if g > 2 * r and g > 2 * b:
            return "green"
        if b > 2 * r and b > 2 * g:
            return "blue"
        if r > 2 * b and g > 2 * b and min(r, g) > 0.7 * max(r, g):
            return "yellow"
        return None

    class Colours(object):
        """Classified samples of a widget's area on screen."""

        def __init__(self, widget, step=SAMPLE_STEP):
            image = grab(widget)
            self.width, self.height = image.width(), image.height()
            self.data = bytes(image.constBits())[:image.sizeInBytes()]
            self.stride = image.bytesPerLine()
            self.samples = {}
            for y in range(0, self.height, step):
                for x in range(0, self.width, step):
                    self.samples[(x, y)] = self.at(x, y)

        def at(self, x, y):
            if not (0 <= x < self.width and 0 <= y < self.height):
                return None
            i = y * self.stride + 4 * x
            return classify(self.data[i], self.data[i + 1], self.data[i + 2])

        def count(self, *names):
            return sum(1 for c in self.samples.values() if c in names)

        def box(self, *names):
            """(left, top, right, bottom) of the samples classified as one of names, or None."""
            points = [p for p, c in self.samples.items() if c in names]
            if not points:
                return None
            xs = [p[0] for p in points]
            ys = [p[1] for p in points]
            return min(xs), min(ys), max(xs), max(ys)

        def counts(self):
            return dict((name, self.count(name)) for name in ("red", "green", "yellow", "blue"))

    def view_colours():
        v = view()
        return Colours(v) if v is not None else None

    def grid_box():
        return state["box"]

    def row(fraction, inset=0.1):
        """A stroke across the grid at fraction of its height, inset from its sides."""
        left, top, right, bottom = grid_box()
        y = int(top + fraction * (bottom - top))
        margin = int(inset * (right - left))
        return QPoint(left + margin, y), QPoint(right - margin, y)

    def path_points(start, end, trim=0.05):
        length = max(abs(end.x() - start.x()), abs(end.y() - start.y()))
        n = max(2, length // PATH_STEP)
        points = []
        for i in range(n + 1):
            t = trim + (1. - 2. * trim) * i / float(n)
            points.append((int(start.x() + t * (end.x() - start.x())), int(start.y() + t * (end.y() - start.y()))))
        return points

    def path_colours(colours, start, end):
        return [colours.at(x, y) for x, y in path_points(start, end)]

    def fraction(values, name):
        return (sum(1 for c in values if c == name) / float(len(values))) if values else 0.

    # Viewer and panels

    def tab():
        for t in widgets_of("ViewerTab"):
            if t.isVisible():
                return hold(t)
        return None

    def switch_button():
        t = tab()
        if t is None:
            return None
        try:
            return hold(t.findChild(QWidget, "viewer3DButton"))
        except RuntimeError:
            return None

    def button_state():
        b = switch_button()
        return (b.isEnabled(), b.isChecked()) if b is not None else (None, None)

    def view3d_knob():
        return bool(viewer.getParam("view3D").getValue())

    def set_a(node):
        """Points the viewer's input 0 at node: connectInput refuses an input that is already connected."""
        viewer.disconnectInput(0)
        return viewer.connectInput(0, node)

    def gl_view():
        visible = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return hold(visible[0]) if visible else None

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    # Scene Graph

    def scene_graph_panel():
        panels = widgets_of("SceneGraphPanel")
        return hold(panels[0]) if panels else None

    def tree_model():
        p = scene_graph_panel()
        try:
            tree = p.findChild(QTreeView, "sceneGraphTree") if p is not None else None
            return hold(tree.model()) if tree is not None else None
        except RuntimeError:
            return None

    def listed_paths():
        """The Scene Graph's paths two levels deep."""
        m = tree_model()
        if m is None:
            return []
        paths = []
        try:
            fetch_rows(m, QModelIndex())
            for r in range(m.rowCount(QModelIndex())):
                top = m.index(r, 0, QModelIndex())
                paths.append(str(top.data(PATH_ROLE)))
                fetch_rows(m, top)
                for c in range(m.rowCount(top)):
                    paths.append(str(m.index(c, 0, top).data(PATH_ROLE)))
        except RuntimeError:
            return paths
        return paths

    def show_scene_graph():
        """Moves the Scene Graph panel into a split of a pane other than the viewer's."""
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        other = None
        for tw in widgets_of("TabWidget"):
            try:
                if tw.objectName() != home.objectName() and tw.isVisible():
                    other = hold(tw)
                    break
            except RuntimeError:
                continue
        require(other is not None, "there is a pane besides the viewer's")
        split = app.getTabWidget(other.objectName()).splitHorizontally()
        require(split is not None, "split a pane besides the viewer's")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel into it")
        ok = yield ("until", lambda: scene_graph_panel() is not None and scene_graph_panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Scene Graph panel shows")

    def no_preview_root(when):
        ok = yield ("until", lambda: bool(listed_paths()), POLL_TIMEOUT_S)
        paths = listed_paths()
        report("NOTE Scene Graph %s (listed: %s): %r" % (when, ok, paths[:20]))
        check(not any(PREVIEW_ROOT in p for p in paths), "%s, the Scene Graph lists no %s" % (when, PREVIEW_ROOT))

    def bake_session(close):
        """Closes the open session with close() and waits for its bake to land and its overlay to go."""
        generation = bake_generation()
        closing = close()
        if closing is not None:
            yield from closing
        ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
        check(ok, "the session's bake landed (bakeGeneration %d, was %d)" % (bake_generation(), generation))
        ok = yield ("until", lambda: overlay_count() == 0, POLL_TIMEOUT_S)
        check(ok, "the unbaked stroke's overlay is gone (%d)" % overlay_count())
        yield settle()

    # Sections

    def stroke_section():
        section("a: stroke over Cd")
        v = view()
        start, end = row(0.3)
        drag(v, start, end)
        ok = yield ("until", lambda: overlay_count() > 0, POLL_TIMEOUT_S)
        check(ok, "the unbaked stroke is drawn over the view")

        def tumble():
            # The view publishes its free camera when it next paints, not when the drag moves it,
            # so the check waits for a paint; a drag that did not take is sent once more.
            before = free_camera()
            moved = False
            for attempt in range(TUMBLE_ATTEMPTS):
                v = view()
                centre = v.rect().center()
                drag(v, centre, centre + QPoint(140, 60), Qt.ControlModifier, steps=TUMBLE_STEPS)
                v.update()
                moved = yield ("until", lambda: free_camera() != before, TUMBLE_TIMEOUT_S)
                if moved:
                    break
                report("NOTE the Ctrl+left drag left the free camera at %r (attempt %d)" % (free_camera(), attempt + 1))
            report("NOTE free camera before %r after %r" % (before, free_camera()))
            check(moved, "a Ctrl+left drag tumbles the camera, closing the session")

        yield from bake_session(tumble)
        ok = yield from top_view()
        check(ok, "the view is back in the top view")
        far_start, far_end = row(0.9)
        ok = yield ("until", lambda: fraction(path_colours(view_colours(), start, end), "red") >= MIN_RED_FRACTION,
                    POLL_TIMEOUT_S)
        colours = view_colours()
        on_stroke = path_colours(colours, start, end)
        away = [c for c in path_colours(colours, far_start, far_end) if c is not None]
        report("NOTE along the stroke %r; away from it %r; view %r" % (on_stroke, away, colours.counts()))
        check(ok, "the grid shows red along the stroke (%.2f of the samples, need %.2f)"
              % (fraction(on_stroke, "red"), MIN_RED_FRACTION))
        check(len(away) > 0 and all(c in ("green", "yellow") for c in away),
              "a row away from the stroke shows Cd, green and yellow only (%r)" % (sorted(set(away)),))
        check("green" in away and "yellow" in away, "that row shows both Cd colours")
        state["a"] = (start, end)
        shot("m427-a-stroke-over-cd.png")
        yield from no_preview_root("with the preview on")

    def group_section():
        section("b: group")
        before = view_colours().counts()
        paint.getParam("group").setValue(GROUP)
        a_start, a_end = state["a"]
        def first_stroke_halved():
            c = view_colours()
            return c is not None and c.count("yellow") >= before["yellow"] + 5 \
                and fraction(path_colours(c, a_start, a_end), "yellow") > 0.2

        ok = yield ("until", first_stroke_halved, POLL_TIMEOUT_S)
        after = view_colours().counts()
        report("NOTE samples before Group %r, after %r" % (before, after))
        check(ok, "with Group \"%s\" the first stroke goes from the ungrouped half, which shows Cd" % GROUP)
        prior = view_colours()
        start, end = row(0.7)
        before_path = path_colours(prior, start, end)
        v = view()
        drag(v, start, end)
        ok = yield ("until", lambda: overlay_count() > 0, POLL_TIMEOUT_S)
        check(ok, "the unbaked stroke is drawn over the view")
        yield from bake_session(lambda: key(view(), Qt.Key_B))

        def grouped_red():
            now = path_colours(view_colours(), start, end)
            grouped = [n for b, n in zip(before_path, now) if b == "green"]
            return fraction(grouped, "red") >= MIN_RED_FRACTION

        yield ("until", grouped_red, POLL_TIMEOUT_S)
        colours = view_colours()
        now = path_colours(colours, start, end)
        grouped = [n for b, n in zip(before_path, now) if b == "green"]
        ungrouped = [n for b, n in zip(before_path, now) if b == "yellow"]
        report("NOTE along the stroke before %r, after %r" % (before_path, now))
        check(len(grouped) >= 3 and len(ungrouped) >= 3, "the stroke crosses both halves (%d grouped samples, %d "
                                                          "ungrouped)" % (len(grouped), len(ungrouped)))
        check(fraction(grouped, "red") >= MIN_RED_FRACTION, "the grouped half turns red under the stroke (%.2f)"
              % fraction(grouped, "red"))
        check(fraction(ungrouped, "red") == 0., "the ungrouped half shows no red under the stroke (%r)" % (ungrouped,))
        was_yellow = [p for p, c in prior.samples.items() if c == "yellow"]
        stray = sum(1 for p in was_yellow if colours.samples.get(p) == "red")
        check(stray <= MAX_STRAY_FRACTION * max(1, len(was_yellow)),
              "no pixel of the ungrouped half turned red (%d of %d)" % (stray, len(was_yellow)))
        state["b"] = (start, end)
        shot("m427-b-group-left-half.png")

    def base_section():
        section("c: Base image")
        constant = make("Constant")
        constant.setPosition(250, 300)
        constant.getParam("color").set(0., 0., 1., 1.)
        prior = view_colours()
        require(paint.connectInput(1, constant), "connect a blue Constant to GeoTexturePaint's Base input")
        was_green = [p for p, c in prior.samples.items() if c == "green"]
        was_red = [p for p, c in prior.samples.items() if c == "red"]
        was_yellow = [p for p, c in prior.samples.items() if c == "yellow"]

        def share(points, colours, name):
            return (sum(1 for p in points if colours.samples.get(p) == name) / float(len(points))) if points else 0.

        ok = yield ("until", lambda: share(was_green, view_colours(), "blue") >= MIN_RED_FRACTION, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        report("NOTE samples before Base %r, after %r" % (prior.counts(), colours.counts()))
        check(ok and len(was_green) >= MIN_COLOUR_SAMPLES, "the unpainted grouped half turns blue (%.2f of %d samples)"
              % (share(was_green, colours, "blue"), len(was_green)))
        check(share(was_red, colours, "red") >= 0.8, "the strokes stay red over the Base (%.2f of %d samples)"
              % (share(was_red, colours, "red"), len(was_red)))
        check(share(was_yellow, colours, "blue") <= MAX_STRAY_FRACTION,
              "the ungrouped half keeps Cd, not the Base (%.2f of %d samples turned blue)"
              % (share(was_yellow, colours, "blue"), len(was_yellow)))
        shot("m427-c-blue-base.png")
        yield from no_preview_root("with a Base image")

    def closed_section():
        section("d: panel closed")
        close_all_panels()
        ok = yield ("until", lambda: panel_of(paint) is None, POLL_TIMEOUT_S)
        check(ok, "GeoTexturePaint's panel is closed")
        ok = yield ("until", lambda: view_colours().count("red", "blue") <= MAX_STRAY_SAMPLES, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        report("NOTE samples with the panel closed %r" % (colours.counts(),))
        check(ok, "the preview goes: no red or blue on the grid (%r)" % (colours.counts(),))
        check(colours.count("green") >= MIN_COLOUR_SAMPLES and colours.count("yellow") >= MIN_COLOUR_SAMPLES,
              "the grid shows its Cd again")
        shot("m427-d-panel-closed.png")

    def display_section():
        section("e: GeoTexturePaint viewed")
        require(set_a(paint), "view GeoTexturePaint")
        ok = yield ("until", lambda: button_state()[0] is True, POLL_TIMEOUT_S)
        require(ok, "the 3D button is enabled on GeoTexturePaint (%r)" % (button_state(),))
        if not button_state()[1]:
            switch_button().click()
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D button shows the 3D view (%r, %r)" % (button_state(), prop("natronSceneError")))
        check(view3d_knob(), "view3D is on")
        ok = yield from top_view()
        check(ok, "the view is in the top view")
        ok = yield ("until", lambda: view_colours().count("red") >= MIN_COLOUR_SAMPLES
                    and view_colours().count("blue") >= MIN_COLOUR_SAMPLES, POLL_TIMEOUT_S)
        colours = view_colours()
        report("NOTE samples in 3D %r" % (colours.counts(),))
        check(ok, "the grid shows the painted texture, red strokes over the blue Base (%r)" % (colours.counts(),))
        shot("m427-e-3d-textured-grid.png")
        yield from no_preview_root("viewing GeoTexturePaint in 3D")

        switch_button().click()
        ok = yield ("until", image_shown, POLL_TIMEOUT_S)
        require(ok, "clicking the 3D button again shows the 2D image (%r)" % (button_state(),))
        check(not view3d_knob(), "view3D is off")
        check(paint.getParam("outputTile").getValue() == 1001, "Output Tile is 1001")
        gl = gl_view()
        require(gl is not None, "the 2D viewer is on screen")
        key(gl, Qt.Key_F)

        def image_colours():
            g = gl_view()
            return Colours(g, IMAGE_SAMPLE_STEP) if g is not None else None

        def tile_shown():
            c = image_colours()
            return c is not None and c.count("red") >= MIN_IMAGE_PIXELS and c.count("blue") >= MIN_IMAGE_PIXELS

        ok = yield ("until", tile_shown, POLL_TIMEOUT_S)
        colours = image_colours()
        require(colours is not None, "the 2D viewer is still on screen")
        report("NOTE 2D samples %r" % (colours.counts(),))
        check(ok, "2D shows tile 1001: red strokes over the blue Base (%r)" % (colours.counts(),))
        shot("m427-e-2d-tile-1001.png")

    def packed_section():
        section("f: packed primitive")
        cube = make("GeoPrimitive")
        cube.getParam("type").setValue(CUBE)
        cube.getParam("cubeSize").set(0.2, 0.2, 0.2)
        card = make("GeoPrimitive")
        copies = make("GeoCopyToPoints")
        copies.getParam("packAndInstance").setValue(True)
        merge = make("GeoMerge")
        cube.setPosition(400, 0)
        card.setPosition(550, 0)
        copies.setPosition(450, 150)
        merge.setPosition(250, 400)
        require(copies.connectInput(0, cube), "connect the cube to GeoCopyToPoints' Source")
        require(copies.connectInput(1, card), "connect the card to GeoCopyToPoints' Target")
        require(merge.connectInput(0, flatten), "connect GeoUVFlatten to the GeoMerge")
        require(merge.connectInput(1, copies), "connect the packed copies to the GeoMerge")
        paint.disconnectInput(0)
        require(paint.connectInput(0, merge), "connect the GeoMerge to GeoTexturePaint's Geometry input")
        paint.getParam("group").setValue("")
        require(set_a(merge), "view the GeoMerge")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the merged geometry (%r)" % (prop("natronSceneError"),))
        ok = yield from top_view()
        check(ok, "the view is in the top view")
        open_panel(paint)
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open GeoTexturePaint's settings panel again")
        yield settle()

        generation = bake_generation()
        start, end = row(0.5)
        drag(view(), start, end)
        key(view(), Qt.Key_B)

        def message():
            return paint.getPersistentMessage() or ""

        def not_polygons(text):
            return "not polygons" in text or "not a polygon" in text

        ok = yield ("until", lambda: not_polygons(message()), POLL_TIMEOUT_S)
        report("NOTE GeoTexturePaint's message after the stroke: %r" % (message(),))
        if not ok:
            report("NOTE no message from the stroke; viewing GeoTexturePaint makes it render")
        yield ("sleep", NO_BAKE_WAIT_MS)
        ok = yield ("until", paint_idle, BAKE_TIMEOUT_S)
        check(ok, "the refused stroke leaves no paint work pending")
        check(bake_generation() == generation, "the stroke does not bake (bakeGeneration %d, was %d)"
              % (bake_generation(), generation))
        shot("m427-f-packed-stroke-refused.png")

        require(set_a(paint), "view GeoTexturePaint")
        ok = yield ("until", lambda: not_polygons(message())
                    and any(not_polygons(m) for m in viewer_messages()), POLL_TIMEOUT_S)
        report("NOTE viewer messages %r" % (viewer_messages(),))
        check(not_polygons(message()), "GeoTexturePaint reports that the selected primitives are not polygons (%r)"
              % (message(),))
        check(ok, "the viewer shows that error")
        check(bake_generation() == generation, "still no bake (bakeGeneration %d, was %d)"
              % (bake_generation(), generation))
        yield settle()
        shot("m427-f-packed-error.png")

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        require(wrangle.connectInput(0, grid), "connect the GeoWrangle to the grid")
        require(group.connectInput(0, wrangle), "connect the GeoGroup to the GeoWrangle")
        require(flatten.connectInput(0, group), "connect GeoUVFlatten to the GeoGroup")
        require(paint.connectInput(0, flatten), "connect GeoTexturePaint's Geometry input to GeoUVFlatten")
        require(set_a(flatten), "connect the Viewer to GeoUVFlatten")
        colour = paint.getParam("strokeColorButton")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the grid (%r)" % (prop("natronSceneError"),))
        for node in (wrangle, group, flatten):
            message = node.getPersistentMessage()
            check(not message, "%s reports no error (%r)" % (node.getPluginID(), message))
        yield from show_scene_graph()
        ok = yield from top_view()
        check(ok, "the view is in the top view, its ground grid hidden")

        open_panel(paint)
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open GeoTexturePaint's settings panel")
        ok = yield ("until", lambda: view_colours().count("green") >= MIN_GRID_SAMPLES // 2
                    and view_colours().count("yellow") >= MIN_GRID_SAMPLES // 2, POLL_TIMEOUT_S)
        colours = view_colours()
        report("NOTE samples before painting %r" % (colours.counts(),))
        require(ok, "the grid shows its Cd, green and yellow halves (%r)" % (colours.counts(),))
        state["box"] = colours.box("green", "yellow")
        left, top, right, bottom = state["box"]
        green, yellow = colours.box("green"), colours.box("yellow")
        report("NOTE grid on screen %r; green %r; yellow %r" % (state["box"], green, yellow))
        require(right - left > 100 and bottom - top > 100, "the grid covers the view (%r)" % (state["box"],))
        yield settle()
        shot("m427-cd-before-painting.png")

        yield from stroke_section()
        yield from group_section()
        yield from base_section()
        yield from closed_section()
        yield from display_section()
        yield from packed_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
