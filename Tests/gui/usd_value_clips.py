"""USDRead plays a numbered sequence of USD files as one animation through value clips.

Writes FILES files tri.0001.usda to tri.0020.usda under $NATRON_GUI_TEST_OUT/usd-value-clips, each a
mesh /World/Tri whose second point sits at x = n at time code n (n the file's number). A USDRead on
the pattern tri.####.usda, with Sequence on, feeds Viewer1; the Scene Graph panel is moved beside the
viewer and its Spreadsheet tab shows /World/Tri's points. The script checks:
  - turning Sequence on sets Start Frame and End Frame to the files on disk, 1 and 20;
  - at frames 1, 5 and 20 the spreadsheet's points[x] column reads the file of that number;
  - with file 21 written, Reload grows End Frame to 21 and frame 21 reads it;
  - Frame Step 2 makes frame 4 show file 3, held until file 5, and Frame Step 1 shows file 4 again;
  - with file 5 deleted, Reload makes the node show an error naming the missing number;
  - Missing Frames set to Hold Previous clears it, and frame 5 shows file 4;
  - on chunk.####.usda, files 1, 3 and 5 each sampled at their number and the frame after, Frames
    Per File 2 makes frames 2 and 4 read the second sample of chunks 1 and 3;
  - USDRead's properties panel shows the Sequence controls, with Manifest File shown once Manifest
    is From File, and USDReference's panel, which has Frame Offset and no Clip Prim Path, shows its
    own.
Screenshots (full window, one file each): usd_value_clips_frame1.png, usd_value_clips_frame5.png,
usd_value_clips_frame20.png, usd_value_clips_added.png, usd_value_clips_step.png,
usd_value_clips_step_off.png, usd_value_clips_missing.png, usd_value_clips_hold.png,
usd_value_clips_chunk2.png, usd_value_clips_chunk4.png, usd_value_clips_panel.png, usd_value_clips_panel_manifest_loop.png and
usd_value_clips_reference_panel.png.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 400
FILES = 20
MISSING = 5
WORLD = "/World"
TRI = WORLD + "/Tri"
SPREADSHEET = "sceneGraphSpreadsheet"
SPREADSHEET_TITLE = "Spreadsheet"
HOLD_PREVIOUS = 1
MANIFEST_FROM_FILE = 2
CHUNKS = (1, 3, 5)


def tri_text(n):
    return ('#usda 1.0\n(\n    defaultPrim = "World"\n    metersPerUnit = 1\n    upAxis = "Y"\n)\n\n'
            'def Xform "World"\n{\n'
            '    def Mesh "Tri"\n    {\n'
            '        int[] faceVertexCounts = [3]\n'
            '        int[] faceVertexIndices = [0, 1, 2]\n'
            '        point3f[] points.timeSamples = {\n'
            '            %d: [(0, 0, 0), (%d, 0, 0), (0, 1, 0)],\n'
            '        }\n'
            '    }\n}\n') % (n, n)


def chunk_text(n):
    return ('#usda 1.0\n(\n    defaultPrim = "World"\n    metersPerUnit = 1\n    upAxis = "Y"\n)\n\n'
            'def Xform "World"\n{\n'
            '    def Mesh "Tri"\n    {\n'
            '        int[] faceVertexCounts = [3]\n'
            '        int[] faceVertexIndices = [0, 1, 2]\n'
            '        point3f[] points.timeSamples = {\n'
            '            %d: [(0, 0, 0), (%d, 0, 0), (0, 1, 0)],\n'
            '            %d: [(0, 0, 0), (%d, 0, 0), (0, 1, 0)],\n'
            '        }\n'
            '    }\n}\n') % (n, n, n + 1, n + 1)


try:
    from PySide6.QtCore import QItemSelectionModel, QMetaObject, QModelIndex, Qt
    from PySide6.QtWidgets import QLabel, QLineEdit, QScrollArea, QTabWidget, QTableView, QTreeView, QWidget

    from guitest import (OUT, check, close_all_panels, finish, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

    PATH_ROLE = Qt.UserRole + 1

    folder = os.path.realpath(os.path.join(OUT, "usd-value-clips"))
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for name in os.listdir(folder):
        os.remove(os.path.join(folder, name))

    def file_of(n):
        return os.path.join(folder, "tri.%04d.usda" % n)

    for n in range(1, FILES + 1):
        with open(file_of(n), "w") as f:
            f.write(tri_text(n))

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    read.setPosition(0, 0)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)

    def param(name):
        p = read.getParam(name)
        require(p is not None, "USDRead has a %s parameter" % name)
        return p

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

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

    def settled_on(path):
        return (str(inspector().property("natronSceneGraphInspectorPath")) == path
                and not inspector().property("natronSceneGraphInspectorBusy"))

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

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

    def select(index):
        selection = tree().selectionModel()
        selection.select(index, QItemSelectionModel.ClearAndSelect | QItemSelectionModel.Rows)
        selection.setCurrentIndex(index, QItemSelectionModel.NoUpdate)

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def table():
        return child(QTableView, SPREADSHEET + "Table")

    def column_cells(name):
        t = table()
        if t is None:
            return None
        m = t.model()
        names = [str(m.headerData(c, Qt.Horizontal)) for c in range(m.columnCount())]
        if name not in names:
            return None
        c = names.index(name)
        return ["" if m.index(r, c).data() is None else str(m.index(r, c).data()) for r in range(m.rowCount())]

    def show_spreadsheet_tab():
        tabs = child(QTabWidget, "sceneGraphInspectorTabs")
        titles = [tabs.tabText(i) for i in range(tabs.count())]
        if SPREADSHEET_TITLE not in titles:
            return False
        tabs.setCurrentIndex(titles.index(SPREADSHEET_TITLE))
        return True

    def message():
        return str(read.getPersistentMessage() or "")

    def node_graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def settings_panel(node):
        label = node.getLabel()
        for p in widgets_of("NodeSettingsPanel"):
            try:
                if not p.isVisible():
                    continue
                for w in p.findChildren(QLineEdit) + p.findChildren(QLabel):
                    if w.text() == label:
                        return hold(p)
            except RuntimeError:
                continue
        return None

    def visible_labels(p):
        texts = set()
        for w in p.findChildren(QLabel):
            try:
                if w.isVisible():
                    texts.add(str(w.text()).rstrip(":").strip())
            except RuntimeError:
                continue
        return texts

    def enlarge(p):
        """Grows the panel's scroll areas to their content so every knob is on screen."""
        for area in p.findChildren(QScrollArea):
            inner = area.widget()
            if inner is not None:
                area.setMinimumHeight(min(inner.sizeHint().height(), 1000))

    def open_panel(node):
        close_all_panels()
        view = node_graph_view()
        require(view is not None, "the node graph is on screen")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: settings_panel(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())
        enlarge(settings_panel(node))
        yield ("sleep", SETTLE_MS)

    def shows_file(py_viewer, frame, n, shot_name):
        py_viewer.seek(frame)
        want = ["0", str(n), "0"]
        ok = yield ("until", lambda: settled_on(TRI) and column_cells("points[x]") == want, POLL_TIMEOUT_S)
        check(ok, "at frame %d points[x] reads file %d (got %r)" % (frame, n, column_cells("points[x]")))
        yield ("sleep", SETTLE_MS)
        shot(shot_name)

    def steps():
        section("sequence on")
        param("filename").setValue(os.path.join(folder, "tri.####.usda"))
        param("sequence").setValue(True)
        ok = yield ("until", lambda: (param("startFrame").getValue(), param("endFrame").getValue()) == (1, FILES), POLL_TIMEOUT_S)
        check(ok, "Start Frame and End Frame are 1 and %d (got %r, %r)"
              % (FILES, param("startFrame").getValue(), param("endFrame").getValue()))

        section("the scene graph")
        require(viewer.connectInput(0, read), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r, node message %r)"
                % (view().property("natronSceneError") if view() is not None else None, message()))
        check(message() == "", "the node shows no message (got %r)" % (message(),))
        require(panel() is not None, "the Scene Graph panel exists")
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible() and [path_of(i) for i in rows()] == [WORLD], POLL_TIMEOUT_S)
        require(ok, "the panel lists /World")
        require(inspector() is not None, "the panel has its inspector")
        require(show_spreadsheet_tab(), "the inspector has a Spreadsheet tab")
        require(table() is not None, "the Spreadsheet tab has its table")
        tree().expand(find(WORLD))
        yield ("sleep", SETTLE_MS)
        select(find(TRI))

        section("frames read their files")
        py_viewer = hold(app.getViewer(viewer.getScriptName()))
        # seek() does nothing when the timeline is already on the frame, so leave frame 1 first.
        py_viewer.seek(2)
        yield from shows_file(py_viewer, 1, 1, "usd_value_clips_frame1.png")
        yield from shows_file(py_viewer, 5, 5, "usd_value_clips_frame5.png")
        yield from shows_file(py_viewer, FILES, FILES, "usd_value_clips_frame20.png")

        section("a file added")
        with open(file_of(FILES + 1), "w") as f:
            f.write(tri_text(FILES + 1))
        param("reload").trigger()
        ok = yield ("until", lambda: param("endFrame").getValue() == FILES + 1, POLL_TIMEOUT_S)
        check(ok, "Reload grows End Frame to %d (got %r)" % (FILES + 1, param("endFrame").getValue()))
        yield from shows_file(py_viewer, FILES + 1, FILES + 1, "usd_value_clips_added.png")

        section("frame step")
        param("frameStep").setValue(2)
        yield from shows_file(py_viewer, 4, 3, "usd_value_clips_step.png")
        param("frameStep").setValue(1)
        yield from shows_file(py_viewer, 4, 4, "usd_value_clips_step_off.png")

        section("a missing file")
        os.remove(file_of(MISSING))
        param("reload").trigger()
        py_viewer.seek(MISSING)
        wanted = "No file numbered %d" % MISSING
        ok = yield ("until", lambda: wanted in message(), POLL_TIMEOUT_S)
        check(ok, "Reload with file %d deleted shows an error naming it (got %r)" % (MISSING, message()))
        yield ("sleep", SETTLE_MS)
        shot("usd_value_clips_missing.png")

        section("hold previous")
        param("missingFrames").set(HOLD_PREVIOUS)
        ok = yield ("until", lambda: wanted not in message(), POLL_TIMEOUT_S)
        check(ok, "Hold Previous clears the error (got %r)" % (message(),))
        ok = yield ("until", lambda: [path_of(i) for i in rows()] == [WORLD], POLL_TIMEOUT_S)
        if ok and not settled_on(TRI):
            tree().expand(find(WORLD))
            select(find(TRI))
        py_viewer.seek(MISSING + 1)
        yield from shows_file(py_viewer, MISSING, MISSING - 1, "usd_value_clips_hold.png")

        section("frames per file")
        for n in CHUNKS:
            with open(os.path.join(folder, "chunk.%04d.usda" % n), "w") as f:
                f.write(chunk_text(n))
        param("framesPerFile").setValue(2)
        param("filename").setValue(os.path.join(folder, "chunk.####.usda"))
        ok = yield ("until", lambda: [path_of(i) for i in rows()] == [WORLD], POLL_TIMEOUT_S)
        if ok and not settled_on(TRI):
            tree().expand(find(WORLD))
            select(find(TRI))
        py_viewer.seek(3)
        yield from shows_file(py_viewer, 2, 2, "usd_value_clips_chunk2.png")
        yield from shows_file(py_viewer, 4, 4, "usd_value_clips_chunk4.png")
        check(message() == "", "the chunks play with no message (got %r)" % (message(),))

        section("USDRead's panel")
        yield from open_panel(read)
        labels = visible_labels(settings_panel(read))
        for label in ("Sequence", "Clip Prim Path", "Template File", "Start Frame", "End Frame", "Frame Step",
                      "Frames Per File", "Missing Frames", "Manifest", "Time In File", "Loop"):
            check(label in labels, "USDRead's panel shows %s" % label)
        check("Manifest File" not in labels, "Manifest File is hidden while Manifest is not From File")
        shot("usd_value_clips_panel.png")
        param("manifest").set(MANIFEST_FROM_FILE)
        param("loop").setValue(True)
        ok = yield ("until", lambda: "Manifest File" in visible_labels(settings_panel(read)), POLL_TIMEOUT_S)
        check(ok, "Manifest From File shows Manifest File")
        yield ("sleep", SETTLE_MS)
        shot("usd_value_clips_panel_manifest_loop.png")
        param("manifest").set(0)
        param("loop").setValue(False)

        section("USDReference's panel")
        reference = app.createNode("USDReference")
        require(reference is not None, "create USDReference", plugin_problem("USDReference"))
        reference.setPosition(200, 0)
        sequence = reference.getParam("sequence")
        require(sequence is not None, "USDReference has a sequence parameter")
        sequence.setValue(True)
        yield from open_panel(reference)
        labels = visible_labels(settings_panel(reference))
        for label in ("Sequence", "Frame Offset", "Template File", "Frames Per File", "Time In File"):
            check(label in labels, "USDReference's panel shows %s" % label)
        check("Clip Prim Path" not in labels, "USDReference's panel has no Clip Prim Path")
        shot("usd_value_clips_reference_panel.png")
        report("NOTE node message at the end: %r" % (message(),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
