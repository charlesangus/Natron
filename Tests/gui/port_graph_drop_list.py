"""A GUI test of dropping a pipe on a shader node's body inside a USD Material Builder. It is driven
by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m516-gui/drop-list GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/port_graph_drop_list.py <AppImage or build/fast/App/Natron>'

A map's output dropped on a DwaBaseMaterial's body, away from its ports, opens a list of the
material's attributes the map can feed, under a heading per page: hidden and never-shown attributes
are listed, a normal-map input is not. Filtering to one attribute and pressing Return shows its port
and connects it; one undo removes both, and redo brings them back. Picking a hidden attribute shows
and connects it. Dropped on a Cycles BSDF, which shares no target with the map, the list says
nothing can take the pipe and nothing connects.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
MAP = "ImageMap"
MATERIAL = "DwaBaseMaterial"
BSDF = "cycles_principled_bsdf"
OUTPUT = "out"
UNSHOWN = "fuzz_albedo"
HIDDEN = "albedo"
INCOMPATIBLE = "input_normal"

try:
    from PySide6.QtCore import Q_ARG, QMetaObject, Qt
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QTreeWidget

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def shown_list():
        shown = [w for w in gt.widgets_of("PortAttributeList") if w.isVisible()]
        return shown[0] if shown else None

    def tree_of(popup):
        return popup.findChild(QTreeWidget, "portAttributeTree")

    def listed(popup):
        """[(page, [attributes])] the list shows past its filter, top to bottom."""
        tree = tree_of(popup)
        found = []
        for i in range(tree.topLevelItemCount()):
            heading = tree.topLevelItem(i)
            if heading.isHidden():
                continue
            names = [heading.child(j).data(0, Qt.UserRole) for j in range(heading.childCount())
                     if not heading.child(j).isHidden()]
            found.append((heading.data(0, Qt.UserRole + 1), names))
        return found

    def attributes(popup):
        return [name for _, names in listed(popup) for name in names]

    def body_point(graph, name):
        body = pg.items(graph, "body", name, visible_only=False)
        require(bool(body), "%s has a body item" % name)
        point = pg.view_point(graph, body[0])
        require(graph.viewport().rect().contains(point.toPoint()), "%s's body is in view (at %r)" % (name, point))
        return point

    def port_point(graph, name, side, port):
        item = pg.item_named(graph, side, name, port)
        require(item is not None, "%s draws its %s port %s" % (name, side, port))
        point = pg.view_point(graph, item)
        require(graph.viewport().rect().contains(point.toPoint()), "%s.%s is in view (at %r)" % (name, port, point))
        return point

    def frame_between(graph, source_name, target_name):
        """Centres the view between the source's output port and the target's body."""
        port = pg.item_named(graph, "output", source_name, OUTPUT)
        body = pg.items(graph, "body", target_name, visible_only=False)
        require(port is not None and bool(body), "%s's output and %s's body are drawn" % (source_name, target_name))
        graph.centerOn((port.sceneBoundingRect().center() + body[0].sceneBoundingRect().center()) / 2.0)
        QApplication.processEvents()

    def drop_on_body(graph, source_name, target_name):
        """Drags the source's output onto the target's body and returns the list it opens, or
        None. A generator for gt.run()."""
        start = port_point(graph, source_name, "output", OUTPUT)
        end = body_point(graph, target_name)
        pg.press(graph, start)
        pg.move_to(graph, start, end)
        pg.release(graph, end)
        ok = yield ("until", lambda: shown_list() is not None, pg.POLL_TIMEOUT_S)
        return shown_list() if ok else None

    def pick(popup, attribute):
        """Presses Return where Qt routes a key while the list is the active popup, which must be
        the filter field, and checks that it picks; through the pick slot only so the rest of the
        test can go on after a failure. A generator for gt.run()."""
        active = QApplication.activePopupWidget()
        check(active is popup, "the list is the active popup (%r)" % active)
        target = (active.focusWidget() or active) if active is not None else popup
        check(target.objectName() == "portAttributeFilter", "the filter field has the popup's focus (%r)" % target.objectName())
        sg.key_click(target, Qt.Key_Return)
        QApplication.processEvents()
        ok = yield ("until", lambda: shown_list() is None, pg.POLL_TIMEOUT_S)
        check(ok, "Return picks %s and closes the list" % attribute)
        if not ok:
            QMetaObject.invokeMethod(popup, "pick", Q_ARG(str, attribute))
            yield ("until", lambda: shown_list() is None, pg.POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)

    def check_bound(stage, node, source, attribute, bound):
        ports = list(node.getPorts())
        if bound:
            check(attribute in ports, "%s: %s is a port (%r)" % (stage, attribute, ports))
            check(sg.input_source(node, attribute) == source.getScriptName(),
                  "%s: %s is connected to %s (got %r)" % (stage, attribute, source.getScriptName(), sg.input_source(node, attribute)))
        else:
            check(attribute not in ports, "%s: %s is not a port (%r)" % (stage, attribute, ports))
            check(sg.input_source(node, attribute) is None, "%s: %s is not connected" % (stage, attribute))

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("build")
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        source = sg.create(app, MAP, -350, 0, builder)
        material = sg.create(app, MATERIAL, 0, 0, builder)
        other_source = sg.create(app, MAP, -350, 900, builder)
        bsdf = sg.create(app, BSDF, 0, 900, builder)
        yield ("sleep", SETTLE_MS)
        require(material.hidePort(HIDDEN), "hid %s" % HIDDEN)
        yield ("sleep", SETTLE_MS)
        graph = sg.graph_of(builder)
        source_name = pg.full_name(builder, source)
        material_name = pg.full_name(builder, material)
        ports = list(material.getPorts())
        require(UNSHOWN not in ports and HIDDEN not in ports, "%s and %s start as no ports (%r)" % (UNSHOWN, HIDDEN, ports))
        frame_between(graph, source_name, material_name)
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")

        gt.section("the list")
        popup = yield from drop_on_body(graph, source_name, material_name)
        require(popup is not None, "a drop on the material's body opens the attribute list")
        groups = listed(popup)
        names = attributes(popup)
        report("NOTE listed %r" % groups)
        check(len(groups) > 1, "the list has a heading per page (%r)" % [page for page, _ in groups])
        check(UNSHOWN in names, "the list offers %s, which is not a port" % UNSHOWN)
        check(HIDDEN in names, "the list offers %s, which is hidden" % HIDDEN)
        check(INCOMPATIBLE not in names, "the list leaves out %s, which a map cannot feed" % INCOMPATIBLE)
        check(len(names) == len(set(names)), "each attribute is listed once")
        check(popup.width() <= 1920 and popup.height() <= 1080, "the list fits the screen (%dx%d)" % (popup.width(), popup.height()))
        gt.shot("port_graph_drop_list.png")

        gt.section("filter and pick")
        popup.findChild(QLineEdit, "portAttributeFilter").setText(UNSHOWN)
        QApplication.processEvents()
        check(attributes(popup) == [UNSHOWN], "filtering by %s lists only it (%r)" % (UNSHOWN, attributes(popup)))
        yield from pick(popup, UNSHOWN)
        check_bound("picked", material, source, UNSHOWN, True)
        check(material.getOutputForInput(UNSHOWN) in ("", OUTPUT), "%s reads %s" % (UNSHOWN, OUTPUT))

        gt.section("undo and redo")
        text = pg.trigger_edit("undo")
        yield ("sleep", SETTLE_MS)
        report("NOTE undid %r" % text)
        check_bound("undo", material, source, UNSHOWN, False)
        pg.trigger_edit("redo")
        yield ("sleep", SETTLE_MS)
        check_bound("redo", material, source, UNSHOWN, True)

        gt.section("pick a hidden attribute")
        ok = yield from sg.focus_graph(graph)
        popup = yield from drop_on_body(graph, source_name, material_name)
        require(popup is not None, "a second drop opens the list")
        popup.findChild(QLineEdit, "portAttributeFilter").setText(HIDDEN)
        QApplication.processEvents()
        names = attributes(popup)
        check(HIDDEN in names, "filtering by %s lists it (%r)" % (HIDDEN, names))
        check(len(names) > 1, "the filter also lists other matches, so Return needs the exact one (%r)" % names)
        current = tree_of(popup).currentItem()
        current_attribute = current.data(0, Qt.UserRole) if current is not None else None
        check(current_attribute == HIDDEN, "the exact match is current before Return (%r)" % current_attribute)
        yield from pick(popup, HIDDEN)
        check_bound("hidden picked", material, source, HIDDEN, True)
        check_bound("hidden picked", material, source, UNSHOWN, True)

        gt.section("nothing compatible")
        other_name = pg.full_name(builder, other_source)
        bsdf_name = pg.full_name(builder, bsdf)
        frame_between(graph, other_name, bsdf_name)
        ok = yield from sg.focus_graph(graph)
        before = [bsdf.getInput(i) for i in range(bsdf.getMaxInputCount())]
        popup = yield from drop_on_body(graph, other_name, bsdf_name)
        require(popup is not None, "a drop on the BSDF's body opens the list")
        check(attributes(popup) == [], "the list offers nothing (%r)" % attributes(popup))
        message = popup.findChild(QLabel, "portAttributeMessage")
        text = message.text() if message is not None else ""
        check(bool(text), "the list says nothing can take the pipe (%r)" % text)
        gt.shot("port_graph_drop_list_empty.png")
        popup.close()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        after = [bsdf.getInput(i) for i in range(bsdf.getMaxInputCount())]
        check(all(n is None for n in after) and len(after) == len(before), "the BSDF stays unconnected")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
