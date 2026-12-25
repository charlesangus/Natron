"""M779 - USD Light Filters: a USDLightFilter shows only its own type's knobs, says which renderers
ignore light filters, and a USDLight's Filters knob warns the same way.

Graph: a ground card, a spot USDLight (a shaped Sphere pointing down) and a USDLightFilter merged
through two USDMerges into Viewer1, at 1920x1080.

Checks:
  - the view renders;
  - the filter's Type lists "Light Filter" and the nine MoonRay classes of
    Engine/Nodes/Scene/Shaders/manifest/moonray_lightfilters.json, and the manifest is read from the
    source tree;
  - for each Type, the knobs the manifest gives that class are shown and the knobs only other classes
    give are hidden; the generic Light Filter shows none of them;
  - the USDLightFilter carries a warning naming Storm, Natron Utility and Cycles among the renderers
    that ignore light filters, whatever its Type;
  - the USDLight carries no filter warning until its Filters knob names the filter's prim path, then
    carries it, and loses it again once Filters is cleared;
  - both of the USDLight's tabs fit its panel without scrolling, with Filters set;
  - with two USDLightFilters connected to the USDLight's Filter1 and Filter2, the light shows those two
    connectors and a spare Filter3 after them, carries the renderers warning with Filters blank and no
    left-out warning, and loses the warning again once both are disconnected;
  - the m779_light_filter_inputs shot frames the light and both filters wholly inside the node graph,
    clear of its navigator.

Screenshots for sign-off, each a full screen plus the panel crop (_panel): m779_panel_light_filter,
m779_panel_decay, m779_panel_barn_door, m779_panel_cookie, m779_panel_combine (the filter's panel
with that Type), m779_light_filters_panel (the USDLight's Shaping And Shadow tab with Filters set) and
m779_light_filter_inputs (the graph with both filters on the light's Filter inputs, its panel open).

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
PANEL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
MANIFEST = os.path.join("Engine", "Nodes", "Scene", "Shaders", "manifest", "moonray_lightfilters.json")
GENERIC_ID = "lightFilter"
MOONRAY_CLASS_COUNT = 9
# getOptions() returns the Type entry ids, not their labels; each pairs with its screenshot name.
SHOT_TYPES = [("lightFilter", "light_filter"), ("DecayLightFilter", "decay"), ("BarnDoorLightFilter", "barn_door"),
              ("CookieLightFilter", "cookie"), ("CombineLightFilter", "combine")]
FILTER_PATH = "/lights/filter"
LIGHT_PATH = "/lights/spot"
LEFT_OUT = "holds no light filter"
IGNORING = "ignore light filters"
IGNORING_RENDERERS = ("Storm", "Natron Utility", "Cycles")
TABS = ("Controls", "Shaping And Shadow")
SKIPPED_ATTRIBUTES = ("node_xform",)
FILTER_INPUTS = 16
FILTER_GAP = 60.0
FILTER_RISE = 150.0
GRAPH_ZOOM = 1.5

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QRect, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QScrollArea, QTabBar, QTabWidget

    import graph_frame_util as gf
    import guitest as gt
    from guitest import check, plugin_problem, report, require, run

    held = []

    def hold(obj):
        if obj is not None:
            held.append(obj)
        return obj

    def make(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def set_vec(node, name, *values):
        p = param(node, name)
        p.set(*values[:p.getNumDimensions()])

    ground = make("USDCard", 0, 150)
    param(ground, "primPath").setValue("/ground")
    set_vec(ground, "rotate", -90.0, 0.0, 0.0)
    set_vec(ground, "scale", 12.0, 12.0, 1.0)

    light = make("USDLight", 200, 0)
    light.setScriptName("spot")
    param(light, "primPath").setValue(LIGHT_PATH)
    param(light, "lightType").setValue(1)
    param(light, "radius").setValue(0.2)
    set_vec(light, "translate", 0.0, 1.5, 0.0)
    set_vec(light, "rotate", -90.0, 0.0, 0.0)
    param(light, "enableShaping").setValue(True)
    param(light, "shapingConeAngle").setValue(50.0)

    light_filter = make("USDLightFilter", 400, 0)
    light_filter.setScriptName("filter")
    param(light_filter, "primPath").setValue(FILTER_PATH)
    set_vec(light_filter, "translate", 0.0, 1.0, 0.0)
    set_vec(light_filter, "rotate", -90.0, 0.0, 0.0)

    merge_light = make("USDMerge", 200, 300)
    require(merge_light.connectInput(0, ground), "connect the ground into the first merge")
    require(merge_light.connectInput(1, light), "connect the light into the first merge")
    merge_filter = make("USDMerge", 400, 300)
    require(merge_filter.connectInput(0, merge_light), "connect the first merge into the second")
    require(merge_filter.connectInput(1, light_filter), "connect the filter into the second merge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 450)
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, merge_filter), "connect the Viewer to the merged scene")

    def view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def save_image(image, name):
        path = os.path.join(gt.OUT, name + ".png")
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return hold(w)
        return None

    def graph_view():
        graphs = [hold(g) for g in gt.widgets_of("NodeGraph")]
        views = [g for g in graphs if g.isVisible()]
        if views:
            return views[0]
        # A finished render leaves the Progress panel current in the node graph's pane.
        for graph in graphs:
            pane = hold(graph.parentWidget())
            while pane is not None and gt.class_name(pane) != "TabWidget":
                pane = hold(pane.parentWidget())
            bars = [hold(b) for b in pane.findChildren(QTabBar)] if pane is not None else []
            for i in range(bars[0].count() if bars else 0):
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                if graph.isVisible():
                    return graph
        return None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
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
        """Steps that open node's panel; retries once. showSelectedNodeSettingsPanel does nothing
        unless the node is the only selected node."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            win = main_window()
            if win is not None:
                win.activateWindow()
                win.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            graph = graph_view()
            if graph is not None:
                QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: panel_of(node) is not None, PANEL_TIMEOUT_S)
            if ok:
                return True
            report("NOTE the %s panel did not open (attempt %d)" % (node.getLabel(), attempt + 1))
        return False

    def tab_widget(panel):
        tabs = [t for t in panel.findChildren(QTabWidget) if t.count() > 0]
        return tabs[0] if tabs else None

    def tab_names(panel):
        tabs = tab_widget(panel)
        if tabs is None:
            return []
        return [tabs.tabText(i).replace("&", "") for i in range(tabs.count())]

    def show_tab(panel, name):
        tabs = tab_widget(panel)
        if tabs is None:
            return False
        for i in range(tabs.count()):
            if tabs.tabText(i).replace("&", "") == name:
                tabs.setCurrentIndex(i)
                QApplication.processEvents()
                return True
        return False

    def enclosing_scroll_area(panel):
        w = panel.parentWidget()
        while w is not None:
            if isinstance(w, QScrollArea):
                return hold(w)
            w = w.parentWidget()
        return None

    def scroll_range(panel):
        area = enclosing_scroll_area(panel)
        if area is None or not area.isVisible():
            return None
        return area.verticalScrollBar().maximum()

    def panel_shot(node, name):
        """A full-screen shot and a crop of node's panel, scrolled to its top."""
        panel = panel_of(node)
        require(panel is not None, "%s's panel is open for %s" % (node.getLabel(), name))
        area = enclosing_scroll_area(panel)
        if area is not None:
            area.verticalScrollBar().setValue(0)
        QApplication.processEvents()
        gt.shot(name + ".png")
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(panel.mapToGlobal(panel.rect().topLeft()), panel.size())
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        save_image(screen.copy(rect).toImage(), name + "_panel")

    def message(node):
        return str(node.getPersistentMessage() or "")

    def drawn_inputs(node):
        """The inputs whose connector node's graph item draws: the connector dots of the vertical node
        style, else the visible input arrows of the classic one."""
        graph = graph_view()
        if graph is None:
            return []
        rects = QMetaObject.invokeMethod(graph, "nodeDecorationRects", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                         Q_ARG(str, node.getScriptName())) or []
        dots = sorted(int(str(r[0]).split(":")[1]) for r in rects if str(r[0]).startswith("input:"))
        if dots:
            return dots
        drawn = []
        for i in range(node.getMaxInputCount()):
            edge = QMetaObject.invokeMethod(graph, "edgeGeometry", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                            Q_ARG(str, node.getScriptName()), Q_ARG(int, i)) or []
            if len(edge) > 1 and edge[1]:
                drawn.append(i)
        return drawn

    # The knob naming of USDLightFilter: a knob is its attribute's camelCase name when every class
    # that has the attribute agrees on it, else prefixed with the class's words.
    def words_of(text):
        words, word = [], ""
        for c in text:
            if c == "_":
                if word:
                    words.append(word)
                word = ""
                continue
            if c.isupper() and word and (word[-1].islower() or word[-1].isdigit()):
                words.append(word)
                word = ""
            word += c
        if word:
            words.append(word)
        return words

    def camel(words):
        return "".join(w.lower() if i == 0 else w[:1].upper() + w[1:] for i, w in enumerate(words)) if words else ""

    def class_words(class_id):
        return words_of(class_id.replace("LightFilter", "", 1))

    def candidates(class_id, attribute):
        unit = words_of(attribute)
        return camel(unit), camel(class_words(class_id) + unit)

    root = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
    manifest_path = os.path.join(root, MANIFEST)
    require(os.path.isfile(manifest_path), "the MoonRay light filter manifest is in the source tree",
            manifest_path)
    with open(manifest_path) as manifest_file:
        manifest_nodes = json.load(manifest_file)["nodes"]
    def knob_units(node):
        units = []
        for a in node["attributes"]:
            if a["name"] in SKIPPED_ATTRIBUTES:
                continue
            unit = (a.get("structure") or {}).get("name") or a["name"]
            if unit not in units:
                units.append(unit)
        return units

    class_attributes = {n["id"]: knob_units(n) for n in manifest_nodes}

    def own_knobs(class_id):
        """The knobs of class_id's attributes that exist on the node. A ramp's attributes share one
        knob named after the ramp; any other attribute without a knob of its own is left out."""
        found = set()
        for attribute in class_attributes[class_id]:
            plain, prefixed = candidates(class_id, attribute)
            if light_filter.getParam(prefixed) is not None:
                found.add(prefixed)
            elif light_filter.getParam(plain) is not None:
                found.add(plain)
        return found

    def visible(name):
        p = light_filter.getParam(name)
        return p is not None and p.getIsVisible()

    def steps():
        gt.section("scene")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        screen = QGuiApplication.primaryScreen().size()
        check((screen.width(), screen.height()) == (1920, 1080), "the screen is 1920x1080 (%dx%d)"
              % (screen.width(), screen.height()))

        gt.section("types")
        type_param = param(light_filter, "type")
        ids = [str(o) for o in type_param.getOptions()]
        report("NOTE Type entries %r" % (ids,))
        check(len(ids) == 1 + MOONRAY_CLASS_COUNT,
              "Type lists the generic filter and %d MoonRay types (%d entries)" % (MOONRAY_CLASS_COUNT, len(ids)))
        check(ids[:1] == [GENERIC_ID], "the first Type is %r (%r)" % (GENERIC_ID, ids[:1]))
        check(len(class_attributes) == MOONRAY_CLASS_COUNT,
              "the manifest holds %d classes (%d)" % (MOONRAY_CLASS_COUNT, len(class_attributes)))
        class_ids = sorted(class_attributes)
        expected = {c: own_knobs(c) for c in class_ids}
        universe = set().union(*expected.values())
        for type_id, _ in SHOT_TYPES:
            check(type_id in ids, "Type has %r" % type_id)

        for index, type_id in enumerate(ids):
            type_param.setValue(index)
            QApplication.processEvents()
            yield ("sleep", 200)
            if index == 0:
                shown = {n for n in universe if visible(n)}
                check(not shown, "%s shows no MoonRay knobs (%r)" % (type_id, sorted(shown)))
                continue
            matches = [c for c in class_ids if c == type_id]
            check(len(matches) == 1, "the Type %r names one manifest class (%r)" % (type_id, matches))
            if len(matches) != 1:
                continue
            want = expected[matches[0]]
            check(bool(want), "%s has knobs of its own (%d)" % (type_id, len(want)))
            missing = sorted(n for n in want if not visible(n))
            check(not missing, "%s shows its own knobs (hidden: %r)" % (type_id, missing))
            leaked = sorted(n for n in universe - want if visible(n))
            check(not leaked, "%s hides the knobs of the other types (shown: %r)" % (type_id, leaked))

        gt.section("filter_panel")
        ok = yield ("until", lambda: IGNORING in message(light_filter), POLL_TIMEOUT_S)
        text = message(light_filter)
        check(ok, "the USDLightFilter warns that renderers ignore light filters (%r)" % text)
        check(all(name in text for name in IGNORING_RENDERERS),
              "the warning names %s (%r)" % (", ".join(IGNORING_RENDERERS), text))
        check(light_filter.getPersistentMessageType() == NatronEngine.Natron.MessageTypeEnum.eMessageTypeWarning,
              "the USDLightFilter message is a warning")
        ok = yield from open_panel(light_filter)
        require(ok, "open the USDLightFilter's panel")
        for type_id, shot in SHOT_TYPES:
            if type_id not in ids:
                continue
            type_param.setValue(ids.index(type_id))
            QApplication.processEvents()
            yield ("sleep", SETTLE_MS)
            check(IGNORING in message(light_filter), "the warning stays with Type %s" % type_id)
            panel_shot(light_filter, "m779_panel_" + shot)
        type_param.setValue(0)
        gt.close_all_panels()

        gt.section("light")
        ok = yield ("until", lambda: view() is not None and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "the scene view shows the scene again")
        check(IGNORING not in message(light), "the USDLight has no filter warning while Filters is blank (%r)"
              % message(light))
        param(light, "filters").setValue(FILTER_PATH)
        ok = yield ("until", lambda: IGNORING in message(light), POLL_TIMEOUT_S)
        text = message(light)
        check(ok, "naming the filter in Filters gives the USDLight the filter warning (%r)" % text)
        check("Storm" in text, "the USDLight's warning names Storm (%r)" % text)
        ok = yield from open_panel(light)
        require(ok, "open the USDLight's panel")
        panel = panel_of(light)
        ok = yield ("until", lambda: tab_widget(panel) is not None and "Controls" in tab_names(panel), PANEL_TIMEOUT_S)
        require(ok, "the USDLight's panel shows its tabs")
        names = tab_names(panel)
        indexes = [names.index(n) if n in names else -1 for n in TABS]
        check(all(i >= 0 for i in indexes) and indexes == sorted(indexes),
              "the tabs %r are present in order (panel tabs %r)" % (TABS, names))
        for tab in TABS:
            require(show_tab(panel, tab), "switch to the %s tab" % tab)
            ok = yield ("until", lambda: scroll_range(panel) == 0, PANEL_TIMEOUT_S)
            check(ok, "the %s tab fits without scrolling with Filters set (scroll range %r)"
                  % (tab, scroll_range(panel)))
        yield ("sleep", SETTLE_MS)
        panel_shot(light, "m779_light_filters_panel")
        gt.close_all_panels()

        param(light, "filters").setValue("")
        ok = yield ("until", lambda: IGNORING not in message(light), POLL_TIMEOUT_S)
        check(ok, "clearing Filters removes the filter warning from the USDLight (%r)" % message(light))

        gt.section("filter_inputs")
        light_filter.setPosition(700, 150)
        inputs = [make("USDLightFilter", 0, 0) for _ in range(2)]
        light_x, light_y = light.getPosition()[0:2]
        light_w = light.getSize()[0]
        filter_w = inputs[0].getSize()[0]
        left = light_x + light_w / 2.0 - filter_w - FILTER_GAP / 2.0
        for i, node in enumerate(inputs):
            node.setScriptName("input_filter%d" % (i + 1))
            node.setPosition(left + i * (filter_w + FILTER_GAP), light_y - FILTER_RISE)
        check(light.getMaxInputCount() == FILTER_INPUTS,
              "the USDLight has %d Filter inputs (%d)" % (FILTER_INPUTS, light.getMaxInputCount()))
        check(str(light.getInputLabel(2)) == "Filter3", "the third input is Filter3 (%r)" % str(light.getInputLabel(2)))
        for i, node in enumerate(inputs):
            require(light.connectInput(i, node), "connect %s into Filter%d" % (node.getScriptName(), i + 1))
        ok = yield ("until", lambda: drawn_inputs(light) == [0, 1, 2], POLL_TIMEOUT_S)
        check(ok, "the USDLight shows Filter1, Filter2 and a spare Filter3 (drawn %r)" % (drawn_inputs(light),))
        check(light.getInput(2) is None, "the spare Filter3 is free")
        ok = yield ("until", lambda: IGNORING in message(light), POLL_TIMEOUT_S)
        text = message(light)
        check(ok, "connected Filter inputs give the USDLight the filter warning with Filters blank (%r)" % text)
        check(LEFT_OUT not in text, "no connected filter is left out (%r)" % text)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene view shows the scene with the Filter inputs connected")
        ok = yield from open_panel(light)
        require(ok, "open the USDLight's panel")
        panel = panel_of(light)
        require(show_tab(panel, "Shaping And Shadow"), "switch to the tab holding the Filters knob")
        framed = inputs + [light]
        graph = graph_view()
        require(graph is not None, "the node graph is shown for the Filter inputs shot")
        # The graph's pane is too short at the default layout to hold a light and the filters above it.
        gf.enlarge_graph_pane(graph)
        yield ("sleep", SETTLE_MS)
        gf.frame(graph, framed, GRAPH_ZOOM)
        yield ("sleep", SETTLE_MS)
        if gf.check_in_view(graph, framed, "m779_light_filter_inputs"):
            panel_shot(light, "m779_light_filter_inputs")
        gt.close_all_panels()

        for i in range(len(inputs)):
            light.disconnectInput(i)
        ok = yield ("until", lambda: IGNORING not in message(light), POLL_TIMEOUT_S)
        check(ok, "disconnecting the Filter inputs removes the filter warning (%r)" % message(light))

        graph = graph_view()
        check(graph is not None, "the node graph is brought back to the front")

    run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
