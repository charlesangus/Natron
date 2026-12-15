"""Under Storm, a painted primitive group on a transformed native mesh, bound by the scene index.

Graph: USDRead (a 2 x 2 grid of 4 x 4 quads under an Xform that translates, turns 30 degrees about
Y and scales by 1.5) -> USDToGeo (local space) -> GeoWrangle (point Cd: green where the grid's own
x <= 0, yellow elsewhere) -> GeoGroup (primitive group "left": the quads with every point at
x <= 0) -> GeoUVFlatten -> GeoTexturePaint (Group "left", a blue Constant on Base), with the Viewer
on GeoUVFlatten, the 3D view in the top view (C) and framed (A), its ground grid hidden (Ctrl+G).
With GeoTexturePaint's panel open the viewer previews it, binding its texture to the group through
the display source. Navigation is the preset whose Ctrl+left drag tumbles, so a plain left drag
paints.

Checks:
  - the view renders with Storm, which serves the mesh from the scene index (natronGeoIndexAdded
    above 0, natronGeoLayerStaged false);
  - before binding, the green and yellow halves meet along a straight line down the top view: in
    local space the Xform's turn is recorded, not baked, and the viewer shows positions as they are;
  - binding: the pixels that showed green turn blue, the yellow ones stay yellow, and nothing else
    turns blue, so the texture sits where the transformed group's faces project and the other
    faces keep the base look;
  - a red stroke baked with B (Bake Paint) turns only pixels of the grouped half red;
  - Group blank binds the whole mesh: the yellow half turns blue too; Group "left" again brings
    the yellow half back;
  - none of binding, baking or rebinding removes or adds a scene index prim (natronGeoIndexRemoved
    and natronGeoIndexAdded stay put);
  - transformed parent: a second USDToGeo reads /World/Xf packed, in world space, and a GeoMerge
    puts that packed USD primitive beside the GeoUVFlatten output. The scene index then serves the
    Xform's translate, turn and scale as the world transform of /World/Xf/Grid. With
    GeoTexturePaint unplugged the view shows the merge's base look, its green-yellow boundary
    tilted by the turn; with GeoTexturePaint fed by the merge, the green pixels turn blue, the
    yellow ones stay yellow, the blue-yellow boundary keeps the tilt, and no scene index prim is
    removed or added.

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
SETTLE_MS = 600
NUKE = 0
PRIMITIVES = 1
BOX = 0
TILE_1K = 0
BUFFER_MODEL = 0
WORLD_SPACE = 1
LOCAL_SPACE = 2
NO_TRAVERSAL = 0
GRID_HALF = 1.
GRID_DIVISIONS = 4
TURN_DEGREES = 30.
TRANSLATE = (1.5, 0., -0.5)
SCALE = 1.5
GRID_PATH = "/World/Xf/Grid"
CD_SNIPPET = "if (@P.x < 0.001) @Cd = {0, 1, 0}; else @Cd = {1, 1, 0};"
GROUP = "left"
SAMPLE_STEP = 6
ROW_STEP = 2
PATH_STEP = 8
MIN_GRID_SAMPLES = 200
MIN_COLOUR_SAMPLES = 20
MIN_SHARE = 0.6
MIN_KEPT_SHARE = 0.8
MAX_STRAY_FRACTION = 0.02
SLOPE_TOLERANCE = 0.2
XFORM_PATH = "/World/Xf"
MAX_EDGE_GAP = 16

try:
    import NatronEngine
    import math

    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    import guitest
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def write_scene(directory):
        """Writes the grid under its transformed Xform and returns the file's path. The quads wind so
        that they face +Y, towards the top view."""
        if not os.path.isdir(directory):
            os.makedirs(directory)
        n = GRID_DIVISIONS
        points = []
        for i in range(n + 1):
            for j in range(n + 1):
                points.append("(%g, 0, %g)" % (-GRID_HALF + 2. * GRID_HALF * i / n, -GRID_HALF + 2. * GRID_HALF * j / n))
        indices = []
        for i in range(n):
            for j in range(n):
                a = i * (n + 1) + j
                indices += [a, a + 1, a + n + 2, a + n + 1]
        path = os.path.join(directory, "m878_transformed_grid.usda")
        with open(path, "w") as f:
            f.write('#usda 1.0\n(\n    defaultPrim = "World"\n    upAxis = "Y"\n)\n')
            f.write('def Xform "World"\n{\n')
            f.write('    def Xform "Xf"\n    {\n')
            f.write('        double3 xformOp:translate = (%g, %g, %g)\n' % TRANSLATE)
            f.write('        float xformOp:rotateY = %g\n' % TURN_DEGREES)
            f.write('        float3 xformOp:scale = (%g, %g, %g)\n' % (SCALE, SCALE, SCALE))
            f.write('        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateY", "xformOp:scale"]\n')
            f.write('        def Mesh "Grid"\n        {\n')
            f.write('            int[] faceVertexCounts = [%s]\n' % ", ".join(["4"] * (n * n)))
            f.write('            int[] faceVertexIndices = [%s]\n' % ", ".join(str(k) for k in indices))
            f.write('            point3f[] points = [%s]\n' % ", ".join(points))
            f.write('        }\n    }\n}\n')
        return path

    scene_path = write_scene(os.path.realpath(os.path.join(OUT, "fixtures", "m878")))

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    end_run = guitest.finish

    def finish_restoring_navigation():
        navigation.setValue(original_navigation)
        end_run()

    # finish() exits the process at once, a failed require() included, so no try/finally in steps()
    # would restore the preference.
    guitest.finish = finish_restoring_navigation
    finish = finish_restoring_navigation
    navigation.setValue(NUKE)

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    reader = make("USDRead")
    reader.getParam("filename").setValue(scene_path)
    to_geo = make("USDToGeo")
    to_geo.getParam("primPattern").setValue(GRID_PATH)
    to_geo.getParam("space").setValue(LOCAL_SPACE)
    wrangle = make("GeoWrangle")
    wrangle.getParam("snippet").setValue(CD_SNIPPET)
    group = make("GeoGroup")
    group.getParam("groupName").setValue(GROUP)
    group.getParam("groupType").setValue(PRIMITIVES)
    group.getParam("usePattern").setValue(False)
    group.getParam("useBounding").setValue(True)
    group.getParam("boundingType").setValue(BOX)
    group.getParam("centre").set(-0.5 * GRID_HALF, 0., 0.)
    group.getParam("size").set(GRID_HALF + 0.02, 1., 2. * GRID_HALF + 0.2)
    flatten = make("GeoUVFlatten")
    paint = make("GeoTexturePaint")
    paint.getParam("tileResolution").setValue(TILE_1K)
    paint.getParam("group").setValue(GROUP)
    # Buffer, so that the stroke stays an overlay until B bakes it: a Direct stroke, the default,
    # lands in the texels as it is laid and is never overlaid.
    paint.getParam("paintModel").setValue(BUFFER_MODEL)
    constant = make("Constant")
    constant.getParam("color").set(0., 0., 1., 1.)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((reader, to_geo, wrangle, group, flatten, paint, viewer)):
        node.setPosition(0, 100 * i)
    constant.setPosition(250, 500)

    _held = []
    state = {}

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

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

    def notices():
        return int(prop("natronGeoIndexRemoved", 0) or 0), int(prop("natronGeoIndexAdded", 0) or 0)

    def check_notices(when):
        removed, added = notices()
        check((removed, added) == state["notices"],
              "%s removes and adds no scene index prim (removed %d, added %d; were %d, %d)"
              % ((when, removed, added) + state["notices"]))

    def overlay_count():
        return int(prop("natronScenePaintOverlayCount", 0) or 0)

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def paint_idle():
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

    def drag(v, start, end, steps=40):
        v.activateWindow()
        v.setFocus()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / float(steps)), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def top_view():
        """Puts the 3D view in the top view, frames everything and hides the ground grid, whose red and
        blue axis lines would be sampled as paint."""
        v = view()
        if v is None:
            return False
        key(v, Qt.Key_C)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(view(), Qt.Key_A)
        if prop("natronSceneShowGrid") is True:
            key(view(), Qt.Key_G, Qt.ControlModifier)
            hidden = yield ("until", lambda: prop("natronSceneShowGrid") is False, POLL_TIMEOUT_S)
            ok = ok and hidden
        yield settle()
        return ok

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
        """Classified samples of the view's area, read from a screen grab: a widget grab of a GL view
        can come out blank under llvmpipe."""

        def __init__(self, widget, step=SAMPLE_STEP):
            origin = widget.mapToGlobal(QPoint(0, 0))
            image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(),
                                                                widget.height()).toImage()
            image = image.convertToFormat(QImage.Format_RGBA8888)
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
            points = [p for p, c in self.samples.items() if c in names]
            if not points:
                return None
            xs = [p[0] for p in points]
            ys = [p[1] for p in points]
            return min(xs), min(ys), max(xs), max(ys)

        def counts(self):
            return dict((name, self.count(name)) for name in ("red", "green", "yellow", "blue"))

        def boundary(self, y):
            """The x where the row at y goes from its green run to its yellow one, or None."""
            greens = [x for x in range(0, self.width, ROW_STEP) if self.at(x, y) == "green"]
            yellows = [x for x in range(0, self.width, ROW_STEP) if self.at(x, y) == "yellow"]
            if len(greens) < 3 or len(yellows) < 3:
                return None
            if sum(greens) / len(greens) < sum(yellows) / len(yellows):
                return 0.5 * (max(greens) + min(yellows))
            return 0.5 * (max(yellows) + min(greens))

    def view_colours():
        v = view()
        return Colours(v) if v is not None else None

    def share(points, colours, *names):
        return (sum(1 for p in points if colours.samples.get(p) in names) / float(len(points))) if points else 0.

    def path_points(start, end, trim=0.05):
        length = max(abs(end.x() - start.x()), abs(end.y() - start.y()))
        n = max(2, length // PATH_STEP)
        return [(int(start.x() + (trim + (1. - 2. * trim) * i / float(n)) * (end.x() - start.x())),
                 int(start.y() + (trim + (1. - 2. * trim) * i / float(n)) * (end.y() - start.y()))) for i in range(n + 1)]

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

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def base_section():
        section("base look")
        check(prop("natronSceneRenderer") == "HdStormRendererPlugin",
              "the view renders with Storm (%r)" % (prop("natronSceneRenderer"),))
        check(not prop("natronGeoLayerStaged", False), "Storm stages no natrongeo layer for the geometry")
        ok = yield ("until", lambda: view_colours().count("green") >= MIN_GRID_SAMPLES // 2
                    and view_colours().count("yellow") >= MIN_GRID_SAMPLES // 2, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        report("NOTE samples before binding %r" % (colours.counts(),))
        require(ok, "the grid shows its Cd, green and yellow halves (%r)" % (colours.counts(),))
        left, top, right, bottom = colours.box("green", "yellow")
        report("NOTE grid on screen %r; green %r; yellow %r" % ((left, top, right, bottom), colours.box("green"),
                                                               colours.box("yellow")))
        rows = [int(top + f * (bottom - top)) for f in (0.35, 0.65)]
        xs = [colours.boundary(y) for y in rows]
        report("NOTE green-yellow boundary at rows %r: %r" % (rows, xs))
        # In local space the Xform's turn is only recorded (usdrootxform), and the viewer shows the
        # detail's positions as they are, so the grid's own x = 0 runs straight down the top view.
        straight = False
        if None not in xs:
            slope = abs((xs[1] - xs[0]) / float(rows[1] - rows[0]))
            straight = slope <= SLOPE_TOLERANCE
            report("NOTE boundary slope %.3f" % slope)
        check(straight, "the halves meet along a straight line: the Xform's %g degree turn is not applied" % TURN_DEGREES)
        state["before"] = colours
        state["box"] = (left, top, right, bottom)
        removed, added = notices()
        state["notices"] = (removed, added)
        check(added > 0, "Storm draws the mesh from the scene index (%d prims added)" % added)
        shot("m878-base-look.png")

    def bind_section():
        section("binding")
        before = state["before"]
        was_green = [p for p, c in before.samples.items() if c == "green"]
        was_yellow = [p for p, c in before.samples.items() if c == "yellow"]
        was_other = [p for p, c in before.samples.items() if c not in ("green", "yellow")]
        require(paint.connectInput(1, constant), "connect a blue Constant to GeoTexturePaint's Base input")
        open_panel(paint)
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open GeoTexturePaint's settings panel, which previews it in the viewer")
        ok = yield ("until", lambda: share(was_green, view_colours(), "blue") >= MIN_SHARE, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        report("NOTE samples bound %r" % (colours.counts(),))
        check(ok and len(was_green) >= MIN_COLOUR_SAMPLES, "the grouped faces show the blue texture (%.2f of %d samples)"
              % (share(was_green, colours, "blue"), len(was_green)))
        check(share(was_yellow, colours, "yellow") >= MIN_KEPT_SHARE,
              "the other faces keep their Cd (%.2f of %d samples yellow)" % (share(was_yellow, colours, "yellow"),
                                                                            len(was_yellow)))
        stray = sum(1 for p in was_yellow + was_other if colours.samples.get(p) == "blue")
        check(stray <= MAX_STRAY_FRACTION * max(1, len(was_yellow)),
              "no pixel off the grouped faces turns blue (%d)" % stray)
        check(not prop("natronGeoLayerStaged", False), "binding stages no natrongeo layer")
        check_notices("binding")
        state["bound"] = colours
        shot("m878-bound-group.png")

    def bake_section():
        section("bake")
        bound = state["bound"]
        left, top, right, bottom = state["box"]
        y = int(top + 0.5 * (bottom - top))
        margin = int(0.1 * (right - left))
        start, end = QPoint(left + margin, y), QPoint(right - margin, y)
        before_path = [bound.at(x, yy) for x, yy in path_points(start, end)]
        generation = bake_generation()
        drag(view(), start, end)
        ok = yield ("until", lambda: overlay_count() > 0, POLL_TIMEOUT_S)
        check(ok, "the unbaked stroke is drawn over the view")
        key(view(), Qt.Key_B)
        ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
        check(ok, "the stroke's bake landed (bakeGeneration %d, was %d)" % (bake_generation(), generation))
        ok = yield ("until", lambda: overlay_count() == 0, POLL_TIMEOUT_S)
        check(ok, "the unbaked stroke's overlay is gone (%d)" % overlay_count())

        def grouped_red():
            now = [view_colours().at(x, yy) for x, yy in path_points(start, end)]
            grouped = [n for b, n in zip(before_path, now) if b == "blue"]
            return bool(grouped) and sum(1 for c in grouped if c == "red") >= MIN_SHARE * len(grouped)

        yield ("until", grouped_red, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        now = [colours.at(x, yy) for x, yy in path_points(start, end)]
        grouped = [n for b, n in zip(before_path, now) if b == "blue"]
        ungrouped = [n for b, n in zip(before_path, now) if b == "yellow"]
        report("NOTE along the stroke before %r, after %r" % (before_path, now))
        check(len(grouped) >= 3 and len(ungrouped) >= 3,
              "the stroke crosses both halves (%d grouped samples, %d ungrouped)" % (len(grouped), len(ungrouped)))
        check(grouped and sum(1 for c in grouped if c == "red") >= MIN_SHARE * len(grouped),
              "the grouped faces turn red under the stroke (%r)" % (grouped,))
        check("red" not in ungrouped, "the other faces show no red under the stroke (%r)" % (ungrouped,))
        check_notices("the bake")
        shot("m878-baked-stroke.png")

    def rebind_section():
        section("rebinding")
        before = state["before"]
        was_yellow = [p for p, c in before.samples.items() if c == "yellow"]
        paint.getParam("group").setValue("")
        ok = yield ("until", lambda: share(was_yellow, view_colours(), "blue", "red") >= MIN_SHARE, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        report("NOTE samples with Group blank %r" % (colours.counts(),))
        check(ok, "with Group blank the whole mesh shows the texture (%.2f of the yellow half's %d samples)"
              % (share(was_yellow, colours, "blue", "red"), len(was_yellow)))
        check_notices("binding the whole mesh")
        shot("m878-whole-mesh.png")

        paint.getParam("group").setValue(GROUP)
        ok = yield ("until", lambda: share(was_yellow, view_colours(), "yellow") >= MIN_KEPT_SHARE, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        report("NOTE samples with Group \"%s\" again %r" % (GROUP, colours.counts()))
        check(ok, "with Group \"%s\" again the other faces show their Cd (%.2f)"
              % (GROUP, share(was_yellow, colours, "yellow")))
        check_notices("binding the group again")
        shot("m878-group-again.png")

    def transition(colours, y, first, second):
        """The x where the row at y passes from a run of the first colours to one of the second, or
        the other way, across a gap of at most MAX_EDGE_GAP, or None. Isolated pixels of either side
        away from the meeting, such as the packed bounds guide, do not move it."""
        last, last_x = None, None
        for x in range(0, colours.width, ROW_STEP):
            c = colours.at(x, y)
            side = 0 if c in first else 1 if c in second else None
            if side is None:
                continue
            if last is not None and side != last and x - last_x <= MAX_EDGE_GAP:
                return 0.5 * (last_x + x)
            last, last_x = side, x
        return None

    def facing_edge(colours, y, first, second):
        """The x of the first colours' extreme pixel toward the second colours on the row at y, or
        None. Only the widest run of the first colours counts, so the interpolated band between the
        two and isolated guide pixels do not move it."""
        xs = [x for x in range(0, colours.width, ROW_STEP) if colours.at(x, y) in first]
        others = [x for x in range(0, colours.width, ROW_STEP) if colours.at(x, y) in second]
        if not xs or not others:
            return None
        runs = [[xs[0]]]
        for x in xs[1:]:
            if x - runs[-1][-1] <= MAX_EDGE_GAP:
                runs[-1].append(x)
            else:
                runs.append([x])
        run = max(runs, key=len)
        if len(run) < 3:
            return None
        toward_right = sum(others) / len(others) > sum(run) / len(run)
        return float(max(run) if toward_right else min(run))

    def tilt(colours, first, second, band=False):
        """The boundary's |dx/dy| between the first and second colours, from two rows of the grid's
        box, or None. With band, the first colours' edge facing the second is measured, for halves
        separated by a blended band."""
        left, top, right, bottom = colours.box(*(first + second))
        rows = [int(top + f * (bottom - top)) for f in (0.35, 0.65)]
        xs = [(facing_edge if band else transition)(colours, y, first, second) for y in rows]
        report("NOTE %s-%s boundary at rows %r: %r" % ("/".join(first), "/".join(second), rows, xs))
        if None in xs:
            return None
        return abs((xs[1] - xs[0]) / float(rows[1] - rows[0]))

    def tilted(slope):
        return slope is not None and abs(slope - math.tan(math.radians(TURN_DEGREES))) <= SLOPE_TOLERANCE

    def transformed_parent_section():
        section("transformed parent")
        packed = make("USDToGeo")
        packed.getParam("primPattern").setValue(XFORM_PATH)
        # The default traversal descends to the gprims below a match, which would pack the grid
        # itself rather than the Xform above it.
        packed.getParam("traversal").setValue(NO_TRAVERSAL)
        packed.getParam("unpack").setValue(False)
        packed.getParam("space").setValue(WORLD_SPACE)
        merge = make("GeoMerge")
        packed.setPosition(-250, 100)
        merge.setPosition(-100, 450)
        require(packed.connectInput(0, reader), "connect the packed USDToGeo to the USDRead")
        require(merge.connectInput(0, flatten), "connect GeoUVFlatten to the GeoMerge")
        require(merge.connectInput(1, packed), "connect the packed /World/Xf to the GeoMerge")
        # With no Geometry input, GeoTexturePaint has no geometry upstream of the view to preview on.
        paint.disconnectInput(0)
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, merge), "connect the Viewer to the GeoMerge")
        ok = yield ("until", lambda: scene_drawn() and view_colours().count("green") >= MIN_GRID_SAMPLES // 2
                    and view_colours().count("yellow") >= MIN_GRID_SAMPLES // 2 and view_colours().count("blue") == 0,
                    POLL_TIMEOUT_S)
        for node in (packed, merge):
            message = node.getPersistentMessage()
            check(not message, "%s reports no error (%r)" % (node.getPluginID(), message))
        key(view(), Qt.Key_A)
        yield settle()
        colours = view_colours()
        report("NOTE samples of the merge, unbound %r" % (colours.counts(),))
        require(ok, "the merge shows the grid's green and yellow halves, untextured (%r)" % (colours.counts(),))
        check(not prop("natronGeoLayerStaged", False), "Storm stages no natrongeo layer for the merge")
        slope = tilt(colours, ("green",), ("yellow",))
        report("NOTE unbound boundary |dx/dy| %r, the turn's tan %.3f" % (slope, math.tan(math.radians(TURN_DEGREES))))
        check(tilted(slope), "the halves meet along a line tilted by the Xform's %g degree turn (|dx/dy| %r)"
              % (TURN_DEGREES, slope))
        state["notices"] = notices()
        shot("m878-parent-base-look.png")

        was_green = [p for p, c in colours.samples.items() if c == "green"]
        was_yellow = [p for p, c in colours.samples.items() if c == "yellow"]
        was_other = [p for p, c in colours.samples.items() if c not in ("green", "yellow")]
        require(paint.connectInput(0, merge), "connect GeoTexturePaint's Geometry input to the GeoMerge")
        ok = yield ("until", lambda: share(was_green, view_colours(), "blue", "red") >= MIN_SHARE, POLL_TIMEOUT_S)
        yield settle()
        bound = view_colours()
        report("NOTE samples of the merge, bound %r" % (bound.counts(),))
        check(ok and len(was_green) >= MIN_COLOUR_SAMPLES,
              "the grouped faces under the transformed parent show the texture (%.2f of %d samples)"
              % (share(was_green, bound, "blue", "red"), len(was_green)))
        check(share(was_yellow, bound, "yellow") >= MIN_KEPT_SHARE,
              "the other faces keep their Cd (%.2f of %d samples yellow)" % (share(was_yellow, bound, "yellow"),
                                                                            len(was_yellow)))
        stray = sum(1 for p in was_yellow + was_other if bound.samples.get(p) in ("blue", "red"))
        check(stray <= MAX_STRAY_FRACTION * max(1, len(was_yellow)),
              "no pixel off the grouped faces takes the texture (%d)" % stray)
        slope = tilt(bound, ("blue", "red"), ("yellow",), band=True)
        check(tilted(slope), "bound, the textured faces keep the Xform's %g degree turn (|dx/dy| %r)"
              % (TURN_DEGREES, slope))
        check(not prop("natronGeoLayerStaged", False), "binding under a transformed parent stages no natrongeo layer")
        check_notices("binding under a transformed parent")
        shot("m878-parent-bound-group.png")

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        require(to_geo.connectInput(0, reader), "connect USDToGeo to the USDRead")
        require(wrangle.connectInput(0, to_geo), "connect the GeoWrangle to USDToGeo")
        require(group.connectInput(0, wrangle), "connect the GeoGroup to the GeoWrangle")
        require(flatten.connectInput(0, group), "connect GeoUVFlatten to the GeoGroup")
        require(paint.connectInput(0, flatten), "connect GeoTexturePaint's Geometry input to GeoUVFlatten")
        require(viewer.connectInput(0, flatten), "connect the Viewer to GeoUVFlatten")
        colour = paint.getParam("strokeColorButton")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the grid (%r)" % (prop("natronSceneError"),))
        for node in (to_geo, wrangle, group, flatten):
            message = node.getPersistentMessage()
            check(not message, "%s reports no error (%r)" % (node.getPluginID(), message))
        ok = yield from top_view()
        check(ok, "the view is in the top view, its ground grid hidden")

        yield from base_section()
        yield from bind_section()
        yield from bake_section()
        yield from rebind_section()
        yield from transformed_parent_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
