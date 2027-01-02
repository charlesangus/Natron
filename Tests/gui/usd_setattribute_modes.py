"""USDSetAttribute's Mode: Add, Multiply and Remove change an attribute that matched prims already have.

Graph: USDEditPrim (Define, schema Sphere, /ball) -> USDSetAttribute, with a Viewer on the latter.
 1. radius (double), Mode Add, Value 2: the composed radius downstream is the fallback 1 plus 2.
 2. Mode Multiply, Value 2: the composed radius is 1 times 2.
 3. Mode Remove: the Value knob is hidden and the composed radius is back at the fallback 1.
 4. A missing attribute in Mode Add fails with a message naming it while Ignore Missing is off, and
    raises no error once it is on.
 5. Mode and Ignore Missing survive saving and reopening the project.
Before these, the Attribute Name's picker (knobNameMenu) lists the Sphere's attributes with their
types; picking radius fills the name, and the type lookup then sets Value Type to double.

Screenshots: usd-setattribute-picker.png (the open picker over the knob page),
usd-setattribute-modes-add.png (the node's knob page in Add mode).

Usage: Tests/gui/run-gui-test.sh Tests/gui/usd_setattribute_modes.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 60.0
PROJECT_NAME = "usd-setattribute-modes.ntpz"
SPHERE_PRIM = "/ball"
MISSING_ATTRIBUTE = "userProperties:missing"
FALLBACK_RADIUS = 1.0

try:
    from PySide6.QtCore import QMetaObject, QRect
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QLineEdit, QMenu

    import guitest as gt
    from guitest import check, plugin_problem, report, require, run

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def set_choice(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return True
        return False

    def selected(node, name):
        p = node.getParam(name)
        return p.getOption(p.get()) if p is not None else None

    def radius_of(node):
        try:
            return node.scene().prim(SPHERE_PRIM).attribute("radius").get()
        except Exception:
            return None

    def radius_is(node, expected):
        value = radius_of(node)
        return value is not None and abs(value - expected) < 1e-6

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        gt.close_all_panels()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())
        yield ("sleep", SETTLE_MS)

    def panel_shot(name, panel):
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(panel.mapToGlobal(panel.rect().topLeft()), panel.size())
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        path = os.path.join(gt.OUT, name)
        if screen.copy(rect).save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    # PySide marks the wrappers findChildren and actions() return as deleted once their parent's
    # wrapper is collected, although the C++ objects live on; holding the parent keeps them usable.
    held = {}

    def picker_button(node):
        panel = panel_of(node)
        if panel is None:
            return None
        held["panel"] = panel
        for w in panel.findChildren(QAbstractButton, "knobNameMenu"):
            try:
                if w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def click_picker_button(node):
        button = picker_button(node)
        if button is None:
            return False
        try:
            button.click()
        except RuntimeError:
            return False
        return True

    def picker_menu():
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, QMenu) and w.objectName() == "knobNameMenuPopup" and w.isVisible():
                    held["menu"] = w
                    return w
            except RuntimeError:
                continue
        return None

    def picker_entry(name):
        menu = picker_menu()
        if menu is None:
            return None
        for a in menu.actions():
            if a.objectName() == "knobNameMenuEntry" and a.data() == name:
                return a
        return None

    def picker_state(node):
        button = picker_button(node)
        menu = picker_menu()
        if menu is None:
            return "button %s, no picker menu on screen" % ("found" if button is not None else "not found")
        entries = []
        for a in menu.actions():
            if a.objectName() in ("knobNameMenuEntry", "knobNameMenuUnavailable"):
                entries.append("%s%s" % (a.text(), "" if a.isEnabled() else " [message]"))
        return "picker shows %r" % (entries,)

    def picker_shot(name, node):
        QApplication.processEvents()
        panel, menu = panel_of(node), picker_menu()
        if panel is None or menu is None:
            report("NOTE could not find the panel or the picker for " + name)
            return
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(panel.mapToGlobal(panel.rect().topLeft()), panel.size()).united(menu.geometry())
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        path = os.path.join(gt.OUT, name)
        if screen.copy(rect).save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def steps():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "create the Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")

        define = make("USDEditPrim", 0, 0)
        param(define, "mode").setValue(1)
        param(define, "primPath").setValue(SPHERE_PRIM)
        require(set_choice(param(define, "schema"), "Sphere"), "the Schema menu lists Sphere")
        set_attr = make("USDSetAttribute", 0, 150)
        require(set_attr.connectInput(0, define), "connect the Sphere prim to USDSetAttribute")
        require(viewer.connectInput(0, set_attr), "view USDSetAttribute")

        ok = yield ("until", lambda: radius_is(define, FALLBACK_RADIUS), POLL_TIMEOUT_S)
        require(ok, "the defined Sphere reads its fallback radius (got %r)" % (radius_of(define),))

        param(set_attr, "primPattern").setValue(SPHERE_PRIM)

        gt.section("picker")
        require(selected(set_attr, "valueType") == "float", "Value Type starts at float (got %r)" % (selected(set_attr, "valueType"),))
        yield from open_panel(set_attr)
        ok = yield ("until", lambda: picker_button(set_attr) is not None, POLL_TIMEOUT_S)
        require(ok, "the Attribute Name field has a picker button")
        ok = yield ("until", lambda: picker_menu() is not None or click_picker_button(set_attr), POLL_TIMEOUT_S)
        require(ok, "clicking the picker button opens the picker (%s)" % (picker_state(set_attr),))
        ok = yield ("until", lambda: picker_entry("radius") is not None, POLL_TIMEOUT_S)
        require(ok, "the picker lists radius (%s)" % (picker_state(set_attr),))
        check(picker_entry("radius").text() == "radius  (double)", "radius shows its type (got %r)" % (picker_entry("radius").text(),))
        check(picker_entry("primvars:displayColor") is not None, "the picker lists the schema's primvars:displayColor")
        picker_shot("usd-setattribute-picker.png", set_attr)
        picker_entry("radius").trigger()
        picker_menu_open = picker_menu()
        if picker_menu_open is not None:
            picker_menu_open.close()
        ok = yield ("until", lambda: param(set_attr, "attributeName").getValue() == "radius", POLL_TIMEOUT_S)
        check(ok, "picking radius fills Attribute Name (got %r)" % (param(set_attr, "attributeName").getValue(),))
        ok = yield ("until", lambda: selected(set_attr, "valueType") == "double", POLL_TIMEOUT_S)
        check(ok, "picking radius sets Value Type to double (got %r)" % (selected(set_attr, "valueType"),))

        param(set_attr, "attributeName").setValue("radius")
        require(set_choice(param(set_attr, "valueType"), "double"), "Value Type lists double")
        yield ("sleep", SETTLE_MS)
        mode = param(set_attr, "mode")
        ignore_missing = param(set_attr, "ignoreMissing")

        gt.section("add")
        require(set_choice(mode, "add"), "the Mode menu lists Add")
        param(set_attr, "value").setValue(2.0)
        ok = yield ("until", lambda: radius_is(set_attr, FALLBACK_RADIUS + 2.0), POLL_TIMEOUT_S)
        check(ok, "Add 2 composes radius 3 downstream (got %r)" % (radius_of(set_attr),))
        yield from open_panel(set_attr)
        panel_shot("usd-setattribute-modes-add.png", panel_of(set_attr))

        gt.section("multiply")
        require(set_choice(mode, "multiply"), "the Mode menu lists Multiply")
        ok = yield ("until", lambda: radius_is(set_attr, FALLBACK_RADIUS * 2.0), POLL_TIMEOUT_S)
        check(ok, "Multiply by 2 composes radius 2 downstream (got %r)" % (radius_of(set_attr),))

        gt.section("remove")
        require(set_choice(mode, "remove"), "the Mode menu lists Remove")
        ok = yield ("until", lambda: not param(set_attr, "value").getIsVisible(), POLL_TIMEOUT_S)
        check(ok, "Remove hides the Value knob")
        ok = yield ("until", lambda: radius_is(set_attr, FALLBACK_RADIUS), POLL_TIMEOUT_S)
        check(ok, "Remove puts radius back at its fallback (got %r)" % (radius_of(set_attr),))

        gt.section("missing attribute")
        require(set_choice(mode, "add"), "back to Add")
        ok = yield ("until", lambda: param(set_attr, "value").getIsVisible(), POLL_TIMEOUT_S)
        check(ok, "Add shows the Value knob again")
        param(set_attr, "attributeName").setValue(MISSING_ATTRIBUTE)
        require(set_choice(param(set_attr, "valueType"), "double"), "Value Type is double")
        ignore_missing.setValue(False)
        ok = yield ("until", lambda: MISSING_ATTRIBUTE in gt.node_error(set_attr), POLL_TIMEOUT_S)
        check(ok, "a missing attribute with Ignore Missing off names it in the error (%r)" % (gt.node_error(set_attr),))
        ignore_missing.setValue(True)
        ok = yield ("until", lambda: gt.node_error(set_attr) == "", POLL_TIMEOUT_S)
        check(ok, "Ignore Missing on clears the error (%r)" % (gt.node_error(set_attr),))

        gt.section("saved")
        require(set_choice(mode, "multiply"), "pick Multiply to save")
        yield ("sleep", SETTLE_MS)
        set_attr_name = set_attr.getScriptName()
        path = os.path.join(gt.OUT, PROJECT_NAME)
        require(app.saveProjectAs(path), "save the project to " + path)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        reloaded = app.loadProject(path)
        require(reloaded is not None, "reopen " + path)
        ok = yield ("until", lambda: reloaded.getNode(set_attr_name) is not None, POLL_TIMEOUT_S)
        require(ok, "the node is back after reopening")
        yield ("sleep", 2 * SETTLE_MS)
        back = reloaded.getNode(set_attr_name)
        check(selected(back, "mode") == "multiply", "Mode survives the load (got %r)" % (selected(back, "mode"),))
        check(back.getParam("ignoreMissing").get() is True, "Ignore Missing survives the load")
        gt.finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
