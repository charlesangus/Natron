"""GeoEdit component transforms: rotate, scale, transform spaces, soft radius and Peak, dragged
on the 3D view's component handles.

Graph: GeoPrimitive Cube (cube, one division per side, size 1) -> GeoEdit Edit -> Viewer1, then
Cube and Cube -> GeoTransform Shift (translate 3 0 0) -> GeoMerge Merge -> Edit for two separate
cubes. The view is put in the front orthographic view (Z) and framed (A); the top view (C) for
Peak, whose handle lies along Z.

Handles are read from natronSceneTransformHandles (handle, x, y; handle = kind * 3 + axis, kind 0
translate, 1 rotate, 2 scale; 13 the Peak handle). Edit's edits are decoded from its edits knob
("<version>;<points> <primitives>;p <point> <dx> <dy> <dz>;..."), as there is no Python access to
the geometry shown.

Checks:
  - Points picked on the cube get handles, and a drag on them writes edits (the handles can be
    manipulated);
  - R, rotate about Z: every point moves in the XY plane and the points' centre stays put;
  - E, scale along X: only X offsets, of one size, summing to zero (about the centre);
  - Peak: each corner moves along its computed normal, outward from the centre;
  - Selection Centre pivot: one picked corner puts the handle on that corner
    (natronSceneTransformFrame, origin first);
  - soft radius: one picked corner moves with its neighbours, which move less;
  - Local Space, one picked corner: the handle's Z axis (natronSceneTransformFrame, origin then
    X, Y and Z) points along the corner's normal, out of the cube; World Space puts it back on
    world Z;
  - the Space menu is Edit's Transform Space: choosing Local sets Local Frame and World sets
    Global, setting the knob checks the matching Space, Local Frame by Connectivity shows as
    Local and keeps its value when Local is chosen, and Parent is greyed out;
  - By Connectivity, two cubes scaled along X: each cube keeps its own centre;
  - the drawn points change after each drag.

Mouse and key events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
PICK_TIMEOUT_S = 3.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
DEFAULT_NAVIGATION_PRESET = 0
TRANSLATE_X = 0
ROTATE_Z = 5
SCALE_X = 6
PEAK = 13
SPACE_GLOBAL = 0
SPACE_LOCAL_FRAME = 1
SPACE_BY_CONNECTIVITY = 2
CUBE_POINTS = 8
CUBE_HALF = 0.5
TOL = 1e-4

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QAction, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(DEFAULT_NAVIGATION_PRESET)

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
    shift.getParam("translate").set(3.0, 0.0, 0.0)
    merge = make("GeoMerge", "Merge", 100, 200)
    edit = make("GeoEdit", "Edit", 0, 300)
    require(edit.connectInput(0, cube), "connect Edit to Cube")
    edits = edit.getParam("edits")
    space = edit.getParam("transformSpace")
    soft_radius = edit.getParam("softRadius")
    require(edits is not None and space is not None and soft_radius is not None,
            "Edit has edits, transformSpace and softRadius parameters")
    for name in ("localFrameMethod", "falloff"):
        check(edit.getParam(name) is not None, "Edit has a %s parameter" % name)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 420)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def count():
        return int(prop("natronGeoSelectionCount", 0))

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def framebuffer():
        v = view()
        image = v.grab().toImage()
        if image.isNull():
            origin = v.mapToGlobal(QPoint(0, 0))
            image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), v.width(), v.height()).toImage()
        return image

    def differs(a, b, step=2):
        if a.size() != b.size():
            return True
        for y in range(0, a.height(), step):
            for x in range(0, a.width(), step):
                if a.pixel(x, y) != b.pixel(x, y):
                    return True
        return False

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))), button, buttons, modifiers))

    def click(pos, modifiers=Qt.NoModifier):
        v = view()
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def drag(start, end, steps=10, before_release=None):
        v = view()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
            QApplication.processEvents()
        if before_release is not None:
            before_release()
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def handle_drag(what, start, end, before_release=None):
        """A drag from a handle, noting where it pressed and what the view dragged: the
        natronSceneDraggedHandle left by the last move is -1 when the drag missed or was dropped."""
        drawn = sorted((h, round(p.x(), 1), round(p.y(), 1)) for h, p in handles().items())
        drag(start, end, before_release=before_release)
        report("NOTE %s: pressed %.1f,%.1f; handles %r; dragged handle %r"
               % (what, start.x(), start.y(), drawn, prop("natronSceneDraggedHandle")))

    def key(k, modifiers=Qt.NoModifier):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def tool_key(k, name):
        key(k)
        return ("until", lambda: prop("natronSceneTransformTool") == name, PICK_TIMEOUT_S)

    def offsets():
        """The point offsets in Edit's edits, by point number."""
        out = {}
        for record in str(edits.getValue()).split(";")[2:]:
            words = record.split()
            if len(words) == 5 and words[0] == "p":
                out[int(words[1])] = [float(w) for w in words[2:]]
        return out

    def total(values):
        return [sum(v[i] for v in values) for i in range(3)]

    def small(v, tol=TOL):
        return all(abs(x) <= tol for x in v)

    def whole_view():
        v = view()
        return QPoint(3, 3), QPoint(v.width() - 4, v.height() - 4)

    def marquee_all(want=None):
        """A marquee over the whole view; with want, waits for exactly that many picked points,
        as a selection left from an earlier pick would satisfy a looser wait."""
        start, end = whole_view()
        drag(start, end)
        if want is None:
            return ("until", lambda: count() >= 1, PICK_TIMEOUT_S)
        return ("until", lambda: count() == want, PICK_TIMEOUT_S)

    def square_centre():
        """The cube's square in the front view: its centre, and its right and top extents."""
        image = framebuffer()
        background = image.pixel(2, 2)
        cy = image.height() // 2
        cx = image.width() // 2
        right = cx
        for x in range(cx, image.width() - 2):
            if image.pixel(x, cy - 3) != background:
                right = x
        top = cy
        for y in range(cy, 1, -1):
            if image.pixel(cx + 3, y) != background:
                top = y
        return QPoint(cx, cy), right - cx, cy - top

    def reset_edits():
        edits.setValue("")
        return wait_scene("clearing the edits")

    def wait_scene(what):
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene is drawn again after %s (%r)" % (what, prop("natronSceneError")))
        yield settle()
        return ok

    def frame_origin():
        value = prop("natronSceneTransformFrame")
        return [float(x) for x in value[:3]] if value and len(value) >= 3 else None

    def frame_axis(axis):
        value = prop("natronSceneTransformFrame")
        f = [float(x) for x in value] if value else []
        if len(f) != 12:
            return None
        a = f[3 + 3 * axis:6 + 3 * axis]
        length = math.sqrt(sum(c * c for c in a)) or 1.0
        return [c / length for c in a]

    def near_axis(a, b, tol=1e-3):
        return a is not None and all(abs(x - y) <= tol for x, y in zip(a, b))

    held = []

    def space_action(name):
        v = view()
        found = [a for a in v.findChildren(QAction) if a.objectName() == name] if v is not None else []
        held.extend(found[:1])
        return found[0] if found else None

    def wait_handles(want):
        return ("until", lambda: all(h in handles() for h in want), PICK_TIMEOUT_S)

    def steps():
        require(viewer.connectInput(0, edit), "connect the Viewer to Edit")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the cube (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_Z)
        yield ("until", lambda: prop("natronSceneViewMode") == "front", PICK_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()
        key(Qt.Key_F9)
        ok = yield ("until", lambda: prop("natronGeoPickMode") == "points", PICK_TIMEOUT_S)
        require(ok, "F9 switches to Points mode")
        yield settle()
        centre, half_w, half_h = square_centre()
        report("NOTE cube square centre %d,%d half %dx%d" % (centre.x(), centre.y(), half_w, half_h))

        section("The handles can be dragged")
        ok = yield marquee_all()
        require(ok, "a marquee selects the cube's points (%d)" % count())
        report("NOTE picked %d points" % count())
        ok = yield tool_key(Qt.Key_T, "translate")
        require(ok, "T picks the Translate tool")
        ok = yield wait_handles([TRANSLATE_X, PEAK])
        require(ok, "picked points get the translate arrows and the Peak handle (%r)" % sorted(handles()))
        before = framebuffer()
        start = handles()[TRANSLATE_X]
        handle_drag("X arrow", start, start + QPointF(60.0, 0.0))
        yield from wait_scene("the X arrow drag")
        moved = offsets()
        check(len(moved) == count() and all(o[0] > TOL and small(o[1:]) for o in moved.values()),
              "the X arrow drag moves each picked point along X (%r)" % (moved,))
        check(differs(before, framebuffer()), "the cube is drawn moved")
        yield from reset_edits()

        section("Rotate")
        ok = yield tool_key(Qt.Key_R, "rotate")
        require(ok, "R picks the Rotate tool")
        ok = yield wait_handles([ROTATE_Z])
        require(ok, "the Rotate tool draws the Z ring (%r)" % sorted(handles()))
        ring = handles()[ROTATE_Z]
        radial = ring - QPointF(centre)
        length = math.hypot(radial.x(), radial.y())
        require(length > 1.0, "the Z ring is off the centre")
        tangent = QPointF(-radial.y() / length, radial.x() / length) * 40.0
        before = framebuffer()
        handle_drag("Z ring", ring, ring + tangent)
        yield from wait_scene("the Z ring drag")
        turned = offsets()
        report("NOTE rotate offsets %r" % (turned,))
        check(any(not small(o) for o in turned.values()), "the Z ring drag writes edits")
        check(all(abs(o[2]) <= TOL for o in turned.values()), "a turn about Z moves the points in the XY plane")
        if len(turned) == CUBE_POINTS:
            check(small(total(turned.values()), 1e-3), "the turn is about the points' centre (%r)" % (total(turned.values()),))
        check(differs(before, framebuffer()), "the cube is drawn turned")
        shot("m605-rotate.png")
        yield from reset_edits()

        section("Scale")
        ok = yield tool_key(Qt.Key_E, "scale")
        require(ok, "E picks the Scale tool")
        ok = yield wait_handles([SCALE_X])
        require(ok, "the Scale tool draws the X box (%r)" % sorted(handles()))
        box = handles()[SCALE_X]
        handle_drag("X box", box, box + QPointF(40.0, 0.0))
        yield from wait_scene("the X box drag")
        stretched = offsets()
        report("NOTE scale offsets %r" % (stretched,))
        sizes = [abs(o[0]) for o in stretched.values()]
        check(stretched and all(small(o[1:]) for o in stretched.values()) and min(sizes) > TOL,
              "a stretch along X moves the points along X only")
        check(stretched and max(sizes) - min(sizes) <= 1e-3, "every corner moves the same distance (%r)" % (sizes,))
        if len(stretched) == CUBE_POINTS:
            check(small(total(stretched.values()), 1e-3), "the stretch is about the points' centre")
        shot("m605-scale.png")
        yield from reset_edits()

        section("Peak")
        # Seen from the front, the Peak handle sits on the centre: it lies along Z.
        key(Qt.Key_C)
        yield ("until", lambda: prop("natronSceneViewMode") == "top", PICK_TIMEOUT_S)
        yield settle()
        ok = yield wait_handles([PEAK])
        require(ok, "the Peak handle is drawn with the Scale tool too")
        peak = handles()[PEAK]
        v = view()
        outward = peak - QPointF(v.width() / 2.0, v.height() / 2.0)
        length = math.hypot(outward.x(), outward.y())
        require(length > 1.0, "the Peak handle is off the centre in the top view")
        handle_drag("Peak", peak, peak + outward * (30.0 / length))
        yield from wait_scene("the Peak drag")
        raised = offsets()
        report("NOTE peak offsets %r" % (raised,))
        check(any(not small(o) for o in raised.values()), "the Peak drag writes edits")
        check(all(abs(abs(o[0]) - abs(o[1])) <= 1e-3 and abs(abs(o[1]) - abs(o[2])) <= 1e-3 for o in raised.values()),
              "each corner moves along its diagonal normal")
        if len(raised) == CUBE_POINTS:
            check(small(total(raised.values()), 1e-3), "the corners move outward evenly")
        yield from reset_edits()
        key(Qt.Key_Z)
        yield ("until", lambda: prop("natronSceneViewMode") == "front", PICK_TIMEOUT_S)
        yield settle()

        section("Soft radius")
        soft_radius.setValue(2.0)
        ok = yield tool_key(Qt.Key_T, "translate")
        require(ok, "T picks the Translate tool")
        corner = centre + QPoint(half_w, -half_h)
        picked = False
        for d in (0, 3, -3, 6):
            click(corner + QPoint(d, -d))
            ok = yield ("until", lambda: count() == 1, PICK_TIMEOUT_S)
            if ok:
                picked = True
                break
        if check(picked, "a click on the cube's corner picks one point"):
            ok = yield wait_handles([TRANSLATE_X])
            require(ok, "the picked point has the translate arrows")
            check(prop("natronSceneTransformPivot") == "selectionCentre", "the pivot is Selection Centre (%r)" % (prop("natronSceneTransformPivot"),))
            yield ("until", lambda: frame_origin() is not None
                   and all(abs(abs(c) - CUBE_HALF) <= TOL for c in frame_origin()), PICK_TIMEOUT_S)
            at = frame_origin()
            check(at is not None and all(abs(abs(c) - CUBE_HALF) <= TOL for c in at),
                  "the handle sits on the picked corner (%r)" % (at,))
            start = handles()[TRANSLATE_X]
            handle_drag("soft X arrow", start, start + QPointF(60.0, 0.0), before_release=lambda: shot("m605-soft-falloff.png"))
            yield from wait_scene("the soft drag")
            soft = offsets()
            report("NOTE soft offsets %r" % (soft,))
            moves = sorted((o[0] for o in soft.values()), reverse=True)
            check(len(moves) > 1, "the soft radius reaches past the picked point (%d moved)" % len(moves))
            check(len(moves) > 1 and moves[0] > moves[-1] > -TOL, "the points it reaches move less than the picked one")
        soft_radius.setValue(0.0)
        yield from reset_edits()

        section("Local space follows the picked corner's normal")
        picked = False
        for d in (0, 3, -3, 6):
            click(corner + QPoint(d, -d))
            ok = yield ("until", lambda: count() == 1, PICK_TIMEOUT_S)
            if ok:
                picked = True
                break
        local = space_action("local")
        world = space_action("world")
        parent = space_action("parent")
        require(local is not None and world is not None and parent is not None, "the view has World, Local and Parent Space actions")

        def shows(name):
            return lambda: prop("natronSceneTransformSpace") == name

        if check(picked, "a click on the cube's corner picks one point"):
            ok = yield wait_handles([TRANSLATE_X])
            require(ok, "the picked point has the translate arrows")
            check(prop("natronSceneTransformSpace") == "world" and world.isChecked(),
                  "a Global Edit shows World Space (%r)" % (prop("natronSceneTransformSpace"),))
            check(not parent.isEnabled(), "Parent Space is greyed out for a GeoEdit")
            yield ("until", lambda: near_axis(frame_axis(2), [0.0, 0.0, 1.0]) and frame_origin() is not None, PICK_TIMEOUT_S)
            check(near_axis(frame_axis(2), [0.0, 0.0, 1.0]), "World Space: the handle's Z is world Z (%r)" % (frame_axis(2),))
            at = frame_origin()
            local.trigger()
            ok = yield ("until", lambda: prop("natronSceneTransformSpace") == "local"
                        and not near_axis(frame_axis(2), [0.0, 0.0, 1.0]), PICK_TIMEOUT_S)
            report("NOTE local frame %r at %r" % (prop("natronSceneTransformFrame"), at))
            check(ok, "Local Space turns the handle")
            check(space.getValue() == SPACE_LOCAL_FRAME, "choosing Local sets Edit's Transform Space to Local Frame (%r)" % (space.getValue(),))
            normal = [math.copysign(1.0 / math.sqrt(3.0), c) for c in at] if at else None
            check(normal is not None and near_axis(frame_axis(2), normal),
                  "Local Space: the handle's Z is the corner's normal, out of the cube (%r, want %r)" % (frame_axis(2), normal))
            x, y, z = frame_axis(0), frame_axis(1), frame_axis(2)
            if x and y and z:
                check(abs(sum(a * b for a, b in zip(x, z))) <= 1e-3 and abs(sum(a * b for a, b in zip(y, z))) <= 1e-3,
                      "Local Space: X and Y are perpendicular to the normal")
            shot("m605-local-corner.png")
            world.trigger()
            ok = yield ("until", lambda: prop("natronSceneTransformSpace") == "world"
                        and near_axis(frame_axis(2), [0.0, 0.0, 1.0]), PICK_TIMEOUT_S)
            check(ok, "World Space puts the handle back on the world axes (%r)" % (frame_axis(2),))
            check(space.getValue() == SPACE_GLOBAL, "choosing World sets Edit's Transform Space to Global (%r)" % (space.getValue(),))
            space.setValue(SPACE_LOCAL_FRAME)
            ok = yield ("until", shows("local"), PICK_TIMEOUT_S)
            check(ok and local.isChecked(), "setting Local Frame on Edit checks Local Space (%r)" % (prop("natronSceneTransformSpace"),))
            space.setValue(SPACE_GLOBAL)
            ok = yield ("until", shows("world"), PICK_TIMEOUT_S)
            check(ok and world.isChecked(), "setting Global on Edit checks World Space (%r)" % (prop("natronSceneTransformSpace"),))

        section("By Connectivity")
        view().setProperty("natronGeoPublishBounds", True)
        require(merge.connectInput(0, cube) and merge.connectInput(1, shift), "connect Cube and Shift into Merge")
        edit.disconnectInput(0)
        require(edit.connectInput(0, merge), "connect Edit to Merge")

        def both_cubes_shown():
            bounds = prop("natronGeoBounds")
            return scene_drawn() and bool(bounds) and len(bounds) == 6 and float(bounds[3]) > 2.0

        # The view still reads as synced on the lone cube until the new graph's scene is requested,
        # and A pressed then frames that cube, leaving the shifted one's far face off screen.
        view().update()
        ok = yield ("until", both_cubes_shown, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the two cubes (%r)" % (prop("natronGeoBounds"),))
        key(Qt.Key_A)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the view frames the two cubes")
        yield settle()
        space.setValue(SPACE_BY_CONNECTIVITY)
        ok = yield marquee_all(2 * CUBE_POINTS)
        require(ok, "a marquee picks the two cubes' points (%d)" % count())
        ok = yield ("until", shows("local"), PICK_TIMEOUT_S)
        check(ok and local.isChecked(), "Local Frame by Connectivity shows as Local Space (%r)" % (prop("natronSceneTransformSpace"),))
        local.trigger()
        check(space.getValue() == SPACE_BY_CONNECTIVITY, "choosing Local keeps Local Frame by Connectivity (%r)" % (space.getValue(),))
        ok = yield tool_key(Qt.Key_E, "scale")
        require(ok, "E picks the Scale tool")
        ok = yield wait_handles([SCALE_X])
        require(ok, "the X box is drawn")
        box = handles()[SCALE_X]
        handle_drag("By Connectivity X box", box, box + QPointF(40.0, 0.0))
        yield from wait_scene("the By Connectivity drag")
        pieces = offsets()
        report("NOTE by connectivity offsets %r" % (pieces,))
        first = [o for p, o in pieces.items() if p < CUBE_POINTS]
        second = [o for p, o in pieces.items() if p >= CUBE_POINTS]
        if check(len(first) == CUBE_POINTS and len(second) == CUBE_POINTS, "both cubes' corners move"):
            check(small(total(first), 1e-3) and small(total(second), 1e-3),
                  "each cube is stretched about its own centre (%r, %r)" % (total(first), total(second)))
            check(not small(first[0]), "the stretch moves the points")
        shot("m605-by-connectivity.png")
        space.setValue(SPACE_GLOBAL)

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
