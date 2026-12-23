"""Snapping drags of geometry onto other drawn geometry: a GeoEdit point dragged by its X arrow onto
a mesh point of a second cube with the Vertex target, and a picked face moved by a geometry node's
handle (Always Edit) onto the second cube's surface with the Surface target.

Graph: GeoPrimitive Cube (cube, one division per side, size 1) and Cube -> GeoTransform Shift
(translate 3 0 0) -> GeoMerge Merge -> GeoEdit Edit, so two cubes side by side, at X 0 and X 3.
The view is put in the front orthographic view (Z) and framed (A).

Handles are read from natronSceneTransformHandles (handle, x, y; handle = kind * 3 + axis, kind 0
translate), what a move landed on from natronSceneSnapMarker (kind, world point, normal), and
world points are put on screen through natronSceneDrawnView. Edit's edits are decoded from its
edits knob ("<version>;<points> <primitives>;p <point> <dx> <dy> <dz>;...").

Checks:
  - Vertex: one picked corner of the left cube, (0.5, 0.5, 0.5), dragged by the X arrow to the
    right cube's corner lands on it: the move is marked as a vertex and the point's offset is
    exactly (2, 0, 0), though the faces using the point are drawn moving with it;
  - Surface: the left cube's front face, picked in Primitives mode and dragged by the X arrow of
    the handle Always Edit draws, onto the right cube's front face, lands on its surface: the
    move is marked as a surface, and the GeoTransform made moves the face along X only, by
    exactly the hit point's X, which puts the face's bounds bottom at the hit on the arrow's axis.

Writes m785-geometry-vertex.png and m785-geometry-surface.png to $NATRON_GUI_TEST_OUT.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
PICK_TIMEOUT_S = 3.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
DEFAULT_NAVIGATION_PRESET = 0
OWNER = 0
ALWAYS_EDIT = 2
TARGET_SURFACE = 1
TARGET_VERTEX = 2
CONTACT_BOUNDS_BOTTOM = 0
UP_Y = 1
TRANSLATE_X = 0
SHIFT_X = 3.0
TOL = 1e-4
DRAG_STEPS = 12

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    settings = NatronEngine.natron.getSettings()

    def preference(name):
        param = settings.getParam(name)
        require(param is not None, "Preferences have a %s parameter" % name)
        return param

    navigation = preference("viewer3DNavigation")
    transform_target = preference("viewer3DTransformTarget")
    snap = preference("viewer3DSnap")
    snap_target = preference("viewer3DSnapTarget")
    snap_align = preference("viewer3DSnapAlignToNormal")
    snap_up = preference("viewer3DSnapUpAxis")
    snap_contact = preference("viewer3DSnapContact")
    originals = [(p, p.getValue()) for p in (navigation, transform_target, snap, snap_target, snap_align, snap_up, snap_contact)]
    navigation.setValue(DEFAULT_NAVIGATION_PRESET)
    transform_target.setValue(OWNER)
    snap.setValue(True)
    snap_target.setValue(0)
    snap_align.setValue(False)
    snap_up.setValue(UP_Y)
    snap_contact.setValue(CONTACT_BOUNDS_BOTTOM)

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(2)
    cube.getParam("cubeSubdivisions").set(1, 1, 1)
    shift = make("GeoTransform", "Shift", 200, 100)
    require(shift.connectInput(0, cube), "connect Shift to Cube")
    shift.getParam("translate").set(SHIFT_X, 0.0, 0.0)
    merge = make("GeoMerge", "Merge", 100, 200)
    require(merge.connectInput(0, cube) and merge.connectInput(1, shift), "connect Cube and Shift into Merge")
    edit = make("GeoEdit", "Edit", 0, 300)
    require(edit.connectInput(0, merge), "connect Edit to Merge")
    edits = edit.getParam("edits")
    require(edits is not None, "Edit has an edits parameter")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 420)

    _held = []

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

    def count():
        return int(prop("natronGeoSelectionCount", 0))

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def marker():
        value = prop("natronSceneSnapMarker")
        if not value or len(value) != 7:
            return None
        return str(value[0]), [float(x) for x in value[1:4]], [float(x) for x in value[4:7]]

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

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

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def wait_scene(what):
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene is drawn again after %s (%r)" % (what, prop("natronSceneError")))
        yield settle()
        return ok

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))), button, buttons, modifiers))

    def click(pos):
        v = view()
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def press_and_move(start, end):
        v = view()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / DRAG_STEPS), Qt.NoButton, Qt.LeftButton)
            QApplication.processEvents()

    def release(end):
        v = view()
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def key(k):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

    def offsets():
        """The point offsets in Edit's edits, by point number."""
        out = {}
        for record in str(edits.getValue()).split(";")[2:]:
            words = record.split()
            if len(words) == 5 and words[0] == "p":
                out[int(words[1])] = [float(w) for w in words[2:]]
        return out

    def near(a, b, tol=TOL):
        return a is not None and len(a) == len(b) and all(abs(x - y) <= tol for x, y in zip(a, b))

    def geo_transforms():
        return [n for n in app.getChildren() if n.getPluginID() == "GeoTransform"]

    def view_input(node, label):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + label)

    def pick_one(world, what):
        """Clicks near where world is drawn until exactly one component is picked."""
        at = on_screen(world)
        require(at is not None, "%s is on screen" % what)
        for d in (0, 3, -3, 6):
            click(at.toPoint() + QPoint(-d, d))
            ok = yield ("until", lambda: count() == 1, PICK_TIMEOUT_S)
            if ok:
                return True
        return False

    def drag_onto(world, kind, picture):
        """Drags the X arrow until the pointer is over world, then waits for the move to land on
        kind and for the scene to be drawn before the picture, and releases."""
        ok = yield ("until", lambda: TRANSLATE_X in handles(), PICK_TIMEOUT_S)
        require(ok, "the X arrow is drawn (%r)" % (sorted(handles()),))
        start = handles()[TRANSLATE_X]
        end = on_screen(world)
        require(end is not None, "the target is on screen")
        press_and_move(start, end)
        ok = yield ("until", lambda: marker() is not None and marker()[0] == kind, POLL_TIMEOUT_S)
        check(ok, "the move lands on a %s (%r)" % (kind, marker()))
        landed = marker()
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        shot(picture)
        release(end)
        yield from wait_scene("the %s snap drop" % kind)
        return landed

    def steps():
        view_input(edit, "Edit")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the cubes (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_Z)
        yield ("until", lambda: prop("natronSceneViewMode") == "front", PICK_TIMEOUT_S)
        key(Qt.Key_A)
        ok = yield ("until", lambda: drawn_view() is not None, POLL_TIMEOUT_S)
        require(ok, "the view publishes its drawn view")
        yield settle()

        section("GeoEdit point onto a vertex")
        transform_target.setValue(OWNER)
        snap_target.setValue(TARGET_VERTEX)
        key(Qt.Key_F9)
        ok = yield ("until", lambda: prop("natronGeoPickMode") == "points", PICK_TIMEOUT_S)
        require(ok, "F9 switches to Points mode")
        yield settle()
        picked = yield from pick_one((0.5, 0.5, 0.5), "the left cube's corner")
        require(picked, "a click on the left cube's corner picks one point (%d)" % count())
        key(Qt.Key_T)
        ok = yield ("until", lambda: prop("natronSceneTransformTool") == "translate", PICK_TIMEOUT_S)
        require(ok, "T picks the Translate tool")
        landed = yield from drag_onto((SHIFT_X - 0.5, 0.5, 0.5), "vertex", "m785-geometry-vertex.png")
        moved = offsets()
        report("NOTE vertex marker %r, offsets %r" % (landed, moved))
        if landed is not None:
            check(near(landed[1][0:2], [SHIFT_X - 0.5, 0.5]), "the vertex marker is on the right cube's corner (%r)" % (landed[1],))
        check(len(moved) == 1 and all(near(o, [SHIFT_X - 1.0, 0.0, 0.0]) for o in moved.values()),
              "the picked point lands exactly on the right cube's corner (%r)" % (moved,))
        edits.setValue("")
        yield from wait_scene("clearing the edits")

        section("A geometry node's handle onto a surface")
        transform_target.setValue(ALWAYS_EDIT)
        snap_target.setValue(TARGET_SURFACE)
        view_input(merge, "Merge")
        yield from wait_scene("viewing Merge")
        key(Qt.Key_F11)
        ok = yield ("until", lambda: prop("natronGeoPickMode") == "primitives", PICK_TIMEOUT_S)
        require(ok, "F11 switches to Primitives mode")
        yield settle()
        picked = yield from pick_one((0.0, 0.0, 0.5), "the left cube's front face")
        require(picked, "a click on the left cube's front face picks it (%d)" % count())
        key(Qt.Key_T)
        ok = yield ("until", lambda: prop("natronSceneTransformTool") == "translate", PICK_TIMEOUT_S)
        require(ok, "T picks the Translate tool")
        before = set(n.getScriptName() for n in geo_transforms())
        landed = yield from drag_onto((SHIFT_X, 0.0, 0.5), "surface", "m785-geometry-surface.png")
        made = [n for n in geo_transforms() if n.getScriptName() not in before]
        report("NOTE surface marker %r, made %r" % (landed, [n.getScriptName() for n in made]))
        # The surface is hit under one pixel, so where on the face is only as exact as a pixel.
        a, b = on_screen((0.0, 0.0, 0.5)), on_screen((1.0, 0.0, 0.5))
        pixel = 1.0 / max(1e-6, abs(b.x() - a.x())) if a is not None and b is not None else 0.05
        if landed is not None:
            check(near(landed[1][0:2], [SHIFT_X, 0.0], 2.0 * pixel) and abs(landed[1][2] - 0.5) <= 1e-3,
                  "the surface marker is on the right cube's front face (%r)" % (landed[1],))
            check(landed[2][2] > 0.99, "with the face's normal (%r)" % (landed[2],))
        check(len(made) == 1, "the drop makes one GeoTransform (%r)" % ([n.getScriptName() for n in made],))
        if made and landed is not None:
            translate = [made[0].getParam("translate").getValue(i) for i in range(3)]
            check(near(translate, [landed[1][0], 0.0, 0.0]),
                  "which moves the face's bounds bottom along X to where the move landed (%r, %r)" % (translate, landed[1]))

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
