"""After a USD file change whose closure walk ends after the viewer took its input's hash, the viewer
shows the new stage without anything else asking it to render.

Graph: USDRead into USDRenderSettings (Default Renderer Natron Utility, Render Mode Ray, Pixel Samples 1,
a small format) into USDRender into Viewer1. The script writes two stages into $NATRON_GUI_TEST_OUT: a
red card (A) and a blue card (B), each filling the camera's view under a white dome light, so the
viewer's centre reads as red or blue. Before any USD node exists it sets
NATRON_TEST_SCENE_WALK_DELAY_MS, which SceneFileSource reads at the first walk of the process: every
closure walk then waits WALK_DELAY_MS before it publishes, so authoring ends after the viewer took its
input's hash, and the viewer request made under that hash is dropped and must be asked for again.

Checks, with no forced re-render and no other knob touched after a change:
  1. the viewer shows A once the graph is set up;
  2. SWITCHES times, the File knob alternates between B and A, and each time the viewer shows the
     stage just named within SWITCH_TIMEOUT_S and stays on it;
  3. RELOADS times, with B named, B is rewritten on disk in another colour (green, then blue, and so
     on) and Reload is pressed, and each time the viewer shows the new colour within
     SWITCH_TIMEOUT_S and stays on it, no sooner than WALK_DELAY_MS after Reload was pressed. A
     reload shown sooner means the walk did not wait, so the request this test is about was never
     dropped and the run proves nothing.
The colour is read from a screen grab of the first visible ViewerGL (guitest.viewer_centre_colour).

Screenshots (full window, one file each): m822-a.png, and m822-switch-<n>.png or m822-reload-<n>.png
for the first switch or reload whose stage the viewer did not show.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots, the stages and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

WALK_DELAY_MS = 1000
POLL_TIMEOUT_S = 60.0
SWITCH_TIMEOUT_S = 30.0
SETTLE_MS = 700
STEADY_S = 2.0
SWITCHES = 10
RELOADS = 4
UTILITY_ID = "HdNatronUtilityRendererPlugin"
SIZE = (160, 90)
# A colour counts as one of the stage colours when its channel is ahead of the other two by this much
# (8-bit screen values, after the viewer's display transform).
DOMINANCE = 40
COLOURS = {
    "red": (0.9, 0.05, 0.05),
    "green": (0.05, 0.9, 0.05),
    "blue": (0.05, 0.05, 0.9),
}
CHANNEL = {"red": 0, "green": 1, "blue": 2}


def stage_text(colour, padding=0):
    """usda text: a card wider than the camera's view at its depth, coloured colour, under a white dome
    light. padding blank lines change the file's size, so a rewrite in the same second still restamps it."""
    r, g, b = COLOURS[colour]
    return """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 24
        float horizontalAperture = 36
        float verticalAperture = 20.25
        float2 clippingRange = (0.1, 200)
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "Card"
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-20, -20, 0), (20, -20, 0), (20, 20, 0), (-20, 20, 0)]
        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (
            interpolation = "vertex"
        )
        color3f[] primvars:displayColor = [(%g, %g, %g)]
    }

    def DomeLight "Dome"
    {
        float inputs:intensity = 1
        color3f inputs:color = (1, 1, 1)
    }
}
""" % (r, g, b) + "\n" * padding


try:
    # Read at the first closure walk, so it is set before any USD node exists.
    os.environ["NATRON_TEST_SCENE_WALK_DELAY_MS"] = str(WALK_DELAY_MS)

    import guitest
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, viewer_centre_colour

    if not os.path.isdir(OUT):
        os.makedirs(OUT)

    def write_stage(path, colour, padding=0):
        # A walk must never read a half-written file.
        with open(path + ".tmp", "w") as f:
            f.write(stage_text(colour, padding))
        os.replace(path + ".tmp", path)

    stage_a = os.path.join(OUT, "m822-a.usda")
    stage_b = os.path.join(OUT, "m822-b.usda")
    write_stage(stage_a, "red")
    write_stage(stage_b, "blue")

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    settings = app.createNode("USDRenderSettings")
    require(settings is not None, "create USDRenderSettings", plugin_problem("USDRenderSettings"))
    render = app.createNode("USDRender")
    require(render is not None, "create USDRender", plugin_problem("USDRender"))
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    read.setPosition(0, 0)
    settings.setPosition(0, 100)
    render.setPosition(0, 200)
    viewer.setPosition(0, 300)

    def options(param):
        return [str(o) for o in param.getOptions()]

    def choose(param, *wanted):
        """Sets a choice parameter to the entry whose id or label matches one of wanted, ignoring case."""
        lowered = [i.lower() for i in options(param)]
        for w in wanted:
            if w.lower() in lowered:
                param.set(lowered.index(w.lower()))
                return True
        return False

    def utility_knob(suffix):
        """The settings node's Natron Utility parameter whose script name ends in suffix."""
        for p in settings.getParams():
            name = str(p.getScriptName())
            if name.lower().startswith("natronutility") and name.endswith(suffix):
                return p
        return None

    def shown_colour():
        """The name of the stage colour the viewer's centre shows, or None for anything else."""
        c = viewer_centre_colour()
        if c is None:
            return None
        for name, channel in CHANNEL.items():
            others = [c[i] for i in range(3) if i != channel]
            if all(c[channel] >= o + DOMINANCE for o in others):
                return name
        return None

    def expect(label, colour, shot_name, started=None, at_least_s=0.0):
        """Steps that wait until the viewer shows colour, then hold it for STEADY_S; returns whether it did.
        Also fails when colour shows less than at_least_s after started (default: now)."""
        if started is None:
            started = time.time()
        ok = yield ("until", lambda: shown_colour() == colour, SWITCH_TIMEOUT_S)
        elapsed = time.time() - started
        if ok:
            state = {"left": None, "since": time.time()}

            def stayed():
                if shown_colour() != colour:
                    state["left"] = viewer_centre_colour()
                    return True
                return time.time() - state["since"] >= STEADY_S

            yield ("until", stayed, STEADY_S + 5.0)
            ok = state["left"] is None
            check(ok, "%s: the viewer stays on %s (left it for %r)" % (label, colour, state["left"]))
        else:
            check(False, "%s: the viewer shows %s within %g s (shows %r)"
                  % (label, colour, SWITCH_TIMEOUT_S, viewer_centre_colour()))
        if ok and elapsed < at_least_s:
            ok = False
            check(False, "%s: %s shown after %.2f s, under the %d ms walk delay: "
                  "NATRON_TEST_SCENE_WALK_DELAY_MS is not in effect, so no stale request was dropped"
                  % (label, colour, elapsed, WALK_DELAY_MS))
        if ok:
            report("NOTE %s: %s shown after %.1f s" % (label, colour, elapsed))
        elif shot_name:
            shot(shot_name)
        return ok

    def main():
        yield ("sleep", SETTLE_MS)
        section("setup")
        guitest.close_all_panels()
        require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
        require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
        read.getParam("filename").setValue(stage_a)
        ok = yield ("until", lambda: settings.getParam("camera") is not None
                    and "/World/Cam" in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists /World/Cam")
        choose(settings.getParam("camera"), "/World/Cam")
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        settings.getParam("NatronParamFormatSize").set(SIZE[0], SIZE[1])
        mode = utility_knob("RenderMode")
        require(mode is not None, "the Natron Utility settings have a Render Mode parameter")
        require(choose(mode, "Ray"), "Render Mode is Ray")
        pixel_samples = utility_knob("PixelSamples")
        if pixel_samples is not None:
            pixel_samples.set(1)
        reload = read.getParam("reload")
        require(reload is not None, "the USDRead has a Reload button")
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield from expect("stage A", "red", "m822-a.png")
        require(ok, "the viewer shows stage A before any switch")
        shot("m822-a.png")

        section("switch")
        failed = []
        for n in range(1, SWITCHES + 1):
            to_b = (n % 2) == 1
            read.getParam("filename").setValue(stage_b if to_b else stage_a)
            label = "switch %d to %s" % (n, "B" if to_b else "A")
            ok = yield from expect(label, "blue" if to_b else "red", None if failed else "m822-switch-%d.png" % n)
            if not ok:
                failed.append(n)
        check(not failed, "the viewer showed the stage named on every one of %d switches (missed %r)" % (SWITCHES, failed))

        section("reload")
        if str(read.getParam("filename").getValue()) != stage_b:
            read.getParam("filename").setValue(stage_b)
            ok = yield from expect("back to B", "blue", None)
            require(ok, "the viewer shows stage B before the reloads")
        failed = []
        for n in range(1, RELOADS + 1):
            colour = "green" if (n % 2) == 1 else "blue"
            write_stage(stage_b, colour, n)
            started = time.time()
            reload.trigger()
            ok = yield from expect("reload %d to %s" % (n, colour), colour, None if failed else "m822-reload-%d.png" % n,
                                   started, WALK_DELAY_MS / 1000.0)
            if not ok:
                failed.append(n)
        check(not failed, "the viewer showed the rewritten stage after every one of %d reloads (missed %r)" % (RELOADS, failed))
        viewer.disconnectInput(0)

    run(main())
except Exception:
    from guitest import check as _check, finish as _finish
    _check(False, "script error: " + traceback.format_exc())
    _finish()
