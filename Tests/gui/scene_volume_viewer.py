"""The 3D viewer and the Scene Graph panel show volumes: their boxes, picks, types and grids.

Graph: a USDRead of a scene the script writes to $NATRON_GUI_TEST_OUT into Viewer1, the Scene
Graph panel docked beside the viewer. The scene holds three volumes reading the small OpenVDB
fixtures by absolute path:
  - /World/Boxed, an authored extent of -0.5 to 0.5 about the origin, its density field reading
    the first density grid of volume-grids.vdb (a 2^3 block of 0.1 voxels, 8 active voxels);
  - /World/Core, a Cube of size 0.2 at the centre of /World/Boxed's box;
  - /World/FileOnly, no extent, translated to (3, 0, 0), its field reading the temperature grid
    of volume-grids.vdb, whose voxels span -0.05 to 0.15 in x and z and 0.95 to 1.15 in y;
  - /World/Missing, no extent, translated to (-3, 0, 0), its field reading a file that does not
    exist;
  - /World/Fresh, invisible, with an authored extent, its field reading the first density grid of
    a copy of volume-grids.vdb the script writes under a name no run has used, which nothing but
    the inspector reads: Storm draws no invisible volume and the guides read no file for a volume
    with an extent, so selecting it makes the first, uncached read of that file.

Checks:
  - no volume box is drawn while nothing is selected; selecting /World/Boxed draws its "volume"
    guide in the selection colour;
  - Frame Selection on /World/Boxed and on /World/FileOnly frames their boxes: the pivot is the
    box's centre and the distance fits half its diagonal, so a volume with no extent frames by the
    grid bounds its file records;
  - a click on an empty part of /World/Boxed's box selects the volume, a click on the cube inside
    it selects the cube, and a click off the box selects neither;
  - the Scene Graph's Type column reads Volume and OpenVDBAsset, each with an icon;
  - the inspector's Volume tab lists the density field's grid with type float, voxel size 0.1 and
    8 active voxels, for the Volume and for its OpenVDBAsset selected alone, and names the missing
    file's failure in its Notes column;
  - selecting the volumes, /World/Fresh's uncached read among them, keeps the main thread's
    heartbeat within HEARTBEAT_BUDGET_MS of CPU and HEARTBEAT_BLOCKED_BUDGET_MS with blocking.

Screenshots for sign-off: scene-volume-unselected, scene-volume-selected, scene-volume-picked,
scene-volume-file-framed, scene-volume-graph, scene-volume-inspector, scene-volume-missing.

Mouse and key events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import shutil
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
LOAD_TIMEOUT_S = 120.0
SETTLE_MS = 500
NUKE_PRESET = 0
HEARTBEAT_MS = 10
HEARTBEAT_BUDGET_MS = 100.0
# Software GL holds the main thread 75-170 ms on any repaint, waiting for the rasteriser to flush.
HEARTBEAT_BLOCKED_BUDGET_MS = 400.0
SEARCH_RADIUS = 4
# How far off the view's centre, as a fraction of half the view's shorter side, a click lands in
# the framed box but clear of the cube: the box spans about half of it, the cube a tenth.
BOX_CLICK_FRACTION = 0.3

ROOT = "/World"
BOXED = ROOT + "/Boxed"
BOXED_FIELD = BOXED + "/density"
CORE = ROOT + "/Core"
FILE_ONLY = ROOT + "/FileOnly"
MISSING = ROOT + "/Missing"
FRESH = ROOT + "/Fresh"
FILE_ONLY_OFFSET = (3.0, 0.0, 0.0)

VOLUME_TAB_TITLE = "Volume"
VOLUME = "sceneGraphVolume"
TYPE_COLUMN = 1
# Field, Grid, Type, Voxel Size, Active Voxels, Memory, File, Notes.
GRID, TYPE, VOXEL_SIZE, ACTIVE_VOXELS, FILE, NOTES = 1, 2, 3, 4, 6, 7


def volume(name, translate, extent, file_path, grid, invisible=False):
    lines = ['    def Volume "%s"\n' % name, '    {\n']
    if invisible:
        lines.append('        token visibility = "invisible"\n')
    if extent is not None:
        lines.append('        float3[] extent = [(%g, %g, %g), (%g, %g, %g)]\n' % (extent[0] + extent[1]))
    lines.append('        rel field:density = <%s/%s/density>\n' % (ROOT, name))
    if translate is not None:
        lines.append('        double3 xformOp:translate = (%g, %g, %g)\n' % translate)
        lines.append('        uniform token[] xformOpOrder = ["xformOp:translate"]\n')
    lines.append('\n        def OpenVDBAsset "density"\n        {\n')
    lines.append('            asset filePath = @%s@\n' % file_path)
    lines.append('            token fieldName = "%s"\n' % grid)
    lines.append('        }\n')
    return lines


def write_scene(path, grids, missing, fresh):
    with open(path, "w") as f:
        f.write('#usda 1.0\n(\n    defaultPrim = "World"\n    upAxis = "Y"\n)\n\n')
        f.write('def Xform "World"\n{\n')
        f.writelines(volume("Boxed", None, ((-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)), grids, "density"))
        f.write('    }\n\n')
        f.write('    def Cube "Core"\n    {\n        double size = 0.2\n    }\n\n')
        f.writelines(volume("FileOnly", FILE_ONLY_OFFSET, None, grids, "temperature"))
        f.write('    }\n\n')
        f.writelines(volume("Missing", (-3.0, 0.0, 0.0), None, missing, "density"))
        f.write('    }\n\n')
        f.writelines(volume("Fresh", (0.0, -3.0, 0.0), ((-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)), fresh, "density", invisible=True))
        f.write('    }\n}\n')


try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QItemSelectionModel, QModelIndex, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QTabWidget, QTreeView, QWidget

    from guitest import FIXTURES, OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    PATH_ROLE = Qt.UserRole + 1

    grids_path = os.path.join(FIXTURES, "volume-grids.vdb")
    require(os.path.isfile(grids_path), "fixture exists: " + grids_path)
    os.makedirs(OUT, exist_ok=True)
    missing_path = os.path.join(OUT, "scene-volume-no-such-file.vdb")
    require(not os.path.exists(missing_path), "the missing volume's file does not exist: " + missing_path)
    for name in os.listdir(OUT):
        if name.startswith("scene-volume-fresh-") and name.endswith(".vdb"):
            os.remove(os.path.join(OUT, name))
    # A name of its own per run, so that no cache in this or an earlier process has read it.
    fresh_path = os.path.join(OUT, "scene-volume-fresh-%d-%d.vdb" % (os.getpid(), time.time_ns()))
    shutil.copyfile(grids_path, fresh_path)
    scene_path = os.path.join(OUT, "scene-volume-viewer.usda")
    write_scene(scene_path, grids_path, missing_path, fresh_path)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    navigation.setValue(NUKE_PRESET)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    viewer.setPosition(0, 150)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return hold(views[0])

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def guides():
        """path -> (kind, QPoint) of the guides the last paint drew."""
        v = view()
        value = v.property("natronSceneGuides") if v is not None else None
        found = {}
        for entry in value or []:
            found[str(entry[0])] = (str(entry[1]), QPoint(int(round(float(entry[2]))), int(round(float(entry[3])))))
        return found

    def selection():
        v = view()
        value = v.property("natronSceneSelection") if v is not None else None
        return sorted(str(p) for p in value) if value else []

    def free_camera():
        return [float(x) for x in view().property("natronSceneFreeCamera")]

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def click(v, pos):
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def key(v, k):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def save_view(name):
        shot(name + ".png")
        image = crop()
        if image is not None:
            path = os.path.join(OUT, name + "_view.png")
            image.save(path)
            report("SHOT " + path)
        return image

    # The selected guide colour SceneViewport draws: (1, 0.8, 0.1).
    def is_selected_colour(c):
        return c.red() > 220 and 150 < c.green() < 235 and c.blue() < 90

    def colour_near(image, point, test):
        if image is None:
            return False
        for dy in range(-SEARCH_RADIUS, SEARCH_RADIUS + 1):
            for dx in range(-SEARCH_RADIUS, SEARCH_RADIUS + 1):
                x, y = point.x() + dx, point.y() + dy
                if 0 <= x < image.width() and 0 <= y < image.height() and test(image.pixelColor(x, y)):
                    return True
        return False

    _found = {}

    def panel():
        if "panel" not in _found:
            panels = widgets_of("SceneGraphPanel")
            if panels:
                _found["panel"] = hold(panels[0])
        return _found.get("panel")

    def child(cls, name):
        if name not in _found:
            p = panel()
            try:
                c = hold(p.findChild(cls, name)) if p is not None else None
            except RuntimeError:
                return None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def tree():
        return child(QTreeView, "sceneGraphTree")

    def model():
        t = tree()
        try:
            return hold(t.model()) if t is not None else None
        except RuntimeError:
            return None

    def inspector():
        return child(QWidget, "sceneGraphInspector")

    def state(name):
        return inspector().property("natronSceneGraphInspector" + name)

    def rows(parent=QModelIndex()):
        m = model()
        if m is None:
            return []
        try:
            while m.canFetchMore(parent):
                m.fetchMore(parent)
            return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]
        except RuntimeError:
            return []

    def path_of(index):
        return str(index.data(PATH_ROLE))

    def find(path):
        parent = QModelIndex()
        found = QModelIndex()
        for depth in range(1, path.count("/") + 1):
            prefix = "/" + "/".join(path.strip("/").split("/")[:depth])
            found = QModelIndex()
            for index in rows(parent):
                if path_of(index) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            parent = found
        return found

    def top_paths():
        return [path_of(i) for i in rows()]

    def opened(*paths):
        """A poll that expands each of paths once the model has read its row, true when all are listed."""
        def step():
            for path in paths:
                index = find(path)
                if not index.isValid():
                    return False
                tree().expand(index)
            return True
        return step

    def select(path):
        index = find(path)
        require(index.isValid(), "the tree lists %s" % path)
        selection_model = tree().selectionModel()
        selection_model.select(index, QItemSelectionModel.ClearAndSelect | QItemSelectionModel.Rows)
        selection_model.setCurrentIndex(index, QItemSelectionModel.NoUpdate)

    def table_rows(name):
        v = child(QTreeView, name)
        m = v.model() if v is not None else None
        if m is None:
            return []
        return [["" if m.index(r, c).data() is None else str(m.index(r, c).data()) for c in range(m.columnCount())]
                for r in range(m.rowCount())]

    def show_volume_tab():
        tabs = child(QTabWidget, "sceneGraphInspectorTabs")
        titles = [tabs.tabText(i).replace("&", "") for i in range(tabs.count())]
        require(VOLUME_TAB_TITLE in titles, "the inspector has a Volume tab (got %r)" % (titles,))
        tabs.setCurrentIndex(titles.index(VOLUME_TAB_TITLE))

    def settled_on(path):
        return str(state("Path")) == path and not state("Busy")

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def main_thread_times_ms():
        """The calling thread's total time on a CPU, and total time ready to run without one."""
        with open("/proc/thread-self/schedstat") as f:
            fields = f.read().split()
        return int(fields[0]) / 1000000.0, int(fields[1]) / 1000000.0

    class Heartbeat:
        """The longest the main thread's event loop has gone without running a short timer: worst_cpu_ms
        is the most CPU one gap used, worst_ms the gap less the time the thread waited for a CPU."""

        def __init__(self):
            self.timer = QTimer()
            self.timer.setInterval(HEARTBEAT_MS)
            self.timer.timeout.connect(self.beat)
            self.reset()

        def reset(self):
            self.last = time.monotonic()
            self.cpu, self.waited = main_thread_times_ms()
            self.worst_cpu_ms = 0.0
            self.worst_ms = 0.0

        def beat(self):
            now = time.monotonic()
            cpu, waited = main_thread_times_ms()
            gap = (now - self.last) * 1000.0
            self.worst_ms = max(self.worst_ms, gap - (waited - self.waited))
            self.worst_cpu_ms = max(self.worst_cpu_ms, cpu - self.cpu)
            self.last = now
            self.cpu = cpu
            self.waited = waited

        def start(self):
            """Starts a measured stretch; the worst gaps carry over from earlier ones."""
            self.last = time.monotonic()
            self.cpu, self.waited = main_thread_times_ms()
            self.timer.start()

        def stop(self):
            self.timer.stop()

    def expected_framing(low, high, fov_y):
        centre = [(a + b) * 0.5 for a, b in zip(low, high)]
        radius = math.sqrt(sum((b - a) ** 2 for a, b in zip(low, high))) * 0.5
        return centre, radius / math.sin(math.radians(fov_y) * 0.5) * 1.05

    def framed_as(low, high):
        camera = free_camera()
        centre, distance = expected_framing(low, high, camera[6])
        return (all(abs(camera[i] - centre[i]) < 1e-3 for i in range(3)) and abs(camera[3] - distance) < 1e-3 * max(1.0, distance),
                camera, centre, distance)

    def volume_rows(path):
        return [r for r in table_rows(VOLUME) if r and settled_on(path)]

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, LOAD_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        require(panel() is not None, "the Scene Graph panel exists")
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible() and ROOT in top_paths(), LOAD_TIMEOUT_S)
        require(ok, "the docked panel lists the scene (got %r)" % (top_paths(),))
        require(inspector() is not None, "the panel has its inspector")
        ok = yield ("until", opened(ROOT, BOXED, FILE_ONLY, MISSING, FRESH, BOXED_FIELD), LOAD_TIMEOUT_S)
        require(ok, "the tree lists the volumes and the field (got %r)" % ([path_of(i) for i in rows(find(ROOT))],))
        v = view()
        key(v, Qt.Key_A)
        yield settle()

        section("volume boxes")
        check(v.property("natronSceneShowGuides") is True, "guides are shown by default")
        drawn = guides()
        check(not any(kind == "volume" for kind, _ in drawn.values()),
              "no volume box is drawn while nothing is selected (%r)" % (drawn,))
        save_view("scene-volume-unselected")

        heartbeat = Heartbeat()
        select(BOXED)
        ok = yield ("until", lambda: selection() == [BOXED] and BOXED in guides(), POLL_TIMEOUT_S)
        check(ok, "selecting the volume draws its box (selection %r, guides %r)" % (selection(), guides()))
        check(guides().get(BOXED, ("", None))[0] == "volume", "the box is a volume guide (%r)" % (guides().get(BOXED),))
        check(MISSING not in guides() and FILE_ONLY not in guides(), "the unselected volumes draw no box")
        key(view(), Qt.Key_F)
        yield settle()
        ok, camera, centre, distance = framed_as((-0.5, -0.5, -0.5), (0.5, 0.5, 0.5))
        check(ok, "Frame Selection frames the authored extent: pivot %r distance %r (want %r, %r)"
              % (camera[:3], camera[3], centre, distance))
        image = save_view("scene-volume-selected")
        if BOXED in guides():
            check(colour_near(image, guides()[BOXED][1], is_selected_colour), "the box is drawn in the selection colour")

        section("framing a volume with no extent")
        select(FILE_ONLY)
        ok = yield ("until", lambda: selection() == [FILE_ONLY], POLL_TIMEOUT_S)
        check(ok, "the volume with no extent is selected (%r)" % (selection(),))
        key(view(), Qt.Key_F)
        yield settle()
        # The recorded guides are those with a segment midpoint on screen, and this box lies
        # off-screen until the framing brings it in.
        ok = yield ("until", lambda: guides().get(FILE_ONLY, ("", None))[0] == "volume", POLL_TIMEOUT_S)
        check(ok, "the volume with no extent draws a box from its file (%r)" % (guides(),))
        low = (FILE_ONLY_OFFSET[0] - 0.05, FILE_ONLY_OFFSET[1] + 0.95, FILE_ONLY_OFFSET[2] - 0.05)
        high = (FILE_ONLY_OFFSET[0] + 0.15, FILE_ONLY_OFFSET[1] + 1.15, FILE_ONLY_OFFSET[2] + 0.15)
        ok, camera, centre, distance = framed_as(low, high)
        check(ok, "Frame Selection frames the file's grid bounds: pivot %r distance %r (want %r, %r)"
              % (camera[:3], camera[3], centre, distance))
        save_view("scene-volume-file-framed")

        section("missing file")
        show_volume_tab()
        heartbeat.start()
        select(MISSING)
        ok = yield ("until", lambda: selection() == [MISSING] and bool(volume_rows(MISSING)), POLL_TIMEOUT_S)
        heartbeat.stop()
        check(MISSING in selection(), "the volume with a missing file is selected (%r)" % (selection(),))
        yield settle()
        check(MISSING not in guides(), "a volume whose file is missing draws no box")
        rows_shown = volume_rows(MISSING)
        check(ok, "the Volume tab reads the missing volume without blocking (got %r)" % (rows_shown,))
        notes = [r[NOTES] for r in rows_shown if len(r) > NOTES]
        check(bool(notes) and all("not found" in n.lower() for n in notes),
              "the missing file's row says it is not found (got %r)" % (rows_shown,))
        check(any(r[FILE] == missing_path for r in rows_shown), "the row names the missing file (got %r)" % (rows_shown,))
        yield ("sleep", SETTLE_MS)
        shot("scene-volume-missing.png")

        section("uncached read")
        heartbeat.start()
        select(FRESH)
        ok = yield ("until", lambda: bool(volume_rows(FRESH)), POLL_TIMEOUT_S)
        heartbeat.stop()
        rows_shown = volume_rows(FRESH)
        check(ok and len(rows_shown) == 1 and rows_shown[0][ACTIVE_VOXELS] == "8" and rows_shown[0][FILE] == fresh_path,
              "the Volume tab reads the fresh copy's grid on first selection (got %r)" % (rows_shown,))

        section("grid details")
        heartbeat.start()
        select(BOXED)
        ok = yield ("until", lambda: bool(volume_rows(BOXED)), POLL_TIMEOUT_S)
        heartbeat.stop()
        rows_shown = volume_rows(BOXED)
        check(ok and len(rows_shown) == 1, "the Volume tab lists the density field's grid (got %r)" % (rows_shown,))
        if rows_shown:
            row = rows_shown[0]
            report("NOTE volume row %r" % (row,))
            check(row[0] == "density" and row[GRID] == "density", "the row names the field and grid (got %r)" % (row,))
            check(row[TYPE] == "float", "the grid's type is float (got %r)" % (row[TYPE],))
            check(row[VOXEL_SIZE] == "0.1", "the voxel size is 0.1 (got %r)" % (row[VOXEL_SIZE],))
            check(row[ACTIVE_VOXELS] == "8", "the grid has 8 active voxels (got %r)" % (row[ACTIVE_VOXELS],))
            check(row[FILE] == grids_path, "the row names the file (got %r)" % (row[FILE],))
            check(row[NOTES] == "", "a readable grid has no note (got %r)" % (row[NOTES],))
        yield ("sleep", SETTLE_MS)
        shot("scene-volume-inspector.png")
        check(heartbeat.worst_cpu_ms <= HEARTBEAT_BUDGET_MS,
              "selecting volumes keeps the main thread free: worst %.0f ms of CPU (budget %.0f)"
              % (heartbeat.worst_cpu_ms, HEARTBEAT_BUDGET_MS))
        check(heartbeat.worst_ms <= HEARTBEAT_BLOCKED_BUDGET_MS,
              "selecting volumes never blocks the main thread: worst %.0f ms (budget %.0f)"
              % (heartbeat.worst_ms, HEARTBEAT_BLOCKED_BUDGET_MS))

        select(BOXED_FIELD)
        ok = yield ("until", lambda: bool(volume_rows(BOXED_FIELD)), POLL_TIMEOUT_S)
        rows_shown = volume_rows(BOXED_FIELD)
        check(ok and len(rows_shown) == 1 and rows_shown[0][ACTIVE_VOXELS] == "8" and rows_shown[0][TYPE] == "float",
              "the OpenVDBAsset selected alone lists its grid (got %r)" % (rows_shown,))

        section("scene graph types")
        for path, type_name in ((BOXED, "Volume"), (BOXED_FIELD, "OpenVDBAsset")):
            index = find(path)
            require(index.isValid(), "the tree lists %s" % path)
            shown = index.siblingAtColumn(TYPE_COLUMN).data()
            check(str(shown) == type_name, "the Type column reads %s for %s (got %r)" % (type_name, path, shown))
            icon = index.data(Qt.DecorationRole)
            check(icon is not None and not icon.isNull(), "%s has an icon in the tree" % path)
        shot("scene-volume-graph.png")

        section("picking")
        select(BOXED)
        ok = yield ("until", lambda: selection() == [BOXED], POLL_TIMEOUT_S)
        require(ok, "the boxed volume is selected again (%r)" % (selection(),))
        v = view()
        key(v, Qt.Key_F)
        yield settle()
        centre = v.rect().center()
        offset = int(BOX_CLICK_FRACTION * min(v.width(), v.height()) * 0.5)
        in_box = QPoint(centre.x(), centre.y() - offset)
        corner = QPoint(4, 4)

        click(v, corner)
        ok = yield ("until", lambda: selection() == [], POLL_TIMEOUT_S)
        check(ok, "a click off the box selects nothing (%r)" % (selection(),))
        click(v, in_box)
        ok = yield ("until", lambda: selection() == [BOXED], POLL_TIMEOUT_S)
        check(ok, "a click on an empty part of the box selects the volume (%r)" % (selection(),))
        save_view("scene-volume-picked")
        click(v, centre)
        ok = yield ("until", lambda: selection() == [CORE], POLL_TIMEOUT_S)
        check(ok, "a click on the cube inside the box selects the cube, not the volume (%r)" % (selection(),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
