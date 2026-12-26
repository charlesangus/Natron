"""Checks that releasing a dragged pipe on empty graph space with Shift held opens the Tab menu, and
that the node chosen there is wired to that pipe.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/pipe_shift_drop_create.py

Builds Read -> Blur, leaves "blur" in the Tab menu's search field, then:
  - drags Blur's input pipe to empty space and releases it with Shift: the Tab menu opens with an
    empty search field and Read -> Blur is left as it was;
  - chooses Grade: the graph becomes Read -> Grade -> Blur and focus is back in the node graph;
  - one undo restores Read -> Blur and removes the Grade;
  - a Shift-drop closed with Escape leaves Read -> Blur;
  - a release without Shift still disconnects Blur's input.

Drags are synthetic QMouseEvents sent to the NodeGraph's viewport. The main window is made active
before each drag: QGraphicsItem::isActive() is false in an inactive window, so a press would miss the
pipe. Wrappers of the Tab menu's children are looked up again after every yield.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
WATCHDOG_S = 200
DRAG_STEPS = 6
# Between Read's bottom and Blur's top, in scene units, so the pipe has a long straight run to press.
GAP = 200.0
# Where the pipe is dropped, right of the pipe's middle: clear of every node and pipe.
DROP_OFFSET = (260.0, 0.0)
ORIGIN = (3000.0, 0.0)

try:
    import faulthandler

    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QMainWindow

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

    def menu_text():
        menu = tab_menu()
        if menu is None:
            return None
        edits = menu.findChildren(QLineEdit)
        return edits[0].text() if edits else None

    def focus_in_graph(graph):
        w = QApplication.focusWidget()
        return w is not None and (w is graph or graph.isAncestorOf(w))

    def create(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def box(node):
        x, y = node.getPosition()
        w, h = node.getSize()
        return x, y, w, h

    def same(a, b):
        return a is not None and b is not None and a.getScriptName() == b.getScriptName()

    def is_grade(node):
        return node is not None and "Grade" in node.getPluginID()

    def grades():
        return [n for n in app.getChildren() if is_grade(n)]

    def describe_input(node):
        src = node.getInput(0)
        return "none" if src is None else src.getScriptName()

    def pipe_middle(src, dest):
        sx, sy, sw, sh = box(src)
        dx, dy, dw, dh = box(dest)
        return (sx + sw / 2.0, (sy + sh + dy) / 2.0)

    def show(graph, nodes):
        xs = [box(n)[0] for n in nodes] + [box(n)[0] + box(n)[2] for n in nodes]
        ys = [box(n)[1] for n in nodes] + [box(n)[1] + box(n)[3] for n in nodes]
        graph.resetTransform()
        graph.centerOn((min(xs) + max(xs)) / 2.0 + DROP_OFFSET[0] / 2.0, (min(ys) + max(ys)) / 2.0)
        QApplication.processEvents()

    def send_mouse(graph, etype, scene_pos, button, buttons, modifiers=Qt.NoModifier):
        p = graph.mapFromScene(QPointF(scene_pos[0], scene_pos[1]))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(etype, QPointF(p), graph.viewport().mapToGlobal(QPointF(p)), button, buttons, modifiers))
        QApplication.processEvents()

    def drag_pipe(graph, start, end, release_modifiers):
        send_mouse(graph, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            f = i / float(DRAG_STEPS)
            pos = (start[0] + (end[0] - start[0]) * f, start[1] + (end[1] - start[1]) * f)
            send_mouse(graph, QEvent.MouseMove, pos, Qt.NoButton, Qt.LeftButton, release_modifiers)
        send_mouse(graph, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, release_modifiers)

    def activate_main_window():
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active",
                "QGraphicsItem::isActive() is false in an inactive window, so the press misses the pipe")

    def close_tab_menu():
        menu = tab_menu()
        if menu is not None:
            QTest.keyClick(menu, Qt.Key_Escape)
        menu = None
        ok = yield ("until", lambda: tab_menu() is None, 5.0)
        return ok

    def edit_actions():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = act.menu()
                if menu is not None and "edit" in act.text().lower():
                    return list(menu.actions())
        return []

    def undo():
        for a in edit_actions():
            if a.text().lower().startswith("undo") and a.isEnabled():
                a.trigger()
                QApplication.processEvents()
                return True
        check(False, "found an enabled Undo action in the Edit menu")
        return False

    def choose(entry_name):
        """Types entry_name into the open Tab menu and picks the entry of exactly that name."""
        menu = tab_menu()
        require(menu is not None, "the Tab menu is open to choose " + entry_name)
        line_edit = menu.findChildren(QLineEdit)[0]
        entries = menu.findChildren(QListView)[0]
        line_edit.setText(entry_name)
        QApplication.processEvents()
        model = entries.model()
        row = next((r for r in range(model.rowCount())
                    if str(model.index(r, 0).data()).split("[")[0].strip() == entry_name), -1)
        require(row >= 0, "the Tab menu offers %s (rows: %s)" % (entry_name, [
            str(model.index(r, 0).data()) for r in range(min(model.rowCount(), 8))]))
        entries.setCurrentIndex(model.index(row, 0))
        QTest.keyClick(line_edit, Qt.Key_Return)

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()

        read = create("Read", ORIGIN[0], ORIGIN[1])
        blur = create("Blur", ORIGIN[0], ORIGIN[1])
        rx, ry, rw, rh = box(read)
        bw = box(blur)[2]
        blur.setPosition(rx + rw / 2.0 - bw / 2.0, ry + rh + GAP)
        require(blur.connectInput(0, read), "connect Read to Blur")
        show(root_graph(), [read, blur])
        yield ("sleep", SETTLE_MS)

        gt.section("leave a search in the Tab menu")
        yield from activate_main_window()
        graph = root_graph()
        graph.setFocus()
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the Tab menu opens from Tab")
        tab_menu().findChildren(QLineEdit)[0].setText("blur")
        QApplication.processEvents()
        ok = yield from close_tab_menu()
        require(ok, "Escape closes the Tab menu")

        gt.section("shift-drop opens an empty Tab menu")
        yield from activate_main_window()
        graph = root_graph()
        start = pipe_middle(read, blur)
        drop = (start[0] + DROP_OFFSET[0], start[1] + DROP_OFFSET[1])
        drag_pipe(graph, start, drop, Qt.ShiftModifier)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "a Shift-drop of Blur's input pipe on empty space opens the Tab menu")
        check(menu_text() == "", "the Tab menu's search field is empty (it holds %r)" % menu_text())
        check(same(blur.getInput(0), read),
              "while the menu is open, Blur is still fed by Read (it is fed by %s)" % describe_input(blur))

        gt.section("choose Grade")
        choose("Grade")
        ok = yield ("until", lambda: tab_menu() is None and len(grades()) == 1, POLL_TIMEOUT_S)
        check(ok, "choosing Grade closes the menu and creates one Grade")
        yield ("sleep", SETTLE_MS)
        created = grades()[0] if grades() else None
        check(created is not None and same(blur.getInput(0), created),
              "Blur is fed by the new Grade (it is fed by %s)" % describe_input(blur))
        check(created is not None and same(created.getInput(0), read),
              "the new Grade is fed by Read (it is fed by %s)" % (describe_input(created) if created else "-"))
        graph = root_graph()
        check(focus_in_graph(graph), "focus is back in the node graph after the creation")

        gt.section("one undo")
        undo()
        yield ("sleep", SETTLE_MS)
        check(not grades(), "one undo removes the Grade")
        check(same(blur.getInput(0), read), "one undo restores Read -> Blur (Blur is fed by %s)" % describe_input(blur))

        gt.section("escape cancels")
        yield from activate_main_window()
        graph = root_graph()
        drag_pipe(graph, start, drop, Qt.ShiftModifier)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        check(ok, "a second Shift-drop opens the Tab menu")
        ok = yield from close_tab_menu()
        check(ok, "Escape closes the Tab menu")
        yield ("sleep", SETTLE_MS)
        check(same(blur.getInput(0), read),
              "after Escape, Blur is still fed by Read (it is fed by %s)" % describe_input(blur))
        check(not grades(), "after Escape, no node was created")

        gt.section("plain release disconnects")
        yield from activate_main_window()
        graph = root_graph()
        drag_pipe(graph, start, drop, Qt.NoModifier)
        yield ("sleep", SETTLE_MS)
        check(tab_menu() is None, "a release without Shift opens no Tab menu")
        check(blur.getInput(0) is None,
              "a release without Shift disconnects Blur's input (it is fed by %s)" % describe_input(blur))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
