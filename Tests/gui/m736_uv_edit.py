"""Selecting and transforming UVs with the UV view's handle.

Graph: GeoPrimitive card (4 x 4 faces) into GeoUVProject (orthographic, so the card's uvs fill the 0..1
tile as a 4 x 4 lattice of quarter-unit squares) into GeoUVEdit into Viewer1, which stays in UV mode
with GeoUVEdit's settings panel open. The view exposes its selection and handle state as properties
and its picking as invokables; the edits themselves are read from GeoUVEdit's edits parameter, whose
text lists a (du, dv) offset per edited vertex number. Checks:
  - the view reports the GeoUVEdit it edits and the class of the uv attribute (vertex);
  - Vertices mode (Ctrl+Alt+5, UV view only): the 3D view picks points meanwhile and the tool bar's Vertices
    button is enabled and checked; a click on the card's corner picks its one vertex, a click inside
    the card the 4 corners sharing that uv; F9 goes back to points;
  - shared selection, switching views with Alt+V both ways: the centre point selected by pattern in
    the 3D view is the UV view's point selection, and picking vertices it is all 4 of its vertices;
    Grow Selection (Ctrl+Up) in the UV view grows the 3D selection too, each inner point taking its 4
    vertices; clearing, a click on the corner vertex, inverting and Ctrl+A in the UV view show in the
    3D view as no point, the corner point, every point but it and every point; the corner point
    selected in the 3D view is its one vertex in the UV view, and the vertex stays selected across a
    round trip; an edge clicked in the UV view is the 3D view's edge selection and stays after one;
  - Faces mode (pick mode Primitives): a box around the centres of the lower-left 2 x 2 faces selects
    exactly 4 faces, and the handle shows its translate, rotate and scale parts;
  - moving faces carries along every corner sharing a uv with theirs, so the layout stays continuous:
    the 4 faces move the 25 vertices at the 9 lattice points under them (their own 16 and the 9 of
    the neighbouring faces meeting them there);
  - a real mouse drag of the translate handle by a known pixel offset edits exactly those 25 vertices
    by the matching uv offset, and the uvs GeoUVEdit cooks are the original ones plus the offsets,
    every other vertex unchanged;
  - Islands mode (pick mode Objects): the card is still one island after the translation, so a click
    picks it whole and an added click on the translated faces adds nothing; a pivot set in the middle
    of the tile is reported, and a real drag of the rotate handle round that pivot turns every vertex
    by 90 degrees about it: the positions recovered from the added offsets, less the offsets made
    before, are the original lattice, corner by corner;
  - Edit > Undo takes back the rotation, restoring the edits text exactly, and a second undo takes
    back the translation, leaving no edits;
  - Tear Off (Shift+T, button uvTearOff in the viewer's top bar, after GeoUVEdit's name, not in
    the side tool bar): on vertex uvs it is available; on, the 4 faces move only
    their own 16 corners, a drag edits just those and says Tear Off, and Shift held at the press
    keeps them joined for that drag only; each drag is one undo;
  - Scale: E shows only the scale handles, the uniform one away from the pivot; its drag message
    shows the factor and edits the uvs, one undo restoring them; T and R show only the move and
    rotate handles, and Y cycles back to the combined handle.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m736-uv-edit-*.png) and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
QUIET_MS = 1500
STARTUP_TIMEOUT_S = 60.0
VIEW = "sceneViewControl"
SEGMENTS = 4
FACES = SEGMENTS * SEGMENTS
VERTICES = 4 * FACES
POINTS = (SEGMENTS + 1) * (SEGMENTS + 1)
# The card's middle point, inside the card however its points are ordered, so 4 faces meet there.
CENTRE_POINT = POINTS // 2
CENTRE_VERTICES = 4
ORTHOGRAPHIC = 0
SELECTED_FACES = 4
# The 3 x 3 lattice points under the selected faces, each with a vertex per card face meeting there.
CARRIED_VERTICES = 1 + 2 + 2 + 2 + 2 + 4 + 4 + 4 + 4
TRANSLATE_UV = (0.1, 0.05)
UV_TOLERANCE = 0.01
ROTATE_TOLERANCE = 0.03
DRAG_STEPS = 12
ARC_STEPS = 18
PICK_TIMEOUT_S = 10.0

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QMainWindow, QWidget

    import guitest as gt
    from guitest import check, class_name, finish, menu_of, plugin_problem, report, require, run, section, shot, widgets_of

    import NatronEngine

    _held = []

    def make(plugin, x, y, panel=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel)}
        node = app.createNode(plugin, -1, None, props)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    card = make("GeoPrimitive", 0, 0)
    param(card, "type").setValue(0)
    param(card, "cardRows").setValue(SEGMENTS)
    param(card, "cardColumns").setValue(SEGMENTS)
    project = make("GeoUVProject", 0, 120)
    require(project.connectInput(0, card), "connect GeoUVProject")
    param(project, "projection").setValue(ORTHOGRAPHIC)
    edit = make("GeoUVEdit", 0, 240, True)
    require(edit.connectInput(0, project), "connect GeoUVEdit")
    edits_knob = param(edit, "edits")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 380)

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def call(name, *args):
        v = view()
        require(v is not None, "the scene view is up for " + name)
        method = getattr(v, name)
        return method(*args)

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def control():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        top = tabs[0].findChild(QWidget, "sceneTopBar")
        if top is None:
            return None
        found = [w for w in top.findChildren(QWidget) if w.objectName() == VIEW]
        return hold(found[0]) if found else None

    def vertices_pick_button():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        found = [w for w in tabs[0].findChildren(QWidget) if w.objectName() == "uvPickVertices"]
        return hold(found[0]) if found else None

    def pick_view(text):
        c = control()
        menu = c.menu() if c is not None else None
        require(menu is not None, "the view control has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the view control's menu has %s" % text)

    def key(k, modifiers=Qt.NoModifier):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def uv_ready():
        return (prop("natronSceneUVMode") is True and prop("natronSceneViewMode") == "uv"
                and prop("natronSceneUVPending") is False)

    def panel_open():
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            try:
                if edit.getLabel() in [w.text() for w in panel.findChildren(QWidget) if hasattr(w, "text")]:
                    return True
            except RuntimeError:
                continue
        return False

    def mouse(kind, pos, button, buttons, modifiers=Qt.NoModifier):
        v = view()
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))),
                                              button, buttons, modifiers))

    def drag_path(points, modifiers=Qt.NoModifier, during=None):
        """Presses at the first point, moves through the rest and releases on the last; what during()
        returns just before the release is returned."""
        mouse(QEvent.MouseButtonPress, points[0], Qt.LeftButton, Qt.LeftButton, modifiers)
        QApplication.processEvents()
        for p in points[1:]:
            mouse(QEvent.MouseMove, p, Qt.NoButton, Qt.LeftButton, modifiers)
            QApplication.processEvents()
        seen = during() if during is not None else None
        mouse(QEvent.MouseButtonRelease, points[-1], Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()
        return seen

    def tool_button(name):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        found = [w for w in tabs[0].findChildren(QWidget) if w.objectName() == name]
        return hold(found[0]) if found else None

    def bar_of(w):
        """The object name of the viewer bar w sits in, or None."""
        while w is not None:
            if w.objectName() in ("sceneTopBar", "sceneToolBar"):
                return w.objectName()
            w = w.parentWidget()
        return None

    def uv_tools_name():
        found = tool_button("sceneUVToolOptionsNode")
        return str(found.text()) if found is not None else None

    def drag_handle_by(handle, du, dv, modifiers=Qt.NoModifier, during=None):
        """Drags the handle by a uv offset; what during() returns mid-drag, or None without the handle."""
        start = pixel_of(handle)
        if start is None:
            return None
        offset = to_pixel(du, dv) - to_pixel(0., 0.)
        path = [start + offset * (float(i) / DRAG_STEPS) for i in range(DRAG_STEPS + 1)]
        return drag_path(path, modifiers, during if during is not None else (lambda: True))

    def pixel_of(handle):
        got = call("uvHandlePixel", handle)
        return QPointF(float(got[0]), float(got[1])) if got and len(got) == 2 else None

    def to_pixel(u, v):
        got = call("uvToPixel", u, v)
        return QPointF(float(got[0]), float(got[1]))

    def decode(text):
        """The offsets of an edits text as {vertex number: (du, dv)}."""
        records = [r for r in str(text).split(";") if r.strip()]
        offsets = {}
        for record in records[2:]:
            n, du, dv = record.split()
            offsets[int(n)] = (float(du), float(dv))
        return offsets

    def edits_text():
        return str(edits_knob.getValue())

    def cooked_uvs():
        """The uvs the view edits on, by vertex number; None for a vertex of no polygon."""
        got = call("uvEditUVs") or []
        return [(float(e[0]), float(e[1])) if e and len(e) == 2 else None for e in got]

    def cooked_error(original, offsets):
        """The largest distance of a cooked uv from its original plus its offset, or None while the
        cooked uvs do not cover the vertices."""
        now = cooked_uvs()
        if len(now) != len(original) or len(now) != VERTICES or any(e is None for e in now):
            return None
        worst = 0.
        for n in range(VERTICES):
            du, dv = offsets.get(n, (0., 0.))
            worst = max(worst, abs(now[n][0] - original[n][0] - du), abs(now[n][1] - original[n][1] - dv))
        return worst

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

    def operation_buttons_enabled(enabled):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return False
        buttons = [tool_button(name) for name in ("sceneUVAlign", "sceneUVStraighten")]
        if any(b is None or bar_of(b) != "sceneTopBar" for b in buttons):
            return False
        return all((not b.isHidden() and b.isEnabled()) == enabled for b in buttons)

    def find_widget(cls, name):
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def select_by_pattern(pattern):
        key(Qt.Key_P, Qt.ShiftModifier)
        ok = yield ("until", lambda: find_widget(QLineEdit, "geoPatternField") is not None, PICK_TIMEOUT_S)
        require(ok, "Shift+P opens the pattern field")
        field = find_widget(QLineEdit, "geoPatternField")
        field.setText(pattern)
        QTest.keyClick(field, Qt.Key_Return)
        QApplication.processEvents()

    def geo_selection():
        return (str(prop("natronGeoPickMode", "")), str(prop("natronGeoSelection", "")), int(prop("natronGeoSelectionCount", 0)))

    def uv_selection():
        listed = prop("natronSceneUVSelection", []) or []
        return (str(prop("natronSceneUVSelectionType", "")),
                [[int(x) for x in e] if isinstance(e, (list, tuple)) else int(e) for e in listed])

    def toggle_view(to_uv):
        key(Qt.Key_V, Qt.AltModifier)
        if to_uv:
            ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        else:
            ok = yield ("until", lambda: prop("natronSceneUVMode") is False and prop("natronSceneViewMode") != "uv", PICK_TIMEOUT_S)
        yield settle()
        return ok

    def pick_mode(shortcut, name):
        key(shortcut)
        return ("until", lambda: prop("natronGeoPickMode") == name, PICK_TIMEOUT_S)

    def lattice_error(points):
        """The largest distance of the points to the lattice of quarter units, and whether each lattice
        point is met as often as the faces meeting there: 4 inside, 2 on an edge, 1 in a corner."""
        worst = 0.
        counts = {}
        for x, y in points:
            gx, gy = round(x * SEGMENTS), round(y * SEGMENTS)
            worst = max(worst, abs(x * SEGMENTS - gx) / SEGMENTS, abs(y * SEGMENTS - gy) / SEGMENTS)
            counts[(gx, gy)] = counts.get((gx, gy), 0) + 1
        expected = {}
        for gx in range(SEGMENTS + 1):
            for gy in range(SEGMENTS + 1):
                expected[(gx, gy)] = (1 if gx in (0, SEGMENTS) else 2) * (1 if gy in (0, SEGMENTS) else 2)
        return worst, counts == expected

    def steps():
        require(viewer.connectInput(0, edit), "connect the Viewer to GeoUVEdit")
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the geometry (%r)" % (prop("natronSceneError"),))
        yield settle()
        if not panel_open():
            app.selectNode(edit, True)
            graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
            if graphs:
                hold(graphs[0])
                QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", panel_open, POLL_TIMEOUT_S)
        require(ok, "GeoUVEdit's settings panel is open")
        pick_view("UV View")
        yield ("sleep", QUIET_MS)
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        require(ok, "the UV view reads the layout (%r)" % (prop("natronSceneUVPending"),))
        yield settle()
        key(Qt.Key_F)
        yield settle()
        yield settle()

        section("Edited node")
        ok = yield ("until", lambda: prop("natronSceneUVEditNode") == edit.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "the view names the node it edits (%r, expected %r)" % (prop("natronSceneUVEditNode"), edit.getScriptName()))
        check(prop("natronSceneUVEditClass") == "vertex", "the uv attribute is on vertices (%r)" % (prop("natronSceneUVEditClass"),))
        initial = edits_text()
        check(not decode(initial), "no edits are held to begin with (%r)" % (initial,))

        section("Vertices")
        key(Qt.Key_5, Qt.ControlModifier | Qt.AltModifier)
        ok = yield ("until", lambda: bool(prop("natronSceneUVPickVertices")), PICK_TIMEOUT_S)
        check(ok, "Ctrl+Alt+5 picks vertices in the UV view (%r)" % (prop("natronSceneUVPickVertices"),))
        check(prop("natronGeoPickMode") == "points", "the 3D view picks points meanwhile (%r)" % (prop("natronGeoPickMode"),))
        vertices_button = vertices_pick_button()
        check(vertices_button is not None and vertices_button.isEnabled() and vertices_button.isChecked(),
              "the tool bar's Vertices button is enabled and checked in the UV view")
        check(call("uvSelectAt", 0.0, 0.0, "replace"), "the click is taken by the edited node")
        yield settle()
        check(prop("natronSceneUVSelectionType") == "vertices", "the selection is of vertices (%r)" % (prop("natronSceneUVSelectionType"),))
        check(int(prop("natronSceneUVSelectionCount", 0)) == 1 and int(prop("natronSceneUVMovedCount", 0)) == 1,
              "a click on the card's corner selects and moves its single vertex (%r, %r)"
              % (prop("natronSceneUVSelection"), prop("natronSceneUVMovedCount")))
        check(call("uvSelectAt", 0.25, 0.25, "replace"), "the second click is taken by the edited node")
        yield settle()
        check(int(prop("natronSceneUVSelectionCount", 0)) == 4 and int(prop("natronSceneUVMovedCount", 0)) == 4,
              "a click inside the continuous card selects the 4 corners sharing that uv (%r, %r)"
              % (prop("natronSceneUVSelection"), prop("natronSceneUVMovedCount")))
        check(call("uvClearSelection"), "the selection is cleared")
        ok = yield pick_mode(Qt.Key_F9, "points")
        ok = ok and (yield ("until", lambda: not prop("natronSceneUVPickVertices"), PICK_TIMEOUT_S))
        check(ok, "F9 leaves vertices for points (%r)" % (prop("natronSceneUVPickVertices"),))
        check(vertices_button is not None and not vertices_button.isChecked(), "the tool bar's Vertices button is unchecked")
        yield settle()

        section("Shared selection")
        ok = yield from toggle_view(False)
        check(ok, "Alt+V switches the UV view to the 3D view (%r, %r)" % (prop("natronSceneViewMode"), prop("natronSceneUVMode")))
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the card again")
        yield from select_by_pattern(str(CENTRE_POINT))
        ok = yield ("until", lambda: geo_selection() == ("points", str(CENTRE_POINT), 1), PICK_TIMEOUT_S)
        check(ok, "the 3D view selects point %d by pattern (%r)" % (CENTRE_POINT, geo_selection()))
        ok = yield from toggle_view(True)
        check(ok, "Alt+V switches the 3D view back to the UV view (%r, %r)" % (prop("natronSceneViewMode"), prop("natronSceneUVPending")))
        ok = yield ("until", lambda: uv_selection() == ("points", [CENTRE_POINT]), PICK_TIMEOUT_S)
        check(ok, "the UV view selects the point picked in the 3D view (%r)" % (uv_selection(),))
        key(Qt.Key_5, Qt.ControlModifier | Qt.AltModifier)
        ok = yield ("until", lambda: uv_selection()[0] == "vertices" and len(uv_selection()[1]) == CENTRE_VERTICES, PICK_TIMEOUT_S)
        check(ok, "picking vertices, the point picked in the 3D view selects all its %d vertices (%r)" % (CENTRE_VERTICES, uv_selection()))
        check(geo_selection() == ("points", str(CENTRE_POINT), 1), "the 3D selection is still the one point (%r)" % (geo_selection(),))
        key(Qt.Key_Up, Qt.ControlModifier)
        ok = yield ("until", lambda: (geo_selection()[2] > 1 and uv_selection()[0] == "vertices"
                                      and len(uv_selection()[1]) == CENTRE_VERTICES * geo_selection()[2]), PICK_TIMEOUT_S)
        check(ok, "Grow Selection in the UV view grows the shared selection, each inner point taking its %d vertices (%r, %r)"
              % (CENTRE_VERTICES, geo_selection(), uv_selection()))
        check(call("uvClearSelection"), "the UV selection is cleared")
        ok = yield ("until", lambda: geo_selection()[2] == 0, PICK_TIMEOUT_S)
        check(ok, "clearing in the UV view clears the 3D selection (%r)" % (geo_selection(),))
        check(call("uvSelectAt", 0.0, 0.0, "replace"), "the corner click is taken by the edited node")
        yield settle()
        corner = uv_selection()
        check(corner[0] == "vertices" and len(corner[1]) == 1, "the corner click selects one vertex (%r)" % (corner,))
        ok = yield from toggle_view(False)
        check(ok, "Alt+V switches to the 3D view with a vertex selected")
        ok = yield ("until", lambda: geo_selection()[0] == "points" and geo_selection()[1] != "" and geo_selection()[2] == 1, PICK_TIMEOUT_S)
        check(ok, "the 3D view shows the vertex picked in the UV view as its point (%r)" % (geo_selection(),))
        corner_point = geo_selection()[1]
        ok = yield from toggle_view(True)
        check(ok, "Alt+V switches back to the UV view")
        ok = yield ("until", lambda: uv_selection() == corner, PICK_TIMEOUT_S)
        check(ok, "back in the UV view the same vertex is selected (%r, expected %r)" % (uv_selection(), corner))
        check(call("uvInvertSelection"), "the UV selection is inverted")
        ok = yield ("until", lambda: len(uv_selection()[1]) == VERTICES - 1, PICK_TIMEOUT_S)
        check(ok, "inverting in the UV view selects the other %d vertices (%r)" % (VERTICES - 1, len(uv_selection()[1])))
        ok = yield ("until", lambda: geo_selection()[2] == POINTS - 1, PICK_TIMEOUT_S)
        check(ok, "the 3D selection is every point but the corner's (%r)" % (geo_selection(),))
        key(Qt.Key_A, Qt.ControlModifier)
        ok = yield ("until", lambda: len(uv_selection()[1]) == VERTICES and geo_selection()[2] == POINTS, PICK_TIMEOUT_S)
        check(ok, "Ctrl+A in the UV view selects every vertex and every 3D point (%r, %r)" % (len(uv_selection()[1]), geo_selection()))
        ok = yield from toggle_view(False)
        check(ok, "Alt+V switches to the 3D view with everything selected")
        yield from select_by_pattern(corner_point)
        ok = yield ("until", lambda: geo_selection() == ("points", corner_point, 1), PICK_TIMEOUT_S)
        check(ok, "the 3D view selects the corner point by pattern (%r)" % (geo_selection(),))
        ok = yield from toggle_view(True)
        check(ok, "Alt+V switches back to the UV view")
        ok = yield ("until", lambda: uv_selection() == corner, PICK_TIMEOUT_S)
        check(ok, "the corner point picked in the 3D view selects its one vertex in the UV view (%r, expected %r)" % (uv_selection(), corner))
        ok = yield pick_mode(Qt.Key_F10, "edges")
        check(ok, "F10 picks edges (%r)" % (prop("natronGeoPickMode"),))
        check(call("uvSelectAt", 0.5 / SEGMENTS, 0.0, "replace"), "the edge click is taken by the edited node")
        yield settle()
        edge = uv_selection()
        check(edge[0] == "edges" and len(edge[1]) == 1, "the click selects one edge (%r)" % (edge,))
        ok = yield ("until", lambda: geo_selection()[0] == "edges" and geo_selection()[2] == 1, PICK_TIMEOUT_S)
        check(ok, "the 3D selection is that edge (%r)" % (geo_selection(),))
        ok = yield from toggle_view(False)
        check(ok, "Alt+V switches to the 3D view with an edge selected")
        check(geo_selection()[0] == "edges" and geo_selection()[2] == 1, "the 3D view shows the edge (%r)" % (geo_selection(),))
        ok = yield from toggle_view(True)
        check(ok, "Alt+V switches back to the UV view")
        ok = yield ("until", lambda: uv_selection() == edge, PICK_TIMEOUT_S)
        check(ok, "the UV view still selects the edge (%r, expected %r)" % (uv_selection(), edge))
        check(call("uvClearSelection"), "the selection is cleared")
        ok = yield pick_mode(Qt.Key_F9, "points")
        check(ok, "F9 goes back to points (%r)" % (prop("natronGeoPickMode"),))
        yield settle()

        section("Faces")
        ok = yield pick_mode(Qt.Key_F11, "primitives")
        check(ok, "F11 picks primitives (%r)" % (prop("natronGeoPickMode"),))
        check(call("uvSelectBox", 0.02, 0.02, 0.48, 0.48, "replace"), "the box select is taken by the edited node")
        yield settle()
        check(prop("natronSceneUVSelectionType") == "faces", "the selection is of faces (%r)" % (prop("natronSceneUVSelectionType"),))
        check(int(prop("natronSceneUVSelectionCount", 0)) == SELECTED_FACES,
              "the box selects %d faces (%r)" % (SELECTED_FACES, prop("natronSceneUVSelection")))
        check(int(prop("natronSceneUVMovedCount", 0)) == CARRIED_VERTICES,
              "the selected faces move the %d vertices sharing their uvs (%r)" % (CARRIED_VERTICES, prop("natronSceneUVMovedCount")))
        check(prop("natronSceneUVHandleVisible") is True, "the handle is shown on the selection")
        handles = [str(h) for h in prop("natronSceneUVHandles", [])]
        check(all(h in handles for h in ("translate", "rotate", "scale")), "the handle offers translate, rotate and scale (%r)" % (handles,))
        shot("m736-uv-edit-select.png")

        section("Translate")
        original_uvs = cooked_uvs()
        check(len(original_uvs) == VERTICES and all(e is not None for e in original_uvs),
              "the view reads a uv for every one of the %d vertices (%d)" % (VERTICES, len(original_uvs)))
        start = pixel_of("translate")
        check(start is not None, "the translate handle has a pixel")
        require(start is not None, "translate handle pixel")
        pivot = prop("natronSceneUVHandlePivot")
        pivot_uv = (float(pivot[0]), float(pivot[1]))
        base = to_pixel(*pivot_uv)
        target = to_pixel(pivot_uv[0] + TRANSLATE_UV[0], pivot_uv[1] + TRANSLATE_UV[1])
        offset = target - base
        path = [start + offset * (float(i) / DRAG_STEPS) for i in range(DRAG_STEPS + 1)]
        drag_path(path)
        yield settle()
        after_translate = edits_text()
        offsets = decode(after_translate)
        check(len(offsets) == CARRIED_VERTICES, "exactly %d vertices are edited (%d)" % (CARRIED_VERTICES, len(offsets)))
        check(all(0 <= n < VERTICES for n in offsets), "the edited vertex numbers exist (%r)" % (sorted(offsets),))
        faces_hit = sorted(set(n // 4 for n in offsets))
        whole = [f for f in faces_hit if sum(1 for n in offsets if n // 4 == f) == 4]
        check(len(whole) == SELECTED_FACES, "the edited vertices take %d faces whole (%r)" % (SELECTED_FACES, whole))
        if len(original_uvs) == VERTICES and all(e is not None for e in original_uvs):
            spots = set()
            for n in offsets:
                spots.add((round(original_uvs[n][0] * SEGMENTS), round(original_uvs[n][1] * SEGMENTS)))
            check(spots == set((x, y) for x in range(3) for y in range(3)),
                  "the edited vertices are those at the 9 lattice points under the faces (%r)" % (sorted(spots),))
            def cooked_moved():
                worst = cooked_error(original_uvs, offsets)
                return worst is not None and worst <= UV_TOLERANCE
            ok = yield ("until", cooked_moved, POLL_TIMEOUT_S)
            check(ok, "the cooked uvs are the original ones plus the offsets, the rest unchanged (worst error %r)"
                  % (cooked_error(original_uvs, offsets),))
        worst = max([max(abs(du - TRANSLATE_UV[0]), abs(dv - TRANSLATE_UV[1])) for du, dv in offsets.values()] or [1.])
        check(worst <= UV_TOLERANCE, "every edited vertex moved by (%.3f, %.3f) (worst error %.4f)" % (TRANSLATE_UV[0], TRANSLATE_UV[1], worst))
        check(prop("natronSceneUVHandleDragging") in ("", None), "the drag has ended (%r)" % (prop("natronSceneUVHandleDragging"),))
        check(int(prop("natronSceneUVSelectionCount", 0)) == SELECTED_FACES, "the selection is kept (%r)" % (prop("natronSceneUVSelectionCount"),))
        shot("m736-uv-edit-translate.png")

        section("Rotate")
        ok = yield pick_mode(Qt.Key_F8, "objects")
        check(ok, "F8 picks objects, which are islands in the UV view (%r)" % (prop("natronGeoPickMode"),))
        check(call("uvClearSelection"), "the selection is cleared")
        check(call("uvSelectAt", 0.9, 0.9, "replace"), "the click select is taken by the edited node")
        yield settle()
        check(prop("natronSceneUVSelectionType") == "islands", "the selection is of islands (%r)" % (prop("natronSceneUVSelectionType"),))
        check(int(prop("natronSceneUVSelectionCount", 0)) == 1, "the click selects the one island (%r)" % (prop("natronSceneUVSelection"),))
        check(int(prop("natronSceneUVMovedCount", 0)) == VERTICES,
              "the translation kept the card one island, which moves all %d vertices (%r)" % (VERTICES, prop("natronSceneUVMovedCount")))
        check(call("uvSelectAt", 0.3, 0.3, "add"), "the added click select is taken by the edited node")
        yield settle()
        check(int(prop("natronSceneUVSelectionCount", 0)) == 1, "the translated faces are of the island already selected (%r)" % (prop("natronSceneUVSelection"),))
        check(int(prop("natronSceneUVMovedCount", 0)) == VERTICES,
              "the island moves all %d vertices (%r)" % (VERTICES, prop("natronSceneUVMovedCount")))
        check(call("setUVPivot", 0.5, 0.5), "the pivot is placed")
        yield settle()
        placed = prop("natronSceneUVHandlePivot")
        check(prop("natronSceneUVHandlePivotSet") is True and placed and abs(float(placed[0]) - 0.5) < 1e-6 and abs(float(placed[1]) - 0.5) < 1e-6,
              "the handle's pivot is the one placed (%r)" % (placed,))
        before_rotate = edits_text()
        before = decode(before_rotate)
        grip = pixel_of("rotate")
        check(grip is not None, "the rotate handle has a pixel")
        require(grip is not None, "rotate handle pixel")
        centre = to_pixel(0.5, 0.5)
        radius = grip - centre
        arc = []
        for i in range(ARC_STEPS + 1):
            a = math.radians(90. * i / ARC_STEPS)
            arc.append(QPointF(centre.x() + radius.x() * math.cos(a) - radius.y() * math.sin(a),
                               centre.y() + radius.x() * math.sin(a) + radius.y() * math.cos(a)))
        drag_path(arc)
        yield settle()
        after_rotate = edits_text()
        after = decode(after_rotate)
        check(after_rotate != before_rotate, "the rotation changes the edits")
        best = None
        for sign in (1., -1.):
            recovered = []
            for n in range(VERTICES):
                a = after.get(n, (0., 0.))
                b = before.get(n, (0., 0.))
                dx, dy = a[0] - b[0], a[1] - b[1]
                qx = 0.5 * (-dx + sign * dy)
                qy = 0.5 * (-sign * dx - dy)
                recovered.append((0.5 + qx - b[0], 0.5 + qy - b[1]))
            worst, covers = lattice_error(recovered)
            if best is None or worst < best[0]:
                best = (worst, covers, sign)
        report("NOTE rotation sense %+d, worst lattice error %.4f" % (int(best[2]), best[0]))
        check(best[0] <= ROTATE_TOLERANCE,
              "the island turned 90 degrees about the pivot: every vertex's original position is on the lattice (worst error %.4f)" % best[0])
        check(best[1], "the original positions meet every lattice point as often as the faces there")
        shot("m736-uv-edit-rotate.png")

        section("Undo")
        check(edit_undo(), "Edit > Undo is available after the rotation")
        ok = yield ("until", lambda: edits_text() == before_rotate, POLL_TIMEOUT_S)
        check(ok, "one undo restores the edits from before the rotation")
        check(edit_undo(), "Edit > Undo is available after the translation")
        ok = yield ("until", lambda: edits_text() == initial, POLL_TIMEOUT_S)
        check(ok, "a second undo restores the edits from before the translation (%r)" % (edits_text(),))

        section("Tear Off")
        ok = yield pick_mode(Qt.Key_F11, "primitives")
        check(ok, "F11 picks primitives again (%r)" % (prop("natronGeoPickMode"),))
        check(call("uvClearSelection"), "the selection is cleared")
        check(call("uvSelectBox", 0.02, 0.02, 0.48, 0.48, "replace"), "the box select is taken by the edited node")
        yield settle()
        tear_button = tool_button("uvTearOff")
        check(tear_button is not None and tear_button.isEnabled() and not tear_button.isChecked(),
              "the Tear Off button is enabled and unchecked on vertex uvs")
        check(tear_button is not None and tear_button.isVisible() and bar_of(tear_button) == "sceneTopBar",
              "Tear Off is shown in the top bar, not the side tool bar (%r)" % (bar_of(tear_button),))
        check(uv_tools_name() == edit.getLabel(), "the top bar names GeoUVEdit before Tear Off (%r)" % (uv_tools_name(),))
        check(prop("natronSceneUVTearOffAvailable") is True and prop("natronSceneUVTearOff") is False,
              "tear off can be used and starts off (%r, %r)" % (prop("natronSceneUVTearOffAvailable"), prop("natronSceneUVTearOff")))
        check(int(prop("natronSceneUVMovedCount", 0)) == CARRIED_VERTICES,
              "without tear off the faces carry the %d vertices sharing their uvs (%r)" % (CARRIED_VERTICES, prop("natronSceneUVMovedCount")))
        key(Qt.Key_T, Qt.ShiftModifier)
        ok = yield ("until", lambda: prop("natronSceneUVTearOff") is True, PICK_TIMEOUT_S)
        check(ok, "Shift+T turns tear off on (%r)" % (prop("natronSceneUVTearOff"),))
        check(tear_button is not None and tear_button.isChecked(), "the Tear Off button shows it on")
        torn = SELECTED_FACES * 4
        check(int(prop("natronSceneUVMovedCount", 0)) == torn,
              "with tear off the faces move only their own %d corners (%r)" % (torn, prop("natronSceneUVMovedCount")))
        before_tear = edits_text()
        seen = drag_handle_by("translate", 0.1, 0.0, during=lambda: (prop("natronSceneUVHandleTearOff"), str(prop("natronSceneTransformMessage", ""))))
        check(seen is not None and seen[0] is True and "Tear Off" in seen[1],
              "the drag tears the faces off and says so (%r)" % (seen,))
        yield settle()
        torn_offsets = decode(edits_text())
        check(len(torn_offsets) == torn and len(set(n // 4 for n in torn_offsets)) == SELECTED_FACES,
              "the torn drag edits only the %d corners of the %d faces (%d)" % (torn, SELECTED_FACES, len(torn_offsets)))
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        yield settle()
        shot("m736-uv-edit-tear-off.png")
        check(edit_undo(), "Edit > Undo is available after the torn drag")
        ok = yield ("until", lambda: edits_text() == before_tear, POLL_TIMEOUT_S)
        check(ok, "undo takes the torn drag back")
        # The Edits text is back at once, the view's layout only after the next cook; until then the
        # torn faces share no corners. Tear Off off only counts the 25 again on the restored layout.
        key(Qt.Key_T, Qt.ShiftModifier)
        ok = yield ("until", lambda: prop("natronSceneUVTearOff") is False
                    and int(prop("natronSceneUVMovedCount", 0)) == CARRIED_VERTICES, POLL_TIMEOUT_S)
        check(ok, "after the undo the faces carry the %d shared vertices again (%r)" % (CARRIED_VERTICES, prop("natronSceneUVMovedCount")))
        key(Qt.Key_T, Qt.ShiftModifier)
        ok = yield ("until", lambda: prop("natronSceneUVTearOff") is True and int(prop("natronSceneUVMovedCount", 0)) == torn, PICK_TIMEOUT_S)
        check(ok, "tear off is on again (%r)" % (prop("natronSceneUVMovedCount"),))
        seen = drag_handle_by("translate", 0.1, 0.0, Qt.ShiftModifier, lambda: prop("natronSceneUVHandleTearOff"))
        check(seen is False, "holding Shift at the press keeps the faces joined for that drag (%r)" % (seen,))
        yield settle()
        joined = decode(edits_text())
        check(len(joined) == CARRIED_VERTICES, "the Shift drag carries the %d shared vertices (%d)" % (CARRIED_VERTICES, len(joined)))
        check(prop("natronSceneUVTearOff") is True, "the toggle itself stays on after the Shift drag")
        check(edit_undo(), "Edit > Undo is available after the Shift drag")
        ok = yield ("until", lambda: edits_text() == before_tear, POLL_TIMEOUT_S)
        check(ok, "undo takes the Shift drag back")
        key(Qt.Key_T, Qt.ShiftModifier)
        ok = yield ("until", lambda: prop("natronSceneUVTearOff") is False, PICK_TIMEOUT_S)
        check(ok, "Shift+T turns tear off off again (%r)" % (prop("natronSceneUVTearOff"),))

        section("Scale")
        key(Qt.Key_E)
        ok = yield ("until", lambda: sorted(str(h) for h in prop("natronSceneUVHandles", [])) == ["scale", "scaleU", "scaleV"], PICK_TIMEOUT_S)
        check(ok, "E shows only the scale handles (%r)" % (prop("natronSceneUVHandles"),))
        uniform = pixel_of("scale")
        mover = to_pixel(*[float(c) for c in prop("natronSceneUVHandlePivot", [0., 0.])])
        check(uniform is not None and math.hypot(uniform.x() - mover.x(), uniform.y() - mover.y()) > 10.,
              "the uniform scale handle sits away from the pivot (%r)" % (uniform,))
        before_scale = edits_text()
        message = drag_handle_by("scale", 0.1, 0.1, during=lambda: str(prop("natronSceneTransformMessage", "")))
        check(message is not None and message.startswith("Scale x"), "the drag message shows the scale factor (%r)" % (message,))
        yield settle()
        check(edits_text() != before_scale, "the uniform scale edits the uvs")
        shot("m736-uv-edit-scale.png")
        check(edit_undo(), "Edit > Undo is available after the scale")
        ok = yield ("until", lambda: edits_text() == before_scale, POLL_TIMEOUT_S)
        check(ok, "undo takes the scale back")
        key(Qt.Key_T)
        ok = yield ("until", lambda: sorted(str(h) for h in prop("natronSceneUVHandles", [])) == ["translate", "translateU", "translateV"], PICK_TIMEOUT_S)
        check(ok, "T shows only the move handles (%r)" % (prop("natronSceneUVHandles"),))
        key(Qt.Key_R)
        ok = yield ("until", lambda: [str(h) for h in prop("natronSceneUVHandles", [])] == ["rotate"], PICK_TIMEOUT_S)
        check(ok, "R shows only the rotate handle (%r)" % (prop("natronSceneUVHandles"),))
        key(Qt.Key_Y)
        key(Qt.Key_Y)
        ok = yield ("until", lambda: len(prop("natronSceneUVHandles", [])) == len(handles), PICK_TIMEOUT_S)
        check(ok, "Y cycles back to the combined handle (%r)" % (prop("natronSceneUVHandles"),))

        section("Unrelated tool panel")
        other = make("GeoUVFlatten", 300, 120, True)
        require(other.connectInput(0, card), "connect the unrelated GeoUVFlatten")
        yield settle()
        yield settle()
        ok = yield ("until", lambda: prop("natronSceneUVEditNode") == edit.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "a later panel of a GeoUVFlatten in another branch leaves the view editing GeoUVEdit (%r)"
              % (prop("natronSceneUVEditNode"),))
        ok = yield ("until", lambda: operation_buttons_enabled(True), POLL_TIMEOUT_S)
        check(ok, "Align and Straighten stay enabled")
        check(call("uvSelectAt", 0.25, 0.25, "replace"), "a click is still taken by GeoUVEdit")

        section("Panel open, view not fed")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, project), "view GeoUVProject, upstream of GeoUVEdit")
        ok = yield ("until", lambda: prop("natronSceneUVEditNode") == "" and prop("natronSceneUVPending") is False, POLL_TIMEOUT_S)
        check(ok, "the view does not edit a GeoUVEdit it does not show (%r)" % (prop("natronSceneUVEditNode"),))
        ok = yield ("until", lambda: operation_buttons_enabled(False), POLL_TIMEOUT_S)
        check(ok, "Align and Straighten are disabled while GeoUVEdit's uvs are not shown")
        centre = QPointF(view().width() / 2., view().height() / 2.)
        mouse(QEvent.MouseButtonPress, centre, Qt.LeftButton, Qt.LeftButton)
        mouse(QEvent.MouseButtonRelease, centre, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        message = str(prop("natronSceneTransformMessage", ""))
        check("not upstream" in message, "a click says why it edits nothing (%r)" % (message,))
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, edit), "view GeoUVEdit again")
        ok = yield ("until", lambda: prop("natronSceneUVEditNode") == edit.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "editing resumes once GeoUVEdit is viewed again (%r)" % (prop("natronSceneUVEditNode"),))

        section("Tool's UV Attribute")
        project2 = make("GeoUVProject", 0, 180)
        require(project2.connectInput(0, project), "connect the second GeoUVProject")
        param(project2, "UVAttribute").setValue("uv2")
        param(project2, "projection").setValue(ORTHOGRAPHIC)
        edit.disconnectInput(0)
        require(edit.connectInput(0, project2), "feed GeoUVEdit both uv attributes")
        choice = param(edit, "UVAttribute")

        def chose_uv2():
            try:
                choice.setValue("uv2")
            except Exception:
                return False
            return str(choice.getOption(choice.getValue())) == "uv2"
        ok = yield ("until", chose_uv2, POLL_TIMEOUT_S)
        require(ok, "GeoUVEdit's UV Attribute lists uv2 once it cooks")
        ok = yield ("until", lambda: (prop("natronSceneUVAttribute") == "uv2" and prop("natronSceneUVPending") is False
                                      and prop("natronSceneUVEditNode") == edit.getScriptName()), POLL_TIMEOUT_S)
        check(ok, "the view draws the attribute GeoUVEdit edits (%r, %r)"
              % (prop("natronSceneUVAttribute"), prop("natronSceneUVEditNode")))
        tabs = widgets_of("ViewerTab")
        menu_button = hold(tabs[0].findChild(QWidget, "sceneUVAttribute")) if tabs else None
        menu = menu_button.menu() if menu_button is not None else None
        require(menu is not None, "the UV Attribute button has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        entries = [a for a in menu.actions() if a.text().replace("&", "") in ("uv", "uv2")]
        check(any(a.text().startswith("Set by") for a in menu.actions()) and entries and not any(a.isEnabled() for a in entries),
              "the UV Attribute menu says GeoUVEdit sets it and offers no other choice")
        check(any(a.isChecked() and a.text().replace("&", "") == "uv2" for a in entries), "uv2 is checked in the menu")
        choice.setValue("uv")
        ok = yield ("until", lambda: prop("natronSceneUVAttribute") == "uv" and prop("natronSceneUVPending") is False, POLL_TIMEOUT_S)
        check(ok, "the view follows GeoUVEdit back to uv (%r)" % (prop("natronSceneUVAttribute"),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
