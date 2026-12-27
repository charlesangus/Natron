"""Cutting and sewing seams of GeoUVFlatten from the scene viewer.

Graph: GeoPrimitive card (4 x 4 faces) into GeoUVFlatten (settings panel open) into Viewer1, which
goes to UV mode. The view lists the seams of the Seams parameter as natronSceneUVSeams and the edges
picked by the tool as natronSceneUVSeamPicked, both as point-number pairs. Checks:
  - with GeoUVFlatten's panel open the Cut and Sew tools are offered in the viewer's top bar, not the
    side tool bar, after GeoUVFlatten's name,
    Quick Selection is on and Seams is empty;
  - Cut with Quick Selection: one pick on an inner edge of the card writes it to Seams at once, as one
    undo step, and the UV view shows it as a seam;
  - Edit > Undo takes the cut back, leaving Seams empty;
  - Sew with Quick Selection: after a cut, a pick on that edge's uvs on either side of the split sews it,
    leaving Seams empty, undo brings the seam back, and sewing it by its point pair empties Seams;
  - Quick Selection off: a pick only selects the edge, Seams unchanged; the edge is the 3D view's edge
    selection and stays picked across a round trip to the 3D view and back with Alt+V; Enter applies
    the tool in one undo step.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (f46-uv-seams-*.png) and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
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
# How far toward its face's centre a side of the split is picked, as a fraction of the way there.
SIDE_NUDGE = 0.02
# Face 5 of the 4 x 4 card is inside it, so each of its edges is shared with another face.
INNER_FACE = 5

try:
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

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
    flatten = make("GeoUVFlatten", 0, 140, True)
    require(flatten.connectInput(0, card), "connect GeoUVFlatten")
    param(flatten, "enablePins").setValue(True)
    seams_knob = param(flatten, "seams")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 280)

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
                if flatten.getLabel() in [w.text() for w in panel.findChildren(QWidget) if hasattr(w, "text")]:
                    return True
            except RuntimeError:
                continue
        return False

    def vertex_uvs():
        flat = call("uvPinVertexUVs")
        out = []
        for i in range(0, len(flat) - 1, 2):
            u, v = flat[i], flat[i + 1]
            out.append(None if u is None or v is None else (float(u), float(v)))
        return out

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

    def seams_text():
        return str(seams_knob.getValue())

    def seams():
        return sorted(tuple(sorted(int(p) for p in e)) for e in prop("natronSceneUVSeams", []))

    def picked():
        return sorted(tuple(sorted(int(p) for p in e)) for e in prop("natronSceneUVSeamPicked", []))

    def edge_middle(a, b):
        """The uv halfway along the edge from vertex a to vertex b, None while the uvs are not read."""
        uvs = vertex_uvs()
        if max(a, b) >= len(uvs) or uvs[a] is None or uvs[b] is None:
            return None
        return ((uvs[a][0] + uvs[b][0]) * 0.5, (uvs[a][1] + uvs[b][1]) * 0.5)

    def wait_seams(count):
        return ("until", lambda: len(seams()) == count and prop("natronSceneUVPending") is False, POLL_TIMEOUT_S)

    def steps():
        require(viewer.connectInput(0, flatten), "connect the Viewer to GeoUVFlatten")
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the geometry (%r)" % (prop("natronSceneError"),))
        yield settle()
        if not panel_open():
            app.selectNode(flatten, True)
            graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
            if graphs:
                hold(graphs[0])
                QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", panel_open, POLL_TIMEOUT_S)
        require(ok, "GeoUVFlatten's settings panel is open")
        pick_view("UV View")
        yield ("sleep", QUIET_MS)
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        require(ok, "the UV view reads the layout (%r)" % (prop("natronSceneUVPending"),))
        yield settle()
        key(Qt.Key_F)
        yield settle()

        section("Tools")
        ok = yield ("until", lambda: bool(call("isUVSeamToolAvailable")), POLL_TIMEOUT_S)
        check(ok, "the seam tools are available with GeoUVFlatten's panel open")
        cut_button = tool_button("uvSeamCut")
        sew_button = tool_button("uvSeamSew")
        check(cut_button is not None and cut_button.isVisible() and cut_button.isEnabled(), "the top bar shows Cut")
        check(sew_button is not None and sew_button.isVisible() and sew_button.isEnabled(), "the top bar shows Sew")
        check(bar_of(cut_button) == "sceneTopBar" and bar_of(sew_button) == "sceneTopBar",
              "Cut and Sew are in the top bar, not the side tool bar (%r, %r)" % (bar_of(cut_button), bar_of(sew_button)))
        tools_name = tool_button("sceneUVToolOptionsNode")
        check(tools_name is not None and tools_name.isVisible() and str(tools_name.text()) == flatten.getLabel(),
              "the top bar names GeoUVFlatten before Cut and Sew (%r)" % (tools_name.text() if tools_name is not None else None,))
        check(prop("natronSceneUVSeamQuick") is True, "Quick Selection is on to begin with (%r)" % (prop("natronSceneUVSeamQuick"),))
        initial = seams_text()
        check(initial == "", "Seams is empty to begin with (%r)" % (initial,))
        a, b = 4 * INNER_FACE, 4 * INNER_FACE + 1
        ok = yield ("until", lambda: edge_middle(a, b) is not None, POLL_TIMEOUT_S)
        require(ok, "the vertex uvs are read")
        middle = edge_middle(a, b)

        section("Cut")
        call("setUVSeamTool", "cut")
        yield settle()
        check(prop("natronSceneUVSeamTool") == "cut" and prop("natronSceneUVSeamNode") == flatten.getScriptName(),
              "Cut is the tool and acts on GeoUVFlatten (%r, %r)" % (prop("natronSceneUVSeamTool"), prop("natronSceneUVSeamNode")))
        check(cut_button.isChecked() and not sew_button.isChecked(), "the Cut button is checked")
        check(call("uvSeamPickAt", middle[0], middle[1], "replace"), "the pick is taken")
        ok = yield wait_seams(1)
        check(ok and seams_text() != initial, "one pick cuts that edge at once (%r, %r)" % (seams_text(), seams()))
        cut_text = seams_text()
        cut_edge = seams()[0] if seams() else None
        check(int(prop("natronSceneUVSeamBorderCount", 0)) > 0, "the UV view has island borders to draw")
        shot("f46-uv-seams-cut.png")
        check(edit_undo(), "Edit > Undo is available after the cut")
        ok = yield ("until", lambda: seams_text() == initial, POLL_TIMEOUT_S)
        check(ok, "undo takes the cut back (%r)" % (seams_text(),))
        ok = yield wait_seams(0)
        check(ok, "the view shows no seam after the undo (%r)" % (seams(),))

        section("Sew")
        for side in (0, 1):
            call("setUVSeamTool", "cut")
            check(call("uvSeamPickAt", middle[0], middle[1], "replace"), "the cut pick is taken")
            ok = yield wait_seams(1)
            check(ok and seams_text() == cut_text, "the edge is cut again (%r)" % (seams_text(),))
            yield settle()
            # After the cut each side of the split has its own uvs; side 0 is face 5's own edge, side 1
            # the neighbouring face's. A slit inside the card may stay closed, both sides at the same
            # uvs, so side 1 is picked just inside the neighbouring face.
            call("setUVSeamTool", "sew")
            if side == 0:
                at = edge_middle(a, b)
            else:
                at = None
                uvs = vertex_uvs()
                for n in range(0, len(uvs) - 3, 4):
                    if n == 4 * INNER_FACE or any(uvs[n + k] is None for k in range(4)):
                        continue
                    centre = (sum(uvs[n + k][0] for k in range(4)) * 0.25, sum(uvs[n + k][1] for k in range(4)) * 0.25)
                    for k in range(4):
                        p, q = n + k, n + (k + 1) % 4
                        mid = ((uvs[p][0] + uvs[q][0]) * 0.5, (uvs[p][1] + uvs[q][1]) * 0.5)
                        mid = (mid[0] + (centre[0] - mid[0]) * SIDE_NUDGE, mid[1] + (centre[1] - mid[1]) * SIDE_NUDGE)
                        call("setUVSeamQuickSelection", False)
                        call("uvSeamPickAt", mid[0], mid[1], "replace")
                        hit = picked() == [cut_edge]
                        call("setUVSeamQuickSelection", True)
                        if hit:
                            at = mid
                            break
                    if at is not None:
                        break
            check(at is not None, "side %d of the split has a place to pick" % side)
            if at is None:
                continue
            check(call("uvSeamPickAt", at[0], at[1], "replace"), "the sew pick is taken")
            ok = yield wait_seams(0)
            check(ok and seams_text() == initial, "a pick on side %d of the split sews it (%r)" % (side, seams_text()))
            if side == 0:
                check(edit_undo(), "Edit > Undo is available after the sew")
                ok = yield ("until", lambda: seams_text() == cut_text, POLL_TIMEOUT_S)
                check(ok, "undo brings the seam back (%r)" % (seams_text(),))
                ok = yield wait_seams(1)
                call("setUVSeamTool", "sew")
                check(call("applyUVSeamToEdges", [list(cut_edge)] if cut_edge else []), "the seam is sewn by its points")
                ok = yield wait_seams(0)
                check(ok and seams_text() == initial, "sewing by points empties Seams (%r)" % (seams_text(),))

        section("Quick Selection off")
        call("setUVSeamQuickSelection", False)
        call("setUVSeamTool", "cut")
        yield settle()
        check(prop("natronSceneUVSeamQuick") is False, "Quick Selection is off (%r)" % (prop("natronSceneUVSeamQuick"),))
        middle = edge_middle(a, b)
        check(middle is not None and call("uvSeamPickAt", middle[0], middle[1], "replace"), "the pick is taken")
        yield settle()
        check(len(picked()) == 1 and seams_text() == initial, "the pick only selects the edge (%r, %r)" % (picked(), seams_text()))
        shot("f46-uv-seams-picked.png")
        shown = picked()
        check(prop("natronGeoPickMode") == "edges" and int(prop("natronGeoSelectionCount", 0)) == 1,
              "the picked edge is the 3D view's edge selection (%r, %r)" % (prop("natronGeoPickMode"), prop("natronGeoSelectionCount")))
        key(Qt.Key_V, Qt.AltModifier)
        ok = yield ("until", lambda: prop("natronSceneUVMode") is False and prop("natronSceneViewMode") != "uv", POLL_TIMEOUT_S)
        check(ok, "Alt+V switches to the 3D view (%r)" % (prop("natronSceneViewMode"),))
        yield settle()
        check(picked() == shown and int(prop("natronGeoSelectionCount", 0)) == 1,
              "the 3D view keeps the edge picked in the UV view (%r, %r)" % (picked(), prop("natronGeoSelectionCount")))
        key(Qt.Key_V, Qt.AltModifier)
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        check(ok, "Alt+V switches back to the UV view (%r)" % (prop("natronSceneViewMode"),))
        yield settle()
        check(picked() == shown, "the UV view still has the edge picked (%r)" % (picked(),))
        key(Qt.Key_Return)
        ok = yield wait_seams(1)
        check(ok and seams_text() == cut_text, "Enter cuts the picked edge (%r)" % (seams_text(),))
        check(not picked(), "the picked edges are cleared once applied (%r)" % (picked(),))
        check(edit_undo(), "Edit > Undo is available after Enter")
        ok = yield ("until", lambda: seams_text() == initial, POLL_TIMEOUT_S)
        check(ok, "one undo takes the Enter cut back (%r)" % (seams_text(),))
        call("setUVSeamQuickSelection", True)
        call("setUVSeamTool", "")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
