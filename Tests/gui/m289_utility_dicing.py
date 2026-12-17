"""Natron Utility's screen-space dicing in the viewer.

Scene (a stage the script writes with pxr): one Catmull-Clark cube, 4 units across, at the origin,
seen straight on by a near and a far camera and by cameras orbiting it. Graph: USDRead into
USDRenderSettings (Default Renderer Natron Utility) into a USDRender with Renderer Natron Utility
and its Headlight on, into Viewer1. In a 1920x1080 window the script checks that:
  - with Subdivision Surfaces off the cube fills its cage: a probe near a cage corner is lit;
  - with it on the corner is cut away by the limit surface, the lit area shrinks, and the middle of
    the cube stays lit;
  - moving the render camera back (dolly) and around the cube (orbit) re-dices: each frame settles,
    the far view is still rounded, and the main thread's heartbeat stays within budget;
and saves m289-dicing-off.png, m289-dicing-near.png, m289-dicing-far.png and the orbit frames.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    NATRON_GUI_TEST_OUT=build/m289-shots GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m289_utility_dicing.py build/fast/App/Natron
Exit status 0 only if every check passed.
"""
import math
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 120.0
WATCHDOG_S = 280
SETTLE_MS = 500
HEARTBEAT_MS = 10
HEARTBEAT_BUDGET_MS = 100.0
# Software GL holds the main thread 75-170 ms on any repaint, with no read at all, waiting for the
# rasteriser to flush.
HEARTBEAT_BLOCKED_BUDGET_MS = 400.0
FORMAT_W = 480
FORMAT_H = 270
UTILITY_ID = "HdNatronUtilityRendererPlugin"
CUBE_HALF = 2.0
NEAR_Z = 8.0
FAR_Z = 16.0
ORBIT_STEPS = 4
ORBIT_AZIMUTH_DEG = 25.0
# The camera sees 12 units across at 8 units' distance, so a cage half-width of 2 is 80 pixels there
# and 40 at 16 units.
PIXELS_PER_UNIT_AT_NEAR = FORMAT_W / 12.0
# A cage corner lies outside the cube's limit surface; probing 90% of the way out to it is lit
# only when the cage is rendered as it is. The lower corner is probed because the viewer's warning
# banner overlays the top of the image and is itself bright.
CORNER_FRACTION = 0.9
LIT_MIN = 40
NEUTRAL_MAX_SPREAD = 24
ROUNDED_AREA_MAX_RATIO = 0.9

try:
    import NatronEngine
    from PySide6.QtCore import QPoint, QPointF, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow
    from pxr import Gf, Usd, UsdGeom, Vt

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, section

    import faulthandler
    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # A child widget's wrapper dies with its parent's; widgets found once are held.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def camera_path(name):
        return "/World/" + name

    def orbit_name(i):
        return "CamOrbit%d" % i

    def add_camera(stage, name, position, target):
        camera = UsdGeom.Camera.Define(stage, camera_path(name))
        camera.CreateFocalLengthAttr(24.0)
        camera.CreateHorizontalApertureAttr(36.0)
        camera.CreateVerticalApertureAttr(20.25)
        camera.CreateClippingRangeAttr(Gf.Vec2f(0.1, 100.0))
        view = Gf.Matrix4d()
        view.SetLookAt(Gf.Vec3d(*position), Gf.Vec3d(*target), Gf.Vec3d(0, 1, 0))
        camera.AddTransformOp().Set(view.GetInverse())

    def build_stage(path):
        stage = Usd.Stage.CreateNew(path)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        world = UsdGeom.Xform.Define(stage, "/World")
        stage.SetDefaultPrim(world.GetPrim())
        mesh = UsdGeom.Mesh.Define(stage, "/World/Cube")
        h = CUBE_HALF
        mesh.CreatePointsAttr(Vt.Vec3fArray([(-h, -h, -h), (h, -h, -h), (h, h, -h), (-h, h, -h),
                                              (-h, -h, h), (h, -h, h), (h, h, h), (-h, h, h)]))
        mesh.CreateFaceVertexCountsAttr(Vt.IntArray([4] * 6))
        mesh.CreateFaceVertexIndicesAttr(Vt.IntArray([0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4,
                                                       2, 3, 7, 6, 0, 4, 7, 3, 1, 2, 6, 5]))
        mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.catmullClark)
        mesh.CreateDisplayColorAttr(Vt.Vec3fArray([(0.9, 0.9, 0.9)]))
        add_camera(stage, "CamNear", (0, 0, NEAR_Z), (0, 0, 0))
        add_camera(stage, "CamFar", (0, 0, FAR_Z), (0, 0, 0))
        for i in range(ORBIT_STEPS):
            a = math.radians(ORBIT_AZIMUTH_DEG * (i + 1))
            add_camera(stage, orbit_name(i), (NEAR_Z * math.sin(a), 0, NEAR_Z * math.cos(a)), (0, 0, 0))
        stage.GetRootLayer().Save()

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def options(p):
        return [str(o) for o in p.getOptions()]

    def choose(p, *wanted):
        """Sets a choice parameter to the entry whose id matches one of wanted, ignoring case."""
        lowered = [o.lower() for o in options(p)]
        for w in wanted:
            if w.lower() in lowered:
                p.set(lowered.index(w.lower()))
                return True
        return False

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def viewer_gl():
        views = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def grab(gl):
        QApplication.processEvents()
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def to_widget(gl, p):
        mapping = gl.property("natronCanonicalToWidget")
        if not mapping or len(mapping) != 4:
            return None
        ox, oy, sx, sy = [float(m) for m in mapping]
        return QPointF(ox + p[0] * sx, oy + p[1] * sy)

    def lit(image, pos):
        c = image.pixelColor(int(pos.x()), int(pos.y()))
        return max(c.red(), c.green(), c.blue()) >= LIT_MIN

    def lit_area(image, top_left, bottom_right):
        # Only neutral grey inside the cage counts: the warning banner is saturated yellow and the
        # format frame line lies outside the cage.
        n = 0
        for y in range(int(top_left.y()), int(bottom_right.y()), 2):
            for x in range(int(top_left.x()), int(bottom_right.x()), 2):
                if not (0 <= x < image.width() and 0 <= y < image.height()):
                    continue
                c = image.pixelColor(x, y)
                hi = max(c.red(), c.green(), c.blue())
                if hi >= LIT_MIN and hi - min(c.red(), c.green(), c.blue()) <= NEUTRAL_MAX_SPREAD:
                    n += 1
        return n

    def save_viewer(gl, name):
        path = os.path.join(OUT, name)
        saved = grab(gl).save(path)
        report(("SHOT " if saved else "NOTE could not save ") + path)

    def main_thread_times_ms():
        """The calling thread's total time on a CPU, and total time ready to run without one."""
        with open("/proc/thread-self/schedstat") as f:
            fields = f.read().split()
        return int(fields[0]) / 1000000.0, int(fields[1]) / 1000000.0

    class Heartbeat:
        """The longest the main thread's event loop has gone without running a short timer.

        worst_cpu_ms is the most CPU one gap used, which is where work on the main thread shows.
        worst_ms leaves out the time the thread was ready to run but had no CPU.
        """

        def __init__(self):
            self.timer = QTimer()
            self.timer.setInterval(HEARTBEAT_MS)
            self.timer.timeout.connect(self.beat)
            self.reset()

        def reset(self):
            self.last = time.monotonic()
            self.cpu, self.waited = main_thread_times_ms()
            self.worst_cpu_ms = 0.0
            self.worst_ms = 0.0
            self.worst_wall_ms = 0.0

        def beat(self):
            now = time.monotonic()
            cpu, waited = main_thread_times_ms()
            gap = (now - self.last) * 1000.0
            self.worst_wall_ms = max(self.worst_wall_ms, gap)
            self.worst_ms = max(self.worst_ms, gap - (waited - self.waited))
            self.worst_cpu_ms = max(self.worst_cpu_ms, cpu - self.cpu)
            self.last = now
            self.cpu = cpu
            self.waited = waited

        def start(self):
            self.reset()
            self.timer.start()

        def stop(self):
            self.timer.stop()
            return self.worst_ms

    def check_heartbeat(beat, what):
        worst = beat.stop()
        report("NOTE worst main-thread gap %s: %.1f ms on a CPU, %.1f ms with blocking, %.1f ms with waiting for a CPU"
               % (what, beat.worst_cpu_ms, worst, beat.worst_wall_ms))
        check(beat.worst_cpu_ms <= HEARTBEAT_BUDGET_MS, "%s leaves the main thread idle (%.1f ms)" % (what, beat.worst_cpu_ms))
        check(worst <= HEARTBEAT_BLOCKED_BUDGET_MS, "%s does not block the main thread (%.1f ms)" % (what, worst))

    if not os.path.isdir(OUT):
        os.makedirs(OUT)
    scene_path = os.path.join(OUT, "m289-scene.usda")
    build_stage(scene_path)

    def steps():
        ok = yield ("until", lambda: bool([w for w in gt.widgets_of("NodeGraph") if w.isVisible()]), STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        gt.close_all_panels()

        section("graph")
        read = make("USDRead", 0, 0)
        settings = make("USDRenderSettings", 0, 100)
        render = make("USDRender", 0, 200)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 300)
        read.getParam("filename").setValue(scene_path)
        require(settings.connectInput(0, read), "connect the USDRead to the USDRenderSettings")
        require(render.connectInput(0, settings), "connect the USDRenderSettings to the USDRender")
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        require(choose(render.getParam("renderer"), UTILITY_ID), "USDRender's Renderer lists Natron Utility")
        # The stage has no light of its own, and unlit the cube is as black as the background.
        headlight = render.getParam("headlight")
        require(headlight is not None, "USDRender has a Headlight parameter")
        headlight.setValue(True)
        ok = yield ("until", lambda: settings.getParam("camera") is not None
                    and camera_path("CamNear") in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists the cameras")
        camera = settings.getParam("camera")

        app.addFormat("m289Dicing %dx%d" % (FORMAT_W, FORMAT_H))
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            index = next((i for i, o in enumerate(options(fmt)) if "m289Dicing" in o), None)
            if index is not None:
                fmt.setValue(index)
        settings.getParam("NatronParamFormatSize").set(FORMAT_W, FORMAT_H)

        def utility_knob(suffix):
            for p in settings.getParams():
                name = str(p.getScriptName())
                if name.lower().startswith("natronutility") and name.endswith(suffix):
                    return p
            return None

        subdivision = utility_knob("SubdivisionSurfaces")
        require(subdivision is not None, "the Natron Utility settings have a Subdivision Surfaces parameter")
        for suffix in ("DicingRate", "MaxSubdivisionLevel", "AdaptiveSpace", "DicingCamera", "OffscreenDicingScale",
                       "MaxSubdivTriangles"):
            check(utility_knob(suffix) is not None, "the Natron Utility settings have a %s parameter" % suffix)
        check(subdivision.getValue() is False, "Subdivision Surfaces is off by default")
        choose(camera, camera_path("CamNear"))

        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "the Viewer shows the USDRender")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gl = viewer_gl()
        require(gl is not None, "the viewer is visible")

        centre = (FORMAT_W / 2.0, FORMAT_H / 2.0)

        def corner_probe(z):
            half_px = CUBE_HALF * PIXELS_PER_UNIT_AT_NEAR * NEAR_Z / z * CORNER_FRACTION
            return (centre[0] + half_px, centre[1] - half_px)

        def centre_lit():
            if bool(gl.property("natronViewerStale")):
                return False
            pos = to_widget(gl, centre)
            return pos is not None and gl.rect().contains(pos.toPoint()) and lit(grab(gl), pos)

        def settle():
            yield ("sleep", SETTLE_MS)
            ok = yield ("until", centre_lit, RENDER_TIMEOUT_S)
            yield ("sleep", SETTLE_MS)
            return ok

        def view_of(z):
            image = grab(gl)
            corner = to_widget(gl, corner_probe(z))
            require(corner is not None and gl.rect().contains(corner.toPoint()), "the cage corner probe is inside the viewer")
            half_px = CUBE_HALF * PIXELS_PER_UNIT_AT_NEAR * NEAR_Z / z
            top_left = to_widget(gl, (centre[0] - half_px, centre[1] + half_px))
            bottom_right = to_widget(gl, (centre[0] + half_px, centre[1] - half_px))
            return lit(image, corner), lit_area(image, top_left, bottom_right)

        section("off")
        ok = yield from settle()
        require(ok, "the cube renders with Subdivision Surfaces off")
        corner_off, area_off = view_of(NEAR_Z)
        report("NOTE off: corner lit %r, lit area %d" % (corner_off, area_off))
        check(corner_off, "off: the cage corner is lit, the cube renders as its polygons")
        save_viewer(gl, "m289-dicing-off.png")

        section("on")
        subdivision.setValue(True)
        yield ("sleep", SETTLE_MS)
        ok = yield from settle()
        check(ok, "the cube renders with Subdivision Surfaces on")
        corner_on, area_on = view_of(NEAR_Z)
        report("NOTE on: corner lit %r, lit area %d (off %d)" % (corner_on, area_on, area_off))
        check(not corner_on, "on: the limit surface cuts the cage corner away")
        check(area_off > 0 and area_on < ROUNDED_AREA_MAX_RATIO * area_off,
              "on: the cube covers less than %.0f%% of its cage's area (%d of %d)" % (ROUNDED_AREA_MAX_RATIO * 100, area_on, area_off))
        save_viewer(gl, "m289-dicing-near.png")
        gt.shot("m289-dicing-window.png")

        section("dolly")
        beat = Heartbeat()
        beat.start()
        choose(camera, camera_path("CamFar"))
        ok = yield from settle()
        check_heartbeat(beat, "dollying the camera back")
        check(ok, "the far view renders")
        corner_far, area_far = view_of(FAR_Z)
        report("NOTE far: corner lit %r, lit area %d" % (corner_far, area_far))
        check(not corner_far, "far: the cube is still rounded")
        check(0 < area_far < area_on, "far: the cube covers less of the frame than near (%d, near %d)" % (area_far, area_on))
        save_viewer(gl, "m289-dicing-far.png")

        section("orbit")
        beat = Heartbeat()
        beat.start()
        for i in range(ORBIT_STEPS):
            choose(camera, camera_path(orbit_name(i)))
            ok = yield from settle()
            check(ok, "orbit step %d renders" % (i + 1))
            save_viewer(gl, "m289-dicing-orbit%d.png" % (i + 1))
        check_heartbeat(beat, "orbiting the camera")

        section("back")
        choose(camera, camera_path("CamNear"))
        ok = yield from settle()
        check(ok, "returning to the near view renders")
        corner_back, _ = view_of(NEAR_Z)
        check(not corner_back, "returning to the near view is rounded again")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
