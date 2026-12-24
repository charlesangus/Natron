"""Checks that a node created from the Tab menu with a node selected is wired to the input that
takes the selected node's kind of data.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/auto_connect_by_kind.py

Creates USDProject3D from the Tab menu three times:
  - with a Constant (image) selected, Constant ends up on input 0 (Image);
  - with a USDCamera selected, USDCamera ends up on input 1 (Camera);
  - with a Dot fed by a USDCamera selected, the Dot ends up on input 1 (Camera), where the
    kind-blind choice would be input 0.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
WATCHDOG_S = 150

IMAGE_INPUT = 0
CAMERA_INPUT = 1

try:
    import faulthandler
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QMainWindow

    import guitest as gt
    from guitest import check, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def tab_menu():
        for d in gt.widgets_of("TabTabTabWidget"):
            if d.isVisible():
                return d
        return None

    def create(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def same(a, b):
        return a is not None and b is not None and a.getScriptName() == b.getScriptName()

    def describe_input(node, index):
        src = node.getInput(index)
        return "none" if src is None else src.getScriptName()

    def project_nodes():
        return [n for n in app.getChildren() if n.getPluginID() == "USDProject3D"]

    def create_project_with_selected(graph, selected):
        before = set(n.getScriptName() for n in project_nodes())
        app.clearSelection()
        app.selectNode(selected, False)
        QApplication.processEvents()
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        graph.setFocus()
        QApplication.processEvents()
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the Tab menu opens")
        line_edit = tab_menu().findChildren(QLineEdit)[0]
        line_edit.setText("USDProject3D")
        yield ("sleep", SETTLE_MS)
        line_edit = tab_menu().findChildren(QLineEdit)[0]
        QTest.keyClick(line_edit, Qt.Key_Return)
        line_edit = None
        ok = yield ("until", lambda: tab_menu() is None, 5.0)
        check(ok, "the Tab menu closes after choosing USDProject3D")
        yield ("sleep", SETTLE_MS)
        created = [n for n in project_nodes() if n.getScriptName() not in before]
        require(len(created) == 1, "one USDProject3D was created (%d new)" % len(created))
        return created[0]

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        graph = root_graph()

        gt.section("image node feeds the Image input")
        image = create("Constant", 3000.0, 0.0)
        project = yield from create_project_with_selected(graph, image)
        check(same(project.getInput(IMAGE_INPUT), image),
              "Constant is on input 0 (input 0 holds %s)" % describe_input(project, IMAGE_INPUT))
        check(project.getInput(CAMERA_INPUT) is None,
              "input 1 is left free (it holds %s)" % describe_input(project, CAMERA_INPUT))
        gt.close_all_panels()

        gt.section("camera feeds the Camera input")
        camera = create("USDCamera", 3600.0, 0.0)
        project = yield from create_project_with_selected(graph, camera)
        check(same(project.getInput(CAMERA_INPUT), camera),
              "USDCamera is on input 1 (input 1 holds %s)" % describe_input(project, CAMERA_INPUT))
        check(project.getInput(IMAGE_INPUT) is None,
              "input 0 is left free (it holds %s)" % describe_input(project, IMAGE_INPUT))
        gt.close_all_panels()

        gt.section("a Dot carrying a scene feeds the Camera input")
        dot_camera = create("USDCamera", 4200.0, 0.0)
        dot = create("Dot", 4200.0, 200.0)
        require(dot.connectInput(0, dot_camera), "the Dot takes the USDCamera")
        project = yield from create_project_with_selected(graph, dot)
        check(same(project.getInput(CAMERA_INPUT), dot),
              "the Dot is on input 1 (input 1 holds %s)" % describe_input(project, CAMERA_INPUT))
        check(project.getInput(IMAGE_INPUT) is None,
              "input 0 is left free (it holds %s)" % describe_input(project, IMAGE_INPUT))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
