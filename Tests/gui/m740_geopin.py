"""GeoPin object solve in the 3D view (M740 - GeoPin Object Solve): with a GeoPin's settings panel
open the view looks through the node's camera over its plate; pins clicked onto the surface and
dragged to their plate pixels solve the geometry's transform.

Graph: GeoPrimitive (cube) into GeoPin Source, a USDCamera into Camera and a 1920x1080 Constant into
Plate; GeoPin into Viewer1. GeoPin starts at a start pose in front of the camera. Four points on
three visible faces of the cube are projected through the camera under the start pose and clicked
to add pins, then each pin is dragged to where its point projects under a known target pose. The
script checks the solved translate and rotate against the target, the solve status and RMS, the
keys on the frame, that Delete removes a pin and that Undo brings it back, and that Export Transform
adds a GeoTransform on the cube keyed with the solved transform, which one Undo removes and Redo
brings back. Last it moves the view to
the free camera, checks that the tool stops taking presses, and picks GeoPin's camera in the view
control's menu to look through it again.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m740-geopin-*.png) and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
DRAG_STEPS = 6
CUBE_HALF = 0.5
START_TRANSLATE = (0.0, 0.0, -6.0)
START_ROTATE = (20.0, 30.0, 0.0)
TARGET_TRANSLATE = (0.35, -0.25, -6.6)
TARGET_ROTATE = (28.0, 18.0, 8.0)
# On the +Z, +Y and -X faces, which face the camera under both poses, inset from the edges so
# a click never lands on an edge.
ANCHORS = (
    ((0.3, -0.3, CUBE_HALF), (0.0, 0.0, 1.0)),
    ((-0.25, 0.3, CUBE_HALF), (0.0, 0.0, 1.0)),
    ((0.2, CUBE_HALF, -0.25), (0.0, 1.0, 0.0)),
    ((-CUBE_HALF, -0.3, -0.2), (-1.0, 0.0, 0.0)),
)
TRANSLATE_TOLERANCE = 2e-3
ROTATE_TOLERANCE_DEG = 0.1
RMS_TOLERANCE_PX = 0.05
PIXEL_TOLERANCE_PX = 0.05
# Pins closer than this in the view could be grabbed in place of one another.
MIN_PIN_SEPARATION_PX = 24.0

try:
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, Qt
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    import guitest as gt
    from guitest import check, finish, menu_of, plugin_problem, report, require, run, section, shot, widgets_of

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a parameter %r" % (node.getPluginID(), name))
        return p

    cube = make("GeoPrimitive", 0, 0)
    param(cube, "type").setValue(2)
    param(cube, "cubeSize").set(2 * CUBE_HALF, 2 * CUBE_HALF, 2 * CUBE_HALF)
    camera = make("USDCamera", 200, 0)
    plate = make("Constant", 400, 0)
    param(plate, "color").set(0.18, 0.22, 0.3, 1.0)
    size = plate.getParam("size")
    if size is not None:
        size.set(1920, 1080)
    geopin = make("GeoPin", 200, 150)
    require(geopin.connectInput(0, cube), "connect the cube into GeoPin's Source")
    require(geopin.connectInput(1, camera), "connect the camera into GeoPin's Camera")
    require(geopin.connectInput(2, plate), "connect the Constant into GeoPin's Plate")
    translate = param(geopin, "translate")
    rotate = param(geopin, "rotate")
    translate.set(*START_TRANSLATE)
    rotate.set(*START_ROTATE)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(200, 300)
    pin_name = geopin.getScriptName()
    _held = [cube, camera, plate, geopin, viewer]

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
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def call(method, ret, *args):
        v = view()
        require(v is not None, "the scene view exists for %s" % method)
        typed = [Q_ARG(int, a) if isinstance(a, int) else Q_ARG(float, float(a)) for a in args]
        return QMetaObject.invokeMethod(v, method, Qt.DirectConnection, Q_RETURN_ARG(ret), *typed)

    def to_widget(px, py):
        at = call("geoPinPixelToWidget", "QVariantList", float(px), float(py))
        return (float(at[0]), float(at[1])) if at and len(at) == 2 else None

    def to_pixel(x, y):
        at = call("geoPinWidgetToPixel", "QVariantList", float(x), float(y))
        return (float(at[0]), float(at[1])) if at and len(at) == 2 else None

    def pins():
        return [dict(p) for p in (prop("natronGeoPinPins", []) or [])]

    def pin_by_id(pin_id):
        for p in pins():
            if int(p.get("id", -1)) == pin_id:
                return p
        return None

    def idle():
        return not prop("natronGeoPinBusy", True) and not prop("natronGeoPinSolving", True)

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def bar_widget(name):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        top = tabs[0].findChild(QWidget, "sceneTopBar")
        if top is None:
            return None
        hold(top)
        found = [w for w in top.findChildren(QWidget) if w.objectName() == name]
        return hold(found[0]) if found else None

    def view_menu_texts():
        c = bar_widget("sceneViewControl")
        menu = c.menu() if c is not None else None
        if menu is None:
            return []
        hold(menu)
        menu.aboutToShow.emit()
        return [a.text().replace("&", "") for a in menu.actions()]

    def pick_view(text):
        c = bar_widget("sceneViewControl")
        menu = c.menu() if c is not None else None
        require(menu is not None, "the view control has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return True
        return False

    def edit_action(prefix):
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is None or not act.text().replace("&", "").lower().startswith("edit"):
                    continue
                for a in menu.actions():
                    if a.text().replace("&", "").startswith(prefix):
                        return hold(a)
        return None

    def undo_action():
        return edit_action("Undo")

    def redo_action():
        return edit_action("Redo")

    def rotation(degrees):
        """Rotate Order XYZ: about X first, then Y, then Z, for column vectors."""
        rx, ry, rz = (math.radians(d) for d in degrees)
        cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
        mx = ((1, 0, 0), (0, cx, -sx), (0, sx, cx))
        my = ((cy, 0, sy), (0, 1, 0), (-sy, 0, cy))
        mz = ((cz, -sz, 0), (sz, cz, 0), (0, 0, 1))

        def mul(a, b):
            return tuple(tuple(sum(a[r][k] * b[k][c] for k in range(3)) for c in range(3)) for r in range(3))

        return mul(mz, mul(my, mx))

    def apply(m, v):
        return tuple(sum(m[r][c] * v[c] for c in range(3)) for r in range(3))

    def posed(local, translate_xyz, rotate_deg):
        r = apply(rotation(rotate_deg), local)
        return tuple(r[i] + translate_xyz[i] for i in range(3))

    def faces_camera(local, normal, translate_xyz, rotate_deg):
        p = posed(local, translate_xyz, rotate_deg)
        n = apply(rotation(rotate_deg), normal)
        return sum(n[i] * -p[i] for i in range(3)) > 0.0

    lens = {}

    def project(world):
        """GeoPinSolve.h's pixels for a world point, through a camera at the origin looking down -Z."""
        x, y, z = world
        require(z < 0.0, "the point %r is in front of the camera" % (world,))
        w, h = lens["width"], lens["height"]
        per_film = w / lens["aperture"]
        film_x = lens["focal"] * x / -z - lens["offsetX"]
        film_y = lens["focal"] * y / -z - lens["offsetY"]
        return (0.5 * w + film_x * per_film, 0.5 * h + film_y * per_film)

    def read_lens():
        lens["focal"] = float(param(camera, "focalLength").getValue())
        lens["aperture"] = float(param(camera, "horizontalAperture").getValue())
        lens["offsetX"] = float(param(camera, "horizontalApertureOffset").getValue())
        lens["offsetY"] = float(param(camera, "verticalApertureOffset").getValue())
        v = view()
        # widgetToPixel maps the view's top and bottom rows to the plate's top and bottom and the
        # view's middle column to the plate's middle, whatever the view's aspect.
        top = to_pixel(0.5 * v.width(), 0.0)
        bottom = to_pixel(0.5 * v.width(), float(v.height()))
        require(top is not None and bottom is not None, "the tool maps view positions to plate pixels")
        lens["width"] = 2.0 * top[0]
        lens["height"] = top[1] - bottom[1]
        report("NOTE lens focal %.4g aperture %.4g offsets (%.4g, %.4g), plate %.1f x %.1f, view %d x %d"
               % (lens["focal"], lens["aperture"], lens["offsetX"], lens["offsetY"], lens["width"], lens["height"],
                  v.width(), v.height()))
        check(abs(lens["width"] - 1920.0) < 0.5 and abs(lens["height"] - 1080.0) < 0.5,
              "the plate pixels are the Constant's 1920x1080 format (%.2f x %.2f)" % (lens["width"], lens["height"]))

    def camera_at_origin():
        for name, rest in (("translate", 0.0), ("rotate", 0.0)):
            p = camera.getParam(name)
            if p is None:
                continue
            values = [float(p.getValue(d)) for d in range(3)]
            if any(abs(v - rest) > 1e-9 for v in values):
                return False, "%s %r" % (name, values)
        return True, ""

    def distance(a, b):
        return math.hypot(a[0] - b[0], a[1] - b[1])

    def solve_section(frame):
        section("solve")
        ok = yield ("until", idle, POLL_TIMEOUT_S)
        require(ok, "the tool is idle before the pins are added")
        for local, normal in ANCHORS:
            require(faces_camera(local, normal, START_TRANSLATE, START_ROTATE),
                    "the point %r faces the camera under the start pose" % (local,))
            require(faces_camera(local, normal, TARGET_TRANSLATE, TARGET_ROTATE),
                    "the point %r faces the camera under the target pose" % (local,))

        starts = [project(posed(local, START_TRANSLATE, START_ROTATE)) for local, _ in ANCHORS]
        targets = [project(posed(local, TARGET_TRANSLATE, TARGET_ROTATE)) for local, _ in ANCHORS]
        report("NOTE start pixels %r" % ([tuple(round(c, 2) for c in s) for s in starts],))
        report("NOTE target pixels %r" % ([tuple(round(c, 2) for c in t) for t in targets],))
        v = view()
        ids = []
        for i, start in enumerate(starts):
            at = to_widget(*start)
            require(at is not None, "pin %d's start pixel maps into the view" % i)
            require(0 <= at[0] < v.width() and 0 <= at[1] < v.height(),
                    "pin %d's start lands inside the view (%r)" % (i, at))
            before = set(int(p["id"]) for p in pins())
            added = call("geoPinAddAt", bool, at[0], at[1])
            require(bool(added), "a click on the cube at %r adds pin %d" % (at, i))
            ok = yield ("until", idle, POLL_TIMEOUT_S)
            require(ok, "the tool is idle after adding pin %d" % i)
            new = [int(p["id"]) for p in pins() if int(p["id"]) not in before]
            require(len(new) == 1, "adding pin %d makes one new pin (%r)" % (i, new))
            ids.append(new[0])
            entry = pin_by_id(new[0])
            key = entry.get("key")
            check(bool(entry.get("keyed")) and bool(entry.get("used")) and bool(entry.get("anchored")),
                  "pin %d is keyed, anchored and used (%r)" % (i, entry))
            check(key is not None and distance((float(key[0]), float(key[1])), start) < PIXEL_TOLERANCE_PX,
                  "pin %d is keyed at the clicked pixel (%r, clicked %r)" % (i, key, start))
            check(frame in [float(f) for f in entry.get("frames", [])],
                  "pin %d is keyed on frame %r (%r)" % (i, frame, entry.get("frames")))
        check(len(pins()) == len(ANCHORS), "the node holds %d pins (%d)" % (len(ANCHORS), len(pins())))
        check(all(translate.getKeyIndex(frame, d) < 0 for d in range(3)),
              "adding pins without dragging keys no transform")
        yield settle()
        shot("m740-geopin-pins.png")

        solves_before = int(prop("natronGeoPinSolveCount", 0) or 0)
        for i, (pin_id, target) in enumerate(zip(ids, targets)):
            goal = to_widget(*target)
            require(goal is not None, "pin %d's target pixel maps into the view" % i)
            require(0 <= goal[0] < v.width() and 0 <= goal[1] < v.height(),
                    "pin %d's target lands inside the view (%r)" % (i, goal))
            here = pin_by_id(pin_id).get("keyWidget")
            require(here is not None, "pin %d shows in the view" % i)
            here = (float(here[0]), float(here[1]))
            others = [p for p in pins() if int(p["id"]) != pin_id and p.get("keyWidget") is not None]
            near = min([distance(here, (float(p["keyWidget"][0]), float(p["keyWidget"][1]))) for p in others] or [1e9])
            require(near >= MIN_PIN_SEPARATION_PX, "pin %d is clear of the other pins (%.1f px)" % (i, near))
            dragged = call("geoPinDragTo", bool, pin_id, goal[0], goal[1], DRAG_STEPS)
            require(bool(dragged), "pin %d is dragged from %r to %r" % (i, here, goal))
            ok = yield ("until", idle, POLL_TIMEOUT_S)
            require(ok, "the drag of pin %d ends and its solve finishes" % i)
            entry = pin_by_id(pin_id)
            key = entry.get("key")
            check(key is not None and distance((float(key[0]), float(key[1])), target) < PIXEL_TOLERANCE_PX,
                  "pin %d is keyed at its target pixel (%r, target %r)" % (i, key, target))
            report("NOTE after pin %d: status %r rms %r translate %r rotate %r"
                   % (i, prop("natronGeoPinSolveStatus"), prop("natronGeoPinRms"),
                      [translate.getValue(d) for d in range(3)], [rotate.getValue(d) for d in range(3)]))
        solves = int(prop("natronGeoPinSolveCount", 0) or 0)
        check(solves > solves_before, "the drags solved the frame (%d solves, %d before)" % (solves, solves_before))

        status = str(prop("natronGeoPinSolveStatus", "") or "")
        check(status == "converged", "the last solve converged (%r)" % status)
        rms = prop("natronGeoPinRms")
        rms = float(rms) if rms is not None else float("nan")
        check(rms < RMS_TOLERANCE_PX, "the solve's RMS error is under %g px (%r)" % (RMS_TOLERANCE_PX, rms))
        solved_t = [float(translate.getValueAtTime(frame, d)) for d in range(3)]
        solved_r = [float(rotate.getValueAtTime(frame, d)) for d in range(3)]
        report("NOTE solved translate %r rotate %r, target %r %r" % (solved_t, solved_r, TARGET_TRANSLATE, TARGET_ROTATE))
        check(all(abs(solved_t[d] - TARGET_TRANSLATE[d]) < TRANSLATE_TOLERANCE for d in range(3)),
              "the solved translate is within %g of %r (%r)" % (TRANSLATE_TOLERANCE, TARGET_TRANSLATE, solved_t))
        check(all(abs(solved_r[d] - TARGET_ROTATE[d]) < ROTATE_TOLERANCE_DEG for d in range(3)),
              "the solved rotate is within %g degrees of %r (%r)" % (ROTATE_TOLERANCE_DEG, TARGET_ROTATE, solved_r))
        check(all(translate.getKeyIndex(frame, d) >= 0 for d in range(3)), "translate is keyed on frame %r" % frame)
        check(all(rotate.getKeyIndex(frame, d) >= 0 for d in range(3)), "rotate is keyed on frame %r" % frame)
        for i, pin_id in enumerate(ids):
            entry = pin_by_id(pin_id)
            error = entry.get("error") if entry is not None else None
            check(error is not None and float(error) < 10 * PIXEL_TOLERANCE_PX,
                  "pin %d's anchor projects onto its key under the solved pose (%r px)" % (i, error))
        yield settle()
        yield settle()
        shot("m740-geopin-aligned.png")
        return ids, solved_t, solved_r

    def delete_section(ids, solved_t, solved_r, frame):
        section("delete and undo")
        victim = ids[-1]
        require(bool(call("geoPinSelect", bool, victim)), "pin %d can be selected" % victim)
        check(int(prop("natronGeoPinSelected", -1)) == victim, "pin %d is selected (%r)" % (victim, prop("natronGeoPinSelected")))
        require(bool(call("geoPinDeleteSelected", bool)), "Delete removes the selected pin")
        ok = yield ("until", lambda: pin_by_id(victim) is None and len(pins()) == len(ids) - 1, POLL_TIMEOUT_S)
        check(ok, "pin %d is gone and %d pins are left (%r)" % (victim, len(ids) - 1, [p["id"] for p in pins()]))
        check(int(prop("natronGeoPinSelected", 0)) < 0, "nothing is selected after the delete (%r)" % (prop("natronGeoPinSelected"),))
        yield settle()
        shot("m740-geopin-deleted.png")

        action = undo_action()
        check(action is not None and action.isEnabled(), "the Edit menu offers an enabled Undo (%r)"
              % (action.text() if action is not None else None,))
        if action is None or not action.isEnabled():
            return
        report("NOTE undo action %r" % action.text())
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: pin_by_id(victim) is not None and len(pins()) == len(ids), POLL_TIMEOUT_S)
        check(ok, "Undo brings pin %d back (%r)" % (victim, [p["id"] for p in pins()]))
        restored = [float(translate.getValueAtTime(frame, d)) for d in range(3)] + \
                   [float(rotate.getValueAtTime(frame, d)) for d in range(3)]
        check(all(abs(a - b) < 1e-9 for a, b in zip(restored, solved_t + solved_r)),
              "Undo of the delete leaves the solved transform as it was (%r)" % (restored,))

    def export_section(frame):
        section("export transform")
        before = set(n.getScriptName() for n in app.getChildren() if n.getPluginID() == "GeoTransform")
        param(geopin, "exportTransform").trigger()
        ok = yield ("until",
                    lambda: any(n.getPluginID() == "GeoTransform" and n.getScriptName() not in before
                                for n in app.getChildren()),
                    POLL_TIMEOUT_S)
        require(ok, "Export Transform adds a GeoTransform node")
        made = [hold(n) for n in app.getChildren() if n.getPluginID() == "GeoTransform" and n.getScriptName() not in before]
        check(len(made) == 1, "Export Transform adds one GeoTransform (%d)" % len(made))
        exported = made[0]
        source = hold(exported.getInput(0))
        check(source is not None and source.getScriptName() == cube.getScriptName(),
              "the exported GeoTransform reads the cube")
        e_translate = param(exported, "translate")
        e_rotate = param(exported, "rotate")
        check(all(e_translate.getKeyIndex(frame, d) >= 0 for d in range(3)),
              "the exported translate is keyed on frame %r" % frame)
        check(all(e_rotate.getKeyIndex(frame, d) >= 0 for d in range(3)),
              "the exported rotate is keyed on frame %r" % frame)
        got = [float(e_translate.getValueAtTime(frame, d)) for d in range(3)] + \
              [float(e_rotate.getValueAtTime(frame, d)) for d in range(3)]
        want = [float(translate.getValueAtTime(frame, d)) for d in range(3)] + \
               [float(rotate.getValueAtTime(frame, d)) for d in range(3)]
        check(all(abs(a - b) < 1e-9 for a, b in zip(got, want)),
              "the exported transform is GeoPin's (%r, GeoPin %r)" % (got, want))
        check(int(param(exported, "rotateOrder").getValue()) == int(param(geopin, "rotateOrder").getValue()),
              "the exported rotate order is GeoPin's")
        yield settle()

        def exported_nodes():
            return [hold(n) for n in app.getChildren() if n.getPluginID() == "GeoTransform" and n.getScriptName() not in before]

        action = undo_action()
        check(action is not None and action.isEnabled(), "the Edit menu offers an enabled Undo after the export (%r)"
              % (action.text() if action is not None else None,))
        if action is None or not action.isEnabled():
            return
        report("NOTE export undo action %r" % action.text())
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: not exported_nodes(), POLL_TIMEOUT_S)
        check(ok, "one Undo removes the exported GeoTransform (%r)" % ([n.getScriptName() for n in exported_nodes()],))
        pin_source = hold(geopin.getInput(0))
        check(pin_source is not None and pin_source.getScriptName() == cube.getScriptName(),
              "after the Undo GeoPin's Source still reads the cube")

        action = redo_action()
        check(action is not None and action.isEnabled(), "the Edit menu offers an enabled Redo after the Undo (%r)"
              % (action.text() if action is not None else None,))
        if action is None or not action.isEnabled():
            return
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: len(exported_nodes()) == 1, POLL_TIMEOUT_S)
        check(ok, "Redo brings the exported GeoTransform back (%r)" % ([n.getScriptName() for n in exported_nodes()],))
        if not ok:
            return
        redone = exported_nodes()[0]
        source = hold(redone.getInput(0))
        check(source is not None and source.getScriptName() == cube.getScriptName(),
              "the redone GeoTransform reads the cube")
        r_translate = param(redone, "translate")
        check(all(r_translate.getKeyIndex(frame, d) >= 0 for d in range(3)),
              "the redone translate is keyed on frame %r" % frame)
        redone_t = [float(r_translate.getValueAtTime(frame, d)) for d in range(3)]
        check(all(abs(a - b) < 1e-9 for a, b in zip(redone_t, want[:3])),
              "the redone translate is GeoPin's (%r, GeoPin %r)" % (redone_t, want[:3]))
        yield settle()

    def leave_section():
        section("leave and return")
        shown = [p for p in pins() if p.get("keyWidget")]
        require(shown, "a keyed pin shows in the view (%r)" % ([p["id"] for p in pins()],))
        at = (float(shown[0]["keyWidget"][0]), float(shown[0]["keyWidget"][1]))
        camera_entry = geopin.getLabel() + " Camera"
        ok = yield ("until", lambda: camera_entry in view_menu_texts(), POLL_TIMEOUT_S)
        check(ok, "the view control's menu offers %r (%r)" % (camera_entry, view_menu_texts()))
        require(pick_view("Free Camera"), "the view control's menu has Free Camera")
        ok = yield ("until", lambda: not prop("natronGeoPinLookThrough", True) and not prop("natronGeoPinActive", True),
                    POLL_TIMEOUT_S)
        check(ok, "after the view leaves GeoPin's camera the tool is inactive (look-through %r, active %r)"
              % (prop("natronGeoPinLookThrough"), prop("natronGeoPinActive")))
        count = len(pins())
        took = bool(call("geoPinPress", bool, at[0], at[1]))
        if took:
            call("geoPinRelease", bool)
        check(not took, "a press on pin %r is not taken in the free view" % (shown[0]["id"],))
        check(len(pins()) == count, "no pin is added in the free view (%d to %d)" % (count, len(pins())))
        yield settle()
        shot("m740-geopin-left.png")
        require(pick_view(camera_entry), "the view control's menu has %r" % camera_entry)
        ok = yield ("until", lambda: bool(prop("natronGeoPinLookThrough", False)) and bool(prop("natronGeoPinActive", False)),
                    POLL_TIMEOUT_S)
        check(ok, "picking %r looks through GeoPin's camera again and the tool is active" % camera_entry)
        yield settle()
        shot("m740-geopin-returned.png")

    def steps():
        section("setup")
        require(viewer.connectInput(0, geopin), "connect GeoPin to Viewer input 1")
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view exists")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the cube (%r)" % (prop("natronSceneError"),))
        check(not prop("natronGeoPinActive", False), "the tool is inactive before GeoPin's panel opens")
        at_origin, moved = camera_at_origin()
        require(at_origin, "the USDCamera sits at the origin looking down -Z", moved)

        open_panel(geopin)
        ok = yield ("until", lambda: prop("natronGeoPinNode", "") == pin_name and bool(prop("natronGeoPinActive", False)),
                    POLL_TIMEOUT_S)
        require(ok, "with its panel open the tool follows %s and is active (node %r, error %r)"
                % (pin_name, prop("natronGeoPinNode"), prop("natronGeoPinError")))
        ok = yield ("until", lambda: bool(prop("natronGeoPinLookThrough", False)), POLL_TIMEOUT_S)
        check(ok, "the view looks through GeoPin's camera")
        check(not prop("natronGeoPinError", ""), "the tool reads its inputs without error (%r)" % (prop("natronGeoPinError"),))
        ok = yield ("until", lambda: prop("natronPlateSource") == plate.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "the view's plate is GeoPin's Plate input (%r)" % (prop("natronPlateSource"),))
        check(prop("natronSceneDrawMode") == "wireframe", "the tool draws the scene in wireframe (%r)"
              % (prop("natronSceneDrawMode"),))
        yield settle()
        read_lens()
        frame = float(app.timelineGetTime())
        report("NOTE frame %r" % frame)

        ids, solved_t, solved_r = yield from solve_section(frame)
        yield from delete_section(ids, solved_t, solved_r, frame)
        yield from export_section(frame)
        yield from leave_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
