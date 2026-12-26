"""A GUI test of navigating a graph by anchor: Jump To Anchor from a link, Cycle Anchor Links, the
Navigate Back/Forward history (a navigator click and Frame All add an entry, a manual pan does not),
Find Anchor and Link To Anchor in the anchor menu (Enter and a single click act and close), Link To Anchor at the cursor, Jump To Anchor Only,
and the Anchor, Link, Local Link and orphaned Link tiles beside a regular node.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/m902-nav/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m902_anchor_navigation.py <AppImage or build/fast/App/Natron>'

Also checks that a jump frames only the anchor's tree up to the Links feeding it, and that Cycle
Anchor Links on an anchor without links changes neither the view nor the history.

Shots: m902_1_jump.png, m902_4_picker_filter.png, m902_5_link_to_anchor.png, m902_tiles.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 280

ANCHOR_ID = "fr.inria.built-in.Anchor"
LINK_ID = "fr.inria.built-in.Link"
LOCAL_LINK_ID = "fr.inria.built-in.LocalLink"

BACKDROP_NAME = "Hero"
BACKDROP_LABEL = "Hero Shot"
ANCHOR_NAMES = ("Alpha", "Bravo", "Charlie")
COLUMN_SPACING = 1500
NEAR_LINK_Y = 1700
FAR_LINK_Y = 3500
ROW_SKEW = 50
PLACE_SLACK = 60.0
CENTRE_SLACK = 30.0
ZOOM_SLACK = 1e-3
TILES_ORIGIN = (-4000, -3000)
TILES_GAP = 60
FAR_TREE_ORIGIN = (6000, 6000)
LINKED_TREE_ORIGIN = (9000, -3000)
LONELY_ORIGIN = (12000, 3000)
LOCAL_STOP_ORIGIN = (-9000, 6000)
ANCHOR_STOP_ORIGIN = (-9000, -6000)
# More than half a zoom-1 view wide, so the Dot is in view only when the jump frames the Dot itself.
DOT_OFFSET_X = 1200

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, QPoint, QPointF, QRectF, Qt
    from PySide6.QtGui import QCursor, QTransform
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import (QApplication, QDialog, QDialogButtonBox, QGraphicsItem, QGraphicsPixmapItem,
                                   QLineEdit, QListView, QMainWindow)

    import guitest as gt
    from guitest import check, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible() and gt.class_name(w) == "Gui":
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def activate():
        """Typing into a panel or a dialog leaves the main window inactive, which drops shortcuts and
        graph clicks."""
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        root_graph().setFocus()
        QApplication.processEvents()

    def press(key, modifiers=Qt.NoModifier):
        graph = root_graph()
        QTest.keyClick(graph, key, modifiers)
        QApplication.processEvents()

    def edit_menu_action(prefix):
        win = main_window()
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def undo():
        a = edit_menu_action("undo")
        require(a is not None and a.isEnabled(), "an enabled undo action is in the Edit menu")
        a.trigger()
        QApplication.processEvents()

    def redo():
        a = edit_menu_action("redo")
        require(a is not None and a.isEnabled(), "an enabled redo action is in the Edit menu")
        a.trigger()
        QApplication.processEvents()

    def children(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def value(node, name):
        p = node.getParam(name)
        return p.getValue() if p is not None else None

    def select(*nodes):
        app.clearSelection()
        app.setSelection(list(nodes))
        QApplication.processEvents()

    def selected_names():
        return sorted(n.getScriptName() for n in app.getSelectedNodes())

    # ---- the view ------------------------------------------------------------------------------

    def view_rect():
        graph = root_graph()
        return graph.mapToScene(graph.viewport().rect()).boundingRect()

    def view_zoom():
        return root_graph().transform().m11()

    def view_state():
        r = view_rect()
        return (r.x(), r.y(), r.width(), r.height())

    def same_view(a, b):
        """Whether two view_state() rects agree to within a few viewport pixels."""
        pixel = a[2] / max(1, root_graph().viewport().width())
        slack = max(4.0, 3.0 * pixel)
        return all(abs(x - y) <= slack for x, y in zip(a, b))

    def node_rect(node):
        pos = node.getPosition()
        size = node.getSize()
        return QRectF(pos[0], pos[1], size[0], size[1])

    def node_centre(node):
        return node_rect(node).center()

    def in_view(node):
        rect = node_rect(node)
        # A Dot reports a 0 x 0 size, and an empty rect intersects nothing.
        if rect.isEmpty():
            return view_rect().contains(rect.topLeft())
        return view_rect().intersects(rect)

    def centre_view_on(point):
        """A manual move: the history must not record it."""
        root_graph().centerOn(point)
        QApplication.processEvents()

    def navigator_shown():
        for item in root_graph().scene().items():
            if (isinstance(item, QGraphicsPixmapItem) and item.isVisible()
                    and bool(item.flags() & QGraphicsItem.ItemIgnoresTransformations)):
                return True
        return False

    # ---- the Anchor dialog and the picker -----------------------------------------------------

    def find_dialog(title):
        for w in QApplication.topLevelWidgets():
            try:
                if isinstance(w, QDialog) and w.isVisible() and w.windowTitle() == title:
                    return w
            except RuntimeError:
                continue
        return None

    def create_anchor_on(node, name):
        select(node)
        yield from activate()
        QMetaObject.invokeMethod(root_graph(), "createAnchor")
        ok = yield ("until", lambda: find_dialog("Create Anchor") is not None, 5.0)
        require(ok, "the 'Create Anchor' dialog opens")
        dialog = find_dialog("Create Anchor")
        dialog.findChildren(QLineEdit)[0].setText(name)
        QApplication.processEvents()
        dialog.findChildren(QDialogButtonBox)[0].button(QDialogButtonBox.Ok).click()
        QApplication.processEvents()
        ok = yield ("until", lambda: app.getNode(name) is not None and find_dialog("Create Anchor") is None, POLL_TIMEOUT_S)
        require(ok, "the anchor %s exists" % name)
        yield ("sleep", SETTLE_MS)

    def links_of(anchor_name):
        return [n for n in children(LINK_ID) if value(n, "anchorName") == anchor_name]

    def add_link(anchor_name):
        """Create Link on the named anchor; returns the new link."""
        before = set(n.getScriptName() for n in children(LINK_ID))
        select(app.getNode(anchor_name))
        yield from activate()
        QMetaObject.invokeMethod(root_graph(), "createAnchorLink")
        ok = yield ("until", lambda: len(children(LINK_ID)) == len(before) + 1, 5.0)
        require(ok, "Create Link made a link to %s" % anchor_name)
        yield ("sleep", SETTLE_MS)
        return [n for n in children(LINK_ID) if n.getScriptName() not in before][0]

    def open_picker(key, modifiers, what, clear=True):
        yield from activate()
        press(key, modifiers)

        def picker_up():
            return picker() is not None

        ok = yield ("until", picker_up, 5.0)
        require(ok, "%s opens the anchor menu" % what)
        yield ("sleep", 200)
        # The menu opens on the query the last choice left, selected so that typing replaces it.
        if clear:
            picker_filter().clear()
            QApplication.processEvents()

    def picker():
        for w in QApplication.topLevelWidgets():
            try:
                if w.objectName() == "anchorTabMenu" and w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    picker_keepalive = []

    def picker_filter():
        dialog = picker()
        picker_keepalive[:] = [dialog]
        return dialog.findChild(QLineEdit, "anchorTabMenuFilter")

    def picker_list():
        # A child wrapper dies with the parent wrapper, so the dialog wrapper must outlive the list.
        dialog = picker()
        picker_keepalive[:] = [dialog]
        return dialog.findChild(QListView, "anchorTabMenuList")

    def picker_items():
        """The names listed, in order, without the menu's " [Anchors]" or " [Backdrops]" group."""
        lst = picker_list()
        model = lst.model()
        return [model.data(model.index(i, 0)).rpartition(" [")[0] for i in range(model.rowCount())]

    def type_filter(text):
        QTest.keyClicks(picker_filter(), text)
        QApplication.processEvents()

    def accept_picker():
        QTest.keyClick(picker_filter(), Qt.Key_Return)
        QApplication.processEvents()

    def click_picker_row(row):
        lst = picker_list()
        rect = lst.visualRect(lst.model().index(row, 0))
        QTest.mouseClick(lst.viewport(), Qt.LeftButton, Qt.NoModifier, rect.center())
        QApplication.processEvents()

    # ---- scene ---------------------------------------------------------------------------------

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("setup")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        backdrop = app.createNode("Backdrop", -1, None, props)
        require(backdrop is not None, "create a Backdrop", gt.plugin_problem("Backdrop"))
        backdrop.setScriptName(BACKDROP_NAME)
        backdrop.setPosition(-120, -80)
        backdrop.setSize(520, 420)
        label = backdrop.getParam("label")
        require(label is not None, "the Backdrop has a label param")
        label.setValue(BACKDROP_LABEL)

        sources = []
        for column, name in enumerate(ANCHOR_NAMES):
            constant = app.createNode("Constant", -1, None, props)
            require(constant is not None, "create a Constant", gt.plugin_problem("Constant"))
            constant.setPosition(column * COLUMN_SPACING, 0)
            sources.append(constant.getScriptName())
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        # The first anchor sits in the labelled Backdrop; the others are loose.
        links = {}
        for column, name in enumerate(ANCHOR_NAMES):
            yield from create_anchor_on(app.getNode(sources[column]), name)
            require(value(app.getNode(name), "anchorId"), "the anchor %s has an anchorId" % name)
            first = links_of(name)
            require(len(first) == 1, "creating %s made one link (found %d)" % (name, len(first)))
            second = yield from add_link(name)
            near = first[0]
            near.setPosition(column * COLUMN_SPACING, NEAR_LINK_Y + ROW_SKEW * column)
            second.setPosition(column * COLUMN_SPACING + 200, FAR_LINK_Y + ROW_SKEW * column)
            links[name] = (near.getScriptName(), second.getScriptName())
        yield ("sleep", SETTLE_MS)
        check(len(children(ANCHOR_ID)) == 3 and len(children(LINK_ID)) == 6, "three anchors with two links each")
        graph = root_graph()

        gt.section("1 jump to anchor from a link")
        bravo = app.getNode("Bravo")
        link_b = app.getNode(links["Bravo"][1])
        graph.setTransform(QTransform())
        centre_view_on(node_centre(link_b))
        check(not in_view(bravo), "the anchor starts out of view")
        select(link_b)
        yield from activate()
        press(Qt.Key_J, Qt.AltModifier)
        ok = yield ("until", lambda: in_view(bravo), 5.0)
        check(ok, "Alt+J brings the anchor into view")
        check(selected_names() == ["Bravo"], "the anchor is selected (got %r)" % (selected_names(),))
        source = bravo.getInput(0)
        check(source is not None and in_view(source), "the anchor's upstream tree is framed with it")
        check(view_zoom() <= 1.0 + ZOOM_SLACK, "framing does not zoom in past 100%% (got %r)" % view_zoom())
        yield ("sleep", SETTLE_MS)
        gt.shot("m902_1_jump.png")

        gt.section("2 cycle anchor links")
        alpha_links = sorted(links["Alpha"], key=lambda n: app.getNode(n).getPosition()[1])
        select(app.getNode("Alpha"))
        yield from activate()
        expected = alpha_links + ["Alpha"]
        for index, name in enumerate(expected):
            press(Qt.Key_L, Qt.AltModifier)
            ok = yield ("until", lambda: selected_names() == [name], 5.0)
            check(ok, "cycle press %d selects %s (got %r)" % (index + 1, name, selected_names()))
            check(in_view(app.getNode(name)), "cycle press %d brings %s into view" % (index + 1, name))

        gt.section("3 history")
        link_a = app.getNode(links["Alpha"][1])
        graph.setTransform(QTransform())
        centre_view_on(node_centre(link_a))
        ok = yield ("until", navigator_shown, POLL_TIMEOUT_S)
        require(ok, "the navigator is shown while the graph is partly out of view")
        yield ("sleep", SETTLE_MS)
        s0 = view_state()
        viewport = graph.viewport()
        QTest.mouseClick(viewport, Qt.LeftButton, Qt.NoModifier, QPoint(viewport.width() - 10, viewport.height() - 10))
        QApplication.processEvents()
        s1 = view_state()
        require(not same_view(s0, s1), "a navigator click moves the view")
        QMetaObject.invokeMethod(graph, "centerOnAllNodes")
        QApplication.processEvents()
        s2 = view_state()
        require(not same_view(s1, s2), "Frame All moves the view")
        centre = view_rect().center()
        centre_view_on(QPointF(centre.x() + 300, centre.y() + 200))
        s2_panned = view_state()
        require(not same_view(s2, s2_panned), "a manual pan moves the view")
        select(app.getNode(links["Charlie"][1]))
        yield from activate()
        press(Qt.Key_J, Qt.AltModifier)
        ok = yield ("until", lambda: selected_names() == ["Charlie"], 5.0)
        require(ok, "a jump follows the pan")
        s3 = view_state()
        check(not same_view(s2_panned, s3), "the jump moved the view")

        for index, (name, state) in enumerate((("the view before the jump", s2_panned),
                                               ("the view after the navigator click", s1),
                                               ("the view before the navigator click", s0))):
            press(Qt.Key_Z, Qt.AltModifier)
            yield ("sleep", 100)
            check(same_view(view_state(), state), "Back %d restores %s: %r against %r" % (index + 1, name, view_state(), state))
        for index, (name, state) in enumerate((("the view after the navigator click", s1),
                                               ("the view before the jump", s2_panned),
                                               ("the view after the jump", s3))):
            press(Qt.Key_Z, Qt.AltModifier | Qt.ShiftModifier)
            yield ("sleep", 100)
            check(same_view(view_state(), state), "Forward %d restores %s: %r against %r" % (index + 1, name, view_state(), state))

        gt.section("4 find anchor")
        yield from open_picker(Qt.Key_A, Qt.AltModifier, "Alt+A")
        items = picker_items()
        check(all(name in items for name in ANCHOR_NAMES), "the menu lists every anchor (got %r)" % (items,))
        check(BACKDROP_LABEL in items, "the menu lists the labelled Backdrop (got %r)" % (items,))
        type_filter("al")
        items = picker_items()
        check(items[:1] == ["Alpha"] and "Bravo" not in items, "'al' ranks Alpha first (got %r)" % (items,))
        picker_filter().clear()
        type_filter("brv")
        items = picker_items()
        check(items == ["Bravo"], "'brv' finds only Bravo (got %r)" % (items,))
        yield ("sleep", SETTLE_MS)
        gt.shot("m902_4_picker_filter.png")
        select(app.getNode("Charlie"))
        graph.setTransform(QTransform())
        centre_view_on(node_centre(app.getNode(links["Charlie"][1])))
        check(not in_view(bravo), "Bravo is out of view before the pick")
        accept_picker()
        ok = yield ("until", lambda: picker() is None and selected_names() == ["Bravo"], 5.0)
        check(ok, "Enter jumps to the chosen anchor and closes the menu (selected %r)" % (selected_names(),))
        check(in_view(bravo), "the chosen anchor is in view")

        charlie = app.getNode("Charlie")
        centre_view_on(node_centre(app.getNode(links["Bravo"][1])))
        check(not in_view(charlie), "Charlie is out of view before the click")
        yield from open_picker(Qt.Key_A, Qt.AltModifier, "Alt+A")
        type_filter("cha")
        require(picker_items()[:1] == ["Charlie"], "'cha' ranks Charlie first (got %r)" % (picker_items(),))
        click_picker_row(0)
        ok = yield ("until", lambda: picker() is None and selected_names() == ["Charlie"], 5.0)
        check(ok, "a single click jumps to the anchor and closes the menu (selected %r)" % (selected_names(),))
        check(in_view(charlie), "the clicked anchor is in view")

        yield from open_picker(Qt.Key_A, Qt.AltModifier, "Alt+A")
        type_filter("hero")
        require(picker_items()[:1] == [BACKDROP_LABEL], "'hero' ranks the Backdrop first (got %r)" % (picker_items(),))
        accept_picker()
        ok = yield ("until", lambda: picker() is None and BACKDROP_NAME in selected_names(), 5.0)
        check(ok, "Enter jumps to the Backdrop and closes the menu (selected %r)" % (selected_names(),))

        gt.section("5 link to anchor")
        count = len(children(LINK_ID))
        centre_view_on(node_centre(app.getNode("Alpha")))
        QCursor.setPos(graph.mapToGlobal(QPoint(graph.width() // 2, graph.height() // 2)))
        QApplication.processEvents()
        scene_pos = graph.mapToScene(graph.mapFromGlobal(QCursor.pos()))
        yield from open_picker(Qt.Key_A, Qt.AltModifier | Qt.ShiftModifier, "Alt+Shift+A", clear=False)
        check(picker_filter().text() == "", "the link menu does not keep the Backdrop query Find left (%r)" % (picker_filter().text(),))
        check(all(name in picker_items() for name in ANCHOR_NAMES), "the link menu lists every anchor (got %r)" % (picker_items(),))
        check(BACKDROP_LABEL not in picker_items(), "the link menu lists anchors only (got %r)" % (picker_items(),))
        type_filter("cha")
        check(picker_items() == ["Charlie"], "'cha' finds only Charlie (got %r)" % (picker_items(),))
        yield ("sleep", SETTLE_MS)
        accept_picker()
        ok = yield ("until", lambda: picker() is None and len(children(LINK_ID)) == count + 1, 5.0)
        require(ok, "Enter created one link and closed the menu")
        charlie_links = links_of("Charlie")
        check(len(charlie_links) == 3, "Charlie has three links (got %d)" % len(charlie_links))
        new = [n for n in charlie_links if n.getScriptName() not in links["Charlie"]][0]
        check(new.getInput(0) is not None and new.getInput(0).getScriptName() == "Charlie", "the new link is fed by Charlie")
        offset = node_centre(new) - scene_pos
        check(abs(offset.x()) <= PLACE_SLACK and abs(offset.y()) <= PLACE_SLACK,
              "the new link sits at the cursor (centre %r, cursor %r)" % (node_centre(new), scene_pos))
        check(selected_names() == [new.getScriptName()], "the new link is selected (got %r)" % (selected_names(),))
        yield ("sleep", SETTLE_MS)
        gt.shot("m902_5_link_to_anchor.png")
        undo()
        ok = yield ("until", lambda: len(children(LINK_ID)) == count, 5.0)
        check(ok, "one undo removes the new link")
        redo()
        ok = yield ("until", lambda: len(children(LINK_ID)) == count + 1, 5.0)
        check(ok, "redo brings it back")

        alpha_count = len(links_of("Alpha"))
        yield from open_picker(Qt.Key_A, Qt.AltModifier | Qt.ShiftModifier, "Alt+Shift+A")
        type_filter("alp")
        require(picker_items()[:1] == ["Alpha"], "'alp' ranks Alpha first (got %r)" % (picker_items(),))
        click_picker_row(0)
        ok = yield ("until", lambda: picker() is None and len(links_of("Alpha")) == alpha_count + 1, 5.0)
        check(ok, "a single click links to the anchor and closes the menu")
        undo()
        ok = yield ("until", lambda: len(links_of("Alpha")) == alpha_count, 5.0)
        check(ok, "one undo removes the clicked link")

        gt.section("6 jump to anchor only")
        alpha = app.getNode("Alpha")
        only = alpha.getParam("jumpToAnchorOnly")
        require(only is not None, "the anchor has a jumpToAnchorOnly knob")
        check(not only.getValue(), "jumpToAnchorOnly defaults to off")
        only.setValue(True)
        graph.setTransform(QTransform.fromScale(0.5, 0.5))
        centre_view_on(node_centre(app.getNode(links["Alpha"][1])))
        check(not in_view(alpha), "Alpha is out of view before the jump")
        select(app.getNode(links["Alpha"][1]))
        yield from activate()
        press(Qt.Key_J, Qt.AltModifier)
        ok = yield ("until", lambda: selected_names() == ["Alpha"], 5.0)
        require(ok, "the jump selects the anchor")
        check(abs(view_zoom() - 1.0) <= ZOOM_SLACK, "the jump leaves zoom at 1 (got %r)" % view_zoom())
        offset = view_rect().center() - node_centre(alpha)
        check(abs(offset.x()) <= CENTRE_SLACK and abs(offset.y()) <= CENTRE_SLACK,
              "the anchor is centred (view centre %r, anchor centre %r)" % (view_rect().center(), node_centre(alpha)))

        gt.section("7 tiles")
        tile_source = app.createNode("Constant", -1, None, props)
        require(tile_source is not None, "create a Constant", gt.plugin_problem("Constant"))
        tile_source.setPosition(TILES_ORIGIN[0], TILES_ORIGIN[1])
        gone_source = app.createNode("Constant", -1, None, props)
        require(gone_source is not None, "create a second Constant", gt.plugin_problem("Constant"))
        gone_source.setPosition(TILES_ORIGIN[0], TILES_ORIGIN[1] + 800)
        source_name = tile_source.getScriptName()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        yield from create_anchor_on(app.getNode(source_name), "Tiles")
        tile_links = links_of("Tiles")
        require(len(tile_links) == 1, "the anchor Tiles has its link")
        tile_link_name = tile_links[0].getScriptName()

        locals_before = len(children(LOCAL_LINK_ID))
        select(app.getNode(source_name))
        yield from activate()
        QMetaObject.invokeMethod(root_graph(), "createLocalLink")
        ok = yield ("until", lambda: len(children(LOCAL_LINK_ID)) == locals_before + 1, 5.0)
        require(ok, "Create Local Link made a Local Link")
        local_name = children(LOCAL_LINK_ID)[-1].getScriptName()

        yield from create_anchor_on(gone_source, "Gone")
        gone_links = links_of("Gone")
        require(len(gone_links) == 1, "the anchor Gone has its link")
        orphan_name = gone_links[0].getScriptName()
        select(app.getNode("Gone"))
        yield from activate()
        press(Qt.Key_Backspace)
        ok = yield ("until", lambda: app.getNode("Gone") is None, 10.0)
        require(ok, "Backspace deleted the anchor Gone")
        ok = yield ("until", lambda: bool(app.getNode(orphan_name).getPersistentMessage()), 5.0)
        check(ok, "the orphaned link warns about its anchor")

        row = [("the regular node", source_name), ("the anchor", "Tiles"), ("the link", tile_link_name),
               ("the local link", local_name), ("the orphaned link", orphan_name)]
        x = TILES_ORIGIN[0]
        for _, name in row:
            node = app.getNode(name)
            size = node.getSize()
            node.setPosition(x, TILES_ORIGIN[1] - size[1] / 2.0)
            x += size[0] + TILES_GAP
        select()
        yield ("sleep", SETTLE_MS)

        glyphs = [item.sceneBoundingRect().center() for item in root_graph().scene().items()
                  if item.data(0) == "nodeTileGlyph" and item.isVisible()]
        for what, name in row:
            rect = node_rect(app.getNode(name))
            count = len([c for c in glyphs if rect.contains(c)])
            expected = 0 if name == source_name else 1
            check(count == expected, "%s shows %d tile glyph(s) (got %d)" % (what, expected, count))

        graph.setTransform(QTransform())
        centre_view_on(QPointF((TILES_ORIGIN[0] + x - TILES_GAP) / 2.0, TILES_ORIGIN[1]))
        yield ("sleep", SETTLE_MS)
        check(abs(view_zoom() - 1.0) <= ZOOM_SLACK, "the tiles are shown at zoom 1 (got %r)" % view_zoom())
        check(all(view_rect().contains(node_rect(app.getNode(name))) for _, name in row), "all five tiles are in view")
        gt.shot("m902_tiles.png")

        gt.section("8 jump framing stops at links")
        far_source = app.createNode("Constant", -1, None, props)
        require(far_source is not None, "create a Constant", gt.plugin_problem("Constant"))
        far_source.setPosition(FAR_TREE_ORIGIN[0], FAR_TREE_ORIGIN[1])
        far_source_name = far_source.getScriptName()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        yield from create_anchor_on(app.getNode(far_source_name), "Far")
        far = app.getNode("Far")
        far.setPosition(FAR_TREE_ORIGIN[0], FAR_TREE_ORIGIN[1] + 200)
        far_links = links_of("Far")
        require(len(far_links) == 1, "the anchor Far has its link")
        through = far_links[0]
        through.setPosition(LINKED_TREE_ORIGIN[0], LINKED_TREE_ORIGIN[1])
        dot = app.createNode("Dot", -1, None, props)
        require(dot is not None, "create a Dot", gt.plugin_problem("Dot"))
        dot.setPosition(LINKED_TREE_ORIGIN[0] + DOT_OFFSET_X, LINKED_TREE_ORIGIN[1] + 200)
        require(dot.connectInput(0, through), "connect the Dot to Far's link")
        dot_name = dot.getScriptName()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        yield from create_anchor_on(app.getNode(dot_name), "Near")
        near = app.getNode("Near")
        near.setPosition(LINKED_TREE_ORIGIN[0], LINKED_TREE_ORIGIN[1] + 400)
        near_links = links_of("Near")
        require(len(near_links) == 1, "the anchor Near has its link")
        near_links[0].setPosition(LINKED_TREE_ORIGIN[0], LINKED_TREE_ORIGIN[1] + 3000)
        yield ("sleep", SETTLE_MS)
        graph.setTransform(QTransform())
        centre_view_on(node_centre(near_links[0]))
        check(not in_view(near), "Near is out of view before the jump")
        select(near_links[0])
        yield from activate()
        press(Qt.Key_J, Qt.AltModifier)
        ok = yield ("until", lambda: selected_names() == ["Near"], 5.0)
        require(ok, "the jump selects Near")
        check(in_view(near) and in_view(app.getNode(dot_name)) and in_view(through),
              "the jump frames Near, its Dot and the Link feeding it")
        check(not in_view(far) and not in_view(app.getNode(far_source_name)),
              "the jump does not frame the tree past the Link (view %r)" % (view_state(),))

        def frame_stops_at(origin, anchor_name, make_stop):
            """Jump to an anchor whose upstream passes a stop tile; the tile is framed, the source behind it is not."""
            source = app.createNode("Constant", -1, None, props)
            require(source is not None, "create a Constant", gt.plugin_problem("Constant"))
            source.setPosition(origin[0], origin[1])
            source_name = source.getScriptName()
            gt.close_all_panels()
            yield ("sleep", SETTLE_MS)
            stop = yield from make_stop(app.getNode(source_name), origin)
            stop_name = stop.getScriptName()
            stop.setPosition(origin[0] + 3000, origin[1])
            stop_dot = app.createNode("Dot", -1, None, props)
            require(stop_dot is not None, "create a Dot", gt.plugin_problem("Dot"))
            stop_dot.setPosition(origin[0] + 3000 + DOT_OFFSET_X, origin[1] + 200)
            require(stop_dot.connectInput(0, app.getNode(stop_name)), "connect the Dot to the stop tile")
            stop_dot_name = stop_dot.getScriptName()
            gt.close_all_panels()
            yield ("sleep", SETTLE_MS)
            yield from create_anchor_on(app.getNode(stop_dot_name), anchor_name)
            target = app.getNode(anchor_name)
            target.setPosition(origin[0] + 3000, origin[1] + 400)
            target_links = links_of(anchor_name)
            require(len(target_links) == 1, "the anchor %s has its link" % anchor_name)
            target_links[0].setPosition(origin[0] + 3000, origin[1] + 3000)
            yield ("sleep", SETTLE_MS)
            graph.setTransform(QTransform())
            centre_view_on(node_centre(target_links[0]))
            check(not in_view(target), "%s is out of view before the jump" % anchor_name)
            select(target_links[0])
            yield from activate()
            press(Qt.Key_J, Qt.AltModifier)
            ok = yield ("until", lambda: selected_names() == [anchor_name], 5.0)
            require(ok, "the jump selects %s" % anchor_name)
            check(in_view(target) and in_view(app.getNode(stop_dot_name)) and in_view(app.getNode(stop_name)),
                  "the jump frames %s, its Dot and the stop tile %s" % (anchor_name, stop_name))
            check(not in_view(app.getNode(source_name)),
                  "the jump does not frame the source behind the stop tile %s (view %r)" % (stop_name, view_state()))

        def make_local_stop(source, origin):
            locals_before = len(children(LOCAL_LINK_ID))
            select(source)
            yield from activate()
            QMetaObject.invokeMethod(root_graph(), "createLocalLink")
            ok = yield ("until", lambda: len(children(LOCAL_LINK_ID)) == locals_before + 1, 5.0)
            require(ok, "Create Local Link made a Local Link")
            local = children(LOCAL_LINK_ID)[-1]
            yield ("sleep", SETTLE_MS)
            return local

        def make_anchor_stop(source, origin):
            yield from create_anchor_on(source, "Stop")
            return app.getNode("Stop")

        yield from frame_stops_at(LOCAL_STOP_ORIGIN, "NearLocal", make_local_stop)
        yield from frame_stops_at(ANCHOR_STOP_ORIGIN, "NearAnchor", make_anchor_stop)

        gt.section("9 cycle on an anchor without links")
        lonely_source = app.createNode("Constant", -1, None, props)
        require(lonely_source is not None, "create a Constant", gt.plugin_problem("Constant"))
        lonely_source.setPosition(LONELY_ORIGIN[0], LONELY_ORIGIN[1])
        lonely_source_name = lonely_source.getScriptName()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        yield from create_anchor_on(app.getNode(lonely_source_name), "Lonely")
        lonely = app.getNode("Lonely")
        lonely.setPosition(LONELY_ORIGIN[0], LONELY_ORIGIN[1] + 200)
        for link in links_of("Lonely"):
            link.destroy()
        ok = yield ("until", lambda: not links_of("Lonely"), 5.0)
        require(ok, "the anchor Lonely has no links")
        graph.setTransform(QTransform())
        centre_view_on(node_centre(near_links[0]))
        before_jump = view_state()
        select(near_links[0])
        yield from activate()
        press(Qt.Key_J, Qt.AltModifier)
        ok = yield ("until", lambda: selected_names() == ["Near"], 5.0)
        require(ok, "a jump to Near records the view before it")
        centre_view_on(QPointF(LONELY_ORIGIN[0] + 900, LONELY_ORIGIN[1] - 600))
        panned = view_state()
        require(not same_view(before_jump, panned), "the pan leaves the view before the jump")
        select(lonely)
        yield from activate()
        press(Qt.Key_L, Qt.AltModifier)
        yield ("sleep", SETTLE_MS)
        check(same_view(view_state(), panned), "cycling an anchor without links leaves the view: %r against %r"
              % (view_state(), panned))
        check(selected_names() == ["Lonely"], "the anchor stays selected (got %r)" % (selected_names(),))
        press(Qt.Key_Z, Qt.AltModifier)
        yield ("sleep", 100)
        check(same_view(view_state(), before_jump),
              "Back skips nothing: the no-op cycle added no history entry (%r against %r)" % (view_state(), before_jump))

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
