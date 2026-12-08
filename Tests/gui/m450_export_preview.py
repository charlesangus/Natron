"""M450 - USDWrite Export Preview: the Preview page lists the prims a Layered write would author, with
the files and nodes behind each, and shows a plan error inline and on the node.

Fixture: Tests/fixtures/m52-layer-stack.usda (World/Cam, World/Asset/Geo).

Graph: USDRead(fixture) -> USDLayerBreak -> A -> B -> USDConfigureLayer(Preceding Layers,
lighting.usda) -> USDLayerBegin -> USDConfigureLayer(Following Layers, key/lights_key.usda) -> C ->
USDLayerEnd -> D -> USDWrite(shot.usda). A to D are USDSetAttributes: A on /World/Asset/Geo, B on
/World/Cam, C on /World/Asset, D on /World/Asset/Geo.

Checks:
 1. The preview lists one row per prim of the fixture, and the File(s) and Node Layer(s) cells of
    Geo, Cam and Asset name the files and nodes that author them, strongest first. The reader is
    above the break, so it is context that authors every fixture prim, and a written ancestor
    holds an over in every file that edits a prim below it.
 2. A node cell names several nodes, so clicking it opens a menu, and choosing an entry selects
    that node.
 3. Selecting a prim row selects the prim in the viewer, and neither a file-filter change nor a
    live refresh changes that selection.
 4. Giving the two regions one Save Path shows an error row, and the USDWrite node carries the error
    before any render.

Screenshots: m450_preview_normal.png, m450_preview_error.png (the whole window).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
PANEL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 800

GEO = "/World/Asset/Geo"
CAM = "/World/Cam"
ASSET = "/World/Asset"

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, QModelIndex, QPoint, Qt, QTimer
    from PySide6.QtWidgets import QApplication, QComboBox, QLabel, QLineEdit, QTabWidget, QTreeView
    from PySide6.QtTest import QTest
    from pxr import Usd

    import guitest as gt
    from guitest import check, finish, plugin_problem, report, require, run

    PRIM_PATH_ROLE = int(Qt.UserRole) + 1
    ERROR_ROLE = int(Qt.UserRole) + 3
    COLUMN_SPEC, COLUMN_FILES, COLUMN_NODES = 1, 2, 3

    layer_path = os.path.join(gt.FIXTURES, "m52-layer-stack.usda")
    require(os.path.isfile(layer_path), "fixture exists: " + layer_path)
    stage = Usd.Stage.Open(layer_path)
    require(stage is not None, "the fixture opens")
    fixture_prims = len([p for p in stage.Traverse()])
    out_dir = os.path.join(gt.OUT, "work", "m450-%d" % int(time.time() * 1000))
    if not os.path.isdir(out_dir):
        os.makedirs(out_dir)
    shot_path = os.path.join(out_dir, "shot.usda")

    # Wrappers of widgets looked up in a panel die with a temporary wrapper of the panel.
    held = []

    def make(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def set_choice(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return True
        return False

    def connect(node, input_node):
        require(node.connectInput(0, input_node), "connect %s to %s" % (input_node.getLabel(), node.getLabel()))

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(400, 1000)

    y = [0]

    def chain(plugin_id, input_node):
        y[0] += 100
        node = make(plugin_id, 0, y[0])
        if input_node is not None:
            connect(node, input_node)
        return node

    def edit(input_node, prim, name, value):
        node = chain("USDSetAttribute", input_node)
        param(node, "primPattern").setValue(prim)
        param(node, "attributeName").setValue("userProperties:" + name)
        param(node, "value").setValue(value)
        return node

    def configure(input_node, applies_to, save_path):
        node = chain("USDConfigureLayer", input_node)
        require(set_choice(param(node, "appliesTo"), applies_to), "Applies To offers " + applies_to)
        param(node, "savePath").setValue(save_path)
        return node

    read = make("USDRead", 0, 0)
    param(read, "filename").setValue(layer_path)
    layer_break = chain("USDLayerBreak", read)
    a = edit(layer_break, GEO, "a", 1.0)
    b = edit(a, CAM, "b", 2.0)
    lighting = configure(b, "preceding", "lighting.usda")
    begin = chain("USDLayerBegin", lighting)
    key = configure(begin, "following", "key/lights_key.usda")
    c = edit(key, ASSET, "c", 3.0)
    end = chain("USDLayerEnd", c)
    d = edit(end, GEO, "d", 4.0)
    writer = chain("USDWrite", d)
    param(writer, "filename").setValue(shot_path)
    require(set_choice(param(writer, "exportMode"), "layered"), "Export Mode offers layered")
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, d), "connect the Viewer to D")

    def main_gui():
        guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
        if guis:
            held.append(guis[0])
            return guis[0]
        return None

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def writer_panel():
        label = writer.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        held.append(panel)
                        return panel
                except RuntimeError:
                    continue
        return None

    def named(panel, cls, name):
        for w in panel.findChildren(cls, name):
            held.append(w)
            return w
        return None

    def tree():
        panel = writer_panel()
        return named(panel, QTreeView, "ExportPreviewTree") if panel else None

    def file_filter():
        panel = writer_panel()
        return named(panel, QComboBox, "ExportPreviewFileFilter") if panel else None

    def status_text():
        panel = writer_panel()
        label = named(panel, QLabel, "ExportPreviewStatus") if panel else None
        return label.text() if label else ""

    def open_panel():
        """Steps that open the USDWrite panel and show its Preview page; retries once."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            app.selectNode(writer, True)
            QApplication.processEvents()
            view = graph_view()
            if view is not None:
                QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: writer_panel() is not None, PANEL_TIMEOUT_S)
            if ok:
                for tabs in writer_panel().findChildren(QTabWidget):
                    for i in range(tabs.count()):
                        if tabs.tabText(i).replace("&", "") == "Preview":
                            tabs.setCurrentIndex(i)
                held.extend(writer_panel().findChildren(QTabWidget))
                ok = yield ("until", lambda: tree() is not None and tree().isVisible(), PANEL_TIMEOUT_S)
                if ok:
                    return True
            report("NOTE the USDWrite Preview page did not open (attempt %d)" % (attempt + 1))
        return False

    def collect(model, parent, out):
        """Every row below parent as {prim path: [spec, files, nodes, is error]}, loading lazy children."""
        while model.canFetchMore(parent):
            model.fetchMore(parent)
        for r in range(model.rowCount(parent)):
            index = model.index(r, 0, parent)
            path = index.data(PRIM_PATH_ROLE)
            key = path if path else "error:%d" % len(out)
            out[key] = [model.index(r, COLUMN_SPEC, parent).data() or "",
                        model.index(r, COLUMN_FILES, parent).data() or "",
                        model.index(r, COLUMN_NODES, parent).data() or "",
                        bool(index.data(ERROR_ROLE))]
            collect(model, index, out)

    def rows():
        t = tree()
        out = {}
        if t is not None and t.model() is not None:
            collect(t.model(), QModelIndex(), out)
        return out

    def index_of(path, column=0):
        t = tree()
        found = []

        def walk(parent):
            m = t.model()
            while m.canFetchMore(parent):
                m.fetchMore(parent)
            for r in range(m.rowCount(parent)):
                index = m.index(r, 0, parent)
                if index.data(PRIM_PATH_ROLE) == path:
                    found.append(m.index(r, column, parent))
                    return
                walk(index)
                if found:
                    return

        walk(QModelIndex())
        return found[0] if found else None

    def ready():
        return "Updating" not in status_text() and GEO in rows()

    def files_of(path):
        return [f.strip() for f in rows()[path][1].split(",") if f.strip()]

    def nodes_of(path):
        return [n.strip() for n in rows()[path][2].split(",") if n.strip()]

    def selected_names():
        return sorted(n.getScriptName() for n in app.getSelectedNodes())

    def viewport():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def viewer_selection():
        v = viewport()
        return sorted(str(p) for p in (v.property("natronSceneSelection") or [])) if v is not None else None

    def scene_drawn():
        v = viewport()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def click_cell(path, column):
        t = tree()
        index = index_of(path, column)
        require(index is not None, "the tree has a cell for %s" % path)
        t.scrollTo(index)
        QApplication.processEvents()
        QTest.mouseClick(t.viewport(), Qt.LeftButton, Qt.NoModifier, t.visualRect(index).center())

    def pick_menu_entry(name, tries=50):
        """Chooses the entry named name of the menu a click opens, as a user would; a menu without
        it is dismissed, so that the click returns."""
        popup = QApplication.activePopupWidget()
        if popup is None or not popup.actions():
            if tries > 0:
                QTimer.singleShot(100, lambda: pick_menu_entry(name, tries - 1))
            return
        held.append(popup)
        entries = [act for act in popup.actions() if act.text() == name]
        if entries:
            # QMenu.exec() only returns an entry the menu itself activated, not a triggered one.
            popup.setActiveAction(entries[0])
            QTest.keyClick(popup, Qt.Key_Return)
        else:
            report("NOTE the node menu has no %s entry (%r)" % (name, [act.text() for act in popup.actions()]))
            QTest.keyClick(popup, Qt.Key_Escape)

    def steps():
        # 1. The preview.
        ok = yield from open_panel()
        require(ok, "the USDWrite Preview page opens")
        ok = yield ("until", ready, POLL_TIMEOUT_S)
        require(ok, "the preview lists the prims (status %r, %d rows)" % (status_text(), len(rows())))
        t = tree()
        t.expandAll()
        listed = rows()
        check(len(listed) == fixture_prims, "the preview lists one row per prim of the fixture (%d, expected %d: %r)"
              % (len(listed), fixture_prims, sorted(listed)))
        key_file = os.path.join("key", "lights_key.usda")
        for prim, files, nodes in ((GEO, ["shot.usda", "lighting.usda"], [d, a, read]),
                                   (CAM, ["lighting.usda"], [b, read]),
                                   (ASSET, ["shot.usda", key_file, "lighting.usda"], [d, c, a, read])):
            check(prim in listed and files_of(prim) == files,
                  "%s File(s) is %r (got %r)" % (prim, files, listed.get(prim)))
            names = nodes_of(prim) if prim in listed else []
            check(names == [n.getScriptName() for n in nodes],
                  "%s Node Layer(s) is %r (got %r)" % (prim, [n.getScriptName() for n in nodes], names))
        yield ("sleep", SETTLE_MS)
        gt.shot("m450_preview_normal.png")

        # 2. Node cells.
        for prim, node in ((CAM, b), (GEO, d)):
            app.clearSelection()
            QTimer.singleShot(300, lambda name=node.getScriptName(): pick_menu_entry(name))
            click_cell(prim, COLUMN_NODES)
            ok = yield ("until", lambda name=node.getScriptName(): selected_names() == [name], PANEL_TIMEOUT_S)
            check(ok, "choosing %s from the %s node menu selects it (selected %r)"
                  % (node.getScriptName(), prim, selected_names()))

        # 3. Prim rows select in the viewer.
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        check(ok, "the viewer draws the scene")
        t = tree()
        t.setFocus()
        # Clicking Geo's node cell above already selected its row, and re-selecting the same row emits
        # no selection change.
        t.clearSelection()
        t.setCurrentIndex(index_of(GEO))
        ok = yield ("until", lambda: viewer_selection() == [GEO], PANEL_TIMEOUT_S)
        check(ok, "selecting the Geo row selects it in the viewer (got %r)" % (viewer_selection(),))

        # A new filter, and a live refresh, rebuild the tree and leave the viewer's selection alone.
        combo = file_filter()
        require(combo is not None and combo.count() > 1, "the file filter lists the written files")
        combo.setCurrentIndex(1)
        combo.activated.emit(1)
        ok = yield ("until", lambda: "Updating" not in status_text() and len(rows()) > 0, POLL_TIMEOUT_S)
        check(ok, "the preview rebuilds for one file")
        yield ("sleep", SETTLE_MS)
        check(viewer_selection() == [GEO], "a file-filter change keeps the viewer's selection (got %r)" % (viewer_selection(),))
        param(a, "value").setValue(5.0)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: "Updating" not in status_text(), POLL_TIMEOUT_S)
        check(ok, "the preview settles after an edit")
        check(viewer_selection() == [GEO], "a live refresh keeps the viewer's selection (got %r)" % (viewer_selection(),))
        combo.setCurrentIndex(0)
        combo.activated.emit(0)
        ok = yield ("until", ready, POLL_TIMEOUT_S)
        check(ok, "the preview shows every file again")

        # 4. A collision.
        param(key, "savePath").setValue("lighting.usda")
        ok = yield ("until", lambda: any(v[3] for v in rows().values()), POLL_TIMEOUT_S)
        check(ok, "a shared Save Path shows an error row (%r)" % (rows(),))
        ok = yield ("until", lambda: bool(writer.getPersistentMessage()), POLL_TIMEOUT_S)
        message = writer.getPersistentMessage() or ""
        check(ok, "the USDWrite node carries the error before a render (%r)" % message)
        check(lighting.getScriptName() in message and key.getScriptName() in message,
              "the node error names both regions (%r)" % message)
        errors = [v for v in rows().values() if v[3]]
        for node in (lighting, key):
            check(any(node.getScriptName() in e[2] for e in errors),
                  "the error row's Node Layer(s) names %s (%r)" % (node.getScriptName(), errors))
        check(not os.listdir(out_dir), "nothing is written for the preview (%r)" % os.listdir(out_dir))
        yield ("sleep", SETTLE_MS)
        gt.shot("m450_preview_error.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
