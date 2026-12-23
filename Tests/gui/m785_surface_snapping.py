"""Snapping a dragged prim onto drawn geometry: the Snap menu's Surface, Vertex and Edge targets,
Align To Normal, Up Axis and Contact entries, a Surface snap that sets a box's bounds bottom on a
sphere with its Y axis along the sphere's normal, and a Vertex snap that lands it exactly on one of
the sphere's mesh points.

Graph: USDRead(m785_surface_snapping/scene.usda) into Viewer1, with the Maya navigation preset. The
scene has a polygon sphere /World/Ball (radius 2 at the origin) and a unit cube /World/Box above
and to the side of it. The box is moved through the default transform target, which inserts a
USDEditTransform after the read.

The box is dragged by a plane square of the Transform tool's handle, which only that tool draws: a
plane moves the contact onto the target itself, where an arrow would keep it on its axis. Handles
are read from natronSceneTransformHandles (handle, x, y; handle = kind * 3 + axis, kind 3 the plane
squares) and the box's frame from natronSceneTransformFrame (origin, then X, Y and Z
axes) in Local Space. What a move landed on is natronSceneSnapMarker: kind, world point, normal.
World points are put on screen through natronSceneDrawnView.

Mid-drag, before the marker shot, the drawn image must show the box where the handles are: in the
framebuffer the box's old place is cleared and the sphere under its new place is covered.

Writes m785-snap-menu.png and m785-surface-marker.png to $NATRON_GUI_TEST_OUT.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
MAYA_PRESET = 1
BALL = "/World/Ball"
BOX = "/World/Box"
RADIUS = 2.0
RINGS = 12
SEGMENTS = 24
BOX_AT = (3.5, 3.0, 0.5)
PLANE_Y = 10
TARGET_SURFACE = 1
CONTACT_BOUNDS_BOTTOM = 0
UP_Y = 1
CONTACT_TOL = 1e-3
ANGLE_TOL_DEG = 1.0
POINT_TOL = 1e-5
DRAG_STEPS = 12

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QAction, QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QWidget
    from pxr import Gf, Usd, UsdGeom, Vt

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    settings = NatronEngine.natron.getSettings()

    def preference(name):
        param = settings.getParam(name)
        require(param is not None, "Preferences have a %s parameter" % name)
        return param

    navigation = preference("viewer3DNavigation")
    handle_size = preference("viewer3DHandleSize")
    snap = preference("viewer3DSnap")
    snap_target = preference("viewer3DSnapTarget")
    snap_align = preference("viewer3DSnapAlignToNormal")
    snap_up = preference("viewer3DSnapUpAxis")
    snap_contact = preference("viewer3DSnapContact")
    originals = [(p, p.getValue()) for p in (navigation, handle_size, snap, snap_target, snap_align, snap_up, snap_contact)]
    navigation.setValue(MAYA_PRESET)
    handle_size.setValue(1.0)
    snap.setValue(False)
    snap_target.setValue(0)
    snap_align.setValue(False)
    snap_up.setValue(UP_Y)
    snap_contact.setValue(CONTACT_BOUNDS_BOTTOM)

    def sphere_mesh():
        """A UV sphere of RADIUS: its points, face counts and indices, wound outward."""
        points = [(0.0, RADIUS, 0.0)]
        for i in range(1, RINGS):
            theta = math.pi * i / RINGS
            for j in range(SEGMENTS):
                phi = 2.0 * math.pi * j / SEGMENTS
                points.append((RADIUS * math.sin(theta) * math.cos(phi), RADIUS * math.cos(theta),
                               RADIUS * math.sin(theta) * math.sin(phi)))
        points.append((0.0, -RADIUS, 0.0))
        bottom = len(points) - 1

        def ring(i, j):
            return 1 + (i - 1) * SEGMENTS + (j % SEGMENTS)

        counts, indices = [], []
        for j in range(SEGMENTS):
            counts.append(3)
            indices += [0, ring(1, j + 1), ring(1, j)]
        for i in range(1, RINGS - 1):
            for j in range(SEGMENTS):
                counts.append(4)
                indices += [ring(i, j), ring(i, j + 1), ring(i + 1, j + 1), ring(i + 1, j)]
        for j in range(SEGMENTS):
            counts.append(3)
            indices += [bottom, ring(RINGS - 1, j), ring(RINGS - 1, j + 1)]
        return points, counts, indices

    ball_points, ball_counts, ball_indices = sphere_mesh()
    fixture_dir = os.path.realpath(os.path.join(OUT, "m785_surface_snapping"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "scene.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    ball = UsdGeom.Mesh.Define(stage, BALL)
    ball.CreatePointsAttr(Vt.Vec3fArray([Gf.Vec3f(*p) for p in ball_points]))
    ball.CreateFaceVertexCountsAttr(Vt.IntArray(ball_counts))
    ball.CreateFaceVertexIndicesAttr(Vt.IntArray(ball_indices))
    ball.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
    ball.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.3, 0.5, 0.8)]))
    box = UsdGeom.Cube.Define(stage, BOX)
    box.CreateSizeAttr(1.0)
    box.AddTranslateOp().Set(Gf.Vec3d(*BOX_AT))
    box.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.9, 0.4, 0.1)]))
    stage.GetRootLayer().Save()
    stage = None

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    viewer.setPosition(0, 300)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def control(name):
        bars = [w for w in QApplication.allWidgets() if w.objectName() == "sceneToolBar" and w.isVisible()]
        if not bars:
            return None
        hold(bars[0])
        found = [w for w in bars[0].findChildren(QWidget) if w.objectName() == name]
        return hold(found[0]) if found else None

    def view_action(name):
        v = view()
        found = [a for a in v.findChildren(QAction) if a.objectName() == name] if v is not None else []
        return hold(found[0]) if found else None

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def frame():
        value = prop("natronSceneTransformFrame")
        return [float(x) for x in value] if value and len(value) == 12 else []

    def marker():
        value = prop("natronSceneSnapMarker")
        if not value or len(value) != 7:
            return None
        return str(value[0]), [float(x) for x in value[1:4]], [float(x) for x in value[4:7]]

    def drawn_view():
        value = prop("natronSceneDrawnView")
        drawn = [float(x) for x in value] if value else []
        return drawn if len(drawn) == 19 else None

    def on_screen(world):
        """Where the drawn view puts a world point, in widget pixels; None behind the eye."""
        drawn = drawn_view()
        if drawn is None:
            return None
        m, width, height, dpr = drawn[:16], drawn[16], drawn[17], drawn[18]
        p = list(world) + [1.0]
        clip = [sum(p[r] * m[r * 4 + c] for r in range(4)) for c in range(4)]
        if clip[3] <= 0.0:
            return None
        return QPointF((clip[0] / clip[3] + 1.0) * 0.5 * width / dpr, (1.0 - clip[1] / clip[3]) * 0.5 * height / dpr)

    def eye():
        """The drawn view's eye: the world point its clip x, y and w all vanish at."""
        drawn = drawn_view()
        if drawn is None:
            return None
        m = drawn[:16]
        rows = [[m[r * 4 + c] for r in range(3)] for c in (0, 1, 3)]
        rhs = [-m[12 + c] for c in (0, 1, 3)]

        def det(a):
            return (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
                    + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))

        d = det(rows)
        if abs(d) < 1e-12:
            return None
        out = []
        for k in range(3):
            swapped = [[rhs[r] if c == k else rows[r][c] for c in range(3)] for r in range(3)]
            out.append(det(swapped) / d)
        return out

    def sub(a, b):
        return [x - y for x, y in zip(a, b)]

    def dot(a, b):
        return sum(x * y for x, y in zip(a, b))

    def length(a):
        return math.sqrt(dot(a, a))

    def unit(a):
        n = length(a)
        return [x / n for x in a] if n > 0.0 else [0.0, 0.0, 0.0]

    def facing(p, normal):
        """How squarely a point with this outward normal faces the eye, -1 to 1."""
        e = eye()
        return dot(unit(normal), unit(sub(e, p))) if e is not None else -1.0

    def contact():
        """The box's bounds bottom along its own Y: its centre less half its unit size."""
        f = frame()
        if not f:
            return None, None
        y = unit(f[6:9])
        return [o - 0.5 * c for o, c in zip(f[0:3], y)], y

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, modifiers))

    def click(v, pos):
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def send_key(v, k):
        QApplication.sendEvent(v, QKeyEvent(QEvent.KeyPress, k, Qt.NoModifier))
        QApplication.sendEvent(v, QKeyEvent(QEvent.KeyRelease, k, Qt.NoModifier))
        QApplication.processEvents()

    def press_and_move(v, start, end):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / DRAG_STEPS), Qt.NoButton, Qt.LeftButton)
        QApplication.processEvents()

    def release(v, end):
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def wait_scene(what):
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene is drawn again within %ds after %s (%r)" % (POLL_TIMEOUT_S, what, prop("natronSceneError")))
        yield settle()
        return ok

    def framebuffer():
        v = view()
        image = v.grab().toImage()
        if image.isNull():
            origin = v.mapToGlobal(QPoint(0, 0))
            image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), v.width(), v.height()).toImage()
        return image

    def box_rect(f):
        """The screen rectangle of the unit box with frame f, shrunk about its middle to where the
        box's silhouette surely covers it, and the whole rectangle."""
        corners = []
        for sx in (-0.5, 0.5):
            for sy in (-0.5, 0.5):
                for sz in (-0.5, 0.5):
                    world = [f[i] + sx * unit(f[3:6])[i] + sy * unit(f[6:9])[i] + sz * unit(f[9:12])[i] for i in range(3)]
                    p = on_screen(world)
                    if p is None:
                        return None, None
                    corners.append(p)
        xs, ys = [p.x() for p in corners], [p.y() for p in corners]
        whole = (min(xs), min(ys), max(xs), max(ys))
        cx, cy = 0.5 * (whole[0] + whole[2]), 0.5 * (whole[1] + whole[3])
        hw, hh = 0.3 * (whole[2] - whole[0]), 0.3 * (whole[3] - whole[1])
        return (cx - hw, cy - hh, cx + hw, cy + hh), whole

    def inside(rect, x, y):
        return rect[0] <= x <= rect[2] and rect[1] <= y <= rect[3]

    def rect_pixels(image, rect, skip=None):
        """The pixels of image in a widget rectangle, outside skip, as (x, y, (r, g, b))."""
        scale = float(image.width()) / max(1, view().width())
        out = []
        y = rect[1]
        while y <= rect[3]:
            x = rect[0]
            while x <= rect[2]:
                if skip is None or not inside(skip, x, y):
                    px, py = int(x * scale), int(y * scale)
                    if 0 <= px < image.width() and 0 <= py < image.height():
                        c = image.pixelColor(px, py)
                        out.append((px, py, (c.redF(), c.greenF(), c.blueF())))
                x += 2.0
            y += 2.0
        return out

    def sphere_blue(c):
        return c[2] > 0.15 and c[2] > 1.3 * c[0] and c[2] > 1.15 * c[1]

    def preview_drawn(before, old_frame):
        """How the drawn image shows the box mid-drag: the share of its old place that changed
        since the press, and how much of the sphere under its new place it hides."""
        f, landed = frame(), marker()
        if not f or landed is None or not scene_drawn():
            return None
        # Placed from where the move landed, so that a drawn box lagging the snap is caught
        # whatever the handles publish.
        centre = [p + 0.5 * n for p, n in zip(landed[1], unit(landed[2]))]
        new_inner, new_whole = box_rect(centre + f[3:12])
        old_inner, _ = box_rect(old_frame)
        if new_inner is None or old_inner is None:
            return None
        now = framebuffer()
        old_now = rect_pixels(now, old_inner, new_whole)
        changed = sum(1 for x, y, c in old_now
                      if max(abs(a - b) for a, b in zip(c, (before.pixelColor(x, y).redF(), before.pixelColor(x, y).greenF(),
                                                            before.pixelColor(x, y).blueF()))) > 0.08)
        blue_before = sum(1 for x, y, c in rect_pixels(before, new_inner) if sphere_blue(c))
        new_now = rect_pixels(now, new_inner)
        blue_now = sum(1 for x, y, c in new_now if sphere_blue(c))
        cleared = float(changed) / len(old_now) if old_now else 1.0
        covered = float(blue_before - blue_now) / len(new_now) if new_now else 0.0
        return cleared, covered

    def plane_handle():
        pixels = handles()
        if PLANE_Y in pixels:
            return pixels[PLANE_Y]
        planes = [pixels[h] for h in sorted(pixels) if 9 <= h <= 11]
        return planes[0] if planes else None

    def surface_target(avoid):
        """A point on the sphere's upper half that faces the eye squarely, away from avoid."""
        best = None
        for a in range(10, 80, 5):
            for b in range(0, 360, 15):
                el, az = math.radians(a), math.radians(b)
                n = [math.cos(el) * math.cos(az), math.sin(el), math.cos(el) * math.sin(az)]
                p = [RADIUS * c for c in n]
                if avoid is not None and length(sub(p, avoid)) < 1.5:
                    continue
                score = facing(p, n)
                if best is None or score > best[0]:
                    best = (score, p)
        return best

    def vertex_target(avoid):
        """The mesh point that faces the eye most squarely, away from avoid."""
        best = None
        for p in ball_points[1:-1]:
            if avoid is not None and length(sub(p, avoid)) < 1.5:
                continue
            score = facing(p, p)
            if best is None or score > best[0]:
                best = (score, list(p))
        return best

    def nearest_point(p):
        return min(length(sub(p, q)) for q in ball_points)

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the read")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))
        report("NOTE scene view %dx%d" % (v.width(), v.height()))
        free_before = prop("natronSceneFreeCamera")
        send_key(v, Qt.Key_A)
        framed = yield ("until", lambda: drawn_view() is not None and prop("natronSceneFreeCamera") != free_before, POLL_TIMEOUT_S)
        report("NOTE A moved the camera: %r" % (framed,))
        ok = yield ("until", lambda: drawn_view() is not None, POLL_TIMEOUT_S)
        require(ok, "the view publishes its drawn view")
        yield settle()

        section("The Snap menu")
        button = control("sceneToolSnap")
        require(button is not None, "the left bar has a snap button")
        menu = hold(button.menu())
        require(menu is not None, "the snap button has its menu")
        menu.aboutToShow.emit()
        names = [a.objectName() for a in menu.actions()]
        report("NOTE snap menu %r" % (names,))
        for wanted in ("snapSurface", "snapVertex", "snapEdge", "snapAlignToNormal", "snapUpAxis", "snapContact"):
            check(wanted in names, "the snap menu has %s" % wanted)
        labels = dict((a.objectName(), a.text().replace("&", "")) for a in menu.actions())
        for name, label in (("snapSurface", "Surface"), ("snapVertex", "Vertex"), ("snapEdge", "Edge"),
                            ("snapAlignToNormal", "Align To Normal"), ("snapUpAxis", "Up Axis"), ("snapContact", "Contact")):
            check(labels.get(name) == label, "%s reads %r (%r)" % (name, label, labels.get(name)))
        check(snap_target.getDefaultValue() == 0, "the snap target defaults to none (%r)" % (snap_target.getDefaultValue(),))
        check(snap_up.getDefaultValue() == UP_Y, "the up axis defaults to Y (%r)" % (snap_up.getDefaultValue(),))
        check(snap_contact.getDefaultValue() == CONTACT_BOUNDS_BOTTOM,
              "the contact defaults to Bounds Bottom (%r)" % (snap_contact.getDefaultValue(),))
        surface = view_action("snapSurface")
        align = view_action("snapAlignToNormal")
        require(surface is not None and align is not None, "the view has the Surface and Align To Normal actions")
        surface.trigger()
        if not align.isChecked():
            align.trigger()
        QApplication.processEvents()
        check(snap_target.getValue() == TARGET_SURFACE and prop("natronSceneSnapTarget") == "surface",
              "Surface sets the snap target (%r, %r)" % (snap_target.getValue(), prop("natronSceneSnapTarget")))
        check(bool(snap_align.getValue()) and bool(prop("natronSceneSnapAlignToNormal")), "Align To Normal turns aligning on")
        check(prop("natronSceneSnapContact") == "boundsBottom", "the contact is Bounds Bottom (%r)" % (prop("natronSceneSnapContact"),))
        menu.aboutToShow.emit()
        menu.popup(button.mapToGlobal(QPoint(button.width(), 0)))
        ok = yield ("until", lambda: menu.isVisible(), POLL_TIMEOUT_S)
        check(ok, "the snap menu opens")
        yield settle()
        shot("m785-snap-menu.png")
        menu.close()
        yield settle()
        snap.setValue(True)
        yield settle()

        section("Surface snap with Align To Normal")
        centre = on_screen(BOX_AT)
        require(centre is not None, "the box is in front of the eye")
        click(v, centre.toPoint())
        require(selection() == [BOX], "a click on the box selects it (got %r)" % (selection(),))
        transform = control("sceneToolTransform")
        require(transform is not None, "the left bar has a Transform button")
        transform.click()
        ok = yield ("until", lambda: prop("natronSceneTransformTool") == "transform", POLL_TIMEOUT_S)
        require(ok, "the Transform button picks the transform tool (%r)" % (prop("natronSceneTransformTool"),))
        local = view_action("local")
        require(local is not None, "the view has the Local Space action")
        local.trigger()
        ok = yield ("until", lambda: prop("natronSceneTransformSpace") == "local", POLL_TIMEOUT_S)
        require(ok, "Local Space is the transform space (%r)" % (prop("natronSceneTransformSpace"),))
        ok = yield ("until", lambda: plane_handle() is not None and frame(), POLL_TIMEOUT_S)
        require(ok, "the transform handle draws its plane squares (%r)" % (sorted(handles()),))
        target = surface_target(None)
        require(target is not None and target[0] > 0.3, "a point on the sphere faces the eye (%r)" % (target,))
        end = on_screen(target[1])
        require(end is not None, "the sphere point is on screen")
        start = plane_handle()
        old_frame = frame()
        before = framebuffer()
        press_and_move(v, start, end)
        ok = yield ("until", lambda: marker() is not None and marker()[0] == "surface", POLL_TIMEOUT_S)
        check(ok, "the move over the sphere lands on its surface (%r)" % (marker(),))

        def preview_follows():
            seen = preview_drawn(before, old_frame)
            return seen is not None and seen[0] >= 0.5 and seen[1] >= 0.3

        ok = yield ("until", preview_follows, POLL_TIMEOUT_S)
        check(ok, "mid-drag the box is drawn where the handles are: its old place cleared and the sphere "
              "under its new place hidden (%r)" % (preview_drawn(before, old_frame),))
        shot("m785-surface-marker.png")
        landed = marker()
        release(v, end)
        yield from wait_scene("the Surface snap drop")
        ok = yield ("until", lambda: contact()[0] is not None and length(sub(contact()[0], list(BOX_AT))) > 0.5, POLL_TIMEOUT_S)
        check(ok, "the drop moves the box (%r)" % (frame(),))
        bottom, y_axis = contact()
        report("NOTE surface marker %r, box bottom %r, Y %r" % (landed, bottom, y_axis))
        if landed is not None and bottom is not None:
            point, normal = landed[1], unit(landed[2])
            check(RADIUS * math.cos(math.pi / RINGS) - 1e-3 <= length(point) <= RADIUS + 1e-3,
                  "the surface point is on the sphere (|p| = %r)" % (length(point),))
            check(dot(normal, unit(point)) > 0.9, "the surface normal points out of the sphere (%r)" % (normal,))
            gap = length(sub(bottom, point))
            check(gap <= CONTACT_TOL, "the box's bounds bottom sits on the surface point (off by %r)" % (gap,))
            angle = math.degrees(math.acos(max(-1.0, min(1.0, dot(y_axis, normal)))))
            check(angle <= ANGLE_TOL_DEG, "the box's Y axis follows the surface normal (%r degrees off)" % (angle,))
        edits = [n for n in app.getChildren() if n.getPluginID().endswith("USDEditTransform")]
        check(len(edits) >= 1, "the drop wrote a USDEditTransform (%r)" % ([n.getScriptName() for n in app.getChildren()],))

        section("Vertex snap")
        vertex = view_action("snapVertex")
        require(vertex is not None, "the view has the Vertex action")
        vertex.trigger()
        QApplication.processEvents()
        check(prop("natronSceneSnapTarget") == "vertex", "Vertex sets the snap target (%r)" % (prop("natronSceneSnapTarget"),))
        y_before = contact()[1]
        target = vertex_target(contact()[0])
        require(target is not None and target[0] > 0.3, "a mesh point faces the eye (%r)" % (target,))
        end = on_screen(target[1])
        start = plane_handle()
        require(end is not None and start is not None, "the mesh point and the plane square are on screen")
        press_and_move(v, start, end)
        ok = yield ("until", lambda: marker() is not None and marker()[0] == "vertex", POLL_TIMEOUT_S)
        check(ok, "the move over the mesh point lands on a vertex (%r)" % (marker(),))
        landed = marker()
        release(v, end)
        yield from wait_scene("the Vertex snap drop")
        if landed is not None:
            ok = yield ("until", lambda: contact()[0] is not None and length(sub(contact()[0], landed[1])) <= CONTACT_TOL,
                        POLL_TIMEOUT_S)
            bottom, y_axis = contact()
            report("NOTE vertex marker %r, box bottom %r" % (landed, bottom))
            check(nearest_point(landed[1]) <= POINT_TOL, "the vertex marker is on a mesh point (off by %r)" % (nearest_point(landed[1]),))
            check(ok, "the box's bounds bottom lands on the mesh point (%r, %r)" % (bottom, landed[1]))
            if y_before is not None and y_axis is not None:
                check(dot(y_before, y_axis) > 1.0 - 1e-6, "a Vertex snap leaves the box's turn alone (%r -> %r)" % (y_before, y_axis))

        for param, value in originals:
            param.setValue(value)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
