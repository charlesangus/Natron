"""The Render Catalogue's Restore Graph, and its undo.

Graph: CheckerBoard -> Blur -> Grade -> Viewer1. The panel is docked in its own pane below the
viewer at 1920x1080.

Checks:
  - a snapshot is taken, then the Grade's gain changes, an Invert is added and the Blur deleted;
  - with the snapshot shown as the viewer's B side, Restore Graph brings back the snapped graph:
    the same nodes, wiring and gain, the Invert gone and the Blur back between CheckerBoard and Grade;
  - the viewer's A and B sides are as they were before the restore;
  - the panel's message line reports the restore and no dialog opens;
  - one undo puts back the edited graph exactly, and redo restores the snapshot's again;
  - restoring an unchanged graph says so in the message line and changes nothing.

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

try:
    from PySide6.QtCore import QItemSelectionModel, Qt
    from PySide6.QtGui import QAction
    from PySide6.QtWidgets import QApplication, QListView, QMainWindow, QToolButton

    from guitest import (check, finish, menu_of, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

    def create(plugin, x, y):
        node = app.createNode(plugin)
        require(node is not None, "create %s" % plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    checker = create("CheckerBoard", 0, 0)
    blur = create("Blur", 0, 100)
    grade = create("Grade", 0, 200)
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 320)
    require(blur.connectInput(0, checker), "connect the Blur to the CheckerBoard")
    require(grade.connectInput(0, blur), "connect the Grade to the Blur")
    require(viewer.connectInput(0, grade), "connect the Viewer to the Grade")
    blur_name = blur.getScriptName()
    grade_name = grade.getScriptName()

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

    def view():
        return child(QListView, "renderCatalogueView")

    def action(name):
        a = child(QAction, name)
        require(a is not None, "the panel has the %s action" % name)
        return a

    def select(name):
        model = view().model()
        selection = view().selectionModel()
        selection.clearSelection()
        for r in range(model.rowCount()):
            index = model.index(r, 0)
            if model.data(index, Qt.DisplayRole) == name:
                selection.select(index, QItemSelectionModel.ClearAndSelect)
                selection.setCurrentIndex(index, QItemSelectionModel.NoUpdate)
                return True
        return False

    def first_pane():
        for i in range(1, 64):
            pane = app.getTabWidget("pane%d" % i)
            if pane is not None:
                return pane
        return None

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def edit_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def trigger_edit(prefix, expect):
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        if graphs:
            graphs[0].setFocus()
            QApplication.processEvents()
        a = edit_action(prefix)
        require(a is not None and a.isEnabled(), "an enabled %s action is in the Edit menu" % prefix)
        check(expect in a.text(), "the Edit menu offers %r (%r)" % (expect, a.text()))
        a.trigger()
        QApplication.processEvents()

    def graph():
        """Every node but the viewers: plugin, inputs by name and every parameter value."""
        out = {}
        for node in app.getChildren():
            if node.getPluginID() == viewer.getPluginID():
                continue
            inputs = []
            for i in range(node.getMaxInputCount()):
                source = node.getInput(i)
                inputs.append(source.getScriptName() if source is not None else None)
            params = {}
            for param in node.getParams():
                try:
                    dims = param.getNumDimensions()
                    params[param.getScriptName()] = tuple(param.getValue(d) for d in range(dims))
                except Exception:
                    continue
            out[node.getScriptName()] = (node.getPluginID(), tuple(inputs), params)
        return out

    def sides():
        return tuple(viewer.getParam(k).getValue() for k in ("aInput", "bInput", "aSnapshot", "bSnapshot", "operation"))

    def gain(node_name):
        node = app.getNode(node_name)
        return None if node is None else node.getParam("gain").getValue(0)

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

        section("snap")
        ok = yield ("until", lambda: bool(prop("SnapEnabled")), POLL_TIMEOUT_S)
        require(ok, "Snap is enabled (reason %r)" % prop("SnapReason"))
        snapped = graph()
        child(QToolButton, "renderCatalogueSnap").click()
        ok = yield ("until", lambda: len(entries()) == 1 and not entries()[0]["live"], SNAP_TIMEOUT_S)
        require(ok and entries()[0]["status"] == "complete", "the snapshot completes (%r)" % (entries(),))
        name = entries()[0]["name"]

        section("edit")
        grade.getParam("gain").setValue(2.5, 0)
        invert = create("Invert", 200, 100)
        invert_name = invert.getScriptName()
        blur.destroy()
        yield ("sleep", SETTLE_MS)
        require(app.getNode(blur_name) is None, "the Blur is deleted")
        edited = graph()
        require(edited != snapped, "the graph differs from the snapshot's")

        require(select(name), "select the snapshot")
        action("renderCatalogueSetAsB").trigger()
        ok = yield ("until", lambda: viewer.getParam("bSnapshot").getValue() == entries()[0]["id"], POLL_TIMEOUT_S)
        require(ok, "the snapshot is the viewer's B side")
        before_sides = sides()

        section("restore")
        restore = action("renderCatalogueRestoreGraph")
        check(restore.isEnabled(), "Restore Graph is enabled for the snapshot")
        restore.trigger()
        ok = yield ("until", lambda: graph() == snapped, POLL_TIMEOUT_S)
        check(ok, "Restore Graph brings back the snapped graph")
        check(app.getNode(invert_name) is None, "the added Invert is gone")
        restored_blur = app.getNode(blur_name)
        check(restored_blur is not None and app.getNode(grade_name).getInput(0) is not None
              and app.getNode(grade_name).getInput(0).getScriptName() == blur_name,
              "the Blur is back between the CheckerBoard and the Grade")
        check(gain(grade_name) == snapped[grade_name][2]["gain"][0], "the Grade's gain is the snapped one (%r)" % gain(grade_name))
        check(sides() == before_sides, "the viewer's sides are unchanged (%r, was %r)" % (sides(), before_sides))
        message = prop("Message") or ""
        check(name in message, "the message line reports the restore (%r)" % message)
        check(QApplication.activeModalWidget() is None, "no dialog opens")
        shot("m574-restore-01-restored.png")

        section("undo and redo")
        trigger_edit("undo", "Restore Graph to %s" % name)
        ok = yield ("until", lambda: graph() == edited, POLL_TIMEOUT_S)
        check(ok, "one undo puts back the edited graph exactly")
        check(sides() == before_sides, "undo leaves the viewer's sides alone")
        trigger_edit("redo", "Restore Graph to %s" % name)
        ok = yield ("until", lambda: graph() == snapped, POLL_TIMEOUT_S)
        check(ok, "redo restores the snapshot's graph again")

        section("nothing to restore")
        require(select(name), "select the snapshot")
        action("renderCatalogueRestoreGraph").trigger()
        yield ("sleep", SETTLE_MS)
        message = prop("Message") or ""
        report("NOTE %s" % message)
        check("already matches" in message, "restoring an unchanged graph says so (%r)" % message)
        check(graph() == snapped, "and changes nothing")
        check(QApplication.activeModalWidget() is None, "no dialog is left open")
        shot("m574-restore-02-unchanged.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
