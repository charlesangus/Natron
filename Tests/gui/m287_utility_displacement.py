"""Natron Utility's texture displacement in the viewer.

Scene (a stage the script writes with pxr): a Catmull-Clark grid in the XZ plane with a vertex st
primvar, seen from above and in front by one camera. Graph: USDRead into USDAssignMaterial (the
material on its Material input is a USDPreviewSurface) into USDRenderSettings (Default Renderer
Natron Utility) into a USDRender with Renderer Natron Utility and its Headlight on, into Viewer1.
In a 1920x1080 window the script checks that the viewer re-renders, which it reads as the viewer
going stale after the edit and then showing a lit, settled image, with its image changing and the
main thread's heartbeat staying within budget, after each of:
  - the flat grid with Subdivision Surfaces off;
  - Subdivision Surfaces on;
  - a constant Displacement;
  - a height texture on Displacement Texture;
  - Subdivision Surfaces off again, which takes the displacement away;
and that Storm still draws the displaced material. It saves m287-displacement-*.png.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    NATRON_GUI_TEST_OUT=build/m287-shots GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m287_utility_displacement.py build/fast/App/Natron
Exit status 0 only if every check passed.
"""
import os
import struct
import sys
import time
import traceback
import zlib

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 120.0
WATCHDOG_S = 280
SETTLE_MS = 500
# How long the viewer's image must hold still before a render counts as finished.
STABLE_S = 1.0
HEARTBEAT_MS = 10
HEARTBEAT_BUDGET_MS = 100.0
# Software GL holds the main thread 75-170 ms on any repaint, with no read at all, waiting for the
# rasteriser to flush.
HEARTBEAT_BLOCKED_BUDGET_MS = 400.0
FORMAT_W = 480
FORMAT_H = 270
UTILITY_ID = "HdNatronUtilityRendererPlugin"
STORM_ID = "HdStormRendererPlugin"
GRID_HALF = 4.0
GRID_CELLS = 8
CAMERA_POSITION = (0.0, 3.0, 9.0)
CONSTANT_DISPLACEMENT = 1.0
# The headlight meets the grid at the camera's 18 degree elevation, so it lights the surface by about
# a third of its albedo, which leaves the material's 0.18 default below LIT_MIN on the viewer.
DIFFUSE = 0.8
HEIGHT_TEXTURE_SIZE = 32
LIT_MIN = 40
# Pixels, sampled every second pixel, that must differ between two states for the image to count
# as changed.
CHANGED_MIN_PIXELS = 150
PIXEL_DIFF_MIN = 24

try:
    import NatronEngine
    from PySide6.QtCore import QPoint, QPointF, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow
    from pxr import Gf, Sdf, Usd, UsdGeom, Vt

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

    def build_stage(path):
        stage = Usd.Stage.CreateNew(path)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        world = UsdGeom.Xform.Define(stage, "/World")
        stage.SetDefaultPrim(world.GetPrim())
        mesh = UsdGeom.Mesh.Define(stage, "/World/Grid")
        n = GRID_CELLS + 1
        points = []
        st = []
        for j in range(n):
            for i in range(n):
                u = i / float(GRID_CELLS)
                v = j / float(GRID_CELLS)
                points.append((GRID_HALF * (2.0 * u - 1.0), 0.0, GRID_HALF * (2.0 * v - 1.0)))
                st.append((u, v))
        indices = []
        for j in range(GRID_CELLS):
            for i in range(GRID_CELLS):
                a = j * n + i
                # Counter-clockwise seen from +Y, so the limit normal points up.
                indices.extend([a, a + n, a + n + 1, a + 1])
        mesh.CreatePointsAttr(Vt.Vec3fArray(points))
        mesh.CreateFaceVertexCountsAttr(Vt.IntArray([4] * (GRID_CELLS * GRID_CELLS)))
        mesh.CreateFaceVertexIndicesAttr(Vt.IntArray(indices))
        mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.catmullClark)
        mesh.CreateDisplayColorAttr(Vt.Vec3fArray([(0.9, 0.9, 0.9)]))
        primvar = UsdGeom.PrimvarsAPI(mesh).CreatePrimvar("st", Sdf.ValueTypeNames.TexCoord2fArray,
                                                          UsdGeom.Tokens.vertex)
        primvar.Set(Vt.Vec2fArray(st))
        camera = UsdGeom.Camera.Define(stage, "/World/Cam")
        camera.CreateFocalLengthAttr(24.0)
        camera.CreateHorizontalApertureAttr(36.0)
        camera.CreateVerticalApertureAttr(20.25)
        camera.CreateClippingRangeAttr(Gf.Vec2f(0.1, 100.0))
        view = Gf.Matrix4d()
        view.SetLookAt(Gf.Vec3d(*CAMERA_POSITION), Gf.Vec3d(0, 0, 0), Gf.Vec3d(0, 1, 0))
        camera.AddTransformOp().Set(view.GetInverse())
        stage.GetRootLayer().Save()

    def write_height_png(path):
        """A left-to-right ramp of 8-bit grey, 0 at the left edge and 255 at the right."""
        def chunk(kind, data):
            body = kind + data
            return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

        size = HEIGHT_TEXTURE_SIZE
        row = b"\x00" + bytes(round(255 * x / (size - 1)) for x in range(size))
        header = struct.pack(">IIBBBBB", size, size, 8, 0, 0, 0, 0)
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(row * size))
                    + chunk(b"IEND", b""))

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

    def image_box(gl):
        """The rendered image's rectangle in widget pixels, which leaves out the viewer's banner."""
        a = to_widget(gl, (0, FORMAT_H))
        b = to_widget(gl, (FORMAT_W, 0))
        require(a is not None and b is not None, "the viewer reports its image placement")
        left, right = sorted((int(a.x()), int(b.x())))
        top, bottom = sorted((int(a.y()), int(b.y())))
        return max(left, 0), max(top, 0), min(right, gl.width()), min(bottom, gl.height())

    def changed_pixels(first, second, box):
        left, top, right, bottom = box
        n = 0
        for y in range(top, bottom, 2):
            for x in range(left, right, 2):
                a = first.pixelColor(x, y)
                b = second.pixelColor(x, y)
                if abs(a.red() - b.red()) + abs(a.green() - b.green()) + abs(a.blue() - b.blue()) >= PIXEL_DIFF_MIN:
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
    scene_path = os.path.join(OUT, "m287-scene.usda")
    height_path = os.path.join(OUT, "m287-height.png")
    build_stage(scene_path)
    write_height_png(height_path)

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
        material = make("USDPreviewSurface", 200, 0)
        material.getParam("diffuseColor").set(DIFFUSE, DIFFUSE, DIFFUSE, 1.0)
        assign = make("USDAssignMaterial", 0, 100)
        settings = make("USDRenderSettings", 0, 200)
        render = make("USDRender", 0, 300)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 400)
        read.getParam("filename").setValue(scene_path)
        assign.getParam("primPattern").setValue("/World/Grid")
        require(assign.connectInput(0, read), "connect the USDRead to the USDAssignMaterial's Scene input")
        require(assign.connectInput(1, material), "connect the USDPreviewSurface to the USDAssignMaterial's Material input")
        require(settings.connectInput(0, assign), "connect the USDAssignMaterial to the USDRenderSettings")
        require(render.connectInput(0, settings), "connect the USDRenderSettings to the USDRender")
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        require(choose(render.getParam("renderer"), UTILITY_ID), "USDRender's Renderer lists Natron Utility")
        # The stage has no light of its own, and unlit the grid is as black as the background.
        headlight = render.getParam("headlight")
        require(headlight is not None, "USDRender has a Headlight parameter")
        headlight.setValue(True)
        displacement = material.getParam("displacement")
        displacement_texture = material.getParam("displacementTexture")
        require(displacement is not None, "USDPreviewSurface has a Displacement parameter")
        require(displacement_texture is not None, "USDPreviewSurface has a Displacement Texture parameter")
        check(displacement.getValue() == 0.0, "Displacement is 0 by default")
        require(material.getMaxInputCount() >= 6, "USDPreviewSurface has a Displacement image input")

        ok = yield ("until", lambda: settings.getParam("camera") is not None
                    and "/World/Cam" in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists the camera")
        choose(settings.getParam("camera"), "/World/Cam")

        app.addFormat("m287Displacement %dx%d" % (FORMAT_W, FORMAT_H))
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            index = next((i for i, o in enumerate(options(fmt)) if "m287Displacement" in o), None)
            if index is not None:
                fmt.setValue(index)
        settings.getParam("NatronParamFormatSize").set(FORMAT_W, FORMAT_H)

        subdivision = None
        for p in settings.getParams():
            name = str(p.getScriptName())
            if name.lower().startswith("natronutility") and name.endswith("SubdivisionSurfaces"):
                subdivision = p
        require(subdivision is not None, "the Natron Utility settings have a Subdivision Surfaces parameter")
        check(subdivision.getValue() is False, "Subdivision Surfaces is off by default")

        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "the Viewer shows the USDRender")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gl = viewer_gl()
        require(gl is not None, "the viewer is visible")
        centre = (FORMAT_W / 2.0, FORMAT_H / 2.0)

        def centre_lit_in(image):
            if bool(gl.property("natronViewerStale")):
                return False
            pos = to_widget(gl, centre)
            return pos is not None and gl.rect().contains(pos.toPoint()) and lit(image, pos)

        def centre_lit():
            return centre_lit_in(grab(gl))

        def stale_transitions():
            return int(gl.property("natronViewerStaleTransitions") or 0)

        def rendered_since(transitions_before):
            """True once the viewer has gone stale after transitions_before, is current again with the
            centre lit, and two grabs STABLE_S apart match, so the image is one rendered after the edit."""
            last = {"image": None, "since": 0.0}

            def predicate():
                if stale_transitions() <= transitions_before:
                    return False
                image = grab(gl)
                if not centre_lit_in(image):
                    last["image"] = None
                    return False
                now = time.monotonic()
                if last["image"] is not None and image == last["image"]:
                    return now - last["since"] >= STABLE_S
                last["image"] = image
                last["since"] = now
                return False

            return predicate

        def settle(transitions_before=None):
            if transitions_before is None:
                yield ("sleep", SETTLE_MS)
                ok = yield ("until", centre_lit, RENDER_TIMEOUT_S)
                yield ("sleep", SETTLE_MS)
                return ok
            ok = yield ("until", rendered_since(transitions_before), RENDER_TIMEOUT_S)
            return ok

        state = {}

        def rerender(label, expect_change, edit, shot_name):
            """Applies edit, waits for the viewer to settle and checks the image against the last state."""
            beat = Heartbeat()
            beat.start()
            transitions = stale_transitions()
            edit()
            ok = yield from settle(transitions)
            check_heartbeat(beat, label)
            check(ok, "%s: the viewer re-renders" % label)
            image = grab(gl)
            box = image_box(gl)
            n = changed_pixels(state["image"], image, box)
            report("NOTE %s: %d sampled pixels changed" % (label, n))
            if expect_change:
                check(n >= CHANGED_MIN_PIXELS, "%s: the image changes (%d pixels)" % (label, n))
            else:
                check(n < CHANGED_MIN_PIXELS, "%s: the image is unchanged (%d pixels)" % (label, n))
            state["image"] = image
            save_viewer(gl, shot_name)

        section("flat")
        ok = yield from settle()
        require(ok, "the grid renders with Subdivision Surfaces off")
        state["image"] = grab(gl)
        save_viewer(gl, "m287-displacement-1-flat.png")

        section("displacement without subdivision")
        yield from rerender("a constant Displacement with Subdivision Surfaces off", False,
                            lambda: displacement.setValue(CONSTANT_DISPLACEMENT),
                            "m287-displacement-2-off-constant.png")

        section("subdivision on")
        yield from rerender("turning Subdivision Surfaces on", True,
                            lambda: subdivision.setValue(True), "m287-displacement-3-constant.png")

        section("zero displacement")
        yield from rerender("zeroing Displacement", True,
                            lambda: displacement.setValue(0.0), "m287-displacement-4-zero.png")

        section("constant displacement")
        yield from rerender("setting a constant Displacement", True,
                            lambda: displacement.setValue(CONSTANT_DISPLACEMENT), "m287-displacement-5-constant.png")

        section("displacement texture")
        yield from rerender("attaching a Displacement Texture", True,
                            lambda: displacement_texture.set(height_path), "m287-displacement-6-texture.png")

        section("subdivision off")
        yield from rerender("turning Subdivision Surfaces off", True,
                            lambda: subdivision.setValue(False), "m287-displacement-7-flat-again.png")

        section("storm")
        renderer = render.getParam("renderer")
        transitions = stale_transitions()
        require(choose(renderer, STORM_ID), "USDRender's Renderer lists Storm")
        ok = yield from settle(transitions)
        check(ok, "Storm draws the material that authors a displacement output")
        save_viewer(gl, "m287-displacement-8-storm.png")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
