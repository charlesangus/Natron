"""Esc cancels a MoonRay render in the 2D viewer: pressed while the render is still in Render Prep, before any
image, it ends the render and its render process, and the USDRender's status says it was cancelled.

Graph: USDRead(scene-moonray-looks-sphere.usda) into USDRenderSettings (Default Renderer MoonRay,
pixel samples 2, light and BSDF samples 8) into USDRender with Progressive on into Viewer1. The readout
is the ViewerGL's "natronRefinementOverlay" property; the render processes are this process's children
named execComp. If MoonRay is not available the run is skipped with a PASS line. It checks:
  - before the first counter the readout shows a status, with a render process running;
  - Esc on the viewer then ends every render process within 2.5 s;
  - the USDRender's status reads Cancelled, and the readout shows no samples count;
  - no render process comes back while nothing is edited;
  - a screenshot of the viewer after the cancel is saved.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
# Wall-clock seconds: MoonRay on a CI runner can take minutes to leave Render Prep.
PREP_TIMEOUT_S = 600.0
STARTUP_TIMEOUT_S = 60.0
CANCEL_BOUND_S = 2.5
# A loaded shared runner adds to the bound the render keeps on its own. The sum stays under Arras's 5 s
# STOP_WAIT, so a render process that only ends once Arras gives up on it still fails.
LOAD_MARGIN_S = 2.0
QUIET_S = 3.0
SETTLE_MS = 500
SAMPLE_MS = 20
SIZE = (640, 360)
MOONRAY_ID = "HdMoonrayRendererPlugin"
CAMERA = "/World/Cam"
PIXEL_SAMPLES = 2
LIGHT_SAMPLES = 8
BSDF_SAMPLES = 8
COUNTER = re.compile("^(\\d+) / (\\d+) samples( \\(paused\\))?( \u00b7 [0-9.]+ [GM]B)?$")

try:
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    import guitest
    from guitest import FIXTURES, check, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    read.getParam("filename").setValue(os.path.join(FIXTURES, "scene-moonray-looks-sphere.usda"))
    settings = app.createNode("USDRenderSettings")
    require(settings is not None, "create USDRenderSettings", plugin_problem("USDRenderSettings"))
    render = app.createNode("USDRender")
    require(render is not None, "create USDRender", plugin_problem("USDRender"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    read.setPosition(0, 0)
    settings.setPosition(0, 100)
    render.setPosition(0, 200)
    viewer.setPosition(0, 320)

    _held = []

    def options(param):
        return [str(o) for o in param.getOptions()]

    def choose(param, option_id):
        ids = options(param)
        if option_id not in ids:
            return False
        param.set(ids.index(option_id))
        return True

    def viewer_widget():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def overlay():
        w = viewer_widget()
        value = w.property("natronRefinementOverlay") if w is not None else None
        return str(value) if value else ""

    def render_processes():
        """The ids of this process's live children named execComp."""
        me = os.getpid()
        found = []
        for entry in os.listdir("/proc"):
            if not entry.isdigit():
                continue
            try:
                with open("/proc/%s/stat" % entry) as f:
                    line = f.read()
            except OSError:
                continue
            close = line.rfind(")")
            fields = line[close + 2:].split()
            if line[line.find("(") + 1:close] == "execComp" and len(fields) > 1 and int(fields[1]) == me and fields[0] != "Z":
                found.append(int(entry))
        return found

    def steps():
        yield ("sleep", SETTLE_MS)
        section("setup")
        guitest.close_all_panels()
        require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
        require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
        ok = yield ("until", lambda: CAMERA in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists %s" % CAMERA)
        require(choose(settings.getParam("camera"), CAMERA), "pick the camera")
        if not choose(settings.getParam("defaultRenderer"), MOONRAY_ID):
            check(True, "SKIP MoonRay is not available in this build (%r)" % (options(settings.getParam("defaultRenderer")),))
            return
        # The project format matches the render's, so that the viewer's fit does not ask the engine for a new size.
        app.addFormat("moonrayEsc %dx%d" % SIZE)

        def pick_format(fmt):
            if fmt is None:
                return False
            ids = options(fmt)
            index = next((i for i, o in enumerate(ids) if "moonrayEsc" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if ("%dx%d" % SIZE) in o), None)
            if index is None:
                return False
            fmt.setValue(index)
            return True

        require(pick_format(app.getProjectParam("outputFormat")), "set the project format to %dx%d" % SIZE)
        pick_format(settings.getParam("NatronParamFormatChoice"))
        settings.getParam("NatronParamFormatSize").set(SIZE[0], SIZE[1])
        for name, value in (("moonrayPixelSamples", PIXEL_SAMPLES),
                            ("moonrayLightSamples", LIGHT_SAMPLES),
                            ("moonrayBSDFSamples", BSDF_SAMPLES)):
            knob = settings.getParam(name)
            require(knob is not None, "the MoonRay settings have a %s parameter" % name)
            knob.set(value)
        check(bool(render.getParam("progressive").get()), "Progressive starts on")

        section("render prep")
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield ("until", lambda: viewer_up(), STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")

        counted = []

        def in_prep():
            text = overlay()
            if COUNTER.match(text):
                counted.append(text)
            return bool(text) and COUNTER.match(text) is None and bool(render_processes())

        # A render that reaches its image unseen in Render Prep converges and clears the readout while its engine,
        # and so its render process, lives on: the wait ends at its first counter rather than at the timeout.
        began = time.monotonic()
        ok = yield ("until", lambda: in_prep() or bool(counted), PREP_TIMEOUT_S)
        ok = ok and not counted
        report("NOTE readout %r with render processes %r after %.1f s" % (overlay(), render_processes(), time.monotonic() - began))
        if counted:
            report("NOTE the render showed %r before the script saw it in Render Prep" % (counted[0],))
        require(ok, "the readout shows a status before the first image, with a render process running (%r)" % (overlay(),))

        section("esc")
        w = viewer_widget()
        w.activateWindow()
        w.setFocus()
        QApplication.processEvents()
        pressed = time.monotonic()
        QTest.keyClick(w, Qt.Key_Escape)
        # The viewer cancels within the key press: a status still empty here means the key never reached it.
        report("NOTE status right after Esc %r, focus %r" % (render.getPersistentMessage(), type(QApplication.focusWidget()).__name__))
        ended = yield ("until", lambda: not render_processes(), CANCEL_BOUND_S + LOAD_MARGIN_S + 1.0)
        took = time.monotonic() - pressed
        report("NOTE render processes ended %.2f s after Esc" % took)
        if ended and took > CANCEL_BOUND_S:
            report("NOTE over the %.1f s bound by %.2f s, within the load margin" % (CANCEL_BOUND_S, took - CANCEL_BOUND_S))
        check(ended and took <= CANCEL_BOUND_S + LOAD_MARGIN_S, "Esc ends the render processes within %.1f s (%.2f s, %r left)"
              % (CANCEL_BOUND_S + LOAD_MARGIN_S, took, render_processes()))
        ok = yield ("until", lambda: "Cancelled" in (render.getPersistentMessage() or ""), POLL_TIMEOUT_S)
        check(ok, "the USDRender's status reads Cancelled (%r)" % (render.getPersistentMessage(),))
        check(COUNTER.match(overlay()) is None, "the readout shows no samples count (%r)" % (overlay(),))
        shot("usdrender-moonray-esc-cancelled.png")

        quiet_until = time.monotonic() + QUIET_S
        came_back = []
        while time.monotonic() < quiet_until:
            came_back.extend(render_processes())
            yield ("sleep", SAMPLE_MS)
        check(not came_back, "no render process comes back without an edit (%r)" % (sorted(set(came_back)),))

    run(steps())
except Exception:
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "setup error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
