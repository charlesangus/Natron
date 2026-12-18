"""Clone strokes back to back after Solid strokes copy the Solid paint, and the view goes on updating after them.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint, Viewer1 viewing USDTexturePaint in 3D, and
USDTexturePaint into a Write. Paint Model is Direct, Tile Resolution 1K, Viewer 3D Navigation preset 0
(Ctrl+left tumbles), so a plain left drag paints.

  - Solid: SOURCE_ROWS pure red strokes across the quad, each waited for until it lands and its pages sync.
    Tile 1001 is rendered through the Write and read back: it holds red.
  - Clone: the Clone brush with Source set to the paint itself (Foreground). A Shift+Ctrl click on the first
    red row sets the clone source; CLONE_ROWS strokes CLONE_DROP of the view's height below the red rows
    then follow each other with no wait in between, each copying the red row above it. Once the view
    settles and the pages sync, tile 1001 read back again holds the copied red: the red texels grow by at
    least MIN_CLONED_SHARE of the Solid red, and every texel the clone changed is a mix of red and what lay
    under it, never another colour.
  - Solid again: FINAL_ROWS pure green strokes below the clones. Each lands, the view's grab over it
    changes, and the tile read back holds green.
  - Throughout, the view's natronLiveSyncLost and natronLiveSyncIncomplete stay 0: no pen-up sync was lost
    or left incomplete.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's widgets
under Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/), one PNG per screenshot. Exit status 0 only if every check
passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 60.0
CTRL_TUMBLE_PRESET = 0
DIRECT = 1
TILE_1K = 0
FOREGROUND = 0
# Rows as fractions of the view's height, strokes from STROKE_X[0] to STROKE_X[1] of its width: all on the quad
# under the default camera.
STROKE_X = (0.415, 0.615)
SOURCE_ROWS = (0.27, 0.30, 0.33)
CLONE_DROP = 0.13
FINAL_ROWS = (0.56, 0.60)
# Clone strokes are sent this far apart, well before the previous one has landed.
CLONE_GAP_MS = 50
CLONE_STROKES_PER_ROW = 2
# Rows nearer the camera hold fewer texels per view pixel, so the copy may cover less of the tile than its source.
MIN_CLONED_SHARE = 0.4
MIN_RED_TEXELS = 200
MIN_GREEN_TEXELS = 100
# The last strokes lie below the clones, so only their soft edges may touch a red texel.
KEPT_SHARE = 0.95
# A texel the clone changed is red over what was there, which the Solid strokes' own edges already show at every
# coverage. The Write's output transform from the ACES working space moves those mixes off the grey axis, so they
# are taken from the Solid tile rather than from a formula.
MAX_FOREIGN_TEXELS = 20
CHANGED_LEVELS = 4
MIN_VIEW_CHANGE = 50
VIEW_BAND = 0.03
DRAG_STEPS = 30
DRAG_STEP_MS = 16
LOOK_MS = 1000
STALE_CUE = "Updating scene"

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    import guitest
    from guitest import (FIXTURES, OUT, check, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
    work_dir = os.path.join(OUT, "fixtures", "m879")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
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
    paint.getParam("paintModel").setValue(DIRECT)
    paint.getParam("tileResolution").setValue(TILE_1K)
    colour = paint.getParam("strokeColorButton")

    held = []
    found_view = [None]

    def set_colour(rgb):
        for dim, value in enumerate(rgb):
            colour.setValue(value, dim)

    def view():
        cached = found_view[0]
        if cached is not None:
            try:
                if cached.isVisible():
                    return cached
            except RuntimeError:
                pass
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        found_view[0] = views[0] if views else None
        return found_view[0]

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

    def paint_synced():
        knob = paint.getParam("paintSynced")
        return knob is None or bool(knob.getValue())

    def settled():
        return (scene_drawn() and paint_idle() and not int(prop("natronScenePaintOverlayCount") or 0)
                and STALE_CUE not in str(prop("natronSceneStaleCueText") or ""))

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              modifiers))

    def drag(v, start, end):
        # The event loop runs between moves, as it does under a real pen, so frames draw mid-stroke.
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            yield ("sleep", DRAG_STEP_MS)
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton)
        yield ("sleep", DRAG_STEP_MS)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)

    def row_ends(v, y_fraction):
        y = int(v.height() * y_fraction)
        return QPoint(int(v.width() * STROKE_X[0]), y), QPoint(int(v.width() * STROKE_X[1]), y)

    def pick_brush(tool_id):
        """Picks the brush whose tool ID is tool_id in the viewer toolbar's tool menus."""
        for button in widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                for act in button.actions():
                    data = act.data()
                    if data and len(data) > 1 and data[1] == tool_id:
                        held.append(act)
                        act.trigger()
                        QApplication.processEvents()
                        return True
            except RuntimeError:
                continue
        return False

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

    def sync_counters():
        """(syncLost, syncIncomplete) as the view publishes them now."""
        v = view()
        QMetaObject.invokeMethod(v, "refreshPaintCounters")
        lost = v.property("natronLiveSyncLost")
        incomplete = v.property("natronLiveSyncIncomplete")
        return (int(lost) if lost is not None else None, int(incomplete) if incomplete is not None else None)

    def check_syncs(when):
        lost, incomplete = sync_counters()
        report("NOTE %s: syncLost %r, syncIncomplete %r, pin waits %r (%r ms), pen-up syncs running %r" % (
            when, lost, incomplete, prop("natronLivePinWaits"), prop("natronLivePinWaitMs"),
            prop("natronPenUpSyncsRunning")))
        check(lost == 0, "%s: no pen-up sync was lost (natronLiveSyncLost %r)" % (when, lost))
        check(incomplete == 0, "%s: no pen-up sync was left incomplete (natronLiveSyncIncomplete %r)" % (
            when, incomplete))

    def tile_texels(name):
        """Tile 1001 of the output rendered through the Write, as a list of (r, g, b, a), or None."""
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
        texels = []
        for y in range(image.height()):
            row = data[y * stride:y * stride + 4 * width]
            texels.extend(zip(row[0::4], row[1::4], row[2::4], row[3::4]))
        return texels

    def is_red(t):
        return t[3] > 200 and t[0] > 200 and t[1] < 60 and t[2] < 60

    def is_green(t):
        return t[3] > 200 and t[1] > 200 and t[0] < 60 and t[2] < 60

    def grab_band(v, y_fraction):
        QApplication.processEvents()
        top = y_fraction - VIEW_BAND / 2
        at = v.mapToGlobal(QPoint(int(v.width() * STROKE_X[0]), int(v.height() * top)))
        return QGuiApplication.primaryScreen().grabWindow(
            0, at.x(), at.y(), int(v.width() * (STROKE_X[1] - STROKE_X[0])), int(v.height() * VIEW_BAND)).toImage()

    def changed_pixels(a, b):
        if a.isNull() or a.size() != b.size():
            return None
        count = 0
        for y in range(a.height()):
            for x in range(a.width()):
                p = a.pixel(x, y)
                q = b.pixel(x, y)
                count += p != q and any(abs(((p >> shift) & 255) - ((q >> shift) & 255)) > CHANGED_LEVELS
                                        for shift in (0, 8, 16))
        return count

    def landed_stroke(v, start, end, label):
        generation = bake_generation()
        yield from drag(v, start, end)
        QApplication.processEvents()
        ok = yield ("until", lambda: settled() and bake_generation() > generation, SETTLE_TIMEOUT_S)
        check(ok, "%s lands within %d s" % (label, SETTLE_TIMEOUT_S))
        ok = yield ("until", paint_synced, SETTLE_TIMEOUT_S)
        check(ok, "%s's pages sync within %d s" % (label, SETTLE_TIMEOUT_S))

    def park_pointer(v):
        mouse(v, QEvent.MouseMove, QPoint(int(v.width() * 0.9), int(v.height() * 0.9)), Qt.NoButton, Qt.NoButton)
        yield ("sleep", LOOK_MS)

    def steps():
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        require(write.connectInput(0, paint), "connect the Write to USDTexturePaint")
        view3d = viewer.getParam("view3D")
        require(view3d is not None, "the Viewer has a view3D parameter")
        view3d.setValue(True)
        require(viewer.connectInput(0, paint), "connect the Viewer to USDTexturePaint")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the Viewer shows USDTexturePaint in 3D")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        ok = yield ("until", settled, SETTLE_TIMEOUT_S)
        require(ok, "the view settles before the first stroke (%r)" % (prop("natronSceneError"),))
        lost, incomplete = sync_counters()
        require(lost is not None and incomplete is not None,
                "the view publishes natronLiveSyncLost and natronLiveSyncIncomplete")
        v = view()
        v.activateWindow()
        v.setFocus()

        section("Solid strokes")
        require(pick_brush("PaintSolidTool"), "the viewer toolbar offers the Solid brush")
        set_colour((1., 0., 0.))
        for i, y in enumerate(SOURCE_ROWS):
            start, end = row_ends(v, y)
            yield from landed_stroke(v, start, end, "Solid stroke %d" % i)
        solid = tile_texels("solid.png")
        require(solid is not None, "tile 1001 renders after the Solid strokes")
        solid_red = sum(1 for t in solid if is_red(t))
        report("NOTE red texels after the Solid strokes: %d" % solid_red)
        require(solid_red >= MIN_RED_TEXELS, "the Solid strokes put red in tile 1001 (%d texels)" % solid_red)
        check_syncs("after the Solid strokes")

        section("Clone strokes back to back")
        require(pick_brush("CloneTool"), "the viewer toolbar offers the Clone brush")
        source = paint.getParam("sourceTypeChoice")
        require(source is not None, "USDTexturePaint has the Source menu")
        source.setValue(FOREGROUND)
        QApplication.processEvents()
        v.activateWindow()
        v.setFocus()
        first_start, _ = row_ends(v, SOURCE_ROWS[0])
        modifiers = Qt.ShiftModifier | Qt.ControlModifier
        mouse(v, QEvent.MouseButtonPress, first_start, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, first_start, Qt.LeftButton, Qt.NoButton, modifiers)
        ok = yield ("until", lambda: len(list(prop("natronScenePaintCloneSource") or [])) >= 2, POLL_TIMEOUT_S)
        require(ok, "the Shift+Ctrl click sets the clone source")
        generation = bake_generation()
        for i, y in enumerate(SOURCE_ROWS):
            for _ in range(CLONE_STROKES_PER_ROW):
                start, end = row_ends(v, y + CLONE_DROP)
                yield from drag(v, start, end)
                yield ("sleep", CLONE_GAP_MS)
        QApplication.processEvents()
        ok = yield ("until", lambda: settled() and bake_generation() > generation, SETTLE_TIMEOUT_S)
        check(ok, "the clone strokes land within %d s" % SETTLE_TIMEOUT_S)
        ok = yield ("until", paint_synced, SETTLE_TIMEOUT_S)
        check(ok, "the clone strokes' pages sync within %d s" % SETTLE_TIMEOUT_S)
        cloned = tile_texels("cloned.png")
        require(cloned is not None and len(cloned) == len(solid), "tile 1001 renders after the clone strokes")
        cloned_red = sum(1 for t in cloned if is_red(t))
        report("NOTE red texels after the clone strokes: %d (Solid alone %d)" % (cloned_red, solid_red))
        check(cloned_red - solid_red >= MIN_CLONED_SHARE * solid_red,
              "the clone strokes copied the Solid red (%d red texels added, %d in the source)" % (
                  cloned_red - solid_red, solid_red))
        changed = [b for a, b in zip(solid, cloned) if a != b]
        mixes = set(solid)
        known = {}

        def is_mix(t):
            if t not in known:
                known[t] = any(all(abs(x - y) <= CHANGED_LEVELS for x, y in zip(t, m)) for m in mixes)
            return known[t]

        foreign = sum(1 for t in changed if not is_mix(t))
        check(foreign <= MAX_FOREIGN_TEXELS,
              "every texel the clone changed is red over what lay there (%d of %d are not)" % (foreign, len(changed)))
        check_syncs("after the clone strokes")
        shot("m879-clone-after-clones.png")

        section("Solid strokes after the clones")
        require(pick_brush("PaintSolidTool"), "the viewer toolbar offers the Solid brush again")
        set_colour((0., 1., 0.))
        v.activateWindow()
        v.setFocus()
        for i, y in enumerate(FINAL_ROWS):
            yield from park_pointer(v)
            before = grab_band(v, y)
            start, end = row_ends(v, y)
            yield from landed_stroke(v, start, end, "Solid stroke %d after the clones" % i)
            yield from park_pointer(v)
            changed_count = changed_pixels(before, grab_band(v, y))
            check(changed_count is not None and changed_count >= MIN_VIEW_CHANGE,
                  "the view shows Solid stroke %d after the clones (%r pixels changed)" % (i, changed_count))
        final = tile_texels("final.png")
        require(final is not None, "tile 1001 renders after the last Solid strokes")
        green = sum(1 for t in final if is_green(t))
        check(green >= MIN_GREEN_TEXELS, "the last Solid strokes put green in tile 1001 (%d texels)" % green)
        final_red = sum(1 for t in final if is_red(t))
        check(final_red >= KEPT_SHARE * cloned_red,
              "the cloned red is still there after the last strokes (%d red texels, %d before)" % (
                  final_red, cloned_red))
        check_syncs("after the last Solid strokes")
        shot("m879-clone-final.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
