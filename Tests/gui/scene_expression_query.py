"""Expressions that read a scene, evaluated on the main thread of the GUI.

Sections:
  - follow: a Transform's translate expression reads a USDCamera's prim translate. A main-thread
    read starts the query and gives the default, and waitForSceneQueries() then get() gives the
    camera's value. Setting the camera's translate knob step by step, as a drag does, the
    Transform's knob follows each step within a timeout with no reload.
  - heavy: a Double knob's expression reads the root bound of a large scene after
    scene.load("/"). While that runs, the main thread's worst gap, from a 10 ms heartbeat timer
    less the time it waited for a CPU, stays within STALL_LIMIT_MS; once waitForSceneQueries()
    returns, get() gives the same size as the scene read directly from the script.
  - close: the project is saved, so that the reset does not ask to save, then reset while a heavy
    query is in flight; the reset returns, the query ends within the timeout, and a node can be
    created after.

The large scene is $NATRON_SCENE_QUERY_STAGE, else the Island scene under .local/usd of the
checkout, else a generated flat file of FLAT_PRIMS spheres in the output folder.

Run through Tests/gui/run-gui-test.sh. Results go to $NATRON_GUI_TEST_OUT/results.txt.
Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
QUERY_TIMEOUT_MS = 600000
SETTLE_MS = 200
HEARTBEAT_MS = 10
STALL_LIMIT_MS = 50.0
WATCHDOG_S = 1500
DRAG_STEPS = 12
FLAT_PRIMS = 20000
CLOSE_FRAME = 7
CAMERA_PRIM = "/camera1"

try:
    import faulthandler

    from PySide6.QtCore import QTimer

    import guitest as gt
    from guitest import check, report, require, run, section

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def write_flat(path):
        with open(path, "w") as f:
            f.write('#usda 1.0\n(\n    defaultPrim = "World"\n)\n\ndef Xform "World"\n{\n')
            for i in range(FLAT_PRIMS):
                f.write('    def Sphere "S%d"\n    {\n        double radius = 0.5\n'
                        '        float3[] extent = [(-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)]\n'
                        '        double3 xformOp:translate = (%d, %d, 0)\n'
                        '        uniform token[] xformOpOrder = ["xformOp:translate"]\n    }\n'
                        % (i, i % 200, i // 200))
            f.write('}\n')

    def heavy_stage():
        candidates = [os.environ.get("NATRON_SCENE_QUERY_STAGE", "")]
        root = gt.ROOT
        for _ in range(3):
            candidates.append(os.path.join(root, ".local", "usd", "island.usda"))
            root = os.path.dirname(root)
        for c in candidates:
            if c and os.path.isfile(c):
                return c
        path = os.path.join(gt.OUT, "scene-expression-query-flat.usda")
        write_flat(path)
        report("NOTE no Island scene found; using a generated flat file of %d spheres" % FLAT_PRIMS)
        return path

    def main_thread_waited_ms():
        """The calling thread's total time ready to run without a CPU."""
        with open("/proc/thread-self/schedstat") as f:
            return int(f.read().split()[1]) / 1000000.0

    # A gap leaves out the time the thread waited for a CPU, which a host busy composing adds.
    class Window(object):
        def __init__(self):
            self.timer = QTimer()
            self.timer.setInterval(HEARTBEAT_MS)
            self.timer.timeout.connect(self.tick)
            self.worst = 0.0
            self.worst_wall = 0.0
            self.last = 0.0
            self.waited = 0.0

        def tick(self):
            now = time.monotonic()
            waited = main_thread_waited_ms()
            wall = (now - self.last) * 1000.0 - HEARTBEAT_MS
            self.worst_wall = max(self.worst_wall, wall)
            self.worst = max(self.worst, wall - (waited - self.waited))
            self.last = now
            self.waited = waited

        def start(self):
            self.worst = 0.0
            self.worst_wall = 0.0
            self.last = time.monotonic()
            self.waited = main_thread_waited_ms()
            self.timer.start()

        def stop(self):
            self.tick()
            self.timer.stop()
            return self.worst

    window = Window()

    def near(a, b, tolerance=1e-6):
        return abs(a - b) <= tolerance * max(1.0, abs(a), abs(b))

    def pending():
        return not app.waitForSceneQueries(0)

    def make_camera(x, y, z):
        camera = app.createNode("USDCamera")
        require(camera is not None, "create USDCamera", gt.plugin_problem("USDCamera"))
        camera.getParam("primPath").setValue(CAMERA_PRIM)
        camera.getParam("translate").set(x, y, z)
        return camera

    def make_heavy_reader(path):
        reader = app.createNode("USDRead")
        require(reader is not None, "create USDRead", gt.plugin_problem("USDRead"))
        reader.getParam("filename").setValue(path)
        return reader

    def bound_expression(reader, axis):
        return "%s.scene().load('/').prim('/').boundSize()[%d]" % (reader.getScriptName(), axis)

    def steps():
        section("follow")
        camera = make_camera(3.0, 4.0, 5.0)
        transform = app.createNode("Transform")
        require(transform is not None, "create Transform", gt.plugin_problem("Transform"))
        translate = transform.getParam("translate")
        for axis in (0, 1):
            require(translate.setExpression("%s.scene().prim('%s').translate()[%d]" % (camera.getScriptName(), CAMERA_PRIM, axis),
                                            False, axis),
                    "set the translate expression of dimension %d" % axis)
        translate.getValue(0)
        translate.getValue(1)
        check(app.waitForSceneQueries(), "waitForSceneQueries() returns once the camera reads are done")
        check(near(translate.getValue(0), 3.0) and near(translate.getValue(1), 4.0),
              "after waitForSceneQueries() the Transform reads the camera's translate (got %r, %r)"
              % (translate.getValue(0), translate.getValue(1)))

        cameraTranslate = camera.getParam("translate")
        for i in range(DRAG_STEPS):
            x = 3.0 + 0.5 * (i + 1)
            cameraTranslate.set(x, 4.0, 5.0)
            ok = yield ("until", lambda: near(translate.getValue(0), x), POLL_TIMEOUT_S)
            if not check(ok, "drag step %d: the Transform follows the camera to %.1f (got %r)" % (i + 1, x, translate.getValue(0))):
                break

        section("heavy")
        stage = heavy_stage()
        report("NOTE heavy scene: %s" % stage)
        reader = make_heavy_reader(stage)
        holder = app.createNode("Transform")
        require(holder is not None, "create the Transform that holds the bound expression")
        size = holder.getParam("translate")
        require(size.setExpression(bound_expression(reader, 0), False, 0), "set the root bound expression")
        yield ("sleep", SETTLE_MS)

        window.start()
        first = size.getValue(0)
        ok = yield ("until", lambda: not pending(), QUERY_TIMEOUT_MS / 1000.0)
        worst = window.stop()
        report("NOTE root bound: first read %r, worst main-thread gap %.1f ms, %.1f ms with waiting for a CPU (budget %.0f ms)"
               % (first, worst, window.worst_wall, STALL_LIMIT_MS))
        require(ok, "the root bound query ends within %d s" % (QUERY_TIMEOUT_MS // 1000))
        check(worst <= STALL_LIMIT_MS, "the main thread's worst gap %.1f ms stays within %.0f ms while the root bound runs"
              % (worst, STALL_LIMIT_MS))
        check(app.waitForSceneQueries(), "waitForSceneQueries() returns after the root bound")
        direct = eval(bound_expression(reader, 0), {reader.getScriptName(): reader})
        value = size.getValue(0)
        check(direct > 0.0 and near(value, direct, 1e-4),
              "get() gives the root bound read directly (got %r, direct %r)" % (value, direct))

        section("close")
        other = make_heavy_reader(stage)
        late = app.createNode("Transform")
        require(late is not None, "create the Transform for the in-flight query")
        lateSize = late.getParam("translate")
        require(lateSize.setExpression(bound_expression(other, 1), False, 1), "set a second root bound expression")
        # A project with nodes that is not saved asks whether to save it, modally, before a reset.
        require(app.saveProjectAs(os.path.join(gt.OUT, "scene-expression-query-close.ntpz")),
                "save, so the reset does not ask to save")
        # The save runs events, which can end a query started before it; a frame not read yet
        # starts another without changing the project.
        lateSize.getValueAtTime(CLOSE_FRAME, 1)
        check(pending(), "a root bound query is in flight before the reset")
        del lateSize, late, other, reader, holder, size, transform, translate, camera, cameraTranslate
        started = time.monotonic()
        require(app.resetProject(), "reset the project with a query in flight")
        report("NOTE the reset took %.1f s" % (time.monotonic() - started))
        check(app.waitForSceneQueries(int(POLL_TIMEOUT_S * 1000)), "no query is left running after the reset")
        yield ("sleep", SETTLE_MS)
        after = app.createNode("Transform")
        check(after is not None, "a node can be created after the reset")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
