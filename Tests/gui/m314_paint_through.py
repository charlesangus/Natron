"""Paint-through inputs in the Viewer's 3D view: the preview, its Viewport handles, and Reveal strokes.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint and into Viewer1, so the 3D view shows the
quad, with USDTexturePaint's panel open, which makes it the node the view paints into, a red and blue
CheckerBoard on its Bg2 input, and USDTexturePaint into a Write. Paint Model is Direct, Tile Resolution 1K,
Texture Mode Static, Viewer 3D Navigation preset 0 (Ctrl+left tumbles).

Viewport: the viewer toolbar's Reveal Tool with Source "background 2" makes Bg2 the active input; the view
draws its preview and the Viewport handles. Dragging the centre handle changes bg2Translate in one undo
step, which the Edit menu's Undo takes back. A plain drag away from the handles paints: once its texels
land (the hidden bakeGeneration knob counts it), tile 1001 rendered through the Write holds checker red
and blue.

Camera: USDRead reads texture-paint-quad-projector.usda, whose /World/Projector moves 1 unit along x from
frame 1 to frame 10. Bg2 Projection is Camera through that path. At frame 10 the projector's frame leaves the
quad's left strip (u below about 0.22); sweeps over the view there reveal the checker on the rest of the
quad but none on that strip, even read back at frame 1, as Static mode keeps the frame painted at. The
same sweeps at frame 1, whose projection covers the strip, then paint it, which shows they reached it.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's
widgets under Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt
go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/), one PNG per screenshot. Exit status 0 only
if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
BAKE_TIMEOUT_S = 180.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
CTRL_TUMBLE_PRESET = 0
DIRECT = 1
TILE_1K = 0
STATIC = 0
VIEWPORT = 0
CAMERA = 1
BACKGROUND_2 = 2
HANDLE_TRANSLATE = 0
CENTRE_DRAG = (90, -40)
MIN_CHECKER_TEXELS = 50
BRUSH_SIZE = 140
# The quad's st over the middle rows the projector reaches at every frame: the left strip lies outside
# its frame at frame 10, the right part inside it at frames 1 and 10.
ROWS = (0.3, 0.7)
LEFT_STRIP = (0.03, 0.19)
RIGHT_PART = (0.3, 0.95)

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QImage, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow

    from guitest import (FIXTURES, OUT, check, finish, menu_of, plugin_problem, report, require, run, section, shot,
                         viewer_up, widgets_of)

    quad_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    projector_path = os.path.join(FIXTURES, "texture-paint-quad-projector.usda")
    require(os.path.isfile(quad_path), "fixture exists: " + quad_path)
    require(os.path.isfile(projector_path), "fixture exists: " + projector_path)
    work_dir = os.path.join(OUT, "fixtures", "m314")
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

    # Every end of the run, a failed require() included, goes through finish(), which exits the
    # process at once, so no try/finally in steps() would run on it.
    guitest.finish = finish_restoring_navigation
    finish = finish_restoring_navigation
    navigation.setValue(CTRL_TUMBLE_PRESET)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("filename").setValue(quad_path)
    paint = app.createNode("USDTexturePaint")
    require(paint is not None, "create USDTexturePaint", plugin_problem("USDTexturePaint"))
    checker = app.createNode("CheckerBoard")
    require(checker is not None, "create CheckerBoard", plugin_problem("CheckerBoard"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    checker.setPosition(200, 0)
    paint.setPosition(0, 100)
    viewer.setPosition(0, 200)
    write = app.createWriter(os.path.join(work_dir, "tile.png"))
    require(write is not None, "create a Write for the output tile")
    write.setPosition(200, 200)

    RED = (1.0, 0.0, 0.0, 1.0)
    BLUE = (0.0, 0.0, 1.0, 1.0)
    checker.getParam("boxSize").set(120.0, 120.0)
    for name, colour in (("color0", RED), ("color1", BLUE), ("color2", RED), ("color3", BLUE)):
        checker.getParam(name).set(*colour)
    checker.getParam("lineWidth").set(0.0)
    centerline = checker.getParam("centerlineWidth")
    if centerline is not None:
        centerline.set(0.0)

    py_viewer = {}

    def seek(frame):
        if "v" not in py_viewer:
            py_viewer["v"] = app.getViewer(viewer.getScriptName())
        py_viewer["v"].seek(frame)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def preview_drawn():
        v = view()
        return v is not None and bool(v.property("natronScenePaintThroughPreviewDrawn"))

    def handles():
        """The Viewport handles drawn, as {handle: (x, y)} in view pixels."""
        v = view()
        found = {}
        for entry in (list(v.property("natronScenePaintThroughHandles") or []) if v is not None else []):
            entry = list(entry)
            if len(entry) == 3:
                found[int(entry[0])] = (float(entry[1]), float(entry[2]))
        return found

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def paint_idle():
        """Whether the node has no stroke, paint or bake left to land: its hidden paintIdle knob."""
        knob = paint.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def sweep_landed(generation):
        """A predicate true once bakeGeneration passed generation and every stroke of the sweep has landed.

        Strokes begun before the previous one lands wait their turn, so a sweep lands stroke by stroke over
        many bakes."""
        return lambda: bake_generation() > generation and paint_idle()

    def translate():
        knob = paint.getParam("bg2Translate")
        return (knob.getValue(0), knob.getValue(1))

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              modifiers))

    def hover(v, pos):
        mouse(v, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        QApplication.processEvents()

    def drag(v, start, delta, modifiers=Qt.NoModifier, steps=10):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, modifiers)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + delta * (i / float(steps)), Qt.NoButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def sweep(v):
        """Horizontal strokes over most of the view, so every part of the quad is under one."""
        width = v.width()
        height = v.height()
        y = int(0.15 * height)
        while y <= int(0.85 * height):
            drag(v, QPoint(int(0.05 * width), y), QPoint(int(0.9 * width), 0), steps=30)
            y += BRUSH_SIZE // 2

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

    def edit_menu_actions():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    return menu.actions()
        return []

    def undo_action():
        for a in edit_menu_actions():
            if a.text().replace("&", "").startswith("Undo"):
                return a
        return None

    def tool_action(tool_id):
        """The viewer toolbar's action for tool_id, from the visible tool buttons."""
        for button in widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                for act in button.actions():
                    data = act.data()
                    if data and len(data) > 1 and data[1] == tool_id:
                        return act
            except RuntimeError:
                continue
        return None

    def read_tile(name):
        """Tile 1001 rendered through the Write at frame 1, as checker texels (all, in LEFT_STRIP, in
        RIGHT_PART, both over ROWS), or None."""
        path = os.path.join(work_dir, name)
        if os.path.exists(path):
            os.remove(path)
        paint.getParam("outputTile").setValue(1001)
        write.getParam("filename").setValue(path)
        app.renderBlocking(write, 1, 1)
        image = QImage(path)
        if image.isNull():
            return None
        image = image.convertToFormat(QImage.Format_RGBA8888)
        data = bytes(image.constBits())[:image.sizeInBytes()]
        stride = image.bytesPerLine()
        width = image.width()
        height = image.height()
        y1 = int((1. - ROWS[1]) * height)
        y2 = int((1. - ROWS[0]) * height)
        counts = [0, 0, 0]
        for y in range(height):
            row = data[y * stride:y * stride + 4 * width]
            for x, (r, g, b, a) in enumerate(zip(row[0::4], row[1::4], row[2::4], row[3::4])):
                if a > 200 and g < 60 and ((r > 200 and b < 60) or (b > 200 and r < 60)):
                    counts[0] += 1
                    if y1 <= y < y2:
                        u = (x + 0.5) / width
                        if LEFT_STRIP[0] <= u < LEFT_STRIP[1]:
                            counts[1] += 1
                        elif RIGHT_PART[0] <= u < RIGHT_PART[1]:
                            counts[2] += 1
        return counts

    def steps():
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        require(paint.connectInput(1, checker), "connect the CheckerBoard to USDTexturePaint's Bg2 input")
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        require(write.connectInput(0, paint), "connect the Write to USDTexturePaint")
        paint.getParam("tileResolution").setValue(TILE_1K)
        paint.getParam("paintModel").setValue(DIRECT)
        paint.getParam("textureMode").setValue(STATIC)
        paint.getParam("bg2Projection").setValue(VIEWPORT)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the quad (%r)" % (v.property("natronSceneError") if v else None,))

        section("Viewport preview")
        reveal = tool_action("RevealTool")
        require(reveal is not None, "the viewer toolbar offers the Reveal Tool")
        reveal.trigger()
        source = paint.getParam("sourceTypeChoice")
        require(source is not None, "USDTexturePaint has the Source menu")
        source.setValue(BACKGROUND_2)
        paint.getParam("sizeSpinbox").setValue(BRUSH_SIZE)
        QApplication.processEvents()
        v.activateWindow()
        v.setFocus()
        centre = v.rect().center()
        hover(v, centre + QPoint(300, 200))
        ok = yield ("until", lambda: preview_drawn() and HANDLE_TRANSLATE in handles(), POLL_TIMEOUT_S)
        check(ok, "the view draws Bg2's preview and its Viewport handles (%r)" % (handles(),))
        yield ("sleep", SETTLE_MS)
        shot("m314-viewport-preview-handles.png")

        section("Centre handle")
        found = handles()
        require(HANDLE_TRANSLATE in found, "the centre handle is drawn")
        start = QPoint(int(round(found[HANDLE_TRANSLATE][0])), int(round(found[HANDLE_TRANSLATE][1])))
        before = translate()
        generation = bake_generation()
        drag(v, start, QPoint(*CENTRE_DRAG))
        moved = translate()
        report("NOTE bg2Translate before %r after the centre drag %r" % (before, moved))
        check(moved != before, "dragging the centre handle changes bg2Translate")
        check(moved[0] > before[0] and moved[1] > before[1], "the centre drag moves Bg2 right and up")
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", paint_idle, BAKE_TIMEOUT_S)
        check(ok, "the handle drag leaves no paint work pending")
        check(bake_generation() == generation, "the handle drag painted nothing (bakeGeneration %d, was %d)"
              % (bake_generation(), generation))
        ok = yield ("until", lambda: abs(handles().get(HANDLE_TRANSLATE, (0., 0.))[0] - (start.x() + CENTRE_DRAG[0])) < 3.,
                    POLL_TIMEOUT_S)
        check(ok, "the centre handle follows the drag (%r)" % (handles().get(HANDLE_TRANSLATE),))
        shot("m314-viewport-moved.png")
        action = undo_action()
        report("NOTE undo action: %r" % (action.text() if action is not None else None,))
        require(action is not None and action.isEnabled(), "the Edit menu offers an enabled Undo")
        action.trigger()
        QApplication.processEvents()
        check(translate() == before, "Undo restores bg2Translate (%r, was %r)" % (translate(), before))

        section("Viewport stroke")
        empty = read_tile("tile-empty.png")
        report("NOTE checker texels before painting: %r" % (empty,))
        require(empty is not None, "tile 1001 renders through the Write")
        check(empty[0] == 0, "tile 1001 has no checker texels before painting")
        hover(v, centre)
        yield ("until", lambda: HANDLE_TRANSLATE in handles(), POLL_TIMEOUT_S)
        found = handles()
        stroke_start = centre + QPoint(-120, 60)
        report("NOTE handles %r, stroke from %r" % (found, (stroke_start.x(), stroke_start.y())))
        generation = bake_generation()
        drag(v, stroke_start, QPoint(240, 0), steps=30)
        ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
        check(ok, "the Reveal stroke's texels landed (bakeGeneration %d, was %d)" % (bake_generation(), generation))
        check(translate() == before, "the plain drag left bg2Translate alone (%r)" % (translate(),))
        yield ("sleep", SETTLE_MS)
        painted = read_tile("tile-viewport.png")
        report("NOTE checker texels after the Viewport stroke: %r" % (painted,))
        check(painted is not None and painted[0] >= MIN_CHECKER_TEXELS,
              "tile 1001 holds the checker's red and blue where the stroke went (%r, need %d)"
              % (painted, MIN_CHECKER_TEXELS))
        shot("m314-viewport-stroke.png")

        section("Camera")
        usd.getParam("filename").setValue(projector_path)
        paint.getParam("bg2CameraPath").setValue("/World/Projector")
        paint.getParam("bg2Projection").setValue(CAMERA)
        seek(10)
        QApplication.processEvents()
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the view shows the projector scene (%r)" % (v.property("natronSceneError"),))
        v.activateWindow()
        v.setFocus()
        hover(v, centre)
        ok = yield ("until", preview_drawn, POLL_TIMEOUT_S)
        check(ok, "the view draws Bg2's projected preview")
        check(not handles(), "Camera projection draws no Viewport handles (%r)" % (handles(),))
        baseline = read_tile("tile-camera-before.png")
        report("NOTE checker texels before the Camera sweeps: %r" % (baseline,))
        require(baseline is not None, "tile 1001 renders before the Camera sweeps")
        generation = bake_generation()
        sweep(v)
        ok = yield ("until", sweep_landed(generation), BAKE_TIMEOUT_S)
        check(ok, "the frame-10 sweeps landed (bakeGeneration %d, was %d)" % (bake_generation(), generation))
        yield ("sleep", 2 * SETTLE_MS)
        at_ten = read_tile("tile-camera-frame10.png")
        report("NOTE checker texels after the frame-10 sweeps: %r" % (at_ten,))
        require(at_ten is not None, "tile 1001 renders after the frame-10 sweeps")
        check(at_ten[2] - baseline[2] >= MIN_CHECKER_TEXELS,
              "the frame-10 projection lands on the quad's right part (%d new texels, need %d)"
              % (at_ten[2] - baseline[2], MIN_CHECKER_TEXELS))
        check(at_ten[1] == baseline[1],
              "the quad's left strip, outside the frame-10 projector frame, stays unpainted (%d, was %d)"
              % (at_ten[1], baseline[1]))
        shot("m314-camera-frame10.png")

        seek(1)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        hover(v, centre)
        generation = bake_generation()
        sweep(v)
        ok = yield ("until", sweep_landed(generation), BAKE_TIMEOUT_S)
        check(ok, "the frame-1 sweeps landed (bakeGeneration %d, was %d)" % (bake_generation(), generation))
        yield ("sleep", 2 * SETTLE_MS)
        at_one = read_tile("tile-camera-frame1.png")
        report("NOTE checker texels after the frame-1 sweeps: %r" % (at_one,))
        check(at_one is not None and at_one[1] - at_ten[1] >= MIN_CHECKER_TEXELS,
              "the same sweeps at frame 1, whose projection covers the left strip, paint it (%r)" % (at_one,))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
