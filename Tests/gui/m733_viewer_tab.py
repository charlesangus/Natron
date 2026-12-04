"""Checks that Tab over a viewer opens the node-creation menu, in the graph that owns the viewer.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m733/out GUI_TEST_TIMEOUT=400 \
        Tests/gui/run-gui-test.sh Tests/gui/m733_viewer_tab.py build/fast/App/Natron'

Graph: CheckerBoard -> Blur -> Viewer1, with the CheckerBoard selected. The pointer is over the
viewer, with no click, and Tab is sent to it; "Grade" is chosen from the menu.
  - Viewer Tab Menu Target = Graph Selection: the Grade connects to the selected CheckerBoard;
  - Viewer Tab Menu Target = Viewed Node: the Grade connects to the Blur the viewer shows, and the
    graph's selection is still the CheckerBoard.
The same pair is then run in the 3D view, with a USDRead viewed and a second USDRead selected, and
"USDMerge" chosen.

Keys are synthetic QKeyEvents sent to the viewer widget under the pointer.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 300
SETTLE_MS = 400
POLL_TIMEOUT_S = 15.0
TARGET_SELECTION = 0
TARGET_VIEWED = 1

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, Qt
    from PySide6.QtGui import QCursor, QKeyEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QMainWindow

    import guitest as gt
    from guitest import check

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    host = app

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def first_visible(class_name):
        found = [w for w in gt.widgets_of(class_name) if w.isVisible()]
        return found[0] if found else None

    def hover(widget):
        QCursor.setPos(widget.mapToGlobal(widget.rect().center()))

    def send_key(widget, key, text=""):
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, key, Qt.NoModifier, text))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, key, Qt.NoModifier, text))
        QApplication.processEvents()

    def target_param():
        param = NatronEngine.natron.getSettings().getParam("viewerTabMenuTarget")
        gt.require(param is not None, "Preferences have a viewerTabMenuTarget parameter")
        return param

    def selected_names():
        return sorted(n.getScriptName() for n in host.getSelectedNodes())

    def input_name(node, index=0):
        source = node.getInput(index)
        return source.getScriptName() if source is not None else None

    def open_menu_over(widget, label):
        """Hovers widget, presses Tab on it and returns the open popup's search field and list."""
        hover(widget)
        yield ("sleep", SETTLE_MS)
        send_key(widget, Qt.Key_Tab)
        ok = yield ("until", lambda: any(d.isVisible() for d in gt.widgets_of("TabTabTabWidget")), POLL_TIMEOUT_S)
        if not check(ok, label + ": Tab over the viewer opens the node-creation menu"):
            return None, None, None
        popup = next(d for d in gt.widgets_of("TabTabTabWidget") if d.isVisible())
        return popup, popup.findChildren(QLineEdit)[0], popup.findChildren(QListView)[0]

    def create_through_menu(widget, text, label, shot_name=None):
        """Opens the menu over widget, chooses the row named text, and returns the node it created."""
        before = set(n.getScriptName() for n in host.getChildren())
        popup, line_edit, view = yield from open_menu_over(widget, label)
        if popup is None:
            return None
        line_edit.setText(text)
        QApplication.processEvents()
        model = view.model()
        rows = [str(model.index(r, 0).data()).split("[")[0].strip() for r in range(model.rowCount())]
        row = next((r for r, name in enumerate(rows) if name == text), -1)
        if not check(row >= 0, "%s: the menu offers %s (got %r)" % (label, text, rows[:8])):
            QTest.keyClick(popup, Qt.Key_Escape)
            return None
        view.setCurrentIndex(model.index(row, 0))
        if shot_name:
            gt.shot(shot_name)
        QTest.keyClick(line_edit, Qt.Key_Return)
        ok = yield ("until", lambda: len(host.getChildren()) > len(before), POLL_TIMEOUT_S)
        if not check(ok, label + ": a node was created"):
            return None
        yield ("sleep", SETTLE_MS)

        return next(n for n in host.getChildren() if n.getScriptName() not in before)

    def steps():
        ok = yield ("until", lambda: first_visible("NodeGraph") is not None and gt.viewer_up(), STARTUP_TIMEOUT_S)
        gt.require(ok, "the node graph and the viewer are up")
        win = main_window()
        gt.require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        gt.require(ok, "the main window is active", "an inactive window drops shortcuts and graph clicks")
        gt.close_all_panels()

        viewer = host.getNode("Viewer1") or host.createNode("Viewer")
        source = host.createNode("CheckerBoard")
        gt.require(source is not None, "create CheckerBoard", gt.plugin_problem("CheckerBoard"))
        blur = host.createNode("Blur")
        gt.require(blur is not None, "create Blur", gt.plugin_problem("Blur"))
        source.setPosition(0, 0)
        blur.setPosition(0, 120)
        viewer.setPosition(0, 240)
        gt.require(blur.connectInput(0, source), "connect the Blur to the CheckerBoard")
        gt.require(viewer.connectInput(0, blur), "connect the Viewer to the Blur")
        yield ("sleep", SETTLE_MS)
        target = target_param()

        # ---- 2D view ------------------------------------------------------------------------
        for value, name in ((TARGET_SELECTION, "graph-selection"), (TARGET_VIEWED, "viewed-node")):
            gt.section("2d-" + name)
            target.setValue(value)
            host.clearSelection()
            host.selectNode(source, False)
            yield ("sleep", SETTLE_MS)
            ok = yield ("until", lambda: first_visible("ViewerGL") is not None, POLL_TIMEOUT_S)
            gt.require(ok, "the 2D viewer is up")
            grade = yield from create_through_menu(first_visible("ViewerGL"), "Grade", "2d-" + name,
                                                   "m733-viewer-tab-menu-2d-%s.png" % name)
            if grade is None:
                continue
            expected = source.getScriptName() if value == TARGET_SELECTION else blur.getScriptName()
            check(input_name(grade) == expected,
                  "the Grade connects to %s (got %r)" % (expected, input_name(grade)))
            if value == TARGET_VIEWED:
                check(selected_names() == [source.getScriptName()],
                      "the graph's selection is still the CheckerBoard (got %r)" % selected_names())
            gt.shot("m733-viewer-tab-created-2d-%s.png" % name)
            grade.destroy()
            yield ("sleep", SETTLE_MS)

        # ---- 3D view ------------------------------------------------------------------------
        scene_path = os.path.join(gt.FIXTURES, "scene-reference.usda")
        gt.require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
        viewed = host.createNode("USDRead")
        other = host.createNode("USDRead")
        gt.require(viewed is not None and other is not None, "create USDRead", gt.plugin_problem("USDRead"))
        for node, x in ((viewed, 300), (other, 500)):
            node.getParam("filename").setValue(scene_path)
            node.setPosition(x, 0)
        gt.require(viewer.connectInput(0, viewed), "connect the Viewer to the viewed USDRead")

        def scene_up():
            v = first_visible("SceneViewport")
            return v is not None and bool(v.property("natronSceneSynced"))

        ok = yield ("until", scene_up, 40.0)
        gt.require(ok, "the 3D view shows the viewed USDRead")

        for value, name in ((TARGET_SELECTION, "graph-selection"), (TARGET_VIEWED, "viewed-node")):
            gt.section("3d-" + name)
            target.setValue(value)
            host.clearSelection()
            host.selectNode(other, False)
            yield ("sleep", SETTLE_MS)
            merge = yield from create_through_menu(first_visible("SceneViewport"), "USDMerge", "3d-" + name,
                                                   "m733-viewer-tab-menu-3d-%s.png" % name)
            if merge is None:
                continue
            expected = other.getScriptName() if value == TARGET_SELECTION else viewed.getScriptName()
            check(input_name(merge) == expected,
                  "the USDMerge connects to %s (got %r)" % (expected, input_name(merge)))
            if value == TARGET_VIEWED:
                check(selected_names() == [other.getScriptName()],
                      "the graph's selection is still the second USDRead (got %r)" % selected_names())
            merge.destroy()
            yield ("sleep", SETTLE_MS)

        target.setValue(TARGET_SELECTION)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
