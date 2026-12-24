"""A GUI test of the USDMaterialBuilder MaterialX presets. It is driven by Tests/gui/run-gui-test.sh
(1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m446-gui/presets GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/material_builder_mtlx_presets.py <AppImage or build/fast/App/Natron>'

A build-tree Natron does not find the bundled PyPlugs, so material_builder_mtlx_presets.natronpath/initGui.py
runs the bundled script, which adds the builder presets, from the source tree.

Sections, one per preset (USDMaterialXOpenPBRBuilder, USDMaterialXStandardSurfaceBuilder):
  - the nodes menu's USD/Materials submenu holds the preset; triggering it over the main graph
    creates one USDMaterialBuilder holding the Output and the surface node;
  - inside the builder, the surface node feeds the Output's MaterialX Surface terminal; one shot
    shows the network.

The OpenPBR section also checks undo of a MaterialX Type change: an `add` node typed color3 by a
color3 source is switched to float by a Script Editor run (which records one undo step), and the
Edit menu's Undo brings back the color3 Type and the link.

Shots: material_builder_mtlx_openpbr.png and material_builder_mtlx_standard_surface.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
SCREEN_SIZE = (1920, 1080)
BUILDER = "USDMaterialBuilder"
OUTPUT = "ShaderOutput"
TERMINAL = "mtlx_surface"
PRESET_PATH = ["USD", "Materials"]
PROP_GROUPING = "natronGrouping"
TYPE_PARAM = "nodeType"
ADD = "mtlx_add"
CONSTANT = "mtlx_constant"
INPUT_PORT = "in1"
OUTPUT_PORT = "out"
PRESETS = [
    ("USDMaterialXOpenPBRBuilder", "mtlx_open_pbr_surface", "material_builder_mtlx_openpbr.png"),
    ("USDMaterialXStandardSurfaceBuilder", "mtlx_standard_surface", "material_builder_mtlx_standard_surface.png"),
]

try:
    import NatronGui
    import NatronEngine
    from PySide6.QtCore import QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow, QPlainTextEdit

    import guitest as gt
    from guitest import check, report, require

    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def find_action(menu, matches, path=()):
        """The first action under menu that matches(action) is true for, with the groupings of the
        submenus it sits in; (None, []) when there is none."""
        if menu is None:
            return None, []
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None:
                found, where = find_action(sub, matches, path + (a.property(PROP_GROUPING) or a.text(),))
                if found is not None:
                    return found, where
            elif matches(a):
                return a, list(path)
        return None, []

    def preset_action(object_name):
        return find_action(NatronGui.natron.nodesMenu(), lambda a: a.objectName() == object_name)

    def root_names():
        return set(n.getScriptName() for n in app.getChildren())

    def new_nodes(before):
        return [n for n in app.getChildren() if n.getScriptName() not in before]

    def output_of(builder):
        found = [n for n in builder.getChildren() if n.getPluginID() == OUTPUT]
        return found[0] if len(found) == 1 else None

    def terminal_source(output, port):
        ports = list(output.getPorts())
        if port not in ports:
            return None
        source = output.getInput(ports.index(port))
        return source.getScriptName() if source is not None else None

    def trigger_over_root(action):
        """Triggers a nodes-menu action as the main graph's user would: the node lands in the graph
        that last had focus, so the main graph gets it first. Returns the root nodes it created."""
        root = sg.show_root_graph(app)
        require(root is not None, "the main graph is shown")
        focused = yield from sg.focus_graph(root)
        check(focused, "the main graph has focus")
        app.clearSelection()
        before = root_names()
        action.trigger()
        yield ("until", lambda: len(new_nodes(before)) > 0, POLL_TIMEOUT_S)
        return new_nodes(before)

    def frame_all(graph):
        """Frames every node of a node graph; the selection must be empty or the graph frames only it."""
        app.clearSelection()
        QMetaObject.invokeMethod(graph, "centerOnAllNodes")
        QApplication.processEvents()

    def rects_overlap(nodes):
        """The script-name pairs of nodes whose position and size rectangles intersect."""
        boxes = [(n.getScriptName(), n.getPosition()[0], n.getPosition()[1], n.getSize()[0], n.getSize()[1])
                 for n in nodes]
        return [(a[0], b[0]) for i, a in enumerate(boxes) for b in boxes[i + 1:]
                if a[1] < b[1] + b[3] and b[1] < a[1] + a[3] and a[2] < b[2] + b[4] and b[2] < a[2] + a[4]]

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    def edit_menu_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def trigger_edit(prefix):
        a = edit_menu_action(prefix)
        if not check(a is not None and a.isEnabled(), "an enabled %s action is in the Edit menu" % prefix):
            return False
        a.trigger()
        QApplication.processEvents()
        return True

    def app_var():
        """The name the Script Editor knows this project by."""
        return "app%d" % (app.getAppID() + 1)

    def run_in_script_editor(script):
        """Puts script into the Script Editor and runs it the way its Execute button does, which
        records the run as one undo step."""
        editors = gt.widgets_of("ScriptEditor")
        editor = next((e for e in editors if e.isVisible()), editors[0] if editors else None)
        if not check(editor is not None, "found a Script Editor"):
            return False
        inputs = [w for w in editor.findChildren(QPlainTextEdit) if gt.class_name(w) == "InputScriptTextEdit"]
        if not check(len(inputs) == 1, "the Script Editor has one input field (got %d)" % len(inputs)):
            return False
        inputs[0].setPlainText(script)
        QMetaObject.invokeMethod(editor, "onExecScriptClicked")
        QApplication.processEvents()
        return True

    def type_of(node):
        param = node.getParam(TYPE_PARAM)
        return param.getOption(param.getValue()) if param is not None else None

    def check_preset(object_name, surface_id):
        """Creates the preset from the menu, checks its network inside the builder, and returns the
        builder with its Output and surface node."""
        ok = yield ("until", lambda: preset_action(object_name)[0] is not None, POLL_TIMEOUT_S)
        require(ok, "the nodes menu holds %s" % object_name)
        action, where = preset_action(object_name)
        check(where == PRESET_PATH, "%s sits under %s (got %r)" % (object_name, "/".join(PRESET_PATH), where))
        created = yield from trigger_over_root(action)
        require(len(created) == 1, "the preset creates one node in the main graph (got %d)" % len(created))
        builder = created[0]
        check(builder.getPluginID() == BUILDER, "the preset creates a %s (got %s)" % (BUILDER, builder.getPluginID()))
        children = sorted(n.getPluginID() for n in builder.getChildren())
        check(children == sorted([surface_id, OUTPUT]), "the preset holds the Output and %s (got %r)" % (surface_id, children))
        output = output_of(builder)
        surfaces = [n for n in builder.getChildren() if n.getPluginID() == surface_id]
        require(output is not None and len(surfaces) == 1, "the preset's Output and %s are found" % surface_id)
        check(terminal_source(output, TERMINAL) == surfaces[0].getScriptName(),
              "%s feeds the MaterialX Surface terminal (%s)" % (surface_id, TERMINAL))

        require(sg.open_graph(app, builder), "dive into the builder")
        view = sg.graph_of(builder)
        require(view is not None and view.isVisible(), "the builder's graph is shown")
        sized = yield ("until", lambda: all(n.getSize()[1] > 0 for n in (output, surfaces[0])), POLL_TIMEOUT_S)
        require(sized, "the builder's nodes are laid out")
        overlaps = rects_overlap([output, surfaces[0]])
        check(not overlaps, "the builder's nodes do not overlap (%r)" % (overlaps,))
        return builder, output, surfaces[0]

    def shot_inner(builder, name):
        view = sg.graph_of(builder)
        frame_all(view)
        yield ("sleep", SETTLE_MS)
        gt.shot(name)

    def check_type_undo(builder, surface):
        """Types a MaterialX add node color3 by a color3 source, switches it to float and undoes."""
        x, y = surface.getPosition()[0:2]
        constant = sg.create(app, CONSTANT, x - 600, y + 300, builder)
        add = sg.create(app, ADD, x - 300, y + 300, builder)
        sized = yield ("until", lambda: all(n.getSize()[1] > 0 for n in (constant, add)), POLL_TIMEOUT_S)
        require(sized, "the add and constant nodes are laid out")
        constant_param = constant.getParam(TYPE_PARAM)
        require(constant_param is not None, "the constant has a Node Type knob")
        constant_param.setValue("color3")
        check(type_of(constant) == "color3", "the constant's Node Type is color3 (got %r)" % type_of(constant))
        sg.connect(constant, OUTPUT_PORT, add, INPUT_PORT)
        check(type_of(add) == "color3", "connecting a color3 source types the add color3 (got %r)" % type_of(add))
        check(sg.input_source(add, INPUT_PORT) == constant.getScriptName(), "the constant feeds the add's %s" % INPUT_PORT)
        yield ("sleep", SETTLE_MS)

        node_path = "%s.%s.%s" % (app_var(), builder.getScriptName(), add.getScriptName())
        require(run_in_script_editor("%s.getParam(\"%s\").setValue(\"float\")\n" % (node_path, TYPE_PARAM)),
                "ran the Type change in the Script Editor")
        yield ("sleep", SETTLE_MS)
        check(type_of(add) == "float", "the Node Type is float after the change (got %r)" % type_of(add))
        check(sg.input_source(add, INPUT_PORT) is None, "the change to float cuts the color3 link")

        require(trigger_edit("undo"), "triggered Edit > Undo")
        yield ("sleep", SETTLE_MS)
        check(type_of(add) == "color3", "Undo restores the Node Type color3 (got %r)" % type_of(add))
        check(sg.input_source(add, INPUT_PORT) == constant.getScriptName(), "Undo restores the link from the constant")

    def main():
        gt.section("startup")
        ok = yield ("until", lambda: sg.root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the main graph is up")
        size = QGuiApplication.primaryScreen().size()
        check((size.width(), size.height()) == SCREEN_SIZE, "the screen is %dx%d (got %dx%d)"
              % (SCREEN_SIZE + (size.width(), size.height())))

        for object_name, surface_id, shot_name in PRESETS:
            gt.section(object_name)
            builder, output, surface = yield from check_preset(object_name, surface_id)
            if surface_id == "mtlx_open_pbr_surface":
                yield from check_type_undo(builder, surface)
            yield from shot_inner(builder, shot_name)
            gt.close_all_panels()
            root = sg.show_root_graph(app)
            require(root is not None, "the main graph is shown again")
            output = None
            surface = None
            root = None
            builder.destroy()
            builder = None
            yield ("sleep", SETTLE_MS)

        faulthandler.cancel_dump_traceback_later()

    gt.run(main())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
