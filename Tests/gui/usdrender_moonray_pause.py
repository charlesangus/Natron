"""Pause in the 2D viewer pauses a MoonRay render in Render Prep, before any image: its render process stops
where it is, the readout marks the status paused, and resuming goes on in the same render process, whose
samples then rise.

Graph: USDRead(scene-moonray-looks-sphere.usda) into USDRenderSettings (Default Renderer MoonRay,
pixel samples 2, light and BSDF samples 8) into USDRender with Progressive on into Viewer1. The readout
is the ViewerGL's "natronRefinementOverlay" property; the render processes are this process's children
named execComp, whose /proc state is T while stopped. Pause is the viewer's "Pause Updates" button. If MoonRay
is not available the run is skipped with a PASS line. It checks:
  - before the first counter the readout shows a status, with one render process running;
  - Pause marks the readout's status "(paused)" and stops the render process, which stays alive;
  - after resuming, the readout counts samples, and the count rises;
  - the render process is the same one throughout: the session was not made again;
  - screenshots of the paused status and of the counter after resuming are saved.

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
# Wall-clock seconds: MoonRay on a CI runner can take minutes to leave Render Prep, and more to its first image.
PREP_TIMEOUT_S = 600.0
REFINE_TIMEOUT_S = 600.0
STARTUP_TIMEOUT_S = 60.0
PAUSE_BOUND_S = 5.0
HELD_S = 3.0
SETTLE_MS = 500
SAMPLE_MS = 20
SIZE = (640, 360)
MOONRAY_ID = "HdMoonrayRendererPlugin"
CAMERA = "/World/Cam"
PIXEL_SAMPLES = 2
LIGHT_SAMPLES = 8
BSDF_SAMPLES = 8
COUNTER = re.compile("^(\\d+) / (\\d+) samples( \\(paused\\))?( \u00b7 [0-9.]+ [GM]B)?$")
PAUSED = " (paused)"

try:
    from PySide6.QtWidgets import QAbstractButton, QApplication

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

    def counter():
        """The sample count the readout shows, or None when it shows none."""
        m = COUNTER.match(overlay())
        return int(m.group(1)) if m else None

    def pause_button():
        tabs = [t for t in widgets_of("ViewerTab") if t.isVisible()]
        if not tabs:
            return None
        _held.append(tabs[0])
        for b in tabs[0].findChildren(QAbstractButton):
            try:
                if b.isCheckable() and "Pause Updates" in b.toolTip():
                    _held.append(b)
                    return b
            except RuntimeError:
                continue
        return None

    def process_state(pid):
        try:
            with open("/proc/%d/stat" % pid) as f:
                line = f.read()
        except OSError:
            return ""
        return line[line.rfind(")") + 2:].split()[0]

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
        app.addFormat("moonrayPause %dx%d" % SIZE)

        def pick_format(fmt):
            if fmt is None:
                return False
            ids = options(fmt)
            index = next((i for i, o in enumerate(ids) if "moonrayPause" in o), None)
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

        processes = render_processes()
        require(len(processes) == 1, "one render process runs (%r)" % (processes,))
        process = processes[0]
        seen = set(processes)

        section("pause")
        button = pause_button()
        require(button is not None, "the viewer has a Pause Updates button")
        require(not button.isChecked(), "the viewer starts unpaused")
        button.click()
        QApplication.processEvents()
        ok = yield ("until", lambda: overlay().endswith(PAUSED) or (PAUSED + " \u00b7") in overlay(), PAUSE_BOUND_S)
        check(ok, "Pause marks the readout's status paused (%r)" % (overlay(),))
        check(COUNTER.match(overlay()) is None, "the paused readout is a status, not a samples count (%r)" % (overlay(),))
        ok = yield ("until", lambda: process_state(process) == "T", PAUSE_BOUND_S)
        check(ok, "Pause stops the render process (state %r)" % (process_state(process),))
        shot("usdrender-moonray-pause-paused.png")
        held_until = time.monotonic() + HELD_S
        while time.monotonic() < held_until:
            seen.update(render_processes())
            yield ("sleep", SAMPLE_MS)
        check(process_state(process) == "T", "the render process stays stopped while paused (state %r)" % (process_state(process),))
        check(PAUSED in overlay(), "the readout stays paused (%r)" % (overlay(),))

        section("resume")
        button = pause_button()
        require(button is not None and button.isChecked(), "the Pause Updates button shows paused")
        button.click()
        QApplication.processEvents()
        first = None
        rose = None
        began = time.monotonic()
        deadline = began + REFINE_TIMEOUT_S
        while time.monotonic() < deadline:
            seen.update(render_processes())
            c = counter()
            if c is not None and first is None:
                first = c
                shot("usdrender-moonray-pause-resumed.png")
            if c is not None and first is not None and c > first:
                rose = c
                break
            yield ("sleep", SAMPLE_MS)
        report("NOTE after resuming: first count %r, then %r, %.0f s; render processes seen %r"
               % (first, rose, time.monotonic() - began, sorted(seen)))
        check(first is not None, "after resuming the readout counts samples (%r)" % (overlay(),))
        check(rose is not None, "the count rises after resuming (%r)" % (overlay(),))
        check(process_state(process) not in ("", "T", "Z"), "the render process runs again (state %r)" % (process_state(process),))
        check(seen == {process}, "the render goes on in the same render process (%r, first %d)" % (sorted(seen), process))

    run(steps())
except Exception:
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "setup error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
