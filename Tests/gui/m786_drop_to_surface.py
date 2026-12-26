"""The 3D view's Drop Selection To Surface command (End): two floating cubes picked together come
to rest on the stepped ground under each, and one Undo puts both back.

Graph: USDRead(m786_drop_to_surface/scene.usda) into Viewer1. The scene's ground /World/Ground is
one mesh of two steps, y = 0 for x < 0 and y = 1.5 for x > 0, joined by a riser at x = 0. Two unit
cubes float over it: /World/Low over the low step and /World/High, higher, over the high one. The
view is the front orthographic view (Z), framed (A).

The cubes are picked by clicks where natronSceneDrawnView puts their centres. End drops them on a
worker; natronSceneDrops counts the drops applied and natronSceneDropResult holds how many landed
and how many missed. The moves go through the default transform target, which inserts a
USDEditTransform after the read. A USDWrite probe flattens the view's input to a .usda read back
with pxr, where the cubes' world bounds are measured.

Checks:
  - End then Escape, before the event loop runs again, cancels the drop: nothing moves and no node
    is inserted;
  - End drops both cubes, none missed, into one USDEditTransform;
  - each cube's bounds bottom is the ground height under it, and it keeps its X and Z;
  - one Undo puts both cubes back where they floated.

Writes m786-before.png and m786-after.png to $NATRON_GUI_TEST_OUT.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
VIEWER_NAVIGATION_PRESET = 0
LEVEL_PRIMS = 0
GROUND = "/World/Ground"
LOW = "/World/Low"
HIGH = "/World/High"
LOW_GROUND = 0.0
HIGH_GROUND = 1.5
GROUND_HALF_WIDTH = 5.0
GROUND_HALF_DEPTH = 3.0
LOW_AT = (-2.5, 3.0, 0.0)
HIGH_AT = (2.5, 6.0, 0.0)
TOL = 1e-4
VIEW_AZIMUTH = 35.0
VIEW_ELEVATION = 30.0
VIEW_TOLERANCE = 3.0
TUMBLE_STEPS = 10
TUMBLE_DEGREES_PER_PIXEL = 0.4

try:
    import NatronEngine
    from pxr import Gf, Usd, UsdGeom, Vt
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow

    from guitest import OUT, check, class_name, menu_of, plugin_problem, report, require, run, section, viewer_up, widgets_of

    SHIFT, CTRL = Qt.ShiftModifier, Qt.ControlModifier

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    level = settings.getParam("viewer3DSelectionLevel")
    require(level is not None, "Preferences have a viewer3DSelectionLevel parameter")
    original_navigation = navigation.getValue()
    original_level = level.getValue()
    navigation.setValue(VIEWER_NAVIGATION_PRESET)
    level.setValue(LEVEL_PRIMS)

    fixture_dir = os.path.realpath(os.path.join(OUT, "m786_drop_to_surface"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "scene.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    w, d = GROUND_HALF_WIDTH, GROUND_HALF_DEPTH
    ground_points = [(-w, LOW_GROUND, d), (0.0, LOW_GROUND, d), (0.0, LOW_GROUND, -d), (-w, LOW_GROUND, -d),
                     (0.0, HIGH_GROUND, d), (w, HIGH_GROUND, d), (w, HIGH_GROUND, -d), (0.0, HIGH_GROUND, -d)]
    ground = UsdGeom.Mesh.Define(stage, GROUND)
    ground.CreatePointsAttr(Vt.Vec3fArray([Gf.Vec3f(*p) for p in ground_points]))
    ground.CreateFaceVertexCountsAttr(Vt.IntArray([4, 4, 4]))
    ground.CreateFaceVertexIndicesAttr(Vt.IntArray([0, 1, 2, 3, 4, 5, 6, 7, 1, 4, 7, 2]))
    ground.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
    ground.CreateDoubleSidedAttr(True)
    ground.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.35, 0.55, 0.35)]))
    for path, at, colour in ((LOW, LOW_AT, (0.9, 0.4, 0.1)), (HIGH, HIGH_AT, (0.2, 0.4, 0.9))):
        cube = UsdGeom.Cube.Define(stage, path)
        cube.CreateSizeAttr(1.0)
        cube.AddTranslateOp().Set(Gf.Vec3d(*at))
        cube.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(*colour)]))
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
    probe = app.createNode("USDWrite")
    require(probe is not None, "create the probe USDWrite", plugin_problem("USDWrite"))
    probe.getParam("exportMode").setValue(2)
    probe.setPosition(300, 300)
    probe_count = [0]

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

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def swapped():
        return int(prop("natronSceneSwappedFrames", 0) or 0)

    def drawn_since(frames):
        """The view shows its scene in a frame swapped after the count frames was read."""
        return scene_drawn() and swapped() > frames

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def drops():
        return int(prop("natronSceneDrops", 0) or 0)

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
        return QPoint(int(round((clip[0] / clip[3] + 1.0) * 0.5 * width / dpr)),
                      int(round((1.0 - clip[1] / clip[3]) * 0.5 * height / dpr)))

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def deferred_clicks(v):
        return int(v.property("natronSceneDeferredClicks") or 0)

    def click(v, pos, modifiers=Qt.NoModifier):
        """Clicks pos and returns the selection once the click is picked: a click the stage could
        not pick at once waits in natronSceneDeferredClicks and selects later."""
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()
        if deferred_clicks(v):
            ok = yield ("until", lambda: deferred_clicks(v) == 0, POLL_TIMEOUT_S)
            require(ok, "the click at (%d, %d) is picked within %ds" % (pos.x(), pos.y(), POLL_TIMEOUT_S))
        return selection()

    def key(v, k, modifiers=Qt.NoModifier):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def save_view(name):
        image = crop()
        path = os.path.join(OUT, name)
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)

    def edit_menu_action(prefix):
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and class_name(w) == "Gui" and w.menuBar() is not None:
                for act in w.menuBar().actions():
                    menu = menu_of(act)
                    if menu is not None and act.text().lower().startswith("edit"):
                        for a in menu.actions():
                            if a.text().lower().startswith(prefix):
                                return a
        return None

    def trigger(prefix):
        a = edit_menu_action(prefix)
        if not check(a is not None and a.isEnabled(), "an enabled %s action is in the Edit menu" % prefix.title()):
            return False
        report("NOTE %s" % a.text())
        a.trigger()
        QApplication.processEvents()
        return True

    def read_bounds():
        """The world bounds (min, max) of the two cubes in the view's input, flattened by the probe."""
        source = viewer.getInput(0)
        require(source is not None, "the Viewer has an input")
        probe_count[0] += 1
        path = os.path.join(fixture_dir, "probe%d.usda" % probe_count[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        out = Usd.Stage.Open(path) if os.path.isfile(path) else None
        require(out is not None, "the probe writes %s" % path)
        cache = UsdGeom.BBoxCache(Usd.TimeCode(1), [UsdGeom.Tokens.default_, UsdGeom.Tokens.render], True)
        bounds = {}
        for name in (LOW, HIGH):
            prim = out.GetPrimAtPath(name)
            require(prim.IsValid(), "the output has %s" % name)
            r = cache.ComputeWorldBound(prim).ComputeAlignedRange()
            bounds[name] = ([float(c) for c in r.GetMin()], [float(c) for c in r.GetMax()])
        return bounds

    def centre(b):
        return [0.5 * (lo + hi) for lo, hi in zip(b[0], b[1])]

    def floats_at(b, at):
        """Whether bounds b are the unit cube's at its authored place."""
        return all(abs(c - a) <= TOL for c, a in zip(centre(b), at))

    def rests_on(b, ground_y, at):
        """Whether bounds b sit on ground_y with the cube's X and Z kept."""
        c = centre(b)
        return abs(b[0][1] - ground_y) <= TOL and abs(c[0] - at[0]) <= TOL and abs(c[2] - at[2]) <= TOL

    def free_camera():
        value = prop("natronSceneFreeCamera")
        return [float(x) for x in value] if value else None

    def framed_bounds():
        value = prop("natronSceneFramedBounds")
        return [float(x) for x in value] if value else None

    def camera_frames(bounds, camera):
        """Whether the free camera is the one Frame All puts on bounds: pivot at their centre, at the distance that fits them."""
        lo, hi = bounds[:3], bounds[3:]
        pivot = [0.5 * (a + b) for a, b in zip(lo, hi)]
        radius = 0.5 * math.sqrt(sum((b - a) ** 2 for a, b in zip(lo, hi)))
        distance = radius / math.sin(math.radians(camera[6]) * 0.5) * 1.05
        return (all(abs(c - p) <= TOL for c, p in zip(camera[:3], pivot))
                and abs(camera[3] - distance) <= TOL * max(1.0, distance))

    def framing_drawn(frames):
        """The framing asked for came back, and a frame swapped since shows the scene with the camera it puts."""
        bounds, camera = framed_bounds(), free_camera()
        return (bounds is not None and camera is not None and drawn_since(frames) and drawn_view() is not None
                and camera_frames(bounds, camera))

    def tumble_by(v, delta):
        centre = v.rect().center()
        mouse(v, QEvent.MouseButtonPress, centre, Qt.LeftButton, Qt.LeftButton, Qt.ControlModifier)
        for i in range(1, TUMBLE_STEPS + 1):
            mouse(v, QEvent.MouseMove, centre + delta * (i / float(TUMBLE_STEPS)), Qt.NoButton, Qt.LeftButton, Qt.ControlModifier)
            QApplication.processEvents()
            yield ("sleep", 50)
        mouse(v, QEvent.MouseButtonRelease, centre + delta, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)

    def angled_view(v):
        """Switches to the perspective view tumbled to look down at the steps from the front right, and frames all."""
        key(v, Qt.Key_V)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "perspective", POLL_TIMEOUT_S)
        require(ok, "V shows the perspective view (%r)" % (prop("natronSceneViewMode"),))
        for _ in range(4):
            camera = free_camera()
            require(camera is not None, "the view reports its free camera")
            azimuth, elevation = camera[4], camera[5]
            if abs(azimuth - VIEW_AZIMUTH) <= VIEW_TOLERANCE and abs(elevation - VIEW_ELEVATION) <= VIEW_TOLERANCE:
                break
            delta = QPoint(int(round(-(VIEW_AZIMUTH - azimuth) / TUMBLE_DEGREES_PER_PIXEL)),
                           int(round((VIEW_ELEVATION - elevation) / TUMBLE_DEGREES_PER_PIXEL)))
            yield from tumble_by(v, delta)
            yield ("sleep", 300)
        camera = free_camera()
        check(prop("natronSceneViewMode") == "perspective", "the shot is taken in the perspective view (%r)" % (prop("natronSceneViewMode"),))
        check(abs(camera[4] - VIEW_AZIMUTH) <= VIEW_TOLERANCE and abs(camera[5] - VIEW_ELEVATION) <= VIEW_TOLERANCE,
              "the perspective view looks down at the steps from the front right (azimuth %.1f, elevation %.1f)" % (camera[4], camera[5]))
        # A key press right after a tumble drag is sometimes lost under the CI display, so press it again.
        # The tumble keeps the framed pivot and distance, so this Frame All may leave the camera as it
        # is and bring a single repaint: a second swap is not owed, only one after the framing lands.
        ok = False
        for _ in range(3):
            v.setProperty("natronSceneFramedBounds", None)
            frames = swapped()
            key(v, Qt.Key_A)
            ok = yield ("until", lambda: framing_drawn(frames), POLL_TIMEOUT_S / 3)
            if ok:
                break
        drawn = drawn_view()
        check(ok, "Frame All is drawn in the angled view (framed bounds %r, free camera %r, frames swapped %d -> %d, "
                  "drawn view %s, scene drawn %r, view mode %r)"
              % (framed_bounds(), free_camera(), frames, swapped(), "None" if drawn is None else "%d values" % len(drawn),
                 scene_drawn(), prop("natronSceneViewMode")))
        check(prop("natronSceneViewMode") == "perspective", "Frame All keeps the perspective view (%r)" % (prop("natronSceneViewMode"),))

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))
        v = view()
        key(v, Qt.Key_Z)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "front", POLL_TIMEOUT_S)
        require(ok, "Z shows the front view (%r)" % (prop("natronSceneViewMode"),))
        frames = swapped()
        key(v, Qt.Key_A)
        ok = yield ("until", lambda: drawn_since(frames) and drawn_view() is not None, POLL_TIMEOUT_S)
        require(ok, "Frame All is applied")
        ok = yield ("until", lambda: drawn_since(frames + 1), POLL_TIMEOUT_S)
        require(ok, "the framed view is drawn")

        section("before")
        start = read_bounds()
        check(floats_at(start[LOW], LOW_AT) and floats_at(start[HIGH], HIGH_AT),
              "the cubes float where the scene puts them (%r)" % (start,))
        low_at, high_at = on_screen(LOW_AT), on_screen(HIGH_AT)
        require(low_at is not None and high_at is not None, "the cubes are in front of the eye")
        picked = yield from click(v, low_at)
        check(picked == [LOW], "a click picks %s (%r)" % (LOW, picked))
        picked = yield from click(v, high_at, SHIFT)
        require(picked == sorted([LOW, HIGH]), "a Shift+click adds %s (%r)" % (HIGH, picked))
        frames = swapped()
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        check(ok, "the selection is drawn")
        yield from angled_view(v)
        save_view("m786-before.png")

        section("cancel")
        # End and Escape reach the view before the event loop runs again, so the solve's result is
        # posted after the cancel whatever its speed: the drop is cancelled once it has been solved.
        count = drops()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_End)
        running = bool(prop("natronSceneDropRunning"))
        QTest.keyClick(v, Qt.Key_Escape)
        QApplication.processEvents()
        check(running, "End starts a drop")
        ok = yield ("until", lambda: drops() > count, POLL_TIMEOUT_S)
        require(ok, "the cancelled drop ends within %ds (%r)" % (POLL_TIMEOUT_S, prop("natronSceneTransformMessage")))
        message = str(prop("natronSceneTransformMessage") or "")
        check("cancelled" in message, "Escape reports the drop cancelled (%r)" % (message,))
        result = [int(x) for x in (prop("natronSceneDropResult") or [])]
        check(result == [0, 0], "a cancelled drop drops nothing (%r)" % (result,))
        source = viewer.getInput(0)
        check(source is not None and source.getScriptName() == usd.getScriptName(),
              "a cancelled drop inserts no node (%r)" % (source.getPluginID() if source else None,))
        kept = read_bounds()
        check(floats_at(kept[LOW], LOW_AT) and floats_at(kept[HIGH], HIGH_AT), "a cancelled drop moves nothing (%r)" % (kept,))
        check(selection() == sorted([LOW, HIGH]), "the selection survives the cancel (%r)" % (selection(),))

        section("drop")
        count = drops()
        frames = swapped()
        key(v, Qt.Key_End)
        ok = yield ("until", lambda: drops() > count, POLL_TIMEOUT_S)
        require(ok, "End drops the selection within %ds (%r)" % (POLL_TIMEOUT_S, prop("natronSceneTransformMessage")))
        result = [int(x) for x in (prop("natronSceneDropResult") or [])]
        report("NOTE drop message %r" % (prop("natronSceneTransformMessage"),))
        check(result == [2, 0], "both cubes land and none misses (%r)" % (result,))
        source = viewer.getInput(0)
        check(source is not None and "EditTransform" in source.getPluginID(),
              "the drop writes into a USDEditTransform after the read (%r)" % (source.getPluginID() if source else None,))
        dropped = read_bounds()
        check(rests_on(dropped[LOW], LOW_GROUND, LOW_AT), "%s rests on the low step at y = %g (%r)" % (LOW, LOW_GROUND, dropped[LOW]))
        check(rests_on(dropped[HIGH], HIGH_GROUND, HIGH_AT), "%s rests on the high step at y = %g (%r)" % (HIGH, HIGH_GROUND, dropped[HIGH]))
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        check(ok, "the dropped cubes are drawn")
        frames = swapped()
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        yield from angled_view(v)
        save_view("m786-after.png")

        section("undo")
        trigger("undo")
        back = None
        for _ in range(int(POLL_TIMEOUT_S * 2)):
            back = read_bounds()
            if floats_at(back[LOW], LOW_AT) and floats_at(back[HIGH], HIGH_AT):
                break
            yield ("sleep", 500)
        check(floats_at(back[LOW], LOW_AT) and floats_at(back[HIGH], HIGH_AT),
              "one Undo puts both cubes back (%r)" % (back,))

        level.setValue(original_level)
        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        from guitest import finish
        finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
