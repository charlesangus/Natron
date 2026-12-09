"""Hovering a Direct USDTexturePaint with a brush readies the paint a pen-down there starts.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint (Paint Model Direct, Tile Resolution 1K), viewed
in 3D by Viewer1, with USDTexturePaint's settings panel open. Opening the panel readies nothing: the node's
hidden paintPrepared knob stays off. A cursor move over the quad with the default Solid brush turns it on. A
stroke dragged across the quad then lands; where it was laid on the GPU (natronGpuDabStrokes grew), the
view's natronGpuPagesFromResident counter grew and natronGpuDabPagesRead did not: the pages under the
stroke came from the resident base tiles rather than from host memory. The project is then saved and loaded
again: with the 3D view back on screen and the paint node in the graph, no preparation runs (paintPrepared
stays off and natronPaintPrepareOutcomes counts none) until a cursor moves over the view.
"""

import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 60.0
DIRECT = 1
TILE_1K = 0
STALE_CUE = "Updating scene"
DRAG_STEPS = 30
DRAG_STEP_MS = 16
# Long enough for a preparation a cursor move would start to have shown on the knob.
QUIET_MS = 1500

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMessageBox, QWidget

    from guitest import FIXTURES, OUT, check, plugin_problem, report, require, run, viewer_up, widgets_of

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("filename").setValue(scene_path)
    paint = app.createNode("USDTexturePaint")
    require(paint is not None, "create USDTexturePaint", plugin_problem("USDTexturePaint"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    paint.setPosition(0, 100)
    viewer.setPosition(0, 200)

    held = []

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

    def paint_prepared():
        return bool(paint.getParam("paintPrepared").getValue())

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

    def prepare_outcomes():
        v = view()
        if v is None:
            return None
        QMetaObject.invokeMethod(v, "refreshPaintCounters")
        return sum(int(n) for n in dict(v.property("natronPaintPrepareOutcomes") or {}).values())

    def answering(answer_box, call):
        """Runs call() while a timer answers each modal question answer_box(box) recognises."""
        asked = []

        def answer_question():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox) and answer_box(box):
                asked.append(box.text())

        timer = QTimer()
        timer.timeout.connect(answer_question)
        timer.start(200)
        try:
            result = call()
        finally:
            timer.stop()
        return result, asked

    def click(box, button):
        found = box.button(button)
        if found is None:
            return False
        found.click()
        return True

    def counters(v):
        QMetaObject.invokeMethod(v, "refreshPaintCounters")
        names = ("natronGpuDabStrokes", "natronGpuDabPagesRead", "natronGpuPagesFromResident")
        return dict((n, int(v.property(n) or 0)) for n in names)

    def steps():
        require(paint.getParam("paintPrepared") is not None, "USDTexturePaint has the hidden paintPrepared knob")
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        view3d = viewer.getParam("view3D")
        require(view3d is not None, "the Viewer has a view3D parameter")
        view3d.setValue(True)
        require(viewer.connectInput(0, paint), "connect the Viewer to USDTexturePaint")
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
        ok = yield ("until", settled, SETTLE_TIMEOUT_S)
        require(ok, "the view settles")

        yield ("sleep", QUIET_MS)
        check(not paint_prepared(), "opening the panel readies no paint without a cursor over the view")

        v = view()
        v.activateWindow()
        v.setFocus()
        width = v.width()
        height = v.height()
        mouse(v, QEvent.MouseMove, QPoint(int(width * 0.5), int(height * 0.5)), Qt.NoButton, Qt.NoButton)
        ok = yield ("until", paint_prepared, SETTLE_TIMEOUT_S)
        require(ok, "hovering the quad with the brush readies the paint")

        before = counters(v)
        resident = v.property("natronPaintPreparedResidentBytes")
        report("NOTE m844 prepare outcomes %r" % (v.property("natronPaintPrepareOutcomes"),))
        # Builds before the prepare outcomes do not publish the resident bytes.
        # A run without a GPU that paints records why rather than laying tiles resident.
        outcomes = dict(v.property("natronPaintPrepareOutcomes") or {})
        if resident is not None and not set(outcomes) & {"no device", "no resident upload"}:
            require(int(resident) > 0, "hovering laid the base tiles resident on the GPU (%r bytes)" % (resident,))
        generation = bake_generation()
        yield from drag(v, QPoint(int(width * 0.4), int(height * 0.5)), QPoint(int(width * 0.2), 0))
        ok = yield ("until", lambda: settled() and bake_generation() > generation, SETTLE_TIMEOUT_S)
        require(ok, "the stroke lands and the view settles")
        after = counters(v)
        if after["natronGpuDabStrokes"] > before["natronGpuDabStrokes"]:
            check(after["natronGpuPagesFromResident"] > before["natronGpuPagesFromResident"],
                  "the stroke's pages came from the resident tiles (%r -> %r)" % (
                      before["natronGpuPagesFromResident"], after["natronGpuPagesFromResident"]))
            check(after["natronGpuDabPagesRead"] == before["natronGpuDabPagesRead"],
                  "no base page under the stroke was read from host memory (%r -> %r)" % (
                      before["natronGpuDabPagesRead"], after["natronGpuDabPagesRead"]))
            report("NOTE m844 prepare adoptions %r" % (v.property("natronPaintPrepareAdoptions"),))
        else:
            report("NOTE m844 the stroke was not laid on the GPU; the resident-tile checks are skipped")
        yield from reload_prepares_nothing()

    def reload_prepares_nothing():
        global paint, usd, viewer
        project_dir = os.path.realpath(os.path.join(OUT, "m844_paint_prepare"))
        os.makedirs(project_dir, exist_ok=True)
        project_path = os.path.join(project_dir, "m844_paint_prepare.ntpz")
        name = paint.getScriptName()
        require(app.saveProjectAs(project_path), "save the project to " + project_path)
        yield ("sleep", QUIET_MS)
        before = prepare_outcomes()
        require(before is not None, "the view publishes its prepare outcomes")

        paint = usd = viewer = None
        del held[:]
        reset, asked = answering(lambda box: click(box, QMessageBox.StandardButton.Discard), app.resetProject)
        if asked:
            report("NOTE m844 discarded unsaved edits (%r)" % (asked[0],))
        require(reset, "reset the project")
        yield ("sleep", QUIET_MS)
        loaded, asked = answering(lambda box: "auto-save" in box.text() and click(box, QMessageBox.StandardButton.No),
                                  lambda: app.loadProject(project_path))
        if asked:
            report("NOTE m844 declined an auto-save (%r)" % (asked[0],))
        require(loaded is not None, "load " + project_path)
        paint = app.getNode(name)
        require(paint is not None, "the loaded project has " + name)
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the loaded project shows its Viewer in 3D")
        ok = yield ("until", settled, SETTLE_TIMEOUT_S)
        require(ok, "the loaded view settles")
        yield ("sleep", QUIET_MS)
        after = prepare_outcomes()
        check(after == before, "loading the project prepared no paint without a hover (%r -> %r)" % (before, after))
        check(not paint_prepared(), "the loaded node's paintPrepared knob stays off without a hover")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        import guitest
        guitest.finish()
    except (NameError, ImportError):
        traceback.print_exc()
        os._exit(1)
