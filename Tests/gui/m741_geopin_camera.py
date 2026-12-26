"""GeoPin camera solve and export in the 3D view: with a GeoPin in Camera mode and its settings panel
open the view looks through the Camera input over the plate; pins clicked onto a fixed cube and
dragged to their plate pixels solve the camera's translate, rotate and focal length, and Export
Camera makes a USDCamera carrying the solved camera.

Graph: GeoPrimitive (cube) into GeoPin Source, a USDCamera at a start pose into Camera and a
1920x1080 Constant into Plate; GeoPin into Viewer1, Mode Camera with Solve Focal Length on. Six
points on three visible faces of the cube are projected through the start camera and clicked to
add pins, then each pin is dragged to where its point projects through a known target camera with
a shorter focal length. The script checks the solved camera translate, rotate and focal length
against the target, the solve status and RMS, that the camera knobs are keyed on the frame and the
object transform is not, that the tool draws the cube's edges as wireframe, which the viewer does
not show in Camera mode, that Export Camera adds a USDCamera whose keyed translate, rotate and
focal length match the solve, and that Undo removes it and Redo brings it back with its keys.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m741-geopin-camera-*.png) and
results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every
check passed.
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
START_TRANSLATE = (2.0, 2.0, 6.0)
START_ROTATE = (-17.6, 18.4, 0.0)
TARGET_TRANSLATE = (2.5, 1.6, 6.3)
TARGET_ROTATE = (-14.0, 22.0, 4.0)
FOCAL_RATIO = 0.85
# On the +Z, +Y and +X faces, which face the camera under both poses, inset from the edges so
# a click never lands on an edge.
ANCHORS = (
    ((0.3, -0.3, CUBE_HALF), (0.0, 0.0, 1.0)),
    ((-0.25, 0.3, CUBE_HALF), (0.0, 0.0, 1.0)),
    ((0.2, CUBE_HALF, -0.25), (0.0, 1.0, 0.0)),
    ((-0.1, CUBE_HALF, 0.0), (0.0, 1.0, 0.0)),
    ((CUBE_HALF, -0.3, -0.2), (1.0, 0.0, 0.0)),
    ((CUBE_HALF, 0.25, 0.3), (1.0, 0.0, 0.0)),
)
TRANSLATE_TOLERANCE = 5e-3
ROTATE_TOLERANCE_DEG = 0.1
FOCAL_TOLERANCE = 0.005
EXPORT_TOLERANCE = 1e-4
RMS_TOLERANCE_PX = 0.05
PIXEL_TOLERANCE_PX = 0.05
# Pins closer than this in the view could be grabbed in place of one another.
MIN_PIN_SEPARATION_PX = 24.0

try:
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, Qt
    from PySide6.QtWidgets import QApplication, QMainWindow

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
    param(camera, "translate").set(*START_TRANSLATE)
    param(camera, "rotate").set(*START_ROTATE)
    plate = make("Constant", 400, 0)
    param(plate, "color").set(0.18, 0.22, 0.3, 1.0)
    size = plate.getParam("size")
    if size is not None:
        size.set(1920, 1080)
    geopin = make("GeoPin", 200, 150)
    require(geopin.connectInput(0, cube), "connect the cube into GeoPin's Source")
    require(geopin.connectInput(1, camera), "connect the camera into GeoPin's Camera")
    require(geopin.connectInput(2, plate), "connect the Constant into GeoPin's Plate")
    param(geopin, "mode").setValue(1)
    param(geopin, "solveFocalLength").setValue(True)
    object_translate = param(geopin, "translate")
    object_rotate = param(geopin, "rotate")
    cam_translate = param(geopin, "cameraTranslate")
    cam_rotate = param(geopin, "cameraRotate")
    cam_focal = param(geopin, "focalLength")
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

    def trigger_edit(prefix):
        action = edit_action(prefix)
        check(action is not None and action.isEnabled(), "the Edit menu offers an enabled %s (%r)"
              % (prefix, action.text() if action is not None else None))
        if action is None or not action.isEnabled():
            return False
        report("NOTE %s action %r" % (prefix, action.text()))
        action.trigger()
        QApplication.processEvents()
        return True

    def find_node(name):
        found = [n for n in app.getChildren() if n.getScriptName() == name]
        return hold(found[0]) if found else None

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

    def transposed(m):
        return tuple(tuple(m[c][r] for c in range(3)) for r in range(3))

    def in_camera(world, translate_xyz, rotate_deg):
        """A world point in the space of a camera posed by translate and rotate, looking down -Z."""
        offset = tuple(world[i] - translate_xyz[i] for i in range(3))
        return apply(transposed(rotation(rotate_deg)), offset)

    def faces_camera(world, normal, translate_xyz):
        return sum(normal[i] * (translate_xyz[i] - world[i]) for i in range(3)) > 0.0

    lens = {}

    def project(world, translate_xyz, rotate_deg, focal):
        """GeoPinSolve.h's pixels for a world point through a posed camera."""
        x, y, z = in_camera(world, translate_xyz, rotate_deg)
        require(z < 0.0, "the point %r is in front of the camera" % (world,))
        w, h = lens["width"], lens["height"]
        per_film = w / lens["aperture"]
        film_x = focal * x / -z - lens["offsetX"]
        film_y = focal * y / -z - lens["offsetY"]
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

    def distance(a, b):
        return math.hypot(a[0] - b[0], a[1] - b[1])

    def values_at(knob, frame, count):
        return [float(knob.getValueAtTime(frame, d)) for d in range(count)]

    def keyed_at(knob, frame, count):
        return all(knob.getKeyIndex(frame, d) >= 0 for d in range(count))

    def solve_section(frame):
        section("solve")
        ok = yield ("until", idle, POLL_TIMEOUT_S)
        require(ok, "the tool is idle before the pins are added")
        target_focal = lens["focal"] * FOCAL_RATIO
        for local, normal in ANCHORS:
            require(faces_camera(local, normal, START_TRANSLATE),
                    "the point %r faces the camera under the start pose" % (local,))
            require(faces_camera(local, normal, TARGET_TRANSLATE),
                    "the point %r faces the camera under the target pose" % (local,))

        starts = [project(local, START_TRANSLATE, START_ROTATE, lens["focal"]) for local, _ in ANCHORS]
        targets = [project(local, TARGET_TRANSLATE, TARGET_ROTATE, target_focal) for local, _ in ANCHORS]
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
        check(not keyed_at(cam_translate, frame, 3) and not keyed_at(cam_rotate, frame, 3),
              "adding pins without dragging keys no camera")
        yield settle()
        shot("m741-geopin-camera-pins.png")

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
            report("NOTE after pin %d: status %r rms %r camera translate %r rotate %r focal %r"
                   % (i, prop("natronGeoPinSolveStatus"), prop("natronGeoPinRms"),
                      [cam_translate.getValue(d) for d in range(3)], [cam_rotate.getValue(d) for d in range(3)],
                      cam_focal.getValue()))
        solves = int(prop("natronGeoPinSolveCount", 0) or 0)
        check(solves > solves_before, "the drags solved the frame (%d solves, %d before)" % (solves, solves_before))

        status = str(prop("natronGeoPinSolveStatus", "") or "")
        check(status == "converged", "the last solve converged (%r)" % status)
        rms = prop("natronGeoPinRms")
        rms = float(rms) if rms is not None else float("nan")
        check(rms < RMS_TOLERANCE_PX, "the solve's RMS error is under %g px (%r)" % (RMS_TOLERANCE_PX, rms))
        solved_t = values_at(cam_translate, frame, 3)
        solved_r = values_at(cam_rotate, frame, 3)
        solved_f = float(cam_focal.getValueAtTime(frame, 0))
        report("NOTE solved translate %r rotate %r focal %r, target %r %r focal ratio %r"
               % (solved_t, solved_r, solved_f, TARGET_TRANSLATE, TARGET_ROTATE, FOCAL_RATIO))
        check(all(abs(solved_t[d] - TARGET_TRANSLATE[d]) < TRANSLATE_TOLERANCE for d in range(3)),
              "the solved camera translate is within %g of %r (%r)" % (TRANSLATE_TOLERANCE, TARGET_TRANSLATE, solved_t))
        check(all(abs(solved_r[d] - TARGET_ROTATE[d]) < ROTATE_TOLERANCE_DEG for d in range(3)),
              "the solved camera rotate is within %g degrees of %r (%r)" % (ROTATE_TOLERANCE_DEG, TARGET_ROTATE, solved_r))
        check(keyed_at(cam_translate, frame, 3), "Camera Translate is keyed on frame %r" % frame)
        check(keyed_at(cam_rotate, frame, 3), "Camera Rotate is keyed on frame %r" % frame)
        check(keyed_at(cam_focal, frame, 1), "Focal Length is keyed on frame %r" % frame)
        check(not any(object_translate.getKeyIndex(frame, d) >= 0 for d in range(3)),
              "no Translate key is written on the GeoPin")
        check(not any(object_rotate.getKeyIndex(frame, d) >= 0 for d in range(3)),
              "no Rotate key is written on the GeoPin")
        for i, pin_id in enumerate(ids):
            entry = pin_by_id(pin_id)
            error = entry.get("error") if entry is not None else None
            check(error is not None and float(error) < 10 * PIXEL_TOLERANCE_PX,
                  "pin %d's anchor projects onto its key under the solved camera (%r px)" % (i, error))
        yield settle()
        yield settle()
        shot("m741-geopin-camera-aligned.png")
        return solved_t, solved_r, solved_f

    def export_section(solved_t, solved_r, solved_f, frame):
        section("export")
        before = set(n.getScriptName() for n in app.getChildren() if n.getPluginID() == "USDCamera")
        param(geopin, "exportCamera").trigger()
        ok = yield ("until",
                    lambda: any(n.getPluginID() == "USDCamera" and n.getScriptName() not in before
                                for n in app.getChildren()),
                    POLL_TIMEOUT_S)
        require(ok, "Export Camera adds a USDCamera node")
        made = [hold(n) for n in app.getChildren() if n.getPluginID() == "USDCamera" and n.getScriptName() not in before]
        check(len(made) == 1, "Export Camera adds one USDCamera (%d)" % len(made))
        exported = made[0]
        e_translate = param(exported, "translate")
        e_rotate = param(exported, "rotate")
        e_focal = param(exported, "focalLength")
        check(keyed_at(e_translate, frame, 3), "the exported translate is keyed on frame %r" % frame)
        check(keyed_at(e_rotate, frame, 3), "the exported rotate is keyed on frame %r" % frame)
        check(keyed_at(e_focal, frame, 1), "the exported focal length is keyed on frame %r" % frame)
        t = values_at(e_translate, frame, 3)
        r = values_at(e_rotate, frame, 3)
        f = float(e_focal.getValueAtTime(frame, 0))
        report("NOTE exported translate %r rotate %r focal %r mm" % (t, r, f))
        check(all(abs(t[d] - solved_t[d]) < EXPORT_TOLERANCE for d in range(3)),
              "the exported translate matches the solve (%r, solved %r)" % (t, solved_t))
        check(all(abs(r[d] - solved_r[d]) < EXPORT_TOLERANCE for d in range(3)),
              "the exported rotate matches the solve (%r, solved %r)" % (r, solved_r))
        # The Camera input's focal length is in millimetres, like the exported knob, so the ratio of
        # the two is the solved focal length's ratio to the start camera's whatever the scene units.
        ratio = f / lens["focal"]
        check(abs(ratio / FOCAL_RATIO - 1.0) < FOCAL_TOLERANCE,
              "the exported focal length is %g of the start camera's within %g (%g)" % (FOCAL_RATIO, FOCAL_TOLERANCE, ratio))
        check(solved_f > 0.0,
              "the solved Focal Length is positive (%r)" % solved_f)
        check(abs(f / solved_f - 1.0) < 1e-4,
              "the exported focal length is GeoPin's Focal Length, both in millimetres (%r, GeoPin %r)" % (f, solved_f))
        check(abs(float(param(exported, "horizontalAperture").getValue()) - lens["aperture"]) < 1e-4,
              "the exported aperture is the Camera input's")
        yield settle()
        shot("m741-geopin-camera-exported.png")

        section("export undo and redo")
        exported_name = exported.getScriptName()
        if not trigger_edit("Undo"):
            return
        ok = yield ("until", lambda: find_node(exported_name) is None, POLL_TIMEOUT_S)
        check(ok, "Undo removes the exported %s" % exported_name)
        check(keyed_at(cam_translate, frame, 3) and keyed_at(cam_rotate, frame, 3),
              "Undo of the export leaves GeoPin's solved camera keys")
        if not trigger_edit("Redo"):
            return
        ok = yield ("until", lambda: find_node(exported_name) is not None, POLL_TIMEOUT_S)
        check(ok, "Redo brings the exported %s back" % exported_name)
        back = find_node(exported_name)
        if back is None:
            return
        b_translate = param(back, "translate")
        b_rotate = param(back, "rotate")
        b_focal = param(back, "focalLength")
        check(keyed_at(b_translate, frame, 3) and keyed_at(b_rotate, frame, 3) and keyed_at(b_focal, frame, 1),
              "after Redo the exported camera is keyed on frame %r again" % frame)
        bt = values_at(b_translate, frame, 3)
        br = values_at(b_rotate, frame, 3)
        bf = float(b_focal.getValueAtTime(frame, 0))
        check(all(abs(bt[d] - t[d]) < EXPORT_TOLERANCE for d in range(3))
              and all(abs(br[d] - r[d]) < EXPORT_TOLERANCE for d in range(3)) and abs(bf - f) < EXPORT_TOLERANCE * f,
              "after Redo the exported camera holds the exported values (%r %r %r)" % (bt, br, bf))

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
        ok = yield ("until", lambda: int(prop("natronGeoPinWireEdges", 0) or 0) >= 12, POLL_TIMEOUT_S)
        check(ok, "the tool draws the cube's edges over the plate (%r edges)" % (prop("natronGeoPinWireEdges"),))
        yield settle()
        shot("m741-geopin-camera-wire.png")
        read_lens()
        frame = float(app.timelineGetTime())
        report("NOTE frame %r" % frame)

        solved_t, solved_r, solved_f = yield from solve_section(frame)
        yield from export_section(solved_t, solved_r, solved_f, frame)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
