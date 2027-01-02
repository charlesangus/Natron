"""The Render Catalogue's compare: snapshots as the viewer's A and B sides.

Graph: Constant into Viewer1. The panel is docked in its own pane below the viewer at 1920x1080.

Checks:
  - two looks of the Constant, red then green, are snapped and named;
  - with both selected, the A button shows the first as A and the second as B, the viewer's A and B
    menus list the snapshots after the inputs and show both names, and the operator turns to Wipe;
  - with the Constant turned blue, the viewer still shows red on one side of the wipe and green on
    the other: the stored pixels, not the live node;
  - Set as A with one snapshot selected changes the A side only;
  - Stop Comparing clears the B side and turns the wipe off, and the whole viewer shows the A
    snapshot;
  - Live during the wipe of two snapshots clears both sides and turns the wipe off, as Stop
    Comparing does, so the whole viewer shows the live input;
  - the A menu is marked while it shows a snapshot, and Live brings the live input back;
  - 0 in the viewer shows the selected snapshot as A and, pressed again, the live input; 0 in the
    node graph with nothing selected in the strip shows the newest snapshot;
  - 1 in the node graph, connecting the viewer to the Constant, shows the live input;
  - double-clicking an entry shows it as A without opening the name editor.

Screenshots go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Run through
Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import json
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SNAP_TIMEOUT_S = 60.0
SETTLE_MS = 300
PANEL = "renderCatalogue"
WIPE_UNDER = 1

RED = (0.8, 0.1, 0.1)
GREEN = (0.1, 0.8, 0.1)
BLUE = (0.1, 0.1, 0.8)

try:
    from PySide6.QtCore import QEvent, QItemSelectionModel, QPointF, Qt
    from PySide6.QtGui import QAction, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QToolButton, QWidget

    from guitest import (check, class_name, finish, plugin_problem, report, require, run, section, shot,
                         viewer_centre_colour, viewer_up, widgets_of)

    constant = app.createNode("Constant")
    require(constant is not None, "create Constant", plugin_problem("Constant"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    constant.setPosition(0, 0)
    viewer.setPosition(0, 150)
    require(viewer.connectInput(0, constant), "connect the Viewer to the Constant")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    _found = {}

    def panel():
        if "panel" not in _found:
            panels = widgets_of("RenderCataloguePanel")
            if panels:
                _found["panel"] = hold(panels[0])
        return _found.get("panel")

    def child(cls, name):
        if name not in _found:
            p = panel()
            c = hold(p.findChild(cls, name)) if p is not None else None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def prop(name):
        return panel().property("natronRenderCatalogue" + name)

    def entries():
        text = prop("Entries")
        return json.loads(text) if text else []

    def entry_named(name):
        return next((e for e in entries() if e["name"] == name), None)

    def view():
        return child(QListView, "renderCatalogueView")

    def action(name):
        a = child(QAction, name)
        require(a is not None, "the panel has the %s action" % name)
        return a

    def knob(name):
        param = viewer.getParam(name)
        require(param is not None, "Viewer1 has %s" % name)
        return param.getValue()

    def set_colour(rgb):
        param = constant.getParam("color")
        for d, v in enumerate(rgb + (1.0,)):
            param.setValue(v, d)

    def settled(entry):
        return not entry["live"] and (entry["status"] != "complete" or entry["thumbnailLoaded"])

    def select(names):
        model = view().model()
        selection = view().selectionModel()
        selection.clearSelection()
        first = None
        for name in names:
            for r in range(model.rowCount()):
                index = model.index(r, 0)
                if model.data(index, Qt.DisplayRole) == name:
                    selection.select(index, QItemSelectionModel.Select)
                    if first is None:
                        first = index
        if first is not None:
            selection.setCurrentIndex(first, QItemSelectionModel.NoUpdate)
        return first is not None

    def first_pane():
        for i in range(1, 64):
            pane = app.getTabWidget("pane%d" % i)
            if pane is not None:
                return pane
        return None

    def viewer_gl():
        visible = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return visible[0] if visible else None

    def viewer_tab():
        gl = viewer_gl()
        tab = gl.parentWidget() if gl is not None else None
        while tab is not None and class_name(tab) != "ViewerTab":
            tab = tab.parentWidget()
        # The menus' wrappers are children of the tab's and are deleted with it.
        return hold(tab) if tab is not None else None

    def node_graph():
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(graphs[0]) if graphs else None

    def press(target, key, text):
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyPress, key, Qt.NoModifier, text))
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyRelease, key, Qt.NoModifier, text))
        QApplication.processEvents()

    def side_menus(names):
        """The viewer's A and B menus, left to right: the ComboBoxes listing every name."""
        tab = viewer_tab()
        if tab is None:
            return []
        menus = []
        for w in tab.findChildren(QWidget):
            try:
                if class_name(w) == "ComboBox":
                    items = [str(i) for i in (w.property("natronItems") or [])]
                    if all(n in items for n in names):
                        menus.append(w)
            except RuntimeError:
                continue
        menus.sort(key=lambda w: w.mapToGlobal(w.rect().topLeft()).x())
        return [hold(m) for m in menus]

    def classify(c):
        if c is None:
            return None
        r, g, b = c
        if r > g + 60 and r > b + 60:
            return "red"
        if g > r + 60 and g > b + 60:
            return "green"
        if b > r + 60 and b > g + 60:
            return "blue"
        return None

    def sides():
        # The HD format fits the viewer's height in the short pane, and the wipe's handle crosses
        # the centre row, so the samples sit inside the image and below that row.
        gl = viewer_gl()
        step = max(2, int(min(gl.width(), gl.height() * 16 / 9)) // 8) if gl is not None else 0
        return (classify(viewer_centre_colour((-step, step // 2))),
                classify(viewer_centre_colour((step, step // 2))))

    def snap_look(rgb, shows, name):
        set_colour(rgb)
        # An edit made while a render holds the Constant is queued until that render ends, and a
        # snap taken before then renders the old colour: snap once the viewer shows the new one.
        ok = yield ("until", lambda: classify(viewer_centre_colour()) == shows, POLL_TIMEOUT_S)
        require(ok, "the viewer shows the %s Constant before the snap (%r)" % (shows, viewer_centre_colour()))
        count = len(entries())
        ok = yield ("until", lambda: bool(prop("SnapEnabled")), POLL_TIMEOUT_S)
        require(ok, "Snap is enabled (reason %r)" % prop("SnapReason"))
        child(QToolButton, "renderCatalogueSnap").click()
        ok = yield ("until", lambda: len(entries()) == count + 1 and all(settled(e) for e in entries()), SNAP_TIMEOUT_S)
        require(ok and entries()[-1]["status"] == "complete", "the snapshot completes (%r)" % (entries()[-1:],))
        model = view().model()
        require(model.setData(model.index(count, 0), name, Qt.EditRole), "rename the snapshot %s" % name)
        ok = yield ("until", lambda: entry_named(name) is not None, POLL_TIMEOUT_S)
        require(ok, "the snapshot is named %s" % name)
        return entry_named(name)["id"]

    def compare_section():
        section("snap two looks")
        red_id = yield from snap_look(RED, "red", "red look")
        green_id = yield from snap_look(GREEN, "green", "green look")

        section("set A and B")
        check(knob("operation") == 0, "the operator starts at None (%r)" % knob("operation"))
        require(select(["red look", "green look"]), "select both looks")
        a_button = child(QToolButton, "renderCatalogueA")
        ok = yield ("until", lambda: a_button.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "the A button is enabled with snapshots selected")
        a_button.click()
        ok = yield ("until", lambda: knob("aSnapshot") == red_id and knob("bSnapshot") == green_id, POLL_TIMEOUT_S)
        check(ok, "A shows the first selected and B the second (%r, %r)" % (knob("aSnapshot"), knob("bSnapshot")))
        check(knob("operation") == WIPE_UNDER, "setting B turns the wipe on (%r)" % knob("operation"))
        ok = yield ("until", lambda: prop("SideA") == red_id and prop("SideB") == green_id, POLL_TIMEOUT_S)
        check(ok, "the strip badges both sides (%r, %r)" % (prop("SideA"), prop("SideB")))

        menus = side_menus(["red look", "green look"])
        check(len(menus) == 2, "the viewer's A and B menus list both snapshots (%d menus)" % len(menus))
        if len(menus) == 2:
            current = [str(m.property("natronCurrentText") or "") for m in menus]
            check(current == ["red look", "green look"], "the menus show the snapshots by name: %r" % current)
            items = [str(i) for i in (menus[0].property("natronItems") or [])]
            check(items.index("red look") > 0, "the snapshots follow the inputs: %r" % items)

        set_colour(BLUE)
        yield ("until", lambda: sorted(s for s in sides() if s) == ["green", "red"], POLL_TIMEOUT_S)
        got = sides()
        report("NOTE wipe sides read %r" % (got,))
        check(sorted(s for s in got if s) == ["green", "red"],
              "one side of the wipe shows the red look and the other the green one, not the live blue (%r)" % (got,))
        shot("m574-compare-01-wipe.png")

        section("set as A")
        require(select(["green look"]), "select the green look")
        set_a = action("renderCatalogueSetAsA")
        check(set_a.isEnabled(), "Set as A is enabled")
        set_a.trigger()
        ok = yield ("until", lambda: knob("aSnapshot") == green_id and knob("bSnapshot") == green_id, POLL_TIMEOUT_S)
        check(ok, "Set as A changes the A side only (%r, %r)" % (knob("aSnapshot"), knob("bSnapshot")))

        section("live during a wipe")
        require(select(["red look", "green look"]), "select both looks")
        a_button.click()
        ok = yield ("until", lambda: knob("aSnapshot") == red_id and knob("bSnapshot") == green_id
                    and knob("operation") == WIPE_UNDER, POLL_TIMEOUT_S)
        require(ok, "the red and green looks are wiped again (%r, %r, %r)" % (knob("aSnapshot"), knob("bSnapshot"), knob("operation")))
        live = child(QToolButton, "renderCatalogueLive")
        require(live is not None, "the panel has the Live button")
        ok = yield ("until", lambda: live.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Live is enabled during the wipe")
        live.click()
        ok = yield ("until", lambda: knob("aSnapshot") == "" and knob("bSnapshot") == "", POLL_TIMEOUT_S)
        check(ok, "Live clears both snapshots (%r, %r)" % (knob("aSnapshot"), knob("bSnapshot")))
        check(knob("operation") == 0, "Live turns the wipe off (%r)" % knob("operation"))
        ok = yield ("until", lambda: prop("SideA") == "" and prop("SideB") == "", POLL_TIMEOUT_S)
        check(ok, "the strip drops both badges (%r, %r)" % (prop("SideA"), prop("SideB")))
        yield ("until", lambda: sides() == ("blue", "blue"), POLL_TIMEOUT_S)
        got = sides()
        check(got == ("blue", "blue"), "the whole viewer shows the live blue Constant after Live (%r)" % (got,))
        shot("m574-compare-01b-live-ends-wipe.png")
        a_button.click()
        ok = yield ("until", lambda: knob("aSnapshot") == red_id and knob("bSnapshot") == green_id, POLL_TIMEOUT_S)
        require(ok, "the looks are compared again")

        section("stop comparing")
        require(select(["red look"]), "select the red look")
        action("renderCatalogueSetAsA").trigger()
        ok = yield ("until", lambda: knob("aSnapshot") == red_id, POLL_TIMEOUT_S)
        require(ok, "the red look is A again")
        stop = action("renderCatalogueStopComparing")
        check(stop.isEnabled(), "Stop Comparing is enabled while B shows something")
        stop.trigger()
        ok = yield ("until", lambda: knob("bSnapshot") == "" and knob("bInput") == -1, POLL_TIMEOUT_S)
        check(ok, "Stop Comparing clears B (%r, %r)" % (knob("bSnapshot"), knob("bInput")))
        check(knob("operation") == 0, "Stop Comparing turns the wipe off (%r)" % knob("operation"))
        ok = yield ("until", lambda: prop("SideB") == "", POLL_TIMEOUT_S)
        check(ok, "the strip drops the B badge")
        yield ("until", lambda: sides() == ("red", "red"), POLL_TIMEOUT_S)
        got = sides()
        check(got == ("red", "red"), "the whole viewer shows the A snapshot (%r)" % (got,))
        check(QApplication.activeModalWidget() is None, "no dialog is left open")
        shot("m574-compare-02-stopped.png")

        section("live input")
        menus = side_menus(["red look"])
        check(bool(menus) and bool(menus[0].property("natronAltered")), "the A menu is marked as showing a snapshot")
        live = child(QToolButton, "renderCatalogueLive")
        require(live is not None, "the panel has the Live button")
        ok = yield ("until", lambda: live.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Live is enabled while a side shows a snapshot")
        live.click()
        ok = yield ("until", lambda: knob("aSnapshot") == "", POLL_TIMEOUT_S)
        check(ok, "Live clears the A snapshot (%r)" % knob("aSnapshot"))
        menus = side_menus(["red look"])
        check(bool(menus) and not menus[0].property("natronAltered"), "the A menu is no longer marked")
        yield ("until", lambda: sides() == ("blue", "blue"), POLL_TIMEOUT_S)
        got = sides()
        check(got == ("blue", "blue"), "the viewer shows the live blue Constant (%r)" % (got,))

        section("0 key")
        tab = viewer_tab()
        require(tab is not None, "the viewer tab is found")
        require(select(["red look"]), "select the red look")
        press(tab, Qt.Key_0, "0")
        ok = yield ("until", lambda: knob("aSnapshot") == red_id, POLL_TIMEOUT_S)
        check(ok, "0 in the viewer shows the selected snapshot as A (%r)" % knob("aSnapshot"))
        press(tab, Qt.Key_0, "0")
        ok = yield ("until", lambda: knob("aSnapshot") == "", POLL_TIMEOUT_S)
        check(ok, "0 again shows the live input (%r)" % knob("aSnapshot"))
        graph = node_graph()
        require(graph is not None, "the node graph is visible")
        view().selectionModel().clearSelection()
        app.clearSelection()
        press(graph, Qt.Key_0, "0")
        ok = yield ("until", lambda: knob("aSnapshot") == green_id, POLL_TIMEOUT_S)
        check(ok, "0 in the node graph with no entry selected shows the newest snapshot (%r)" % knob("aSnapshot"))
        check(knob("aInput") == 0, "the live input stays chosen underneath (%r)" % knob("aInput"))

        section("viewer connection overrides")
        app.selectNode(constant, True)
        press(graph, Qt.Key_1, "1")
        ok = yield ("until", lambda: knob("aSnapshot") == "", POLL_TIMEOUT_S)
        check(ok, "1 in the node graph shows the live input (%r)" % knob("aSnapshot"))
        yield ("until", lambda: sides() == ("blue", "blue"), POLL_TIMEOUT_S)
        got = sides()
        check(got == ("blue", "blue"), "the viewer shows the live blue Constant again (%r)" % (got,))

        section("double-click")
        model = view().model()
        index = next((model.index(r, 0) for r in range(model.rowCount()) if model.data(model.index(r, 0), Qt.DisplayRole) == "red look"), None)
        require(index is not None, "the red look is listed")
        at = QPointF(view().visualRect(index).center())
        port = view().viewport()
        global_at = QPointF(port.mapToGlobal(at.toPoint()))
        for etype in (QEvent.MouseButtonPress, QEvent.MouseButtonRelease, QEvent.MouseButtonDblClick, QEvent.MouseButtonRelease):
            buttons = Qt.NoButton if etype == QEvent.MouseButtonRelease else Qt.LeftButton
            QApplication.sendEvent(port, QMouseEvent(etype, at, global_at, Qt.LeftButton, buttons, Qt.NoModifier))
        QApplication.processEvents()
        ok = yield ("until", lambda: knob("aSnapshot") == red_id, POLL_TIMEOUT_S)
        check(ok, "double-clicking the red look shows it as A (%r)" % knob("aSnapshot"))
        editors = [w for w in port.findChildren(QLineEdit) if w.isVisible()]
        check(not editors, "double-clicking does not open the name editor (%d editors)" % len(editors))
        yield ("until", lambda: sides() == ("red", "red"), POLL_TIMEOUT_S)
        got = sides()
        check(got == ("red", "red"), "the viewer shows the red snapshot (%r)" % (got,))
        shot("m574-compare-03-double-click.png")

    def steps():
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        pane = first_pane()
        require(pane is not None, "the main window has a pane")
        split = pane.splitVertically()
        require(split is not None, "split the first pane")
        require(app.moveTab(PANEL, split), "move the Render Catalogue into its own pane")
        split = None
        ok = yield ("until", lambda: panel() is not None and panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Render Catalogue shows")
        yield from compare_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
