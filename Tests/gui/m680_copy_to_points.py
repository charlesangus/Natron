"""GeoCopyToPoints: the Target Attributes rules table, Reset Attributes, Pack And Instance, Display As and the piece knobs.

Graph: GeoPrimitive cube (Prototype, input 0) and GeoPrimitive grid (Points, input 1) -> GeoCopyToPoints -> Viewer.
The node's settings panel is opened and the KnobGuiAttributeRules table (a TableView) found in it.

Checks:
  - the panel's table lists the default rule: one row, enabled on, every attribute but the transform ones, apply to
    points, apply method copy, under the headers Enabled, Attributes, Apply To and Apply Method;
  - a rule added through the knob API (pattern Cd, apply method multiply) shows in the table widget and reads back;
  - the Reset Attributes button puts the table, and the knob, back to the default row;
  - the Apply Method cell of a row opened in the table's editor offers the five methods, picking multiply and
    committing sets the knob, and one undo puts copy back;
  - Pack And Instance with each Display As and the Pivot choices cook without a scene error and keep the scene
    drawn (Display As hidden draws nothing, so only the absence of an error is checked);
  - Use Piece Attribute with a piece attribute the points lack shows an error, and cooks cleanly again once two
    GeoAttribCreate nodes add that attribute to the Points input's points and the Prototype's primitives.

The screenshot m680-copy-to-points-table.png of the settings panel goes to $NATRON_GUI_TEST_OUT (default
build/gui-test-out/). Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
CUBE = 2
GRID = 1
CLASS_POINT = 0
CLASS_PRIMITIVE = 2
TYPE_INTEGER = 1
PLUGIN_ID = "GeoCopyToPoints"
RULES_KNOB = "targetAttributes"
RESET_KNOB = "resetAttributes"
TABLE_CLASS = "TableView"
HEADERS = ["Enabled", "Attributes", "Apply To", "Apply Method"]
TAGS = ["Enabled", "Attributes", "ApplyTo", "ApplyMethod"]
DISPLAY_AS = (("full", 0), ("points", 1), ("box", 2), ("centroid", 3), ("hidden", 4))
PIVOT = (("origin", 0), ("centroid", 1))
SHOT_NAME = "m680-copy-to-points-table.png"

try:
    from PySide6.QtCore import QEvent, QMetaObject, QRect, Qt
    from PySide6.QtGui import QGuiApplication, QKeyEvent
    from PySide6.QtWidgets import QApplication, QComboBox, QLabel, QMainWindow, QLineEdit, QScrollArea, QTreeView

    import guitest as gt
    from guitest import check, finish, plugin_problem, report, require, run, section, widgets_of

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    def link(node, index, source):
        require(node.connectInput(index, source), "connect %s input %d to %s" % (node.getScriptName(), index, source.getScriptName()))

    source = make("GeoPrimitive")
    source.getParam("type").setValue(CUBE)
    target = make("GeoPrimitive")
    target.getParam("type").setValue(GRID)
    copy = make(PLUGIN_ID)
    link(copy, 0, source)
    link(copy, 1, target)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((source, target, copy, viewer)):
        node.setPosition(180 * i, 0)
    require(viewer.connectInput(0, copy), "view " + copy.getScriptName())

    rules = copy.getParam(RULES_KNOB)
    require(rules is not None, "%s has a %s knob" % (PLUGIN_ID, RULES_KNOB))
    reset = copy.getParam(RESET_KNOB)
    require(reset is not None, "%s has a %s knob" % (PLUGIN_ID, RESET_KNOB))

    def add_variant(node, attribute_class):
        """Makes node write an integer attribute variant = 0 of attribute_class."""
        node.getParam("attribute1Name").setValue("variant")
        node.getParam("attribute1Class").setValue(attribute_class)
        node.getParam("attribute1Type").setValue(TYPE_INTEGER)
        node.getParam("attribute1WriteValues").setValue(True)
        node.getParam("attribute1Value").setValue(0.)

    def decode(text):
        """The rows of a KnobTable value: one list of cell strings per row."""
        cells = []
        for m in re.finditer(r"<(%s)>(.*?)</\1>" % "|".join(TAGS), str(text), re.S):
            cells.append(m.group(2))
        width = len(TAGS)
        return [cells[i:i + width] for i in range(0, len(cells) - width + 1, width)]

    def encode(rows):
        return "".join("".join("<%s>%s</%s>" % (t, c, t) for t, c in zip(TAGS, row)) for row in rows)

    def graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for p in widgets_of("NodeSettingsPanel"):
            if not p.isVisible():
                continue
            for w in p.findChildren(QLineEdit) + p.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(p)
                except RuntimeError:
                    continue
        return None

    def table_view():
        p = panel_of(copy)
        if p is None:
            return None
        for w in p.findChildren(QTreeView):
            try:
                if gt.class_name(w) == TABLE_CLASS and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def widget_rows():
        """The table widget's rows as lists of cell text, or None when the widget is not up."""
        t = table_view()
        if t is None or t.model() is None:
            return None
        m = t.model()
        return [[str(m.index(r, c).data(Qt.DisplayRole)) for c in range(m.columnCount())] for r in range(m.rowCount())]

    def widget_headers():
        t = table_view()
        if t is None or t.model() is None:
            return None
        m = t.model()
        return [str(m.headerData(c, Qt.Horizontal, Qt.DisplayRole)) for c in range(m.columnCount())]

    def enlarge(p):
        for area in p.findChildren(QScrollArea):
            content = area.widget()
            if content is not None:
                area.setMinimumHeight(content.sizeHint().height() + 4)
        QApplication.processEvents()

    def panel_shot(name, p):
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(p.mapToGlobal(p.rect().topLeft()), p.size()).intersected(QRect(0, 0, screen.width(), screen.height()))
        path = os.path.join(gt.OUT, name)
        if screen.copy(rect).save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def is_default(rows):
        return (len(rows) == 1 and rows[0][0] == "on" and rows[0][1].startswith("*")
                and rows[0][2] == "points" and rows[0][3] == "copy")

    def scene_error():
        v = view()
        return str(v.property("natronSceneError") or "") if v is not None else None

    def undo_edit():
        win = [w for w in QApplication.topLevelWidgets() if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui"]
        if not win or win[0].menuBar() is None:
            return False
        for act in win[0].menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith("undo") and a.isEnabled():
                        a.trigger()
                        QApplication.processEvents()
                        return True
        return False

    def cooks(label):
        """Steps that wait for the scene to show the node's output and check the scene reports no error."""
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "%s: the output geometry is drawn (%r)" % (label, view().property("natronSceneError") if view() else None))
        check(scene_error() == "", "%s: no scene error (%r)" % (label, scene_error()))

    def steps():
        ok = yield ("until", lambda: graph_view() is not None and (viewer_ready()), STARTUP_TIMEOUT_S)
        require(ok, "the node graph and the viewer are up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the copies (%r)" % (view().property("natronSceneError") if view() else None,))

        section("panel")
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(copy, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(graph_view(), "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(copy) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % PLUGIN_ID)
        yield ("sleep", 800)
        enlarge(panel_of(copy))
        yield ("sleep", 300)
        ok = yield ("until", lambda: widget_rows() is not None, POLL_TIMEOUT_S)
        require(ok, "the panel shows the attribute rules table (a %s)" % TABLE_CLASS)

        check(widget_headers() == HEADERS, "the table's columns are %r (%r)" % (HEADERS, widget_headers()))
        rows = widget_rows()
        check(is_default(rows), "the table shows the default rule: enabled, every attribute, points, copy (%r)" % (rows,))
        check(is_default(decode(rules.getValue())), "the knob holds the default rule (%r)" % (rules.getValue(),))

        section("add row")
        rows = decode(rules.getValue())
        rows.append(["on", "Cd", "points", "multiply"])
        rules.setValue(encode(rows))
        ok = yield ("until", lambda: len(widget_rows() or []) == 2, POLL_TIMEOUT_S)
        check(ok, "the table widget shows the added row (%r)" % (widget_rows(),))
        shown = widget_rows() or []
        check(len(shown) == 2 and shown[1][1] == "Cd" and shown[1][3] == "multiply",
              "the new row reads Cd and multiply in the widget (%r)" % (shown,))
        stored = decode(rules.getValue())
        check(len(stored) == 2 and stored[1] == ["on", "Cd", "points", "multiply"], "the knob reads the new row back (%r)" % (stored,))
        yield from cooks("with the Cd multiply rule")
        panel_shot(SHOT_NAME, panel_of(copy))

        section("reset")
        reset.trigger()
        ok = yield ("until", lambda: len(widget_rows() or []) == 1, POLL_TIMEOUT_S)
        check(ok, "Reset Attributes brings the table back to one row (%r)" % (widget_rows(),))
        check(is_default(widget_rows() or []), "the table shows the default rule again (%r)" % (widget_rows(),))
        check(is_default(decode(rules.getValue())), "the knob holds the default rule again (%r)" % (rules.getValue(),))

        section("apply method editor")
        t = table_view()
        require(t is not None, "the table view is up")
        index = t.model().index(0, 3)
        t.edit(index)
        QApplication.processEvents()
        combos = [c for c in t.findChildren(QComboBox) if c.isVisible()]
        require(len(combos) == 1, "editing an Apply Method cell opens one combo box (%d)" % len(combos))
        combo = hold(combos[0])
        methods = [combo.itemText(i) for i in range(combo.count())]
        check(methods == ["copy", "multiply", "add", "subtract", "nothing"], "the editor offers the five methods (%r)" % (methods,))
        combo.setCurrentText("multiply")
        QApplication.sendEvent(combo, QKeyEvent(QEvent.KeyPress, Qt.Key_Return, Qt.NoModifier))
        QApplication.processEvents()
        ok = yield ("until", lambda: decode(rules.getValue())[0][3] == "multiply", POLL_TIMEOUT_S)
        check(ok, "committing the editor sets the knob to multiply (%r)" % (rules.getValue(),))
        check((widget_rows() or [[]])[0][3:] == ["multiply"], "the table shows multiply (%r)" % (widget_rows(),))
        check(undo_edit(), "an enabled Undo is in the Edit menu after the cell edit")
        ok = yield ("until", lambda: is_default(decode(rules.getValue())), POLL_TIMEOUT_S)
        check(ok, "one undo restores copy in the knob (%r)" % (rules.getValue(),))
        check(is_default(widget_rows() or []), "one undo restores copy in the table (%r)" % (widget_rows(),))

        section("pack and instance")
        copy.getParam("packAndInstance").setValue(True)
        check(copy.getParam("packAndInstance").getValue() is True, "Pack And Instance reads back on")
        for name, index in DISPLAY_AS:
            copy.getParam("displayAs").setValue(index)
            check(copy.getParam("displayAs").getValue() == index, "Display As %s reads back" % name)
            if name == "hidden":
                yield ("sleep", SETTLE_MS)
                ok = yield ("until", lambda: view() is not None and bool(view().property("natronSceneSynced")), POLL_TIMEOUT_S)
                check(ok, "Display As hidden: the scene view is synced")
                check(scene_error() == "", "Display As hidden: no scene error (%r)" % (scene_error(),))
            else:
                yield from cooks("Pack And Instance, Display As " + name)
        copy.getParam("displayAs").setValue(0)
        for name, index in PIVOT:
            copy.getParam("pivot").setValue(index)
            yield from cooks("Pack And Instance, Pivot " + name)

        section("pieces")
        copy.getParam("usePieceAttribute").setValue(True)
        copy.getParam("pieceAttribute").setValue("variant")
        check(copy.getParam("usePieceAttribute").getValue() is True, "Use Piece Attribute reads back on")
        check(copy.getParam("pieceAttribute").getValue() == "variant", "Piece Attribute reads back")
        ok = yield ("until", lambda: view() is not None and "variant" in str(view().property("natronSceneError") or ""), POLL_TIMEOUT_S)
        check(ok, "a Piece Attribute missing on the target gives an error in the scene view (%r)" % (view().property("natronSceneError") if view() else None,))

        piece_source = make("GeoAttribCreate")
        add_variant(piece_source, CLASS_PRIMITIVE)
        link(piece_source, 0, source)
        piece_target = make("GeoAttribCreate")
        add_variant(piece_target, CLASS_POINT)
        link(piece_target, 0, target)
        piece_source.setPosition(0, 110)
        piece_target.setPosition(180, 110)
        copy.disconnectInput(0)
        copy.disconnectInput(1)
        link(copy, 0, piece_source)
        link(copy, 1, piece_target)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "with variant on both inputs the scene view shows no error (%r)" % (view().property("natronSceneError") if view() else None,))
        yield from cooks("pieces with a variant attribute on both inputs")
        copy.getParam("packAndInstance").setValue(False)
        yield from cooks("pieces without Pack And Instance")

        gt.close_all_panels()
        finish()

    def viewer_ready():
        return gt.viewer_up() or view() is not None

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
