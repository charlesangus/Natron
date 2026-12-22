"""A level-set VDB on a USDVolume shows in the 3D viewer as a lit surface; a fog VDB does not.

Graph: GeoPrimitive (sphere) into VDBFromPolygons, whose default output is a level set, into a VDBWrite that
writes a two-frame sequence (radius SMALL_RADIUS at frame 1, LARGE_RADIUS at frame 2) to
$NATRON_GUI_TEST_OUT/m720-level-set/. A VDBConvert turning the level set to fog, into a second VDBWrite, writes
the fog file. Two USDVolume nodes read the sequence and the fog file and are shown in Viewer1 in turn. The
script checks:
  - the level set draws a silhouette: with the grid hidden and the view framed on frame 2, the pixel at the view's
    centre differs from the background, the silhouette is round, centred and clear of the view's edges, and the
    pixels beyond its radius in eight directions are background;
  - the surface is lit: the luminance across the silhouette varies by more than SHADE_RANGE levels;
  - the shown surface follows the frame: at frame 1 the silhouette's radius is about SMALL_RADIUS / LARGE_RADIUS of
    the one at frame 2, and back at frame 2 it is the larger again;
  - a click at the centre selects the level set's prim and draws no volume guide for it, as the prim is shown as
    a mesh;
  - the fog file's USDVolume stays a volume: a click at its centre selects its prim and draws its volume guide,
    and the guide is still drawn after the view has settled;
  - the USDVolume's panel opens and lists the file's grid.
The viewer draws a volume's guide only while the volume is selected, so each guide check selects first.

Screenshots: m720_level_set_surface.png (the viewer at frame 2), m720_level_set_panel.png (the USDVolume's panel).
Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

VIEWER_NAVIGATION_PRESET = 0
POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 60.0
MESH_TIMEOUT_S = 90.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 800
CLICK_INTERVAL_S = 0.5
SPHERE = 3
CONVERT_TO_VDB = 1
SDF_TO_FOG = 2
FRAME_RANGE_MANUAL = 2
VOXEL_SIZE = 0.05
SMALL_RADIUS = 0.5
LARGE_RADIUS = 1.0
BACKGROUND_TOLERANCE = 12
BACKGROUND_RUN = 3
MIN_RADIUS_PX = 40
MAX_RADIUS_SHARE = 0.45
ROUNDNESS = 0.15
OUTSIDE_FACTOR = 1.3
SHADE_RANGE = 20
RATIO_TOLERANCE = 0.12
DIRECTIONS = [(1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (-1, 1), (1, -1), (-1, -1)]

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    from guitest import (OUT, check, close_all_panels, finish, plugin_problem, report, require, run, section, shot,
                         viewer_up, widgets_of)
    from view_pixels_util import CORNER_INSET, PATCH_RADIUS, grab, median

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(VIEWER_NAVIGATION_PRESET)

    folder = os.path.join(OUT, "m720-level-set")
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for name in os.listdir(folder):
        os.remove(os.path.join(folder, name))
    level_pattern = os.path.join(folder, "sphere.####.vdb")
    fog_path = os.path.join(folder, "fog.0001.vdb")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").setValue(SPHERE)
    radius = param(sphere, "sphereRadius")
    to_vdb = make("VDBFromPolygons", 0, 120)
    require(to_vdb.connectInput(0, sphere), "connect the sphere into VDBFromPolygons")
    param(to_vdb, "voxelSize").setValue(VOXEL_SIZE)
    level_write = make("VDBWrite", 0, 240)
    require(level_write.connectInput(0, to_vdb), "connect VDBFromPolygons into the level-set VDBWrite")
    param(level_write, "filename").setValue(level_pattern)
    param(level_write, "frameRange").setValue(FRAME_RANGE_MANUAL)
    to_fog = make("VDBConvert", 200, 240)
    require(to_fog.connectInput(0, to_vdb), "connect VDBFromPolygons into VDBConvert")
    param(to_fog, "convertTo").setValue(CONVERT_TO_VDB)
    param(to_fog, "VDBClass").setValue(SDF_TO_FOG)
    fog_write = make("VDBWrite", 200, 360)
    require(fog_write.connectInput(0, to_fog), "connect VDBConvert into the fog VDBWrite")
    param(fog_write, "filename").setValue(os.path.join(folder, "fog.####.vdb"))
    param(fog_write, "frameRange").setValue(FRAME_RANGE_MANUAL)

    level_volume = make("USDVolume", 450, 120)
    param(level_volume, "file").setValue(level_pattern)
    fog_volume = make("USDVolume", 450, 360)
    param(fog_volume, "file").setValue(fog_path)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(700, 240)

    keep = {}

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return hold(views[0])

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def poke():
        v = view()
        if v is not None:
            v.update()

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def volume_guides():
        found = []
        for entry in prop("natronSceneGuides") or []:
            if str(entry[1]) == "volume":
                found.append(str(entry[0]))
        return found

    def selection():
        return [str(p) for p in prop("natronSceneSelection") or []]

    def click(v, at):
        for kind, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
            QApplication.sendEvent(v, QMouseEvent(kind, QPointF(at), QPointF(v.mapToGlobal(at)), Qt.LeftButton,
                                                  buttons, Qt.NoModifier))

    def picks_centre(volume):
        """A poll that clicks the view's centre every CLICK_INTERVAL_S until a paint after the first click shows
        what it selected there as a volume with its guide drawn when volume is set, and as a prim with no volume
        guide otherwise. A pick made before the scene caught up selects nothing or the prim shown before."""
        state = {"at": 0.0, "paints": 0}

        def picked():
            chosen = selection()
            return bool(chosen) and volume == any(path in chosen for path in volume_guides())

        def poll():
            v = view()
            if v is None or not scene_drawn():
                return False
            paints = int(v.property("natronScenePaintCount") or 0)
            if state["at"] and paints > state["paints"] and picked():
                return True
            if time.time() - state["at"] > CLICK_INTERVAL_S:
                if not state["at"]:
                    state["paints"] = paints
                click(v, v.rect().center())
                state["at"] = time.time()
            v.update()
            return False

        return poll

    def luma(c):
        return 0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue()

    def silhouette(image):
        """None when the view's centre is background, else (radius, roundness, outside_ok, shade_range).

        The background is the median colour of the bottom-left corner. radius is the mean distance from the
        centre to the first background run along the four axes; roundness the spread of those four over the
        radius; outside_ok whether the pixels OUTSIDE_FACTOR radii out in eight directions are background;
        shade_range the spread of luminance along the centre row within 70% of the radius.
        """
        background = median(image, CORNER_INSET + PATCH_RADIUS, image.height() - CORNER_INSET - PATCH_RADIUS)

        def is_background(x, y):
            if not (0 <= x < image.width() and 0 <= y < image.height()):
                return True
            c = image.pixelColor(x, y)
            return max(abs(c.red() - background[0]), abs(c.green() - background[1]),
                       abs(c.blue() - background[2])) <= BACKGROUND_TOLERANCE

        cx, cy = image.width() // 2, image.height() // 2
        if is_background(cx, cy):
            return None
        reach = []
        for dx, dy in DIRECTIONS[:4]:
            step = 0
            run_length = 0
            while True:
                step += 1
                x, y = cx + dx * step, cy + dy * step
                if not (0 <= x < image.width() and 0 <= y < image.height()):
                    break
                run_length = run_length + 1 if is_background(x, y) else 0
                if run_length >= BACKGROUND_RUN:
                    step -= BACKGROUND_RUN - 1
                    break
            reach.append(step)
        mean = sum(reach) / 4.0
        roundness = (max(reach) - min(reach)) / mean
        outside = True
        for dx, dy in DIRECTIONS:
            norm = (dx * dx + dy * dy) ** 0.5
            distance = OUTSIDE_FACTOR * mean + 4
            x, y = int(round(cx + dx * distance / norm)), int(round(cy + dy * distance / norm))
            if not (0 <= x < image.width() and 0 <= y < image.height()) or not is_background(x, y):
                outside = False
        lumas = [luma(image.pixelColor(cx + o, cy)) for o in range(-int(0.7 * mean), int(0.7 * mean) + 1, 2)]
        return mean, roundness, outside, max(lumas) - min(lumas)

    def measured():
        v = view()
        return silhouette(grab(v)) if v is not None else None

    def settled_radius(sample, previous):
        """A poll over the measurement of the drawn view: true once two successive measurements have the same
        radius to within a pixel and satisfy accept(radius)."""
        def poll():
            poke()
            if not scene_drawn():
                return False
            result = measured()
            ok = result is not None and (previous.get("radius") is not None) and abs(result[0] - previous["radius"]) <= 1.0
            previous["radius"] = result[0] if result is not None else None
            if ok and sample.get("accept", lambda r: True)(result[0]):
                sample["result"] = result
                return True
            return False

        return poll

    def seek(frame):
        if "viewer" not in keep:
            keep["viewer"] = app.getViewer(viewer.getScriptName())
        keep["viewer"].seek(frame)

    def write_frame(node, frame, name):
        path = os.path.join(folder, name % frame)
        param(node, "firstFrame").setValue(frame)
        param(node, "lastFrame").setValue(frame)
        app.render(node, frame, frame)
        state = {"size": -1}

        def stable():
            if not os.path.exists(path):
                return False
            size = os.path.getsize(path)
            same = size > 0 and size == state["size"]
            state["size"] = size
            return same

        ok = yield ("until", stable, RENDER_TIMEOUT_S)
        if not ok:
            report("NOTE VDBWrite message %r, directory %r" % (node.getPersistentMessage(), sorted(os.listdir(folder))))
        require(ok, "VDBWrite wrote " + os.path.basename(path))

    def show(node, label):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + label)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows %s (%r)" % (label, v.property("natronSceneError") if v else None))
        v.activateWindow()
        v.setFocus()
        if v.property("natronSceneShowGrid"):
            QTest.keyClick(v, Qt.Key_G, Qt.ControlModifier)
        ok = yield ("until", lambda: v.property("natronSceneShowGrid") is False, POLL_TIMEOUT_S)
        require(ok, "Ctrl+G hides the grid")

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
            if label in (panel.windowTitle() or ""):
                return hold(panel)
        return None

    def labels_in(panel):
        found = []
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible():
                    found.append(str(w.text()).strip().rstrip(":").strip())
            except RuntimeError:
                continue
        return found

    def open_panel(node):
        from PySide6.QtCore import QMetaObject

        for attempt in range(2):
            close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            gv = graph_view()
            if gv is not None:
                QMetaObject.invokeMethod(gv, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

    def describe(result):
        return "radius %.1f px, roundness %.2f, outside background %r, shade range %.1f" % result

    def steps():
        section("write the files")
        radius.setValue(SMALL_RADIUS)
        yield from write_frame(level_write, 1, "sphere.%04d.vdb")
        radius.setValue(LARGE_RADIUS)
        yield from write_frame(level_write, 2, "sphere.%04d.vdb")
        yield from write_frame(fog_write, 1, "fog.%04d.vdb")

        section("level set shown as a surface")
        yield from show(level_volume, "the level-set USDVolume")
        seek(2)
        previous = {}
        found = {}
        ok = yield ("until", settled_radius(found, previous), MESH_TIMEOUT_S)
        require(ok, "the level set draws a silhouette at the view's centre at frame 2 (%r)" % (prop("natronSceneError"),))
        v = view()
        QTest.keyClick(v, Qt.Key_A)
        previous.clear()
        found.clear()
        found["accept"] = lambda r: r > MIN_RADIUS_PX
        ok = yield ("until", settled_radius(found, previous), MESH_TIMEOUT_S)
        require(ok, "the framed silhouette is larger than %d px" % MIN_RADIUS_PX)
        large = found["result"]
        report("NOTE frame 2: " + describe(large))
        check(large[0] < MAX_RADIUS_SHARE * min(v.width(), v.height()),
              "the silhouette is clear of the view's edges (%.1f px of %d x %d)" % (large[0], v.width(), v.height()))
        check(large[1] < ROUNDNESS, "the silhouette is round: its axis reaches differ by %.0f%%" % (large[1] * 100))
        check(large[2], "the pixels beyond the silhouette's radius are background")
        check(large[3] > SHADE_RANGE, "the surface is shaded, not flat: luminance varies by %.1f levels" % large[3])
        image = grab(v)
        path = os.path.join(OUT, "m720_level_set_surface.png")
        image.save(path)
        report("SHOT " + path)

        ok = yield ("until", picks_centre(False), POLL_TIMEOUT_S)
        check(ok, "the meshed level set, selected, draws no volume guide (selection %r, volume guides %r)"
              % (selection(), volume_guides()))
        app.clearSelection()

        section("the surface follows the frame")
        seek(1)
        small = {"accept": lambda r: r < 0.75 * large[0]}
        ok = yield ("until", settled_radius(small, {}), MESH_TIMEOUT_S)
        check(ok, "at frame 1 the drawn silhouette shrinks")
        if ok:
            report("NOTE frame 1: " + describe(small["result"]))
            ratio = small["result"][0] / large[0]
            expected = SMALL_RADIUS / LARGE_RADIUS
            check(abs(ratio - expected) < RATIO_TOLERANCE,
                  "frame 1's radius is %.2f of frame 2's (expected %.2f)" % (ratio, expected))
        seek(2)
        grown = {"accept": lambda r: r > 0.9 * large[0]}
        ok = yield ("until", settled_radius(grown, {}), MESH_TIMEOUT_S)
        check(ok, "back at frame 2 the drawn silhouette grows again")

        section("panel")
        opened = yield from open_panel(level_volume)
        check(opened, "the USDVolume's settings panel opens")
        yield ("sleep", SETTLE_MS)
        panel = panel_of(level_volume)
        if panel is not None:
            ok = yield ("until", lambda: any(t.endswith(" Grid") for t in labels_in(panel_of(level_volume) or panel)),
                        POLL_TIMEOUT_S)
            report("NOTE panel labels: %r" % (labels_in(panel_of(level_volume) or panel),))
            check(ok, "the panel lists the file's grid")
        shot("m720_level_set_panel.png")
        close_all_panels()

        section("fog volume is not a surface")
        yield from show(fog_volume, "the fog USDVolume")
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", picks_centre(True), MESH_TIMEOUT_S)
        report("NOTE selection %r, volume guides %r" % (selection(), volume_guides()))
        check(ok, "the fog volume stays a volume: selected, it draws its volume guide")
        for _ in range(3):
            yield ("sleep", SETTLE_MS)
            poke()
        check(any(path in selection() for path in volume_guides()),
              "the fog volume is still a volume once the view has settled (selection %r, volume guides %r)"
              % (selection(), volume_guides()))

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
