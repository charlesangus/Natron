"""Switching the Viewer's 3D view between two paint nodes leaves the view's live textures where they were.

Graph: USDRead(texture-paint-seam-cube.usda) into USDTexturePaint, and GeoPrimitive (grid, one quad) into
GeoUVFlatten into GeoTexturePaint, both paint nodes in Direct at Tile Resolution 1K, with Viewer1 in 3D.
Navigation is the preset whose Ctrl+left drag tumbles, so a plain left drag paints.

  - The Viewer views USDTexturePaint; with its panel open and the Solid brush picked, a red stroke from
    the cube's front face onto its top face lands.
  - The Viewer views GeoTexturePaint; in the top view, framed, with its panel open, a red stroke across
    the card lands. Both panels are then open, as they are while a user moves between the two nodes.
  - The Viewer input then goes back and forth between the two nodes SWITCHES times. After each switch the
    scene is drawn, the frames settle and the view's counters are refreshed and read: natronLiveIdentifiers
    (the view's live-texture identifiers), natronLiveIdentifiersAllViewers, natronStormTextureBytes and
    natronStormLookupAllocations. The first round trip warms both nodes up; on every later visit to a node
    the identifier counts equal that node's first visit, and the texture bytes stay within
    BYTES_SLACK of it.

One JSON object per switch goes to $NATRON_GUI_TEST_OUT/m879_viewer_switch.jsonl. Mouse events are sent to
the SceneViewport (synthesized window-system events do not reach Natron's widgets under Xvfb). Run through
Tests/gui/run-gui-test.sh at 1920x1080. Exit status 0 only if every check passed.
"""
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

SWITCHES = int(os.environ.get("M879_SWITCHES", "12"))
POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 60.0
# Frames go on after the scene is drawn; the view's identifier count is taken as a frame ends.
FRAME_SETTLE_MS = 1500
CTRL_TUMBLE_PRESET = 0
DIRECT = 1
TILE_1K = 0
GRID = 1
GRID_SIZE = 2.
# Storm frees textures no material holds on its own schedule, so a visit may still hold a few of the
# last one's; anything past this over the node's first visit is growth.
BYTES_SLACK = 8 * 1024 * 1024
DRAG_STEPS = 30
DRAG_STEP_MS = 16
STALE_CUE = "Updating scene"
# Where the default view (azimuth 35, elevation 25 degrees) shows the cube's front and top faces' centres,
# in cube half-widths right of and above the view centre.
FRONT_CENTRE = (-0.57, -0.35)
TOP_CENTRE = (0.0, 0.91)
COUNTERS = ("natronLiveIdentifiers", "natronLiveIdentifiersAllViewers", "natronStormTextureBytes",
            "natronStormLookupAllocations", "natronSceneSyncCount")

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    import guitest
    from guitest import (FIXTURES, OUT, check, plugin_problem, report, require, run, section, viewer_up,
                         widgets_of)

    scene_path = os.path.join(FIXTURES, "texture-paint-seam-cube.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
    jsonl_path = os.path.join(OUT, "m879_viewer_switch.jsonl")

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

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    usd = make("USDRead")
    usd.getParam("filename").setValue(scene_path)
    cube_paint = make("USDTexturePaint")
    grid = make("GeoPrimitive")
    grid.getParam("type").setValue(GRID)
    grid.getParam("gridSize").set(GRID_SIZE, GRID_SIZE)
    grid.getParam("gridRows").setValue(1)
    grid.getParam("gridColumns").setValue(1)
    flatten = make("GeoUVFlatten")
    card_paint = make("GeoTexturePaint")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    cube_paint.setPosition(0, 100)
    grid.setPosition(300, -100)
    flatten.setPosition(300, 0)
    card_paint.setPosition(300, 100)
    viewer.setPosition(150, 250)
    for node in (cube_paint, card_paint):
        node.getParam("paintModel").setValue(DIRECT)
        node.getParam("tileResolution").setValue(TILE_1K)
        colour = node.getParam("strokeColorButton")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)

    held = []
    found_view = [None]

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

    def paint_idle(node):
        knob = node.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def paint_synced(node):
        knob = node.getParam("paintSynced")
        return knob is None or bool(knob.getValue())

    def bake_generation(node):
        return int(node.getParam("bakeGeneration").getValue())

    def settled(node):
        return (scene_drawn() and paint_idle(node) and not int(prop("natronScenePaintOverlayCount") or 0)
                and STALE_CUE not in str(prop("natronSceneStaleCueText") or ""))

    def key(widget, k, modifiers=Qt.NoModifier):
        """A key press on widget, after making its window active: an inactive window drops shortcuts."""
        widget.activateWindow()
        widget.setFocus()
        QApplication.processEvents()
        QTest.keyClick(widget, k, modifiers)
        QApplication.processEvents()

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

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())

    def view_node(node):
        """Connects the Viewer to node and waits for the scene to be drawn; the seconds it took."""
        started = time.time()
        # connectInput refuses an input that is already connected.
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getLabel())
        QApplication.processEvents()
        # The previous node's scene is still drawn right after the switch, so the new sync is waited for.
        ok = yield ("until", lambda: scene_drawn() and int(prop("natronSceneSyncCount") or 0) > synced_before[0],
                    SETTLE_TIMEOUT_S)
        took = time.time() - started
        check(ok, "the view draws %s within %d s (%r)" % (node.getLabel(), SETTLE_TIMEOUT_S,
                                                           prop("natronSceneError")))
        return took

    synced_before = [0]

    def paint_stroke(node, start, end):
        require(pick_brush("PaintSolidTool"), "the viewer toolbar offers the Solid brush")
        v = view()
        v.activateWindow()
        v.setFocus()
        ok = yield ("until", lambda: settled(node), SETTLE_TIMEOUT_S)
        require(ok, "the view settles before the stroke on " + node.getLabel())
        generation = bake_generation(node)
        yield from drag(v, start, end)
        QApplication.processEvents()
        ok = yield ("until", lambda: settled(node) and bake_generation(node) > generation, SETTLE_TIMEOUT_S)
        check(ok, "the stroke on %s lands within %d s" % (node.getLabel(), SETTLE_TIMEOUT_S))
        ok = yield ("until", lambda: paint_synced(node), SETTLE_TIMEOUT_S)
        check(ok, "the stroke's pages on %s sync within %d s" % (node.getLabel(), SETTLE_TIMEOUT_S))

    def read_counters():
        v = view()
        QMetaObject.invokeMethod(v, "refreshPaintCounters")
        values = {}
        for name in COUNTERS:
            value = v.property(name)
            values[name] = int(value) if value is not None else None
        return values

    def steps():
        require(cube_paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        require(flatten.connectInput(0, grid), "connect GeoUVFlatten to the GeoPrimitive")
        require(card_paint.connectInput(0, flatten), "connect GeoTexturePaint to GeoUVFlatten")
        view3d = viewer.getParam("view3D")
        require(view3d is not None, "the Viewer has a view3D parameter")
        view3d.setValue(True)
        require(viewer.connectInput(0, cube_paint), "connect the Viewer to USDTexturePaint")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, SETTLE_TIMEOUT_S)
        require(ok, "the view shows the cube (%r)" % (prop("natronSceneError"),))
        published = read_counters()
        for name in COUNTERS:
            require(published[name] is not None, "the view publishes %s" % name)

        section("Paint the cube and the card")
        yield from open_panel(cube_paint)
        v = view()
        scale = 0.25 * min(v.width(), v.height())
        centre = v.rect().center()
        front = centre + QPoint(int(FRONT_CENTRE[0] * scale), -int(FRONT_CENTRE[1] * scale))
        top = centre + QPoint(int(TOP_CENTRE[0] * scale), -int(TOP_CENTRE[1] * scale))
        yield from paint_stroke(cube_paint, front, top)

        synced_before[0] = int(prop("natronSceneSyncCount") or 0)
        yield from view_node(card_paint)
        key(view(), Qt.Key_C)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        check(ok, "the view goes to the top view")
        key(view(), Qt.Key_A)
        yield ("sleep", FRAME_SETTLE_MS)
        yield from open_panel(card_paint)
        v = view()
        yield from paint_stroke(card_paint, QPoint(int(v.width() * 0.4), int(v.height() * 0.5)),
                                QPoint(int(v.width() * 0.6), int(v.height() * 0.5)))
        yield from open_panel(cube_paint)

        section("Switch the viewed node %d times" % SWITCHES)
        out = open(jsonl_path, "w")
        first = {}
        rows = []
        for n in range(SWITCHES):
            node = cube_paint if n % 2 == 0 else card_paint
            name = "cube" if node is cube_paint else "card"
            synced_before[0] = int(prop("natronSceneSyncCount") or 0)
            took = yield from view_node(node)
            yield ("sleep", FRAME_SETTLE_MS)
            row = {"switch": n, "node": name, "draw_s": round(took, 3)}
            row.update(read_counters())
            rows.append(row)
            out.write(json.dumps(row) + "\n")
            out.flush()
            report("NOTE switch %d to %s: drawn in %.2f s, %r" % (n, name, took, row))
            # The first visit to each node is a warm-up: its textures are loaded then.
            if n < 2:
                continue
            if name not in first:
                first[name] = row
                continue
            base = first[name]
            for counter in ("natronLiveIdentifiers", "natronLiveIdentifiersAllViewers"):
                check(row[counter] == base[counter], "switch %d to %s: %s stays %r (now %r)" % (
                    n, name, counter, base[counter], row[counter]))
            check(row["natronStormTextureBytes"] <= base["natronStormTextureBytes"] + BYTES_SLACK,
                  "switch %d to %s: natronStormTextureBytes stays near %d (now %d)" % (
                      n, name, base["natronStormTextureBytes"], row["natronStormTextureBytes"]))
        out.close()
        check(any((row["natronLiveIdentifiers"] or 0) > 0 for row in rows),
              "the view held live-texture identifiers on some visit, so the counts measure something")
        check(len(rows) == SWITCHES, "every switch was recorded (%d of %d)" % (len(rows), SWITCHES))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
