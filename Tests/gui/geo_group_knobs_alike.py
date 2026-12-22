"""GeoTransform and GeoDelete present their Group knobs identically.

Graph: GeoPrimitive -> GeoTransform -> GeoDelete -> Viewer1, with both settings panels open.

Checks: both nodes have the params group and groupType, their labels read "Group" and "Group Type",
and the Group Type option lists are identical. Shot: geo-group-knobs-alike.png (both panels visible).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 1000

try:
    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QLabel, QLineEdit

    from guitest import check, finish, plugin_problem, report, require, run, shot, widgets_of

    primitive = app.createNode("GeoPrimitive")
    require(primitive is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    transform = app.createNode("GeoTransform")
    require(transform is not None, "create GeoTransform", plugin_problem("GeoTransform"))
    delete = app.createNode("GeoDelete")
    require(delete is not None, "create GeoDelete", plugin_problem("GeoDelete"))
    require(transform.connectInput(0, primitive), "connect the GeoTransform to the GeoPrimitive")
    require(delete.connectInput(0, transform), "connect the GeoDelete to the GeoTransform")
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    require(viewer.connectInput(0, delete), "connect the Viewer to the GeoDelete")
    primitive.setPosition(0, 0)
    transform.setPosition(0, 100)
    delete.setPosition(0, 200)
    viewer.setPosition(0, 300)

    _held = []

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        # A child wrapper dies with a temporary parent wrapper, so keep the panel alive.
                        _held.append(panel)
                        return panel
                except RuntimeError:
                    continue
        return None

    def open_panel(node):
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(bool(graphs), "the node graph is on screen")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())

    def steps():
        yield ("sleep", SETTLE_MS)
        yield from open_panel(transform)
        yield from open_panel(delete)
        yield ("sleep", SETTLE_MS)
        check(panel_of(transform) is not None and panel_of(delete) is not None,
              "both settings panels are visible at once")

        options = {}
        for node in (transform, delete):
            name = node.getLabel()
            group, group_type = node.getParam("group"), node.getParam("groupType")
            check(group is not None and group_type is not None, "%s has the params group and groupType" % name)
            if group is None or group_type is None:
                continue
            check(str(group.getLabel()) == "Group", "%s: group's label is 'Group' (got %r)" % (name, str(group.getLabel())))
            check(str(group_type.getLabel()) == "Group Type",
                  "%s: groupType's label is 'Group Type' (got %r)" % (name, str(group_type.getLabel())))
            options[name] = [str(o) for o in group_type.getOptions()]
        values = list(options.values())
        check(len(values) == 2 and values[0] == values[1], "the Group Type option lists are identical (%r)" % (options,))
        report("NOTE Group Type options: %r" % (values[0] if values else None,))
        shot("geo-group-knobs-alike.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
