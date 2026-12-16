"""Solid strokes painted in the Viewer's 3D view are seen there, not only written to the tile.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint, which Viewer1 shows in 3D and a Write renders.
Paint Model is Direct, Tile Resolution 1K. Runs on the CPU or the GPU dabs, whichever the host has.

STROKES red Solid strokes are dragged across the quad at different heights. After each, once the view is settled,
these are taken in this order, as the second and third may repair what the first shows:
  a. a grab of the whole screen, of which the view's part is counted: what is presented;
  b. QWidget.grab() of the view, which runs its paintGL again as grabFramebuffer() would (the bundle has no
     QtOpenGLWidgets): what it draws;
  c. tile 1001 rendered through the Write: what the paint holds.
The view is counted again after HOLD_S, after a small orbit, orbited back, and after 2D and back to 3D. Last, a
stroke of another colour has the node prepare its live textures anew.

No knob of USDTexturePaint is set between the red strokes: that would have the live textures prepared anew, and
so load the whole tile again, hiding a live patch that never reached the view.

A failed check starts with one of these, and the NOTE lines have the numbers:
  TEXTURE-MISSING       the tile holds no paint: the stroke was not laid
  DISPLAY-MISSING       the tile holds it and the view's own drawing does not
  CAPTURE-STALE         the view draws it and the screen does not show it

The counters NOTE lines give follow a stroke's texels to the texture the view samples: the held-texture
rewrites that found a stored texture (natronLiveHeldRewrites*), the publishes a view wanted (natronLiveFeed*),
the frames that took them (natronLivePatchUploads, natronLive*Deliveries) and whether each found the texture
Storm holds (natronLiveLookups*).

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STROKES = 3
HOLD_S = 3
ORBIT = (0, 6)
MIN_RED_PIXELS = 200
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
GPU_LINES = ("GPU compute ready on", "GPU compute is unavailable:")
COUNTERS = ("natronDirectDabsLaidCount", "natronGpuDabStrokes", "natronGpuDabFallbacks", "natronLivePrepareCount",
            "natronLiveAdoptCount", "natronLiveAdoptLastChange", "natronSceneSyncCount", "natronPaintRenderCount",
            "natronStrokeFrames", "natronDirectPublishCount", "natronLivePaintRung", "natronLivePatchReadbacks",
            "natronLiveTextureVersions", "natronStrokeFirstHandOff", "natronStrokeFinalHandOff",
            "natronStrokeFinalDeliveryWrittenMs", "natronPenUpHostTexelsChanged", "natronScenePaintOverlayCount",
            "natronLiveHeldRewrites", "natronLiveHeldRewritesUntargeted", "natronLiveHeldTexturesWritten",
            "natronLiveFeedWanted", "natronLiveFeedUnwanted", "natronLiveFeedHostQueued", "natronLivePatchUploads",
            "natronLiveHostDeliveries", "natronLiveDeviceDeliveries", "natronLiveLookupsFound",
            "natronLiveLookupsUnrecorded", "natronLiveLookupsUnheld", "natronLiveLookupsMismatched")
TOOL_KNOBS = ("strokeColorButton", "opacitySpinbox", "sizeSpinbox", "hardnessSpinbox", "blendingModeButton",
              "multiStrokeEnabledButton", "paintModel", "tileResolution", "outputTile")
ITEM_KNOBS = ("activated", "color", "opacity", "brushSize", "lifeTime", "lifeTimeFrame")

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QWidget

    from guitest import (FIXTURES, OUT, check, plugin_problem, report, require, run, section, viewer_up,
                         widgets_of)

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
    work_dir = os.path.join(OUT, "fixtures", "m845")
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

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              modifiers))

    def drag(v, start, delta, modifiers=Qt.NoModifier):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, modifiers)
        for i in range(1, DRAG_STEPS + 1):
            yield ("sleep", DRAG_STEP_MS)
            mouse(v, QEvent.MouseMove, start + delta * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton,
                  modifiers)
        yield ("sleep", DRAG_STEP_MS)
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton, modifiers)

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

    def gpu_log_line():
        """The first GPU compute start-up line of natron.log, else None."""
        path = os.path.join(OUT, "natron.log")
        if os.path.isfile(path):
            with open(path, errors="replace") as f:
                for line in f:
                    if any(wanted in line for wanted in GPU_LINES):
                        return line.strip()
        return None

    def invokable(v, signature):
        return v.metaObject().indexOfMethod(signature) >= 0

    def counter_values():
        v = view()
        if invokable(v, "refreshPaintCounters()"):
            QMetaObject.invokeMethod(v, "refreshPaintCounters")
        return dict((name, v.property(name)) for name in COUNTERS if v.property(name) is not None)

    def knob_values(owner, names):
        found = {}
        for name in names:
            param = owner.getParam(name)
            if param is None:
                continue
            try:
                dims = param.getNumDimensions()
                found[name] = [param.getValue(dim) for dim in range(dims)] if dims > 1 else param.getValue()
            except Exception as e:
                found[name] = repr(e)
        return found

    def picked_tools():
        """The ids of the tools the viewer toolbar's buttons show as picked."""
        found = []
        for button in widgets_of("ViewerToolButton"):
            try:
                if button.isVisible() and button.isChecked():
                    act = button.defaultAction()
                    held.append(act)
                    data = act.data() if act is not None else None
                    found.append(str(data[1]) if data and len(data) > 1 else act.text())
            except (RuntimeError, AttributeError):
                continue
        return found

    def paint_items():
        """(script name, knob values) of each item of the paint, or a reason there is none to show."""
        try:
            layer = paint.getRotoContext().getBaseLayer()
            return [(str(item.getScriptName()), knob_values(item, ITEM_KNOBS)) for item in layer.getChildren()]
        except Exception as e:
            return "unreadable: %r" % (e,)

    def current_frame():
        try:
            return app.getViewer(viewer.getScriptName()).getCurrentFrame()
        except Exception as e:
            return "unreadable: %r" % (e,)

    def pixels(image):
        """One row of (r, g, b) tuples per row of image."""
        image = image.convertToFormat(QImage.Format_RGBA8888)
        data = bytes(image.constBits())[:image.sizeInBytes()]
        stride = image.bytesPerLine()
        rows = []
        for y in range(image.height()):
            row = data[y * stride:y * stride + 4 * image.width()]
            rows.append(list(zip(row[0::4], row[1::4], row[2::4])))
        return rows

    def is_red(p):
        return p[0] > 60 and p[0] > 2 * p[1] and p[0] > 2 * p[2]

    def grab(name):
        """The view's rows as the screen shows them and as the view draws them, saved under name."""
        v = view()
        require(v is not None, "a 3D view is visible for the %s grab" % name)
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        path = os.path.join(OUT, "m845-%s-screen.png" % name)
        screen.save(path)
        report("SHOT " + path)
        ratio = screen.devicePixelRatio()
        at = v.mapToGlobal(QPoint(0, 0))
        shown = screen.toImage().copy(int(at.x() * ratio), int(at.y() * ratio), int(v.width() * ratio),
                                      int(v.height() * ratio))
        drawn = v.grab().toImage()
        path = os.path.join(OUT, "m845-%s-view.png" % name)
        drawn.save(path)
        report("SHOT " + path)
        return pixels(shown), pixels(drawn)

    def count(rows, base):
        """(red pixels, red pixels that were not red in base, pixels unlike base)."""
        red = fresh = changed = 0
        for row, old_row in zip(rows, base):
            if row == old_row:
                red += sum(1 for p in row if is_red(p))
                continue
            for p, old in zip(row, old_row):
                if is_red(p):
                    red += 1
                    if not is_red(old):
                        fresh += 1
                if max(abs(p[0] - old[0]), abs(p[1] - old[1]), abs(p[2] - old[2])) > 8:
                    changed += 1
        return red, fresh, changed

    def verdict(what, texels, shown, drawn, previous=0, moved=False):
        """Checks one stage. previous: the fresh red pixels the view drew a stage ago, to be exceeded by as
        many as a stroke adds. moved: the camera differs from the baseline's, so red is compared by its total."""
        report("NOTE %s: tile red texels %s; screen (red, new red, changed) %r; view %r" % (what, texels, shown, drawn))
        base_red = [sum(1 for row in rows for p in row if is_red(p)) for rows in baseline]
        seen = (shown[0] - base_red[0]) if moved else shown[1]
        drew = (drawn[0] - base_red[1]) if moved else drawn[1]
        need = previous + MIN_RED_PIXELS
        if texels < MIN_RED_TEXELS:
            check(False, "TEXTURE-MISSING %s: tile 1001 holds %d red texels, need %d" % (what, texels, MIN_RED_TEXELS))
        else:
            check(True, "%s: tile 1001 holds the paint (%d red texels)" % (what, texels))
        if drew < need:
            # Grid antialiasing alone alters thousands of pixels, so a pixel-difference count says nothing of the paint.
            check(False, "DISPLAY-MISSING %s: the view draws %d red pixels, need %d (%d pixels changed)"
                  % (what, drew, need, drawn[2]))
        else:
            check(True, "%s: the view draws the paint (%d red pixels)" % (what, drew))
        if seen < need <= drew:
            check(False, "CAPTURE-STALE %s: the screen shows %d red pixels, the view draws %d" % (what, seen, drew))
        elif seen >= need:
            check(True, "%s: the screen shows the paint (%d red pixels)" % (what, seen))
        return drew

    def park(v):
        """Puts the pointer, and so the brush ring, where the baseline had it."""
        mouse(v, QEvent.MouseMove, QPoint(4, v.height() - 4), Qt.NoButton, Qt.NoButton)
        QApplication.processEvents()

    def pick_solid():
        for button in widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                for act in button.actions():
                    data = act.data()
                    if data and len(data) > 1 and data[1] == "PaintSolidTool":
                        held.append(act)
                        act.trigger()
                        QApplication.processEvents()
                        return
            except RuntimeError:
                continue
        require(False, "the viewer toolbar offers the Solid brush")

    baseline = []

    def pure_red_texels(name):
        """Texels of tile 1001, rendered through the Write, that are exactly pure red; -1 if none was written."""
        path = os.path.join(work_dir, name)
        if os.path.exists(path):
            os.remove(path)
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
        report("NOTE GPU compute: %s" % (gpu_log_line() or "no start-up line in natron.log"))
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
        # Before the first grab: a knob set later would have the live textures prepared anew.
        paint.getParam("outputTile").setValue(1001)
        red_before = pure_red_texels("tile-before.png")
        check(red_before == 0, "tile 1001 has no pure red texel before painting (%d)" % red_before)
        pick_solid()
        v.activateWindow()
        v.setFocus()
        if invokable(v, "countHostTexelsChanged(bool)"):
            QMetaObject.invokeMethod(v, "countHostTexelsChanged", Q_ARG(bool, True))
        park(v)
        yield ("until", settled, SETTLE_TIMEOUT_S)
        yield ("sleep", 1000)
        baseline.extend(grab("before"))
        report("NOTE view %dx%d, frame %s, picked tools %r" % (v.width(), v.height(), current_frame(), picked_tools()))
        report("NOTE baseline counters: %r" % (counter_values(),))

        section("Strokes")
        width = v.width()
        height = v.height()
        drew = 0
        for n in range(STROKES):
            report("NOTE before stroke %d: frame %s, tools %r, knobs %r" % (n, current_frame(), picked_tools(),
                                                                           knob_values(paint, TOOL_KNOBS)))
            generation = bake_generation()
            y = int(height * (0.35 + 0.3 * (n / float(max(1, STROKES - 1)))))
            yield from drag(v, QPoint(int(width * 0.4), y), QPoint(int(width * 0.2), 0))
            park(v)
            ok = yield ("until", lambda: settled() and bake_generation() > generation, SETTLE_TIMEOUT_S)
            check(ok, "stroke %d settled and landed (bakeGeneration %d, was %d)" % (n, bake_generation(), generation))
            shown, drawn = [count(rows, base) for rows, base in zip(grab("stroke%d" % n), baseline)]
            values = counter_values()
            texels = pure_red_texels("tile-stroke%d.png" % n)
            report("NOTE after stroke %d: counters %r" % (n, values))
            items = paint_items()
            report("NOTE after stroke %d: %s items %r" % (n, len(items) if isinstance(items, list) else "?", items))
            drew = verdict("stroke %d" % n, texels, shown, drawn, drew)
            yield ("until", settled, SETTLE_TIMEOUT_S)
        report("NOTE prepares over the strokes are in the counters: a rise after stroke 0 reloads the whole tile")

        section("Held")
        yield ("sleep", HOLD_S * 1000)
        shown, drawn = [count(rows, base) for rows, base in zip(grab("held"), baseline)]
        verdict("%d s later" % HOLD_S, texels, shown, drawn)

        section("Re-rendered")
        centre = v.rect().center()
        for name, delta in (("orbited", QPoint(*ORBIT)), ("orbited-back", QPoint(-ORBIT[0], -ORBIT[1]))):
            yield from drag(v, centre, delta, Qt.ControlModifier)
            park(v)
            yield ("sleep", 1000)
            yield ("until", settled, SETTLE_TIMEOUT_S)
            shown, drawn = [count(rows, base) for rows, base in zip(grab(name), baseline)]
            report("NOTE the %s view differs from the baseline in %d pixels" % (name, drawn[2]))
            verdict("view %s" % name, texels, shown, drawn, 0, True)
        view3d = viewer.getParam("view3D")
        view3d.setValue(False)
        ok = yield ("until", lambda: view() is None, POLL_TIMEOUT_S)
        report("NOTE the Viewer %s to 2D" % ("went" if ok else "did not go"))
        yield ("sleep", 500)
        view3d.setValue(True)
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the Viewer is back in 3D")
        yield ("until", settled, SETTLE_TIMEOUT_S)
        v = view()
        park(v)
        yield ("sleep", 1000)
        shown, drawn = [count(rows, base) for rows, base in zip(grab("toggled"), baseline)]
        verdict("after 2D and back", texels, shown, drawn, 0, True)

        section("Prepared anew")
        before = counter_values()
        colour = paint.getParam("strokeColorButton")
        for dim, value in enumerate((0., 1., 0.)):
            colour.setValue(value, dim)
        yield ("sleep", 500)
        yield ("until", settled, SETTLE_TIMEOUT_S)
        v.activateWindow()
        v.setFocus()
        generation = bake_generation()
        yield from drag(v, QPoint(int(width * 0.4), int(height * 0.425)), QPoint(int(width * 0.2), 0))
        park(v)
        yield ("until", lambda: settled() and bake_generation() > generation, SETTLE_TIMEOUT_S)
        shown, drawn = [count(rows, base) for rows, base in zip(grab("prepared"), baseline)]
        report("NOTE counters before the green stroke %r, after %r" % (before, counter_values()))
        verdict("after a green stroke", texels, shown, drawn, 0, True)
        report("NOTE the live patches never reach the view if the red is drawn only from here on")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
