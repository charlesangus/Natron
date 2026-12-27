"""The Scene Graph panel's Load Masks popup edits what the linked viewer's stage populates, loads,
mutes and selects, and the masks are saved with the project.

Generates a small scene under $NATRON_GUI_TEST_OUT: /World/Block0 and /World/Block1 with buildings
behind payloads, /World/FromExtra defined by a sublayer of its own, and /World/Asset with an
unselected modelingVariant set whose variants are full and proxy, and /World/Cam looking down on
them, Block1 in the lower half of its frame. Then it checks:
  - the toolbar's Load Masks button opens the popup, which fits the screen and lists the stage's
    file layers and variant sets;
  - the row menu's Populate Only Selected leaves the other prims out of the stage and the panel;
    turning Populate All on brings them back and holds the paths, turning it off restores them;
    a path typed into the population entry joins the mask, and one that names no prim is marked;
  - Load All Payloads loads every building; a rule set to None from the popup unloads its building;
  - muting the sublayer takes away the prim it defines, and unmuting brings it back;
  - a variant fallback of proxy selects the asset's proxy, and disabling the row keeps it listed
    but selects nothing;
  - saving and reopening the project restores the population mask, the muted layer, the fallback
    and the loaded payloads, with no request from the script;
  - with the viewer masked to leave Block1 out, a layer muted and a fallback set, a USDRender of the
    USDRead still renders Block1: renders ignore the viewer's masks;
  - Create USDConfigureStage From Load Masks creates the node after the USDRead with the viewer's
    population, muted layer and fallback in its Set modes, and views it; a USDRender of the node
    leaves Block1 out; one undo removes the node;
  - Reset All Load Masks empties the lists and leaves both toggles;
  - the main thread keeps running through every edit.

Screenshots for sign-off: scene-load-masks-open, scene-load-masks-population, scene-load-masks-restored,
scene-load-masks-configure-stage (the created node's settings panel).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback
import zipfile

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
HEARTBEAT_MS = 10
HEARTBEAT_BUDGET_MS = 500.0
SCREEN_W, SCREEN_H = 1920, 1080
WORLD = "/World"
BLOCK0 = "/World/Block0"
BLOCK1 = "/World/Block1"
BUILDINGS = ["/World/Block0/B0", "/World/Block0/B1", "/World/Block1/B0"]
EXTRA = "/World/FromExtra"
ASSET = "/World/Asset"
VARIANT_SET = "modelingVariant"
NOWHERE = "/World/Nowhere"
CAM = "/World/Cam"
STATE_NONE, STATE_UNLOADED, STATE_LOADING, STATE_LOADED, STATE_FAILED = range(5)


def write_scene(directory):
    """Writes the root layer, its sublayer and the payload files, and returns the root's path."""
    payloads = os.path.join(directory, "payloads")
    os.makedirs(payloads, exist_ok=True)

    def building(name, x, z):
        with open(os.path.join(payloads, name + ".usda"), "w") as f:
            f.write('#usda 1.0\n(\n    defaultPrim = "Building"\n)\n'
                    'def Xform "Building"\n{\n'
                    '    def Cube "Geo"\n    {\n        double size = 1\n'
                    '        double3 xformOp:translate = (%g, 0, %g)\n'
                    '        uniform token[] xformOpOrder = ["xformOp:translate"]\n    }\n}\n' % (x, z))
        return '@./payloads/%s.usda@' % name

    def row(prim, arc):
        return '        def Xform "%s" (\n            prepend payload = %s\n        )\n        {\n        }\n' % (prim, arc)

    with open(os.path.join(directory, "extra.usda"), "w") as f:
        f.write('#usda 1.0\nover "World"\n{\n    def Cube "FromExtra"\n    {\n        double size = 0.25\n    }\n}\n')
    path = os.path.join(directory, "load_masks.usda")
    with open(path, "w") as f:
        f.write('#usda 1.0\n(\n    defaultPrim = "World"\n    upAxis = "Y"\n    subLayers = [@./extra.usda@]\n)\n')
        f.write('def Xform "World"\n{\n')
        f.write('    def Xform "Block0"\n    {\n')
        f.write(row("B0", building("b0_0", -2, 0)))
        f.write(row("B1", building("b0_1", 2, 0)))
        f.write('    }\n    def Xform "Block1"\n    {\n')
        f.write(row("B0", building("b1_0", -2, 3)))
        f.write('    }\n')
        f.write('    def Xform "Asset" (\n        prepend variantSets = "%s"\n    )\n    {\n' % VARIANT_SET)
        f.write('        variantSet "%s" = {\n' % VARIANT_SET)
        f.write('            "full" {\n                def Cube "Full"\n                {\n                }\n            }\n')
        f.write('            "proxy" {\n                def Cube "Proxy"\n                {\n                }\n            }\n')
        f.write('        }\n    }\n')
        f.write('    def Camera "Cam"\n    {\n        float focalLength = 24\n        float horizontalAperture = 36\n'
                '        float verticalAperture = 20.25\n'
                '        double3 xformOp:translate = (0, 10, 1.5)\n        float3 xformOp:rotateXYZ = (-90, 0, 0)\n'
                '        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]\n    }\n')
        f.write('}\n')
    return path


try:
    from PySide6.QtCore import QEvent, QItemSelectionModel, QMetaObject, QModelIndex, Qt, QTimer
    from PySide6.QtGui import QGuiApplication, QImage, QKeyEvent
    from PySide6.QtWidgets import (QApplication, QCheckBox, QLabel, QLineEdit, QMainWindow, QMessageBox, QPushButton,
                                   QTableWidget, QToolButton, QTreeView, QTreeWidget, QWidget)

    import shiboken6

    from guitest import (OUT, check, close_all_panels, fetch_rows, menu_of, plugin_problem, report, require, run, section, shot,
                         viewer_up, widgets_of)

    PATH_ROLE = Qt.UserRole + 1
    PAYLOAD_STATE_ROLE = Qt.UserRole + 3

    fixture_dir = os.path.realpath(os.path.join(OUT, "scene_load_masks"))
    scene_path = write_scene(fixture_dir)
    project_path = os.path.join(fixture_dir, "scene_load_masks.ntpz")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    # The predicates poll on the main thread the heartbeat times, and one scan of every widget costs
    # tens of milliseconds, so a widget found once is reused while it is alive and still fits.
    _located = {}

    def located(key, scan, fits):
        w = _located.get(key)
        if w is not None and shiboken6.isValid(w) and fits(w):
            return w
        w = scan()
        _located[key] = hold(w)
        return w

    def forget_widgets():
        """Drops the wrappers of a closed project's widgets, whose C++ objects are gone."""
        _located.clear()
        del _held[:]

    def view():
        def scan():
            views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
            return views[0] if views else None
        return located("view", scan, lambda w: w.isVisible())

    def panel():
        def scan():
            panels = widgets_of("SceneGraphPanel")
            return panels[0] if panels else None
        return located("panel", scan, lambda w: True)

    def tree():
        p = panel()
        return hold(p.findChild(QTreeView, "sceneGraphTree")) if p is not None else None

    def model():
        t = tree()
        return hold(t.model()) if t is not None else None

    def popup():
        def scan():
            found = [w for w in widgets_of("SceneLoadMasksPopup") if w.objectName() == "sceneGraphLoadMasksPopup"]
            return found[0] if found else None
        return located("popup", scan, lambda w: True)

    def child(kind, name):
        p = popup()
        return hold(p.findChild(kind, name)) if p is not None else None

    def button(name):
        return child(QPushButton, name)

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def rows(parent=QModelIndex()):
        m = model()
        if m is None:
            return []
        fetch_rows(m, parent)
        return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]

    def find(path):
        parent = QModelIndex()
        found = QModelIndex()
        for depth in range(1, path.count("/") + 1):
            prefix = "/" + "/".join(path.strip("/").split("/")[:depth])
            found = QModelIndex()
            for index in rows(parent):
                if str(index.data(PATH_ROLE)) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            parent = found
        return found

    def names_under(path):
        return sorted(str(i.data()) for i in rows(find(path)))

    def payload_state(path):
        index = find(path)
        return index.data(PAYLOAD_STATE_ROLE) if index.isValid() else None

    def prop(name):
        p = panel()
        value = p.property(name) if p is not None else None
        return [str(v) for v in value] if isinstance(value, (list, tuple)) else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def loads_quiet():
        v = view()
        return v is not None and not v.property("natronSceneLoadsPending")

    def sources_read():
        return prop("natronSceneGraphLoadMaskOpen") is True and prop("natronSceneGraphLoadMaskSourcesBusy") is False

    def settled():
        return loads_quiet() and sources_read()

    def extra_layer():
        hits = [layer for layer in (prop("natronSceneGraphLoadMaskLayers") or []) if layer.endswith("extra.usda")]
        return hits[0] if hits else None

    def layer_item(identifier):
        layers = child(QTreeWidget, "sceneGraphLoadMaskLayers")
        if layers is None:
            return None
        for i in range(layers.topLevelItemCount()):
            item = layers.topLevelItem(i)
            if item.text(0) == identifier:
                return item
        return None

    def select_items(tree_widget, texts):
        tree_widget.clearSelection()
        for i in range(tree_widget.topLevelItemCount()):
            item = tree_widget.topLevelItem(i)
            item.setSelected(item.text(0) in texts)

    def select_rows(paths):
        t = tree()
        t.selectionModel().clearSelection()
        for path in paths:
            index = find(path)
            t.selectionModel().select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)

    def main_thread_times_ms():
        """The calling thread's total time on a CPU, and total time ready to run without one."""
        with open("/proc/thread-self/schedstat") as f:
            fields = f.read().split()
        return int(fields[0]) / 1000000.0, int(fields[1]) / 1000000.0

    class Heartbeat:
        """The longest the main thread's event loop has gone without running a short timer, less the
        time it was ready to run but had no CPU, which a busy host adds."""

        def __init__(self):
            self.timer = QTimer()
            self.timer.setInterval(HEARTBEAT_MS)
            self.timer.timeout.connect(self.beat)
            self.last = time.monotonic()
            self.waited = main_thread_times_ms()[1]
            self.worst_ms = 0.0

        def beat(self):
            now = time.monotonic()
            waited = main_thread_times_ms()[1]
            self.worst_ms = max(self.worst_ms, (now - self.last) * 1000.0 - (waited - self.waited))
            self.last = now
            self.waited = waited

        def start(self):
            self.last = time.monotonic()
            self.waited = main_thread_times_ms()[1]
            self.worst_ms = 0.0
            self.timer.start()

        def stop(self):
            self.timer.stop()
            return self.worst_ms

    heartbeat = Heartbeat()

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
            timer = None
        return result, asked

    def click(box, which):
        found = box.button(which)
        if found is None:
            return False
        found.click()
        return True

    def saved_project_yaml():
        if zipfile.is_zipfile(project_path):
            with zipfile.ZipFile(project_path) as archive:
                for name in archive.namelist():
                    if name.endswith("project.yaml"):
                        return archive.read(name).decode("utf-8")
            return ""
        with open(project_path, "rb") as f:
            return f.read().decode("utf-8", "replace")

    def show_panel():
        """Puts the Scene Graph panel beside the viewer, unless a reopened layout already shows it."""
        p = panel()
        if p is not None and p.isVisible() and len(rows()) == 1:
            return
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel() is not None and panel().isVisible() and len(rows()) == 1, POLL_TIMEOUT_S)
        require(ok, "the panel lists /World")

    def wait_for_scene(label):
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "%s: the viewer is up" % label)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "%s: the scene view shows the scene" % label)
        yield from show_panel()

    def open_popup(label):
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskEnabled") is True, POLL_TIMEOUT_S)
        require(ok, "%s: the Load Masks button is enabled" % label)
        toolbar_button = hold(panel().findChild(QToolButton, "sceneGraphLoadMasks")) or hold(panel().findChild(QPushButton, "sceneGraphLoadMasks"))
        if toolbar_button is not None:
            toolbar_button.click()
        else:
            QMetaObject.invokeMethod(panel(), "openLoadMasks")
        ok = yield ("until", lambda: popup() is not None and popup().isVisible() and sources_read(), POLL_TIMEOUT_S)
        require(ok, "%s: the Load Masks popup opens and reads the stage" % label)

    def reopen(label):
        heartbeat.stop()
        reset, asked = answering(lambda box: click(box, QMessageBox.StandardButton.Discard), app.resetProject)
        if asked:
            report("NOTE %s: discarded the layout edits (%r)" % (label, asked[0]))
        require(reset, "%s: reset the project (close it, keep the window)" % label)
        forget_widgets()
        yield ("sleep", SETTLE_MS)
        reopened, asked = answering(lambda box: "auto-save" in box.text() and click(box, QMessageBox.StandardButton.No),
                                    lambda: app.loadProject(project_path))
        if asked:
            report("NOTE %s: declined an auto-save of the closed project (%r)" % (label, asked[0]))
        require(reopened is not None, "%s: reopen %s" % (label, project_path))

    def popup_section():
        section("popup")
        yield from open_popup("first open")
        g = popup().frameGeometry()
        check(g.width() <= SCREEN_W and g.height() <= SCREEN_H, "the popup fits a 1920x1080 screen (%dx%d)" % (g.width(), g.height()))
        screen = QGuiApplication.primaryScreen().availableGeometry()
        check(screen.contains(g), "the popup is placed on the screen (%r in %r)" % (g, screen))
        check(extra_layer() is not None, "the sublayer is listed among the file layers (%r)" % (prop("natronSceneGraphLoadMaskLayers"),))
        check(VARIANT_SET in (prop("natronSceneGraphLoadMaskVariantSets") or []),
              "the asset's variant set is offered (%r)" % (prop("natronSceneGraphLoadMaskVariantSets"),))
        check(prop("natronSceneGraphLoadMaskPopulateAll") is True, "Populate All is on at first")
        ok = yield ("until", lambda: all(payload_state(p) == STATE_UNLOADED for p in BUILDINGS), POLL_TIMEOUT_S)
        check(ok, "every building starts unloaded (%r, rules %r, load all %r)"
              % ([payload_state(p) for p in BUILDINGS], prop("natronSceneGraphLoadMaskRules"), prop("natronSceneGraphLoadMaskLoadAll")))
        yield ("sleep", SETTLE_MS)
        shot("scene-load-masks-open.png")

    def population_section():
        section("population")
        heartbeat.start()
        select_rows([BLOCK0])
        QMetaObject.invokeMethod(panel(), "populateOnlySelected")
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskPopulation") == [BLOCK0] and settled()
                    and not find(BLOCK1).isValid(), POLL_TIMEOUT_S)
        check(ok, "Populate Only Selected leaves the other prims out (population %r, rows %r)"
              % (prop("natronSceneGraphLoadMaskPopulation"), names_under(WORLD)))
        check(find(BLOCK0).isValid(), "the selected prim stays")
        populate_all = child(QCheckBox, "sceneGraphLoadMaskPopulateAll")
        ok = yield ("until", lambda: populate_all is not None and not populate_all.isChecked(), POLL_TIMEOUT_S)
        check(ok, "the popup shows Populate All off (property %r)" % (prop("natronSceneGraphLoadMaskPopulateAll"),))
        yield ("sleep", SETTLE_MS)
        shot("scene-load-masks-population.png")

        populate_all.click()
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskPopulateAll") is True and settled() and find(BLOCK1).isValid(), POLL_TIMEOUT_S)
        check(ok, "Populate All brings every prim back")
        check(prop("natronSceneGraphLoadMaskHeldPopulation") == [BLOCK0],
              "Populate All holds the paths (%r)" % (prop("natronSceneGraphLoadMaskHeldPopulation"),))
        populate_all.click()
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskPopulation") == [BLOCK0] and settled() and not find(BLOCK1).isValid(), POLL_TIMEOUT_S)
        check(ok, "turning Populate All off restores the held paths (%r)" % (prop("natronSceneGraphLoadMaskPopulation"),))

        entry = child(QLineEdit, "sceneGraphLoadMaskPopulationEntry")
        entry.setText("%s %s %s %s" % (BLOCK1, EXTRA, ASSET, NOWHERE))
        button("sceneGraphLoadMaskPopulationAdd").click()
        want = sorted([BLOCK0, BLOCK1, EXTRA, ASSET, NOWHERE])
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskPopulation") == want and settled()
                    and find(BLOCK1).isValid() and NOWHERE in (prop("natronSceneGraphLoadMaskMissing") or []), POLL_TIMEOUT_S)
        check(ok, "typed paths join the mask and one naming no prim is marked (population %r, missing %r)"
              % (prop("natronSceneGraphLoadMaskPopulation"), prop("natronSceneGraphLoadMaskMissing")))
        check(heartbeat.stop() <= HEARTBEAT_BUDGET_MS, "population edits keep the main thread running (worst %.0f ms)" % heartbeat.worst_ms)

    def payload_section():
        section("payloads")
        heartbeat.start()
        child(QCheckBox, "sceneGraphLoadMaskLoadAll").click()
        ok = yield ("until", lambda: all(payload_state(p) == STATE_LOADED for p in BUILDINGS) and settled(), POLL_TIMEOUT_S)
        check(ok, "Load All Payloads loads every building (%r)" % ([payload_state(p) for p in BUILDINGS],))
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskLoadAll") is True, POLL_TIMEOUT_S)
        check(ok, "the popup shows Load All Payloads on")

        target = BUILDINGS[2]
        rule_entry = child(QLineEdit, "sceneGraphLoadMaskRuleEntry")
        rule_entry.setText(target)
        rule_entry.returnPressed.emit()
        ok = yield ("until", lambda: any(r.startswith(target + "=") for r in (prop("natronSceneGraphLoadMaskRules") or [])), POLL_TIMEOUT_S)
        check(ok, "a typed path gets a rule of its own (%r)" % (prop("natronSceneGraphLoadMaskRules"),))
        select_items(child(QTreeWidget, "sceneGraphLoadMaskRules"), [target])
        button("sceneGraphLoadMaskRule_none").click()
        ok = yield ("until", lambda: payload_state(target) == STATE_UNLOADED and settled()
                    and (target + "=none") in (prop("natronSceneGraphLoadMaskRules") or []), POLL_TIMEOUT_S)
        check(ok, "a rule set to None unloads its building (state %r, rules %r)" % (payload_state(target), prop("natronSceneGraphLoadMaskRules")))
        check(payload_state(BUILDINGS[0]) == STATE_LOADED, "the other buildings stay loaded")
        check(prop("natronSceneGraphLoadMaskLoadAll") is False, "a None rule shows Load All Payloads off")
        select_items(child(QTreeWidget, "sceneGraphLoadMaskRules"), [target])
        button("sceneGraphLoadMaskRule_all").click()
        ok = yield ("until", lambda: payload_state(target) == STATE_LOADED and settled(), POLL_TIMEOUT_S)
        check(ok, "setting the rule to All loads it again (state %r)" % (payload_state(target),))
        check(heartbeat.stop() <= HEARTBEAT_BUDGET_MS, "payload edits keep the main thread running (worst %.0f ms)" % heartbeat.worst_ms)

    def layer_section():
        section("muted layers")
        heartbeat.start()
        identifier = extra_layer()
        item = layer_item(identifier) if identifier else None
        require(item is not None, "the sublayer has a row with a mute box")
        item.setCheckState(0, Qt.Checked)
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskMuted") == [identifier] and settled() and not find(EXTRA).isValid(), POLL_TIMEOUT_S)
        check(ok, "muting the sublayer takes away the prim it defines (muted %r)" % (prop("natronSceneGraphLoadMaskMuted"),))
        muted_item = layer_item(identifier)
        check(muted_item is not None and muted_item.checkState(0) == Qt.Checked, "the muted layer stays listed, checked")
        muted_item.setCheckState(0, Qt.Unchecked)
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskMuted") == [] and settled() and find(EXTRA).isValid(), POLL_TIMEOUT_S)
        check(ok, "unmuting brings the prim back")
        layer_item(identifier).setCheckState(0, Qt.Checked)
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskMuted") == [identifier] and settled(), POLL_TIMEOUT_S)
        check(ok, "the sublayer is muted again for the save")
        check(heartbeat.stop() <= HEARTBEAT_BUDGET_MS, "muting keeps the main thread running (worst %.0f ms)" % heartbeat.worst_ms)

    def fallback_section():
        section("variant fallbacks")
        heartbeat.start()
        check(names_under(ASSET) == [], "the asset selects no variant at first (%r)" % (names_under(ASSET),))
        table = child(QTableWidget, "sceneGraphLoadMaskFallbacks")
        button("sceneGraphLoadMaskFallbackAdd").click()
        yield ("sleep", 100)
        editor = QApplication.focusWidget()
        row = table.rowCount() - 1
        if isinstance(editor, QLineEdit) and ancestor_of_class(editor, "QTableWidget") is not None:
            editor.setText(VARIANT_SET)
            QApplication.sendEvent(editor, QKeyEvent(QEvent.KeyPress, Qt.Key_Return, Qt.NoModifier))
            QApplication.sendEvent(editor, QKeyEvent(QEvent.KeyRelease, Qt.Key_Return, Qt.NoModifier))
        else:
            report("NOTE no name editor had the focus; setting the name cell directly")
            table.item(row, 1).setText(VARIANT_SET)
        yield ("sleep", 100)
        table.item(row, 2).setText("proxy")
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskFallbacks") == [VARIANT_SET + "=proxy"] and settled()
                    and names_under(ASSET) == ["Proxy"], POLL_TIMEOUT_S)
        check(ok, "a fallback of proxy selects the asset's proxy (fallbacks %r, children %r)"
              % (prop("natronSceneGraphLoadMaskFallbacks"), names_under(ASSET)))
        table.item(row, 0).setCheckState(Qt.Unchecked)
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskFallbacks") == [] and settled() and names_under(ASSET) == [], POLL_TIMEOUT_S)
        check(ok, "disabling the row selects nothing (children %r)" % (names_under(ASSET),))
        check(prop("natronSceneGraphLoadMaskDisabledFallbacks") == [VARIANT_SET + "=proxy"] and table.rowCount() == row + 1,
              "the disabled row stays listed (%r)" % (prop("natronSceneGraphLoadMaskDisabledFallbacks"),))
        table.item(row, 0).setCheckState(Qt.Checked)
        ok = yield ("until", lambda: names_under(ASSET) == ["Proxy"] and settled(), POLL_TIMEOUT_S)
        check(ok, "enabling it again selects the proxy")
        check(heartbeat.stop() <= HEARTBEAT_BUDGET_MS, "fallback edits keep the main thread running (worst %.0f ms)" % heartbeat.worst_ms)

    def of_plugin(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def lower_half_coverage(path):
        """The share of the lower half of the PNG at path that something covers, or None."""
        image = QImage(path)
        if image.isNull():
            return None
        covered = 0
        total = 0
        for y in range(image.height() // 2 + image.height() // 16, image.height(), 2):
            for x in range(0, image.width(), 2):
                c = image.pixelColor(x, y)
                total += 1
                if c.alpha() > 8 or max(c.red(), c.green(), c.blue()) > 8:
                    covered += 1
        return covered / float(total) if total else 0.0

    render_nodes = {}

    def render_lower_half(name, source):
        """Renders source through a USDRender and a Write to OUT/<name>.png; returns lower_half_coverage()."""
        path = os.path.join(OUT, name + ".png")
        if os.path.exists(path):
            os.remove(path)
        if "render" not in render_nodes:
            render_nodes["render"] = app.createNode("USDRender")
            require(render_nodes["render"] is not None, "create USDRender", plugin_problem("USDRender"))
            render_nodes["writer"] = app.createWriter(path)
            require(render_nodes["writer"] is not None, "create a Write")
            require(render_nodes["writer"].connectInput(0, render_nodes["render"]), "connect the Write to the USDRender")
        render, writer = render_nodes["render"], render_nodes["writer"]
        if render.getInput(0) is not None:
            render.disconnectInput(0)
        require(render.connectInput(0, source), "connect the USDRender to %s" % source.getScriptName())
        writer.getParam("filename").setValue(path)
        app.renderBlocking(writer, 1, 1)
        if not os.path.isfile(path):
            report("NOTE %s: no image; USDRender says %r" % (name, render.getPersistentMessage() or ""))
            return None
        report("SHOT " + path)
        return lower_half_coverage(path)

    def edit_menu_action(prefix):
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().replace("&", "").lower().startswith(prefix):
                            return a
        return None

    def graph_view():
        """The visible node graph, brought to the front of its pane when a render's Progress tab covers it."""
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        if not views and widgets_of("NodeGraph"):
            home = ancestor_of_class(widgets_of("NodeGraph")[0], "TabWidget")
            pane = app.getTabWidget(home.objectName()) if home is not None else None
            if pane is not None:
                for i in range(pane.count()):
                    if pane.getTabLabel(i) == "Node Graph":
                        pane.setCurrentIndex(i)
                QApplication.processEvents()
            views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def node_panel(node):
        label = node.getLabel()
        for settings in widgets_of("NodeSettingsPanel"):
            if not settings.isVisible():
                continue
            if label in (settings.windowTitle() or "") or any(w.text() == label for w in settings.findChildren(QLineEdit) + settings.findChildren(QLabel)):
                return hold(settings)
        return None

    def open_panel(node):
        """Steps that open node's settings panel; returns whether it opened."""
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
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d, graph view %r, panels %r)"
                   % (node.getScriptName(), attempt + 1, gv is not None,
                      [(p.windowTitle(), p.isVisible()) for p in widgets_of("NodeSettingsPanel")]))
        return False

    def renders_section(read):
        section("renders ignore viewer masks")
        entry = child(QLineEdit, "sceneGraphLoadMaskPopulationEntry")
        entry.setText(CAM)
        button("sceneGraphLoadMaskPopulationAdd").click()
        population = child(QTreeWidget, "sceneGraphLoadMaskPopulationList")
        if population is not None:
            select_items(population, [BLOCK1])
            button("sceneGraphLoadMaskPopulationRemove").click()
        else:
            report("NOTE the population list is not a QTreeWidget; Block1 stays populated")
        ok = yield ("until", lambda: CAM in (prop("natronSceneGraphLoadMaskPopulation") or []) and BLOCK1 not in (prop("natronSceneGraphLoadMaskPopulation") or [])
                    and settled() and not find(BLOCK1).isValid(), POLL_TIMEOUT_S)
        require(ok, "the viewer leaves Block1 out and populates the camera (population %r)" % (prop("natronSceneGraphLoadMaskPopulation"),))
        coverage = render_lower_half("scene-load-masks-render-unmasked", read)
        check(coverage is not None and coverage > 0.002,
              "a USDRender of the USDRead renders Block1, which the viewer leaves out (lower half %r covered)" % (coverage,))

    def configure_stage_section(read):
        section("create USDConfigureStage")
        create = button("sceneGraphLoadMaskCreateNode")
        require(create is not None, "the popup has Create USDConfigureStage From Load Masks")
        ok = yield ("until", lambda: create.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Create USDConfigureStage From Load Masks is enabled while masks are set")
        before = len(of_plugin("USDConfigureStage"))
        create.click()
        ok = yield ("until", lambda: len(of_plugin("USDConfigureStage")) == before + 1, POLL_TIMEOUT_S)
        require(ok, "the action creates a USDConfigureStage")
        node = of_plugin("USDConfigureStage")[-1]
        check(node.getInput(0) is not None and node.getInput(0).getScriptName() == read.getScriptName(), "the node reads the USDRead")
        viewer = app.getNode("Viewer1")
        check(viewer is not None and viewer.getInput(0) is not None and viewer.getInput(0).getScriptName() == node.getScriptName(),
              "the viewer views the node")
        populate = node.getParam("populatePaths").getValue().split("\n")
        check(node.getParam("populateMode").getValue() == 2 and CAM in populate and BLOCK0 in populate and BLOCK1 not in populate,
              "the node populates what the viewer does, in Set mode (%r)" % (populate,))
        check(node.getParam("muteMode").getValue() == 2 and "extra.usda" in node.getParam("mutePaths").getValue(),
              "the node mutes the sublayer, in Set mode (%r)" % (node.getParam("mutePaths").getValue(),))
        coverage = render_lower_half("scene-load-masks-render-configured", node)
        check(coverage is not None and coverage < 0.001, "a USDRender of the node leaves Block1 out (lower half %r covered)" % (coverage,))
        opened = yield from open_panel(node)
        check(opened, "the node's settings panel opens")
        yield ("sleep", SETTLE_MS)
        shot("scene-load-masks-configure-stage.png")
        close_all_panels()
        if render_nodes.get("render") is not None:
            render_nodes["render"].disconnectInput(0)
        node = None
        viewer = None
        undo = edit_menu_action("undo")
        require(undo is not None and undo.isEnabled(), "an enabled Undo is in the Edit menu")
        check("USDConfigureStage" in undo.text(), "the undo step names the action (%r)" % (undo.text(),))
        undo.trigger()
        ok = yield ("until", lambda: len(of_plugin("USDConfigureStage")) == before, POLL_TIMEOUT_S)
        check(ok, "one undo removes the node")
        viewer = app.getNode("Viewer1")
        check(viewer is not None and viewer.getInput(0) is not None and viewer.getInput(0).getScriptName() == read.getScriptName(),
              "the viewer views the USDRead again")
        viewer = None
        yield from open_popup("after undo")

    def steps():
        usd = app.createNode("USDRead")
        require(usd is not None, "create USDRead", plugin_problem("USDRead"))
        usd.getParam("initialDraw").setValue(3)
        usd.getParam("filename").setValue(scene_path)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        usd = None
        viewer = None
        yield from wait_for_scene("first open")

        yield from popup_section()
        yield from population_section()
        yield from payload_section()
        yield from layer_section()
        yield from fallback_section()

        saved = {
            "population": prop("natronSceneGraphLoadMaskPopulation"),
            "muted": prop("natronSceneGraphLoadMaskMuted"),
            "fallbacks": prop("natronSceneGraphLoadMaskFallbacks"),
        }
        section("save and reopen")
        require(app.saveProjectAs(project_path), "save the project to " + project_path)
        text = saved_project_yaml().split("sceneView:", 1)[-1]
        check("extra.usda" in text and "proxy" in text and NOWHERE in text, "the saved sceneView holds the masks")
        yield from reopen("restore")
        yield from wait_for_scene("restore")
        ok = yield ("until", lambda: loads_quiet() and prop("natronSceneGraphLoadMaskPopulation") == saved["population"], POLL_TIMEOUT_S)
        check(ok, "the population mask is restored (%r)" % (prop("natronSceneGraphLoadMaskPopulation"),))
        check(prop("natronSceneGraphLoadMaskMuted") == saved["muted"], "the muted layer is restored (%r)" % (prop("natronSceneGraphLoadMaskMuted"),))
        check(prop("natronSceneGraphLoadMaskFallbacks") == saved["fallbacks"], "the fallback is restored (%r)" % (prop("natronSceneGraphLoadMaskFallbacks"),))
        ok = yield ("until", lambda: all(payload_state(p) == STATE_LOADED for p in BUILDINGS) and not find(EXTRA).isValid()
                    and names_under(ASSET) == ["Proxy"], POLL_TIMEOUT_S)
        check(ok, "the stage reopens loaded, muted and falling back as saved (buildings %r, extra %r, asset %r)"
              % ([payload_state(p) for p in BUILDINGS], find(EXTRA).isValid(), names_under(ASSET)))
        yield from open_popup("restore")
        check(not child(QCheckBox, "sceneGraphLoadMaskPopulateAll").isChecked(), "the reopened popup shows Populate All off")
        yield ("sleep", SETTLE_MS)
        shot("scene-load-masks-restored.png")

        read = of_plugin("USDRead")[0]
        yield from renders_section(read)
        yield from configure_stage_section(read)
        read = None

        section("reset")
        heartbeat.start()
        button("sceneGraphLoadMaskReset").click()
        ok = yield ("until", lambda: prop("natronSceneGraphLoadMaskPopulation") == [] and prop("natronSceneGraphLoadMaskMuted") == []
                    and prop("natronSceneGraphLoadMaskFallbacks") == [] and settled() and not find(WORLD).isValid(), POLL_TIMEOUT_S)
        check(ok, "Reset All Load Masks empties the lists and, with Populate All off, the stage (population %r, muted %r, fallbacks %r)"
              % (prop("natronSceneGraphLoadMaskPopulation"), prop("natronSceneGraphLoadMaskMuted"), prop("natronSceneGraphLoadMaskFallbacks")))
        check(prop("natronSceneGraphLoadMaskPopulateAll") is False, "Reset leaves Populate All off")
        ok = yield ("until", lambda: child(QWidget, "sceneGraphLoadMaskPopulationMessage") is not None
                    and child(QWidget, "sceneGraphLoadMaskPopulationMessage").isVisible(), POLL_TIMEOUT_S)
        check(ok, "the popup says why the stage is empty (popup %r)" % (popup() is not None and popup().isVisible(),))
        check(heartbeat.stop() <= HEARTBEAT_BUDGET_MS, "Reset keeps the main thread running (worst %.0f ms)" % heartbeat.worst_ms)

    run(steps())
except Exception:
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "setup error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
