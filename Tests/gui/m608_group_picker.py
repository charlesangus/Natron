"""The geometry group field's helpers and the 3D view's group tools.

Graph: GeoPrimitive (sphere) -> GeoGroup (point group "top", @P.y>0) -> GeoGroup (point group
"bottom", @P.y<0) -> GeoTransform (Group Type Points) -> Viewer1, with the GeoTransform's settings
panel open.

Checks:
  - the Group field's dropdown (knobGeoGroupMenu) lists the input's point groups; picking "top"
    sets the field to "top", and a Ctrl-pick of "bottom" appends it, "top bottom";
  - Select in Viewer (knobGeoGroupSelect) starts reselecting on the GeoTransform's input; three
    points selected there and Enter write "0-2" into the field;
  - the display bar's Group List toggle (sceneGroupList) shows the list over the view; clicking
    "top" selects as many points as the list counts for it;
  - clicking top's swatch colours "top" and clicking it again stops, without opening a menu;
    right-clicking a swatch opens the colour menu (geoGroupListColourMenu): its Coloured action
    colours "top" again in the same colour, and a colour typed into its picker's hex field colours
    "bottom" in that colour;
    the two highlight guides, HighlightPoints0 and HighlightPoints1, stay while the list is hidden,
    and the reopened list shows both swatches coloured, bottom in the picked colour;
  - Shift+P opens the pattern field (geoPatternField); @P.y>0 selects the same points as the "top"
    group, the upper half of the sphere, and fewer than all of them;
  - on a second branch, GeoPrimitive -> GeoPython (names every point pieceN, past the 200-entry cap)
    -> GeoTransform, the dropdown shows its filter field; typing "piece12" there key by key keeps
    the focus in the field and narrows the @name entries at each key;
  - with the Viewer back on the first GeoTransform and the list hidden, the project is saved, reset
    and reopened: top and bottom are coloured again, bottom still in the picked colour.

The three points are selected through the pattern field rather than by clicking, so the test does
not depend on where the sphere's points land on screen.

Shots: m608-dropdown.png, m608-reselect.png, m608-group-list.png, m608-group-colours-list-hidden.png,
m608-pattern.png.

Key and mouse events are sent to the widgets (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
PICKED_RGB = (0x40, 0x80, 0xC0)
PICK_TIMEOUT_S = 5.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
SPHERE_OPTION = 3
POINTS_OPTION = 0
RESELECT_DELAY_MS = 3000
NAMED_POINTS = 300

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QKeyEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QLineEdit, QMenu, QToolButton, QTreeWidget

    import guitest
    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    primitive = app.createNode("GeoPrimitive")
    require(primitive is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    primitive.getParam("type").setValue(SPHERE_OPTION)

    def make_group(name, pattern):
        node = app.createNode("GeoGroup")
        require(node is not None, "create GeoGroup", plugin_problem("GeoGroup"))
        node.getParam("groupName").setValue(name)
        node.getParam("groupType").setValue(POINTS_OPTION)
        node.getParam("usePattern").setValue(True)
        node.getParam("pattern").setValue(pattern)
        return node

    top = make_group("top", "@P.y>0")
    bottom = make_group("bottom", "@P.y<0")
    transform = app.createNode("GeoTransform")
    require(transform is not None, "create GeoTransform", plugin_problem("GeoTransform"))
    transform.getParam("groupType").setValue(POINTS_OPTION)
    require(top.connectInput(0, primitive), "connect the first GeoGroup to the GeoPrimitive")
    require(bottom.connectInput(0, top), "connect the second GeoGroup to the first")
    require(transform.connectInput(0, bottom), "connect the GeoTransform to the second GeoGroup")

    named = app.createNode("GeoPython")
    require(named is not None, "create GeoPython", plugin_problem("GeoPython"))
    named.getParam("script").setValue("geo.add_points(%d)\n"
                                      "geo.points['name'] = ['piece%%d' %% (i %% %d) for i in range(len(geo.points))]\n" % (NAMED_POINTS, NAMED_POINTS))
    named_transform = app.createNode("GeoTransform")
    require(named_transform is not None, "create the second GeoTransform", plugin_problem("GeoTransform"))
    named_transform.getParam("groupType").setValue(POINTS_OPTION)
    require(named.connectInput(0, primitive), "connect the GeoPython to the GeoPrimitive")
    require(named_transform.connectInput(0, named), "connect the second GeoTransform to the GeoPython")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    primitive.setPosition(0, 0)
    top.setPosition(0, 100)
    bottom.setPosition(0, 200)
    transform.setPosition(0, 300)
    named.setPosition(300, 100)
    named_transform.setPosition(300, 200)
    viewer.setPosition(0, 420)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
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

    def count():
        return int(prop("natronGeoSelectionCount", 0))

    def selection():
        return str(prop("natronGeoSelection", ""))

    def reselecting():
        return bool(prop("natronGeoReselecting", False))

    def guide(name):
        entry = prop("natronGeoGuides", {}).get(name)
        return list(entry) if entry else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def key(widget, k, modifiers=Qt.NoModifier):
        widget.activateWindow()
        widget.setFocus()
        QApplication.processEvents()
        QTest.keyClick(widget, k, modifiers)
        QApplication.processEvents()

    def group_value():
        return str(transform.getParam("group").getValue())

    def input_name(node):
        inp = node.getInput(0) if node is not None else None
        return inp.getScriptName() if inp is not None else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def open_panel(node):
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(bool(graphs), "the node graph is on screen")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        if not ok:
            popup, modal = QApplication.activePopupWidget(), QApplication.activeModalWidget()
            report("NOTE panel open failed: popup %r, modal %r, selection %r, visible panels %r"
                   % (popup.objectName() if popup is not None else None, modal.objectName() if modal is not None else None,
                      [n.getLabel() for n in (app.getSelectedNodes() if hasattr(app, "getSelectedNodes") else [])],
                      [p.objectName() or p.metaObject().className() for p in widgets_of("NodeSettingsPanel") if p.isVisible()]))
        require(ok, "open %s's settings panel" % node.getLabel())

    def panel_button(node, name):
        panel = panel_of(node)
        return hold(panel.findChild(QAbstractButton, name)) if panel is not None else None

    def group_menu():
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, QMenu) and w.objectName() == "knobGeoGroupMenuPopup" and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def entry(menu, term):
        for a in menu.actions():
            if a.objectName() == "knobGeoGroupEntry" and a.data() == term:
                return a
        return None

    def open_group_menu():
        button = panel_button(transform, "knobGeoGroupMenu")
        require(button is not None, "the GeoTransform's Group field has a groups dropdown")
        button.click()
        ok = yield ("until", lambda: group_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the groups dropdown opens")
        return group_menu()

    def find_widget(cls, name):
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def list_item(tree, name):
        for i in range(tree.topLevelItemCount()):
            item = tree.topLevelItem(i)
            if item.text(1) == name and item.data(0, Qt.UserRole + 1) == name:
                return item
        return None

    def click_item(tree, item, modifiers=Qt.NoModifier):
        rect = tree.visualItemRect(item)
        pos = QPoint(tree.header().sectionPosition(1) + 4, rect.center().y())
        target = tree.viewport()
        for kind, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
            QApplication.sendEvent(target, QMouseEvent(kind, QPointF(pos), QPointF(target.mapToGlobal(pos)), Qt.LeftButton,
                                                       buttons, modifiers))
        QApplication.processEvents()

    def swatch(name):
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, QToolButton) and w.objectName() == "geoGroupListColour" and w.property("groupName") == name:
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def swatch_rgb(name):
        button = swatch(name)
        if button is None or not button.property("coloured"):
            return None
        image = button.icon().pixmap(button.iconSize()).toImage()
        c = image.pixelColor(image.width() // 2, image.height() // 2)
        return (c.red(), c.green(), c.blue())

    def close_to(rgb, expected):
        return rgb is not None and all(abs(a - b) <= 2 for a, b in zip(rgb, expected))

    def open_colour_menu(name):
        button = swatch(name)
        require(button is not None, "the Group List has a swatch for %s" % name)
        button.customContextMenuRequested.emit(QPoint(button.width() // 2, button.height() // 2))
        ok = yield ("until", lambda: find_widget(QMenu, "geoGroupListColourMenu") is not None, POLL_TIMEOUT_S)
        require(ok, "right-clicking the %s swatch opens the colour menu" % name)
        return find_widget(QMenu, "geoGroupListColourMenu")

    def click_swatch(name):
        button = swatch(name)
        require(button is not None, "the Group List has a swatch for %s" % name)
        button.click()
        QApplication.processEvents()

    def select_by_pattern(pattern):
        key(view(), Qt.Key_P, Qt.ShiftModifier)
        ok = yield ("until", lambda: find_widget(QLineEdit, "geoPatternField") is not None, PICK_TIMEOUT_S)
        require(ok, "Shift+P opens the pattern field")
        field = find_widget(QLineEdit, "geoPatternField")
        field.setText(pattern)
        QTest.keyClick(field, Qt.Key_Return)
        QApplication.processEvents()

    def steps():
        require(viewer.connectInput(0, transform), "connect the Viewer to the GeoTransform")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the GeoTransform output (%r)" % (prop("natronSceneError"),))
        yield settle()

        section("groups dropdown")
        yield from open_panel(transform)
        menu = yield from open_group_menu()
        picked = entry(menu, "top")
        check(picked is not None and entry(menu, "bottom") is not None,
              "the dropdown lists the point groups top and bottom (%r)" % ([a.data() for a in menu.actions()],))
        shot("m608-dropdown.png")
        require(picked is not None, "the dropdown has a top entry")
        picked.trigger()
        QApplication.processEvents()
        menu.close()
        ok = yield ("until", lambda: group_value() == "top", PICK_TIMEOUT_S)
        check(ok, "picking top sets the Group field (%r)" % (group_value(),))

        menu = yield from open_group_menu()
        appended = entry(menu, "bottom")
        require(appended is not None, "the dropdown has a bottom entry")
        menu.setActiveAction(appended)
        QApplication.sendEvent(menu, QKeyEvent(QEvent.KeyPress, Qt.Key_Return, Qt.ControlModifier))
        QApplication.processEvents()
        if menu.isVisible():
            menu.close()
        ok = yield ("until", lambda: group_value() == "top bottom", PICK_TIMEOUT_S)
        check(ok, "a Ctrl-pick of bottom appends it (%r)" % (group_value(),))

        section("select in viewer")
        button = panel_button(transform, "knobGeoGroupSelect")
        require(button is not None, "the Group field has a Select in Viewer button")
        os.environ["NATRON_TEST_RESELECT_DELAY_MS"] = str(RESELECT_DELAY_MS)
        button.click()
        ok = yield ("until", reselecting, POLL_TIMEOUT_S)
        require(ok, "Select in Viewer starts reselecting")
        check(input_name(viewer) == bottom.getScriptName(),
              "the Viewer shows the GeoTransform's input meanwhile (its input is %r)" % (input_name(viewer),))
        # NATRON_TEST_RESELECT_DELAY_MS holds the input's evaluation, so the pattern is typed while it loads: the
        # group's own selection, loaded after it, must not replace it.
        check(bool(prop("natronGeoReselectLoading", False)), "the input's geometry is still loading when the pattern is typed")
        yield from select_by_pattern("0-2")
        check(reselecting(), "Enter in the pattern field selects without ending reselecting")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()
        ok = yield ("until", lambda: count() == 3, PICK_TIMEOUT_S)
        os.environ.pop("NATRON_TEST_RESELECT_DELAY_MS", None)
        check(ok, "the pattern typed before the load lands selects three points (%d, %r)" % (count(), selection()))
        yield settle()
        shot("m608-reselect.png")
        key(view(), Qt.Key_Return)
        ok = yield ("until", lambda: group_value() == "0-2", PICK_TIMEOUT_S)
        check(ok, "Enter writes the three points into the Group field (%r)" % (group_value(),))
        check(not reselecting(), "reselect mode is off")
        ok = yield ("until", lambda: input_name(viewer) == transform.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "the Viewer shows the GeoTransform again (its input is %r)" % (input_name(viewer),))
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()

        section("group list")
        toggle = find_widget(QToolButton, "sceneGroupList")
        require(toggle is not None, "the display bar has a Group List toggle")
        toggle.click()
        ok = yield ("until", lambda: find_widget(QTreeWidget, "geoGroupListTree") is not None, PICK_TIMEOUT_S)
        require(ok, "the Group List shows over the view")
        tree = find_widget(QTreeWidget, "geoGroupListTree")
        ok = yield ("until", lambda: list_item(tree, "top") is not None and list_item(tree, "bottom") is not None, POLL_TIMEOUT_S)
        require(ok, "the Group List lists top and bottom")
        top_item = list_item(tree, "top")
        top_count = int(top_item.text(2))
        check(top_count > 0, "the list counts top's points (%d)" % top_count)
        click_item(tree, top_item)
        ok = yield ("until", lambda: count() == top_count and prop("natronGeoPickMode") == "points", PICK_TIMEOUT_S)
        check(ok, "clicking top selects its %d points (%d selected, mode %r)" % (top_count, count(), prop("natronGeoPickMode")))
        top_selection = selection()
        report("NOTE top's selection pattern: %r" % (top_selection,))

        click_swatch("top")
        ok = yield ("until", lambda: swatch_rgb("top") is not None, POLL_TIMEOUT_S)
        check(ok, "clicking top's swatch colours top")
        check(find_widget(QMenu, "geoGroupListColourMenu") is None, "a left-click on the swatch opens no colour menu")
        first_top_rgb = swatch_rgb("top")
        click_swatch("top")
        ok = yield ("until", lambda: swatch_rgb("top") is None, POLL_TIMEOUT_S)
        check(ok, "clicking top's swatch again stops colouring top")
        menu = yield from open_colour_menu("top")
        shown = [a for a in menu.actions() if a.objectName() == "geoGroupListColourShown"]
        require(len(shown) == 1 and not shown[0].isChecked(), "the colour menu has an unchecked Coloured action")
        shown[0].trigger()
        menu.close()
        ok = yield ("until", lambda: swatch_rgb("top") is not None, POLL_TIMEOUT_S)
        check(ok, "the Coloured action colours top")
        check(close_to(swatch_rgb("top"), first_top_rgb),
              "top comes back in the colour it had (%r, was %r)" % (swatch_rgb("top"), first_top_rgb))
        menu = yield from open_colour_menu("bottom")
        hex_field = hold(menu.findChild(QLineEdit, "ColorSelectorHex"))
        require(hex_field is not None, "the colour menu holds the colour picker")
        hex_field.setText("#4080c0")
        hex_field.returnPressed.emit()
        QApplication.processEvents()
        menu.close()
        ok = yield ("until", lambda: close_to(swatch_rgb("bottom"), PICKED_RGB), POLL_TIMEOUT_S)
        check(ok, "picking #4080c0 colours bottom in it (%r)" % (swatch_rgb("bottom"),))
        check(not close_to(swatch_rgb("top"), PICKED_RGB), "and leaves top in its own colour (%r)" % (swatch_rgb("top"),))
        ok = yield ("until", lambda: (guide("HighlightPoints0") or [0])[0] > 0 and (guide("HighlightPoints1") or [0])[0] > 0,
                    POLL_TIMEOUT_S)
        check(ok, "colouring two groups authors two highlight guides (%r, %r)" % (guide("HighlightPoints0"), guide("HighlightPoints1")))
        yield settle()
        shot("m608-group-list.png")
        toggle.click()
        ok = yield ("until", lambda: find_widget(QTreeWidget, "geoGroupListTree") is None, PICK_TIMEOUT_S)
        check(ok, "the Group List toggle hides the list")
        yield settle()
        check((guide("HighlightPoints0") or [0])[0] > 0 and (guide("HighlightPoints1") or [0])[0] > 0,
              "the coloured groups stay coloured with the list hidden (%r, %r)" % (guide("HighlightPoints0"), guide("HighlightPoints1")))
        shot("m608-group-colours-list-hidden.png")
        toggle.click()
        ok = yield ("until", lambda: find_widget(QTreeWidget, "geoGroupListTree") is not None, PICK_TIMEOUT_S)
        require(ok, "the Group List shows again")
        tree = find_widget(QTreeWidget, "geoGroupListTree")
        yield ("until", lambda: swatch("top") is not None and swatch("bottom") is not None, POLL_TIMEOUT_S)
        check(all(swatch_rgb(n) is not None for n in ("top", "bottom")) and close_to(swatch_rgb("bottom"), PICKED_RGB),
              "reopened, the list shows top and bottom coloured, bottom in the picked colour (%r, %r)"
              % (swatch_rgb("top"), swatch_rgb("bottom")))

        section("pattern selection")
        bottom_count = int(list_item(tree, "bottom").text(2))
        click_item(tree, list_item(tree, "bottom"))
        ok = yield ("until", lambda: count() == bottom_count, PICK_TIMEOUT_S)
        require(ok, "clicking bottom selects its points first (%d)" % count())
        yield from select_by_pattern("@P.y>0")
        ok = yield ("until", lambda: selection() == top_selection, PICK_TIMEOUT_S)
        check(ok, "@P.y>0 selects the upper half, the top group's points (%r, expected %r)" % (selection(), top_selection))
        check(count() == top_count and top_count < top_count + bottom_count,
              "and as many as top holds, fewer than all (%d of %d)" % (count(), top_count + bottom_count))
        check(find_widget(QLineEdit, "geoPatternField") is None, "Enter closes the pattern field")
        yield settle()
        shot("m608-pattern.png")

        section("dropdown filter")
        viewer.disconnectInput(0)
        connected_ms = int(time.time() * 1000)
        require(viewer.connectInput(0, named_transform), "connect the Viewer to the GeoTransform reading the named points")
        # The view still reports the previous scene as drawn; only a sync after the reconnect means the
        # GeoPython has cooked and left the summary the dropdown lists.
        ok = yield ("until", lambda: int(prop("natronSceneSyncedAtMs", 0) or 0) >= connected_ms and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the named points (%r)" % (prop("natronSceneError"),))
        yield from open_panel(named_transform)
        button = panel_button(named_transform, "knobGeoGroupMenu")
        require(button is not None, "the named GeoTransform's Group field has a groups dropdown")
        button.click()
        ok = yield ("until", lambda: group_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the named GeoTransform's dropdown opens")
        menu = group_menu()
        field = hold(menu.findChild(QLineEdit, "knobGeoGroupFilter"))
        require(field is not None and field.isVisible(), "%d values, past the 200-entry cap, show the filter field (%r)"
                % (NAMED_POINTS, [a.data() or a.text() for a in menu.actions()][:5]))
        field.setFocus()
        QApplication.processEvents()
        narrowed = {}
        for ch in "piece12":
            target = QApplication.focusWidget()
            if target is not None:
                QTest.keyClicks(target, ch)
            QApplication.processEvents()
            narrowed[field.text()] = [a.data() for a in menu.actions() if a.objectName() == "knobGeoGroupEntry"]
        check(field.text() == "piece12" and field.hasFocus(),
              "typing keeps the focus in the filter field (%r, focus %r)" % (field.text(), field.hasFocus()))
        wide = narrowed.get("piece1", [])
        narrow = narrowed.get("piece12", [])
        check(len(wide) == 111 and all("piece1" in t for t in wide),
              "piece1 lists piece1, piece10-19 and piece100-199 (%d entries)" % len(wide))
        check(len(narrow) == 11 and all("piece12" in t for t in narrow),
              "piece12 narrows the list to piece12 and piece120-129 (%r)" % (narrow,))
        menu.close()

        section("saved group colours")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, transform), "connect the Viewer to the GeoTransform again")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the GeoTransform again")
        toggle = find_widget(QToolButton, "sceneGroupList")
        if toggle is not None and toggle.isChecked():
            toggle.click()
        yield settle()
        path = os.path.join(guitest.OUT, "m608_group_picker.ntpz")
        require(app.saveProjectAs(path), "save the project to " + path)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        del _held[:]
        require(app.loadProject(path) is not None, "reopen " + path)
        ok = yield ("until", lambda: app.getNode("Viewer1") is not None, STARTUP_TIMEOUT_S)
        require(ok, "the Viewer is back after reopening")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the reopened Viewer shows the GeoTransform")
        ok = yield ("until", lambda: (guide("HighlightPoints0") or [0])[0] > 0 and (guide("HighlightPoints1") or [0])[0] > 0,
                    POLL_TIMEOUT_S)
        check(ok, "the reopened project colours top and bottom with the list hidden (%r, %r)"
              % (guide("HighlightPoints0"), guide("HighlightPoints1")))
        toggle = find_widget(QToolButton, "sceneGroupList")
        require(toggle is not None, "the reopened Viewer has the Group List toggle")
        toggle.click()
        ok = yield ("until", lambda: close_to(swatch_rgb("bottom"), PICKED_RGB) and swatch_rgb("top") is not None, POLL_TIMEOUT_S)
        check(ok, "the reopened list keeps bottom's picked colour (%r, %r)" % (swatch_rgb("top"), swatch_rgb("bottom")))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
