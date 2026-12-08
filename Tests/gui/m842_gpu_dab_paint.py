"""Solid strokes painted in the Viewer's 3D view are laid on the GPU, each counted once, with no CPU fallback.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint, which Viewer1 shows in 3D and a Write renders.
USDTexturePaint's panel is open so the view paints into it. Paint Model is Direct, Tile Resolution 1K, Viewer
3D Navigation preset 0. m842_gpu_dab_paint.environment starts Natron with NATRON_GPU=force and
NATRON_GPU_DEVICE=llvmpipe: the remote GUI jobs have only lavapipe, which the Auto mode refuses, and the GPU
context reads both before any script runs. natron.log must show the GPU compute ready.

STROKES pure red Solid strokes are dragged across the quad at different heights, with the pen lifted between
them, so the paint tool adds them to one multi-stroke item. After each the script waits until the view is settled
and the stroke landed (the hidden bakeGeneration knob advanced). The view's refreshPaintCounters() then publishes
natronGpuDabStrokes, natronGpuDabFallbacks and natronGpuDabMs: the strokes since the baseline must equal STROKES,
the fallbacks must not grow, and the GPU time must. Tile 1001, rendered through the Write and read back, must hold
at least MIN_RED_TEXELS texels of exactly pure red, which the CPU lays there too (pure red survives any colour
transform); the texel-level CPU/GPU parity is GpuTexelSplatParity_Test's.

Run through Tests/gui/run-gui-test.sh at 1920x1080, which reads the .environment file. Screenshots and results.txt
go to $NATRON_GUI_TEST_OUT. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STROKES = 4
POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 120.0
CTRL_TUMBLE_PRESET = 0
DIRECT = 1
TILE_1K = 0
MIN_RED_TEXELS = 200
STALE_CUE = "Updating scene"
DRAG_STEPS = 20
DRAG_STEP_MS = 16
GPU_READY_LINE = "GPU compute ready on"
GPU_UNAVAILABLE_LINE = "GPU compute is unavailable:"

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QImage, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QWidget

    from guitest import (FIXTURES, OUT, check, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
    work_dir = os.path.join(OUT, "fixtures", "m842")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()

    import guitest
    end_run = guitest.finish

    def finish_restoring_navigation():
        navigation.setValue(original_navigation)
        end_run()

    # finish() exits the process at once, a failed require() included, so a try/finally in steps() would not run.
    guitest.finish = finish_restoring_navigation
    navigation.setValue(CTRL_TUMBLE_PRESET)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("filename").setValue(scene_path)
    paint = app.createNode("USDTexturePaint")
    require(paint is not None, "create USDTexturePaint", plugin_problem("USDTexturePaint"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    write = app.createWriter(os.path.join(work_dir, "tile.png"))
    require(write is not None, "create a Write for the output tile")
    usd.setPosition(0, 0)
    paint.setPosition(0, 100)
    viewer.setPosition(0, 200)
    write.setPosition(200, 200)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def paint_idle():
        knob = paint.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def settled():
        return (scene_drawn() and paint_idle() and not int(prop("natronScenePaintOverlayCount") or 0)
                and STALE_CUE not in str(prop("natronSceneStaleCueText") or ""))

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              Qt.NoModifier))

    def drag(v, start, delta):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            yield ("sleep", DRAG_STEP_MS)
            mouse(v, QEvent.MouseMove, start + delta * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton)
        yield ("sleep", DRAG_STEP_MS)
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton)

    held = []

    def switch_button():
        for tab in widgets_of("ViewerTab"):
            if tab.isVisible():
                held.append(tab)
                button = tab.findChild(QWidget, "viewer3DButton")
                if button is not None:
                    held.append(button)
                return button
        return None

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def gpu_log_state():
        """("ready", line) or ("unavailable", line) from the first GPU compute start-up line in natron.log, else None."""
        path = os.path.join(OUT, "natron.log")
        if not os.path.isfile(path):
            return None
        with open(path, errors="replace") as f:
            for line in f:
                if GPU_READY_LINE in line:
                    return ("ready", line.strip())
                if GPU_UNAVAILABLE_LINE in line:
                    return ("unavailable", line.strip())
        return None

    def counters(v):
        QMetaObject.invokeMethod(v, "refreshPaintCounters")
        fallbacks = v.property("natronGpuDabFallbacks") or {}
        return (int(v.property("natronGpuDabStrokes") or 0),
                dict((str(k), int(n)) for k, n in dict(fallbacks).items()),
                float(v.property("natronGpuDabMs") or 0.))

    def pure_red_texels(name):
        """Texels of tile 1001, rendered through the Write, that are exactly pure red; -1 if none was written."""
        path = os.path.join(work_dir, name)
        if os.path.exists(path):
            os.remove(path)
        paint.getParam("outputTile").setValue(1001)
        write.getParam("filename").setValue(path)
        app.renderBlocking(write, 1, 1)
        image = QImage(path)
        if image.isNull():
            return -1
        image = image.convertToFormat(QImage.Format_RGBA8888)
        data = bytes(image.constBits())[:image.sizeInBytes()]
        stride = image.bytesPerLine()
        width = image.width()
        red = 0
        for y in range(image.height()):
            row = data[y * stride:y * stride + 4 * width]
            for r, g, b, a in zip(row[0::4], row[1::4], row[2::4], row[3::4]):
                if r == 255 and g == 0 and b == 0 and a == 255:
                    red += 1
        return red

    def steps():
        section("Setup")
        gpu = gpu_log_state()
        report("NOTE GPU compute: %s" % (gpu[1] if gpu else "no start-up line in natron.log"))
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        view3d = viewer.getParam("view3D")
        require(view3d is not None, "the Viewer has a view3D parameter")
        view3d.setValue(True)
        require(viewer.connectInput(0, paint), "connect the Viewer to USDTexturePaint")
        require(write.connectInput(0, paint), "connect the Write to USDTexturePaint")
        colour = paint.getParam("strokeColorButton")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)
        paint.getParam("tileResolution").setValue(TILE_1K)
        paint.getParam("paintModel").setValue(DIRECT)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        if not ok:
            button = switch_button()
            require(button is not None and button.isEnabled(), "the toolbar's 3D button is enabled")
            if not button.isChecked():
                button.click()
            ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the Viewer shows USDTexturePaint in 3D")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the quad (%r)" % (v.property("natronSceneError") if v else None,))
        ok = yield ("until", settled, SETTLE_TIMEOUT_S)
        require(ok, "the view settles before the first stroke")
        gpu = gpu_log_state()
        require(gpu is not None and gpu[0] == "ready", "natron.log shows the GPU compute ready",
                gpu[1] if gpu else "no start-up line")
        red_before = pure_red_texels("tile-before.png")
        report("NOTE pure red texels before painting: %d" % red_before)
        require(red_before == 0, "tile 1001 has no pure red texel before painting (%d)" % red_before)
        strokes_before, fallbacks_before, ms_before = counters(v)
        report("NOTE baseline: GPU strokes %d, fallbacks %r, GPU %.3f ms" % (strokes_before, fallbacks_before,
                                                                          ms_before))

        section("Strokes")
        v.activateWindow()
        v.setFocus()
        width = v.width()
        height = v.height()
        for n in range(STROKES):
            generation = bake_generation()
            y = int(height * (0.35 + 0.3 * (n / float(max(1, STROKES - 1)))))
            yield from drag(v, QPoint(int(width * 0.4), y), QPoint(int(width * 0.2), 0))
            QApplication.processEvents()
            ok = yield ("until", lambda: settled() and bake_generation() > generation, SETTLE_TIMEOUT_S)
            check(ok, "stroke %d settled and landed (bakeGeneration %d, was %d)" % (n, bake_generation(), generation))
        shot("m842-gpu-strokes.png")

        section("Counters")
        strokes_after, fallbacks_after, ms_after = counters(v)
        report("NOTE after %d strokes: GPU strokes %d, fallbacks %r, GPU %.3f ms" % (STROKES, strokes_after,
                                                                                  fallbacks_after, ms_after))
        check(strokes_after - strokes_before == STROKES, "every stroke is laid on the GPU (%d of %d)"
              % (strokes_after - strokes_before, STROKES))
        check(fallbacks_after == fallbacks_before, "no stroke fell back to the CPU (%r, was %r)"
              % (fallbacks_after, fallbacks_before))
        check(ms_after > ms_before, "the GPU spent time painting (%.3f ms, was %.3f ms)" % (ms_after, ms_before))

        section("Texels")
        red = pure_red_texels("tile-painted.png")
        report("NOTE pure red texels after the strokes: %d" % red)
        check(red >= MIN_RED_TEXELS, "tile 1001 holds the strokes' pure red (%d texels, need %d)"
              % (red, MIN_RED_TEXELS))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
