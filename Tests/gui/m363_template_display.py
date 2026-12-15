"""Checks the Template Display flag on geometry nodes: the node graph menu action, the ring indicator and undo.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/m363_template_display.py

Graph: two GeoPrimitive nodes, A and B, and a Blur, nothing connected.

Asserts:
  - the Template Display knob exists on the GeoPrimitive nodes and not on the Blur;
  - with A flagged and only B selected, the right-click menu's View > Template Display action is
    enabled, and triggering it leaves only B flagged and one ring drawn;
  - one undo flags A again and clears B;
  - with a third GeoPrimitive viewed and A flagged, the 3D view's natronGeoTemplateNode property is A's
    name; flagging B switches it to B's name, and unflagging B empties it.

Shots: m363-template-display.png (the node graph after the menu action).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
POPUP_DELAY_MS = 500
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 120
NODE_GAP = 300
KNOB_NAME = "templateDisplay"
ACTION_NAME = "templateDisplay"

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Q_ARG, Q_RETURN_ARG, Qt, QTimer
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QMenu

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        if not views:
            return None
        _held.append(views[0])
        return views[0]

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def flag_of(node):
        return node.getParam(KNOB_NAME)

    def flagged(node):
        param = flag_of(node)
        return param is not None and bool(param.get())

    def ring_shown(view, node):
        return QMetaObject.invokeMethod(view, "isNodeTemplateRingShown", Qt.DirectConnection,
                                        Q_RETURN_ARG("bool"), Q_ARG(str, node.getScriptName()))

    def ring_count(view, nodes):
        return sum(1 for n in nodes if ring_shown(view, n))

    def edit_menu_action(prefix):
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui" and w.menuBar() is not None:
                for act in w.menuBar().actions():
                    menu = gt.menu_of(act)
                    if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                        for a in menu.actions():
                            if a.text().replace("&", "").lower().startswith(prefix):
                                return a
        return None

    def open_popups():
        return [w for w in QApplication.topLevelWidgets() if isinstance(w, QMenu) and w.isVisible()]

    def find_action(menu, name, seen):
        for a in menu.actions():
            if a.objectName() == name:
                return a
            sub = gt.menu_of(a)
            if sub is not None and id(sub) not in seen:
                seen.add(id(sub))
                found = find_action(sub, name, seen)
                if found is not None:
                    return found
        return None

    def right_click_and_pick(view, node, outcome):
        """Right-clicks node, which opens the blocking graph menu, and from a timer inside that menu's
        event loop records the Template Display action's state and triggers it when enabled."""
        def pick():
            try:
                popups = open_popups()
                action = None
                for popup in popups:
                    action = find_action(popup, ACTION_NAME, set())
                    if action is not None:
                        break
                outcome["found"] = action is not None
                if action is not None:
                    outcome["enabled"] = action.isEnabled()
                    if action.isEnabled():
                        action.trigger()
            except Exception:
                outcome["error"] = traceback.format_exc()
            finally:
                for popup in open_popups():
                    popup.close()

        x, y = node.getPosition()
        w, h = node.getSize()
        view.centerOn(QPointF(x + w / 2.0, y + h / 2.0))
        QApplication.processEvents()
        pos = view.mapFromScene(QPointF(x + w / 2.0, y + h / 2.0))
        QTimer.singleShot(POPUP_DELAY_MS, pick)
        press = QMouseEvent(QEvent.MouseButtonPress, QPointF(pos), Qt.RightButton, Qt.RightButton, Qt.NoModifier)
        QApplication.sendEvent(view.viewport(), press)
        release = QMouseEvent(QEvent.MouseButtonRelease, QPointF(pos), Qt.RightButton, Qt.NoButton, Qt.NoModifier)
        QApplication.sendEvent(view.viewport(), release)
        QApplication.processEvents()
        check("error" not in outcome, "the menu callback ran without error %s" % outcome.get("error", ""))

    def steps():
        ok = yield ("until", lambda: graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("template display")
        a = create("GeoPrimitive", 0, 0)
        b = create("GeoPrimitive", 0, NODE_GAP)
        blur = create("Blur", 0, 2 * NODE_GAP)
        nodes = [a, b]
        check(flag_of(a) is not None and flag_of(b) is not None, "the GeoPrimitive nodes have the Template Display knob")
        check(flag_of(blur) is None, "the Blur has no Template Display knob")

        flag_of(a).setValue(True)
        yield ("sleep", SETTLE_MS)
        view = graph_view()
        require(view is not None, "the node graph is still up")
        check(flagged(a) and not flagged(b), "A is flagged, B is not")
        check(ring_shown(view, a) and not ring_shown(view, b), "the ring is drawn on A only")

        app.clearSelection()
        app.selectNode(b, True)
        yield ("sleep", SETTLE_MS)
        outcome = {}
        right_click_and_pick(view, b, outcome)
        check(outcome.get("found", False), "the right-click menu has a Template Display action")
        check(outcome.get("enabled", False), "Template Display is enabled with only B selected")
        yield ("sleep", SETTLE_MS)
        check(flagged(b) and not flagged(a), "the menu action leaves only B flagged")
        check(ring_count(view, nodes) == 1 and ring_shown(view, b), "the hook reports one ring, on B")
        gt.shot("m363-template-display.png")

        undo = edit_menu_action("undo")
        require(undo is not None, "an Edit menu undo action exists")
        undo.trigger()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check(flagged(a) and not flagged(b), "one undo flags A again and clears B")
        check(ring_count(view, nodes) == 1 and ring_shown(view, a), "after the undo the ring is on A")

        gt.section("the viewer serves the template")
        viewed = create("GeoPrimitive", 300, 0)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(300, NODE_GAP)
        require(viewer.connectInput(0, viewed), "connect the Viewer to the viewed GeoPrimitive")

        def scene_view():
            views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
            return views[0] if views else None

        def template_node():
            v = scene_view()
            value = v.property("natronGeoTemplateNode") if v is not None else None
            return "" if value is None else str(value)

        ok = yield ("until", lambda: gt.viewer_up() or scene_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: template_node() == a.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "the flagged A is the template served with the viewed geometry (%r)" % (template_node(),))

        flag_of(b).setValue(True)
        ok = yield ("until", lambda: template_node() == b.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "flagging B switches the template to B (%r)" % (template_node(),))
        check(flagged(b) and not flagged(a), "flagging B cleared A")

        flag_of(b).setValue(False)
        ok = yield ("until", lambda: template_node() == "", POLL_TIMEOUT_S)
        check(ok, "unflagging B leaves no template (%r)" % (template_node(),))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
