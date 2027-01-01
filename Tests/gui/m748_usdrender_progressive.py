"""Progressive USDRender in the 2D viewer (M748 - USDRender Progressive Viewer): with Cycles, a viewer
on a USDRender shows the image as passes and a "N / M samples" counter in its corner.

Graph: USDRead(scene-cycles.usda) into USDRenderSettings (Default Renderer Cycles, a small format,
adaptive sampling off so every pass counts towards the target) into USDRender into Viewer1. The counter is read from the ViewerGL's "natronRefinementOverlay"
property, which holds the text the viewer draws (empty when none). If Cycles is not available the
run is skipped (exit 0). It then checks, in order:
  - at 64 samples the counter appears, its count rises, the image on screen changes between passes,
    and the counter disappears once the target is reached and stays away (screenshots: early pass,
    converged);
  - a Cycles Samples edit restarts the refinement from a low count (the hash changed);
  - Pause Refinement shows "(paused)", holds the count, and unpausing continues past it without
    dropping back (screenshot: paused counter);
  - Viewer <- Merge <- USDRender refines too: its counter appears, rises and disappears at the
    target, and Pause Refinement holds it (screenshot: a pass through the Merge);
  - First Pass playback over frames 1 to 3 shows counted passes below the target, and the frame
    playback stops on then refines;
  - Storm as the Renderer greys Progressive, Pause Refinement and Playback Samples, and Cycles
    enables them again (screenshot: the knob panel on Storm).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
REFINE_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
HOLD_MS = 1500
WATCH_MS = 6000
PLAY_MS = 1500
SIZE = (160, 90)
CYCLES_ID = "HdCyclesPlugin"
STORM_ID = "HdStormRendererPlugin"
CAMERA = "/World/Cam"
SAMPLES = 64
LONG_SAMPLES = 100000
MERGE_SAMPLES = 96
PLAY_RANGE = (1, 3)
COUNTER = re.compile("^(\\d+) / (\\d+) samples( \\(paused\\))?( \u00b7 [0-9.]+ [GM]B)?$")

try:
    from PySide6.QtCore import QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QLabel, QLineEdit

    import guitest
    from guitest import FIXTURES, check, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    read.getParam("filename").setValue(os.path.join(FIXTURES, "scene-cycles.usda"))
    settings = app.createNode("USDRenderSettings")
    require(settings is not None, "create USDRenderSettings", plugin_problem("USDRenderSettings"))
    render = app.createNode("USDRender")
    require(render is not None, "create USDRender", plugin_problem("USDRender"))
    merge = app.createNode("Merge")
    require(merge is not None, "create Merge", plugin_problem("Merge"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    read.setPosition(0, 0)
    settings.setPosition(0, 100)
    render.setPosition(0, 200)
    merge.setPosition(200, 200)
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

    def rect_of(name):
        w = viewer_widget()
        value = w.property(name) if w is not None else None
        return value if value is not None and value.isValid() else None

    def counter():
        """(count, target, paused) from the overlay, or None when there is no counter."""
        m = COUNTER.match(overlay())
        return (int(m.group(1)), int(m.group(2)), bool(m.group(3))) if m else None

    def count():
        c = counter()
        return c[0] if c is not None else -1

    def picture():
        """The bytes of the viewer's pixels on screen, from a screen grab: a widget grab of the GL
        viewer can come out blank under llvmpipe. The top-left corner, where the counter is drawn,
        is left out."""
        w = viewer_widget()
        if w is None:
            return None
        top_left = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        margin = 240
        crop = image.copy(top_left.x() + margin, top_left.y(), max(w.width() - margin, 1), w.height())
        return bytes(crop.constBits())

    def node_graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def open_panel(node):
        view = node_graph_view()
        require(view is not None, "the node graph is on screen")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())

    def watch_counts(seen, ms):
        """Steps that record every counter text on screen for ms into seen."""
        waited = 0
        while waited < ms:
            seen.append(overlay())
            yield ("sleep", 50)
            waited += 50

    def steps():
        yield ("sleep", SETTLE_MS)
        section("setup")
        guitest.close_all_panels()
        require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
        require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
        ok = yield ("until", lambda: CAMERA in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists %s" % CAMERA)
        require(choose(settings.getParam("camera"), CAMERA), "pick the camera")
        if not choose(settings.getParam("defaultRenderer"), CYCLES_ID):
            report("SKIP Cycles is not available in this build (%r)" % (options(settings.getParam("defaultRenderer")),))
            return
        settings.getParam("NatronParamFormatSize").set(SIZE[0], SIZE[1])
        samples = settings.getParam("cyclesSamples")
        require(samples is not None, "the Cycles settings have a cyclesSamples parameter")
        samples.set(SAMPLES)
        # The adaptive sampler finishes this flat scene within a fraction of a second whatever the
        # target, so no second pass would ever be counted.
        adaptive = settings.getParam("cyclesUseAdaptiveSampling")
        require(adaptive is not None, "the Cycles settings have a cyclesUseAdaptiveSampling parameter")
        adaptive.set(False)
        for name in ("progressive", "pauseRefinement", "playbackSamples"):
            require(render.getParam(name) is not None, "USDRender has a %s parameter" % name)
        check(bool(render.getParam("progressive").get()), "Progressive starts on")
        check(not render.getParam("pauseRefinement").get(), "Pause Refinement starts off")
        check(render.getParam("playbackSamples").get() == 0, "Playback Samples starts on First Pass")
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python wrapper")
        app.getProjectParam("frameRange").set(PLAY_RANGE[0], PLAY_RANGE[1])
        py_viewer.seek(PLAY_RANGE[0])

        section("refine")
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield ("until", lambda: viewer_up(), STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: counter() is not None, REFINE_TIMEOUT_S)
        require(ok, "the viewer shows a samples counter (%r)" % (overlay(),))
        first = counter()
        check(first[1] == SAMPLES and first[0] < SAMPLES, "the early pass is below the target (%r)" % (overlay(),))
        ok = yield ("until", lambda: rect_of("natronRefinementOverlayRect") is not None, POLL_TIMEOUT_S)
        require(ok, "the counter's drawn rectangle is published")
        counter_rect = rect_of("natronRefinementOverlayRect")
        banner_rect = rect_of("natronPersistentMessageRect")
        check(not counter_rect.isEmpty(), "the counter has a drawn rectangle")
        check(banner_rect is None or banner_rect.isEmpty() or not counter_rect.intersects(banner_rect),
              "the counter does not overlap the persistent-message banner (%r vs %r)" % (counter_rect, banner_rect))
        early_picture = picture()
        shot("m748-early-pass.png")
        ok = yield ("until", lambda: count() > first[0] or counter() is None, REFINE_TIMEOUT_S)
        check(ok, "the count rises between passes (%d -> %r)" % (first[0], count()))
        ok = yield ("until", lambda: counter() is None, REFINE_TIMEOUT_S)
        require(ok, "the counter disappears once the target is reached (%r)" % (overlay(),))
        yield ("sleep", SETTLE_MS)
        check(picture() != early_picture, "the converged image differs from the early pass")
        seen = []
        yield from watch_counts(seen, HOLD_MS)
        check(not any(seen), "the counter stays away after convergence (%r)" % ([s for s in seen if s][:3],))
        shot("m748-converged.png")

        section("restart")
        samples.set(LONG_SAMPLES)
        ok = yield ("until", lambda: counter() is not None and counter()[1] == LONG_SAMPLES, REFINE_TIMEOUT_S)
        require(ok, "a Samples edit restarts the refinement (%r)" % (overlay(),))
        check(count() < LONG_SAMPLES // 10, "the restart begins at a low count (%r)" % (overlay(),))

        section("pause")
        ok = yield ("until", lambda: count() >= 2, REFINE_TIMEOUT_S)
        require(ok, "the long render passes a second sample (%r)" % (overlay(),))
        render.getParam("pauseRefinement").set(True)
        ok = yield ("until", lambda: counter() is not None and counter()[2], POLL_TIMEOUT_S)
        check(ok, "pausing shows (paused) in the counter (%r)" % (overlay(),))
        yield ("sleep", SETTLE_MS)
        held = count()
        yield ("sleep", HOLD_MS)
        check(count() == held and counter() is not None and counter()[2],
              "the count holds while paused (%d -> %d)" % (held, count()))
        shot("m748-paused.png")
        render.getParam("pauseRefinement").set(False)
        ok = yield ("until", lambda: counter() is not None and not counter()[2] and count() > held, REFINE_TIMEOUT_S)
        check(ok, "unpausing continues past the held count (%d -> %d)" % (held, count()))

        section("comp")
        require(merge.connectInput(0, render), "connect the Merge to the USDRender")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, merge), "connect the Viewer to the Merge")
        ok = yield ("until", lambda: counter() is not None and counter()[1] == LONG_SAMPLES, REFINE_TIMEOUT_S)
        require(ok, "Viewer <- Merge <- USDRender shows a samples counter (%r)" % (overlay(),))
        first = count()
        shot("m748-merge-pass.png")
        ok = yield ("until", lambda: count() > first, REFINE_TIMEOUT_S)
        check(ok, "the count rises through the Merge (%d -> %r)" % (first, overlay()))
        samples.set(MERGE_SAMPLES)
        ok = yield ("until", lambda: counter() is None or counter()[1] == MERGE_SAMPLES, REFINE_TIMEOUT_S)
        require(ok, "the Samples edit reaches the view through the Merge (%r)" % (overlay(),))
        ok = yield ("until", lambda: counter() is None, REFINE_TIMEOUT_S)
        check(ok, "the view through the Merge converges and the counter disappears (%r)" % (overlay(),))
        samples.set(LONG_SAMPLES)
        ok = yield ("until", lambda: counter() is not None and counter()[1] == LONG_SAMPLES and count() >= 2, REFINE_TIMEOUT_S)
        require(ok, "the long render refines through the Merge (%r)" % (overlay(),))
        render.getParam("pauseRefinement").set(True)
        ok = yield ("until", lambda: counter() is not None and counter()[2], POLL_TIMEOUT_S)
        check(ok, "pausing shows (paused) in the counter through the Merge (%r)" % (overlay(),))
        yield ("sleep", SETTLE_MS)
        held = count()
        yield ("sleep", HOLD_MS)
        check(count() == held and counter() is not None and counter()[2],
              "the count holds while paused through the Merge (%d -> %d)" % (held, count()))
        render.getParam("pauseRefinement").set(False)
        ok = yield ("until", lambda: counter() is not None and not counter()[2] and count() > held, REFINE_TIMEOUT_S)
        check(ok, "unpausing continues through the Merge (%d -> %d)" % (held, count()))
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "connect the Viewer back to the USDRender")
        samples.set(SAMPLES)
        ok = yield ("until", lambda: counter() is None, REFINE_TIMEOUT_S)
        check(ok, "the direct view converges again (%r)" % (overlay(),))

        section("playback")
        samples.set(LONG_SAMPLES)
        ok = yield ("until", lambda: counter() is not None, REFINE_TIMEOUT_S)
        require(ok, "the long render shows a counter before playback (%r)" % (overlay(),))
        py_viewer.startForward()
        seen = []
        yield from watch_counts(seen, PLAY_MS)
        py_viewer.pause()
        counted = [COUNTER.match(s) for s in seen if COUNTER.match(s)]
        check(bool(counted) and all(int(m.group(1)) < LONG_SAMPLES for m in counted),
              "playback shows counted passes below the target (%d readings)" % len(counted))
        report("NOTE playback paused at frame %d" % py_viewer.getCurrentFrame())
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: counter() is not None and not counter()[2], REFINE_TIMEOUT_S)
        require(ok, "the stopped frame shows a counter (%r)" % (overlay(),))
        stopped = count()
        ok = yield ("until", lambda: count() > stopped, REFINE_TIMEOUT_S)
        check(ok, "the stopped frame refines (%d -> %d)" % (stopped, count()))
        samples.set(SAMPLES)
        ok = yield ("until", lambda: counter() is None, REFINE_TIMEOUT_S)
        check(ok, "the stopped frame converges to its final samples (%r)" % (overlay(),))

        section("storm")
        knob_names = ("progressive", "pauseRefinement", "playbackSamples")
        check(all(render.getParam(n).getIsEnabled(0) for n in knob_names), "the three knobs are enabled on Cycles")
        require(choose(render.getParam("renderer"), STORM_ID), "USDRender's Renderer lists Storm")
        ok = yield ("until", lambda: not any(render.getParam(n).getIsEnabled(0) for n in knob_names), POLL_TIMEOUT_S)
        check(ok, "Storm greys all three knobs (%r)" % ([render.getParam(n).getIsEnabled(0) for n in knob_names],))
        yield from open_panel(render)
        yield ("sleep", SETTLE_MS)
        shot("m748-knob-panel.png")
        require(choose(render.getParam("renderer"), "sceneDefault"), "USDRender's Renderer lists Scene Default")
        ok = yield ("until", lambda: all(render.getParam(n).getIsEnabled(0) for n in knob_names), POLL_TIMEOUT_S)
        check(ok, "Scene Default resolving to Cycles enables the knobs again")

    run(steps())
except Exception:
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "setup error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
