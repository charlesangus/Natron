"""A single click in the 3D view selects; a double click targets what it hit for editing.

Graph: USDCard Card (Prim Path /Card, translate -3 0 0) and USDRead(scene-reference.usda) into
USDMerge Merge, into Viewer1, with the Nuke navigation preset. The card is placed by Card's own
transform knobs; the box /World/Box comes from a file and has no owner node. Each drag is the X
arrow dragged 100 px with the Transform tool.

Checks:
  - with the Transform tool, a single click on the card selects /Card, draws no handles, targets
    nothing and selects no node;
  - a double click on the card targets it, selects and opens Card and draws handles; the drag
    writes Card's translate and adds no node, and one Undo restores it;
  - a double click on the box targets it; the drag inserts one USDEditTransform with pattern
    /World/Box after Merge, selected and open, and a second drag edits that node rather than adding
    another; two Undos remove it;
  - after a marquee over the card and the box, a double click on the card targets both and leaves
    the Select tool active with no handles drawn; one drag with the Transform tool moves both, and
    one Undo reverts the whole drag;
  - a double click on empty space clears the target and the selection;
  - selecting another node in the graph drops the target.

Screenshot: m1164-double-click-handles.png (full window) with a _viewer.png crop, the card's handles
right after the double click.

Mouse and key events are sent to the SceneViewport. Run through Tests/gui/run-gui-test.sh.
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0
only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
GRID_COLUMNS = 24
GRID_ROWS = 14
NUKE_PRESET = 0
CARD = "/Card"
BOX = "/World/Box"
TRANSLATE_X = 0
MARQUEE_PAD = 6

try:
    import NatronEngine
    from PySide6.QtCore import QElapsedTimer, QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QWidget

    from guitest import (FIXTURES, OUT, check, class_name, double_click, edit_target, finish, menu_of, plugin_problem,
                         report, require, run, shot, widgets_of)

    scene_path = os.path.join(FIXTURES, "scene-reference.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(NUKE_PRESET)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    card = make("USDCard", "Card", 0, 0)
    card.getParam("primPath").setValue(CARD)
    card.getParam("translate").set(-3.0, 0.0, 0.0)
    usd = make("USDRead", "Read", 300, 0)
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    merge = make("USDMerge", "Merge", 150, 150)
    require(merge.connectInput(0, card), "connect Card into Merge")
    require(merge.connectInput(1, usd), "connect Read into Merge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(150, 400)
    card_translate = card.getParam("translate")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def tab():
        tabs = widgets_of("ViewerTab")
        if tabs:
            _held.append(tabs[0])
            return tabs[0]
        return None

    def control(bar_name, name):
        t = tab()
        b = t.findChild(QWidget, bar_name) if t is not None else None
        if b is None:
            return None
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def selection():
        v = view()
        value = v.property("natronSceneSelection") if v is not None else None
        return sorted(str(p) for p in value) if value else []

    def handles():
        v = view()
        value = v.property("natronSceneTransformHandles") if v is not None else None
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def tool():
        return str(view().property("natronSceneTransformTool"))

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def click(v, pos):
        """Clicks pos and returns the selection once the click has picked. A click made while the
        render thread is busy, as with the hover pick the last release started, waits in
        natronSceneDeferredClicks, and reading the selection before it picks reads the last one."""
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        timer = QElapsedTimer()
        timer.start()
        while int(v.property("natronSceneDeferredClicks") or 0) and timer.elapsed() < POLL_TIMEOUT_S * 1000:
            QTest.qWait(5)
        return selection()

    def marquee(v, start, end, steps=10):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, QPointF(start) + (QPointF(end) - QPointF(start)) * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def key(v, k):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, Qt.NoModifier)
        QApplication.processEvents()

    def pick_transform_tool():
        button = control("sceneToolBar", "sceneToolTransform")
        require(button is not None, "the left bar has a Transform button")
        button.click()
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def values(param):
        return [param.getValue(i) for i in range(3)]

    def edit_nodes():
        return sorted((n for n in app.getChildren() if n.getPluginID() == "USDEditTransform"), key=lambda n: n.getScriptName())

    def selected_nodes():
        return sorted(n.getScriptName() for n in app.getSelectedNodes())

    def viewer_input():
        node = viewer.getInput(0)
        return node.getScriptName() if node is not None else None

    def save_shots(name):
        shot(name + ".png")
        v = view()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(top_left.x(), top_left.y(), v.width(), v.height())
        path = os.path.join(OUT, name + "_viewer.png")
        image.save(path)
        report("SHOT " + path)

    def edit_undo():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or class_name(win) != "Gui" or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().replace("&", "").lower().startswith("undo") and a.isEnabled():
                            report("NOTE undoing %r" % (a.text(),))
                            a.trigger()
                            QApplication.processEvents()
                            return True
        return False

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def wait_scene():
        """Waits for the scene the last edit asked for, then for a paint of it."""
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()
        return ok

    def drag_x(v):
        """Drags the X arrow 100 px to the right; False when the arrow is not drawn."""
        pixels = handles()
        if TRANSLATE_X not in pixels:
            return False
        start = pixels[TRANSLATE_X]
        end = start + QPointF(100.0, 0.0)
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / 10.0), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return True

    def target(v, point, wanted):
        """Double-clicks point under the Select tool; True when the target becomes wanted. The target
        is cleared first, so one left from an earlier step cannot pass for this one, and the Select
        tool keeps the press off any handle already drawn. A single click first leaves the prim at
        point selected alone, as a double click inside a multi-selection targets all of it."""
        key(v, Qt.Key_Q)
        QMetaObject.invokeMethod(v, "clearEditTarget")
        QApplication.processEvents()
        click(v, point)
        double_click(v, point)
        ok = yield ("until", lambda: edit_target(view()) == sorted(wanted), POLL_TIMEOUT_S)
        yield settle()
        return ok

    def steps():
        require(viewer.connectInput(0, merge), "connect the Viewer to Merge")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        key(v, Qt.Key_A)
        yield settle()

        # Where the card, the box and empty space are drawn, with single clicks of the Select tool.
        # The Viewer the graph starts with may be selected, which no click made.
        app.clearSelection()
        sx = max(1, v.width() // GRID_COLUMNS)
        sy = max(1, v.height() // GRID_ROWS)
        hits = {CARD: [], BOX: [], "": []}
        for row in range(GRID_ROWS):
            for column in range(GRID_COLUMNS):
                p = QPoint(sx // 2 + column * sx, sy // 2 + row * sy)
                picked = click(v, p)
                if picked == [CARD] or picked == [BOX]:
                    hits[picked[0]].append(p)
                elif picked == []:
                    hits[""].append(p)
            yield ("sleep", 0)
        require(hits[CARD], "the grid finds %s" % CARD)
        require(hits[BOX], "the grid finds %s" % BOX)
        require(hits[""], "the grid finds empty space")

        def middle(points):
            cx = sum(p.x() for p in points) / float(len(points))
            cy = sum(p.y() for p in points) / float(len(points))
            return min(points, key=lambda p: abs(p.x() - cx) + abs(p.y() - cy))

        card_point = middle(hits[CARD])
        box_point = middle(hits[BOX])
        empty_point = hits[""][0]
        check(edit_target(v) == [] and selected_nodes() == [], "single clicks target nothing and select no node (%r, %r)"
              % (edit_target(v), selected_nodes()))

        # A single click only selects.
        pick_transform_tool()
        yield settle()
        check(tool() == "transform", "the Transform button picks the transform tool (got %r)" % (tool(),))
        app.clearSelection()
        require(click(v, card_point) == [CARD], "a single click on the card selects %s (got %r)" % (CARD, selection()))
        yield settle()
        check(handles() == {}, "a single click draws no handles (got %r)" % (sorted(handles()),))
        check(edit_target(v) == [] and selected_nodes() == [], "and targets nothing and selects no node (%r, %r)"
              % (edit_target(v), selected_nodes()))

        # A double click on an owned prim targets it, selects and opens its node.
        double_click(v, card_point)
        ok = yield ("until", lambda: edit_target(view()) == [CARD], POLL_TIMEOUT_S)
        require(ok, "a double click on the card targets %s (got %r)" % (CARD, edit_target(view())))
        check(selected_nodes() == ["Card"], "and selects Card in the node graph (got %r)" % (selected_nodes(),))
        ok = yield ("until", lambda: panel_of(card) is not None, POLL_TIMEOUT_S)
        check(ok, "and opens Card's settings panel")
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        require(ok, "and draws the card's handles (%r)" % (sorted(handles()),))
        ok = yield from wait_scene()
        save_shots("m1164-double-click-handles")
        count = len(app.getChildren())
        before = values(card_translate)
        require(drag_x(v), "the X arrow is drawn on the card")
        ok = yield from wait_scene()
        report("NOTE Card translate %r -> %r" % (before, values(card_translate)))
        check(values(card_translate) != before, "the drag writes Card's translate")
        check(len(app.getChildren()) == count and edit_nodes() == [] and viewer_input() == "Merge",
              "and adds no node (%d -> %d)" % (count, len(app.getChildren())))
        check(edit_undo(), "Edit > Undo is enabled after the drag")
        check(values(card_translate) == before, "one Undo restores Card's translate exactly (%r)" % (values(card_translate),))
        ok = yield from wait_scene()

        # An unowned prim gets an edit node, which later drags reuse.
        app.clearSelection()
        ok = yield from target(v, box_point, [BOX])
        require(ok, "a double click on the box targets it (got %r)" % (edit_target(view()),))
        check(selected_nodes() == [], "an unowned prim selects no node (got %r)" % (selected_nodes(),))
        pick_transform_tool()
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        require(ok and drag_x(v), "the X arrow is drawn on the box (%r)" % (sorted(handles()),))
        created = edit_nodes()
        if check(len(created) == 1, "dragging the box inserts one USDEditTransform (got %d)" % len(created)):
            node = created[0]
            check(node.getParam("primPattern").getValue() == BOX, "its pattern is the box (%r)" % (node.getParam("primPattern").getValue(),))
            source = node.getInput(0)
            check(source is not None and source.getScriptName() == "Merge" and viewer_input() == node.getScriptName(),
                  "it is inserted between Merge and the Viewer")
            check(node.getScriptName() in selected_nodes(), "it is selected (%r)" % (selected_nodes(),))
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
            check(ok, "and its settings panel is open")
            ok = yield from wait_scene()
            first = node.getParam("translate").getValue(0)
            ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
            require(ok and drag_x(v), "the X arrow is drawn on the box after the first drag")
            check(len(edit_nodes()) == 1, "a second drag reuses the inserted node (%d nodes)" % len(edit_nodes()))
            check(abs(node.getParam("translate").getValue(0) - first) > 1e-3, "and moves it further")
            check(edit_undo(), "Edit > Undo undoes the second drag")
            ok = yield from wait_scene()
        check(edit_undo(), "Edit > Undo undoes the first drag")
        ok = yield ("until", lambda: edit_nodes() == [], POLL_TIMEOUT_S)
        check(ok and viewer_input() == "Merge", "which removes the inserted node (Viewer on %r)" % (viewer_input(),))
        ok = yield ("until", lambda: handles() == {}, POLL_TIMEOUT_S)
        check(ok, "and no handles are drawn after the Undo (got %r)" % (sorted(handles()),))
        ok = yield from wait_scene()

        # A double click inside a multi-selection targets all of it.
        app.clearSelection()
        key(v, Qt.Key_Q)
        QMetaObject.invokeMethod(v, "clearEditTarget")
        both = hits[CARD] + hits[BOX]
        start = QPoint(min(p.x() for p in both) - MARQUEE_PAD, min(p.y() for p in both) - MARQUEE_PAD)
        end = QPoint(max(p.x() for p in both) + MARQUEE_PAD, max(p.y() for p in both) + MARQUEE_PAD)
        marquee(v, start, end)
        ok = yield ("until", lambda: CARD in selection() and BOX in selection(), POLL_TIMEOUT_S)
        require(ok, "a marquee over the card and the box selects both (got %r)" % (selection(),))
        marqueed = selection()
        double_click(v, card_point)
        ok = yield ("until", lambda: edit_target(view()) == marqueed, POLL_TIMEOUT_S)
        require(ok, "a double click on the card targets the whole selection %r (got %r)" % (marqueed, edit_target(view())))
        yield settle()
        check(tool() == "select", "a double click leaves the Select tool active (got %r)" % (tool(),))
        check(handles() == {}, "and the Select tool draws no handles (got %r)" % (sorted(handles()),))
        check("Card" in selected_nodes(), "and Card, which places the card, is selected (%r)" % (selected_nodes(),))
        pick_transform_tool()
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        before = values(card_translate)
        require(ok and drag_x(v), "the X arrow is drawn on the targeted prims (%r)" % (sorted(handles()),))
        ok = yield from wait_scene()
        created = edit_nodes()
        check(values(card_translate) != before, "one drag writes Card's translate")
        check(len(created) == 1 and BOX in str(created[0].getParam("primPattern").getValue()),
              "and moves the box through one inserted USDEditTransform (%r)"
              % ([(n.getScriptName(), n.getParam("primPattern").getValue()) for n in created],))
        if created:
            moved = [created[0].getParam("translate").getValue(i) for i in range(3)]
            check(any(abs(c) > 1e-3 for c in moved), "and the drag moves the box (translate %r)" % (moved,))
        check(edit_undo(), "Edit > Undo is enabled after the multi-prim drag")
        ok = yield ("until", lambda: edit_nodes() == [], POLL_TIMEOUT_S)
        check(ok and values(card_translate) == before,
              "one Undo reverts the whole drag (Card %r, %d edit nodes)" % (values(card_translate), len(edit_nodes())))
        ok = yield from wait_scene()

        # Empty space and another node's selection both drop the target.
        app.clearSelection()
        ok = yield from target(v, card_point, [CARD])
        require(ok, "a double click on the card targets it again (got %r)" % (edit_target(view()),))
        double_click(v, empty_point)
        ok = yield ("until", lambda: edit_target(view()) == [] and selection() == [], POLL_TIMEOUT_S)
        check(ok, "a double click on empty space clears the target and the selection (%r, %r)" % (edit_target(view()), selection()))
        ok = yield from target(v, card_point, [CARD])
        require(ok, "a double click on the card targets it once more (got %r)" % (edit_target(view()),))
        app.selectNode(usd, True)
        QApplication.processEvents()
        ok = yield ("until", lambda: edit_target(view()) == [], POLL_TIMEOUT_S)
        check(ok, "selecting Read in the node graph drops the target (%r)" % (edit_target(view()),))

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
