"""The Render Catalogue's compare: snapshots as the viewer's A and B sides.

Graph: Constant into Viewer1. The panel is docked in its own pane below the viewer at 1920x1080.

Checks:
  - two looks of the Constant, red then green, are snapped and named;
  - with both selected, the A button shows the first as A and the second as B, the viewer's A and B
    menus list the snapshots after the inputs and show both names, and the operator turns to Wipe;
  - with the Constant turned blue, the viewer still shows red on one side of the wipe and green on
    the other: the stored pixels, not the live node;
  - Set as A with one snapshot selected changes the A side only;
  - Stop Comparing clears the B side, and the whole viewer shows the A snapshot.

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
RENDER_MS = 1500
PANEL = "renderCatalogue"
WIPE_UNDER = 1

RED = (0.8, 0.1, 0.1)
GREEN = (0.1, 0.8, 0.1)
BLUE = (0.1, 0.1, 0.8)

try:
    from PySide6.QtCore import QItemSelectionModel, Qt
    from PySide6.QtGui import QAction
    from PySide6.QtWidgets import QApplication, QListView, QToolButton, QWidget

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

    def side_menus(names):
        """The viewer's A and B menus, left to right: the ComboBoxes listing every name."""
        gl = viewer_gl()
        tab = gl.parentWidget() if gl is not None else None
        while tab is not None and class_name(tab) != "ViewerTab":
            tab = tab.parentWidget()
        if tab is None:
            return []
        # The menus' wrappers are children of the tab's and are deleted with it.
        hold(tab)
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

    def snap_look(rgb, name):
        set_colour(rgb)
        yield ("sleep", RENDER_MS)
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
        red_id = yield from snap_look(RED, "red look")
        green_id = yield from snap_look(GREEN, "green look")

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
        yield ("sleep", RENDER_MS)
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
        ok = yield ("until", lambda: prop("SideB") == "", POLL_TIMEOUT_S)
        check(ok, "the strip drops the B badge")
        yield ("sleep", RENDER_MS)
        got = sides()
        check(got == ("red", "red"), "the whole viewer shows the A snapshot (%r)" % (got,))
        check(QApplication.activeModalWidget() is None, "no dialog is left open")
        shot("m574-compare-02-stopped.png")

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
