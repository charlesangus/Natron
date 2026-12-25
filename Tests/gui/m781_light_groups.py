"""M781 - Light Group Authoring: two USDLights in different light groups give USDRenderSettings a Light
Groups list for Cycles, and ticking both renders one layer per group in which that light dominates.

Graph: a card, a USDCamera and two sphere USDLights, "key" on the left and "fill" on the right of the
card, into USDMerge, USDRenderSettings (Default Renderer Cycles) and USDRender, which feeds Viewer1. In a
1920x1080 window the script:
  - checks the USDLights carry a Light Group knob and that it reads back what was set;
  - waits for the settings' Cycles Light Groups list to hold a tick for key and for fill, with no
    other group and no tick ticked;
  - ticks both and waits for the viewer's Layer menu to list a light-group layer of each, with no
    reconnection;
  - shows each of the two layers, and checks it is lit and that the card is brighter on the side of its
    own light than on the other side (key left, fill right);
  - checks USDRender and USDRenderSettings carry no error.

Screenshots for sign-off, each a full screen: m781-light-panel (the key USDLight's Controls tab),
m781-light-groups-list (USDRenderSettings' AOVs tab with the Cycles Light Groups list, both ticked), and
m781-layer-key and m781-layer-fill (the viewer showing each light-group layer).
A build without Cycles reports SKIP.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
RENDER_TIMEOUT_S = 90.0
FORMAT_W = 480
FORMAT_H = 270
STEADY_S = 0.75
LAYER_MENU_TOOLTIP = "The layer that the Viewer node will fetch"
# On-screen 8-bit display values: a pixel is lit when its channels sum above LIT_SUM.
LIT_SUM = 12
MIN_SIDE_RATIO = 1.5
GROUPS = ("key", "fill")
LIGHT_INTENSITY = 150.0
LIGHT_X = 3.0

try:
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QScrollArea, QTabWidget, QWidget

    from guitest import check, close_all_panels, finish, plugin_problem, report, require, run, shot, widgets_of

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def choose_containing(p, word):
        for i, o in enumerate(str(o) for o in p.getOptions()):
            if word.lower() in o.lower():
                p.set(i)
                return True
        return False

    app.addFormat("m781Groups %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = [str(o) for o in project_format.getOptions()]
    project_format.setValue(next((i for i, o in enumerate(format_options) if "m781Groups" in o), len(format_options) - 1))

    card = make("USDCard", 0, 0)
    param(card, "scale").set(8.0, 4.5, 1.0)
    camera = make("USDCamera", 200, 0)
    param(camera, "translate").set(0.0, 0.0, 6.0)
    lights = {}
    for i, (group, side) in enumerate(zip(GROUPS, (-LIGHT_X, LIGHT_X))):
        light = make("USDLight", 400 + 200 * i, 0)
        light.setScriptName("light_" + group)
        param(light, "primPath").setValue("/lights/" + group)
        param(light, "lightType").setValue(1)
        param(light, "radius").setValue(0.3)
        param(light, "intensity").setValue(LIGHT_INTENSITY)
        param(light, "translate").set(side, 0.0, 3.0)
        param(light, "lightGroup").setValue(group)
        lights[group] = light
    merge = make("USDMerge", 0, 150)
    for node in [card, camera] + [lights[g] for g in GROUPS]:
        for i in range(merge.getMaxInputCount()):
            if merge.getInput(i) is None:
                require(merge.connectInput(i, node), "connect %s to USDMerge" % node.getLabel())
                break
    settings = make("USDRenderSettings", 0, 300)
    render = make("USDRender", 0, 400)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(200, 500)
    require(settings.connectInput(0, merge), "connect USDMerge to USDRenderSettings")
    require(render.connectInput(0, settings), "connect USDRenderSettings to USDRender")
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, render), "connect Viewer1 to USDRender")

    # A child widget's wrapper dies with its parent's; widgets found once are held.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def node_panel(node):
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
            if label in (panel.windowTitle() or ""):
                return hold(panel)
        return None

    def open_panel(node):
        for attempt in range(2):
            close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            gv = graph_view()
            if gv is not None:
                QMetaObject.invokeMethod(gv, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
        return False

    def show_tab(node, name):
        panel = node_panel(node)
        tabs = [t for t in panel.findChildren(QTabWidget) if t.count() > 0] if panel is not None else []
        if not tabs:
            return False
        hold(tabs[0])
        for i in range(tabs[0].count()):
            if tabs[0].tabText(i).replace("&", "").lower() == name.lower():
                tabs[0].setCurrentIndex(i)
                QApplication.processEvents()
                return True
        return False

    def scroll_to_text(node, text):
        """Scrolls the panel so the first visible label reading text is in view; False if there is none."""
        panel = node_panel(node)
        if panel is None:
            return False
        for w in panel.findChildren(QWidget):
            try:
                if w.isVisible() and getattr(w, "text", None) is not None and w.text() == text:
                    parent = w.parentWidget()
                    while parent is not None and not isinstance(parent, QScrollArea):
                        parent = parent.parentWidget()
                    if parent is not None:
                        parent.ensureWidgetVisible(hold(w))
                    QApplication.processEvents()
                    return True
            except RuntimeError:
                continue
        return False

    def group_tick(group):
        return settings.getParam("cyclesAOVsLightGroup" + group[:1].upper() + group[1:])

    def listed_ticks():
        return sorted(str(p.getScriptName()) for p in settings.getParams()
                      if str(p.getScriptName()).startswith("cyclesAOVsLightGroup")
                      and str(p.getScriptName()) not in ("cyclesAOVsLightGroups", "cyclesAOVsLightGroupsTicked"))

    def layer_combo():
        for c in widgets_of("ComboBox"):
            try:
                if c.isVisible() and LAYER_MENU_TOOLTIP in (c.toolTip() or ""):
                    return hold(c), [str(i) for i in (c.property("natronItems") or [])]
            except RuntimeError:
                continue
        return None, []

    def group_layer_index(items, group):
        """The index of the light-group layer of group: the name carries both lightgroup and the group's."""
        for i, t in enumerate(items):
            low = t.lower()
            if "lightgroup" in low and low.replace("lightgroup", "").strip(":_. ").endswith(group):
                return i
        return None

    def viewer_layer():
        p = viewer.getParam("layer")
        return str(p.getLayer()) if p is not None and hasattr(p, "getLayer") else None

    def viewer_gl():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def format_crop():
        """The project format's area of the viewer, from the screen, 3 px inside its frame."""
        v = viewer_gl()
        mapping = v.property("natronCanonicalToWidget") if v is not None else None
        if not mapping or len(mapping) != 4:
            return None
        ox, oy, sx, sy = [float(m) for m in mapping]
        xs = sorted((ox, ox + FORMAT_W * sx))
        ys = sorted((oy, oy + FORMAT_H * sy))
        x0, y0 = int(round(xs[0])) + 3, int(round(ys[0])) + 3
        w, h = int(round(xs[1])) - 3 - x0, int(round(ys[1])) - 3 - y0
        if w < 16 or h < 16:
            return None
        QApplication.processEvents()
        origin = v.mapToGlobal(v.rect().topLeft())
        return QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(origin.x() + x0, origin.y() + y0, w, h)

    def side_means(image):
        """Mean display brightness 0..1 of the left and right quarters of image, and the lit pixel count."""
        quarter = max(1, image.width() // 4)
        sums = {"left": 0.0, "right": 0.0}
        counts = {"left": 0, "right": 0}
        lit = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                p = image.pixel(x, y)
                total = ((p >> 16) & 255) + ((p >> 8) & 255) + (p & 255)
                if total > LIT_SUM:
                    lit += 1
                side = "left" if x < quarter else ("right" if x >= image.width() - quarter else None)
                if side is not None:
                    sums[side] += total / (3.0 * 255.0)
                    counts[side] += 1
        return (sums["left"] / max(1, counts["left"]), sums["right"] / max(1, counts["right"]), lit)

    def steady_viewer(name):
        """True once the viewer's layer knob is name, its image is current, and the format's area has
        not changed for STEADY_S."""
        seen = []
        since = [0.0]

        def settled():
            if viewer_layer() != name:
                return False
            v = viewer_gl()
            if v is None or bool(v.property("natronViewerStale")):
                del seen[:]
                return False
            image = format_crop()
            if image is None:
                return False
            signature = tuple(image.pixel(x, y) for y in range(0, image.height(), 4) for x in range(0, image.width(), 4))
            if not seen or seen[-1] != signature:
                del seen[:]
                seen.append(signature)
                since[0] = time.time()
            return time.time() - since[0] >= STEADY_S

        return settled

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        for group in GROUPS:
            knob = param(lights[group], "lightGroup")
            check(knob.getValue() == group, "the %s light's Light Group reads back %r" % (group, knob.getValue()))

        defaults = param(settings, "defaultRenderer")
        if not choose_containing(defaults, "cycles"):
            report("SKIP the Default Renderer menu has no Cycles in this build")
            finish()
            return
        cam = settings.getParam("camera")
        if cam is not None:
            options = [str(o) for o in cam.getOptions()]
            real = [i for i, o in enumerate(options) if "cam" in o.lower()]
            if real:
                cam.set(real[0])

        ok = yield ("until", lambda: all(group_tick(g) is not None for g in GROUPS), POLL_TIMEOUT_S)
        check(ok, "the Cycles Light Groups list gets a tick for key and for fill (%r)" % listed_ticks())
        if not ok:
            finish()
            return
        names = listed_ticks()
        check(names == ["cyclesAOVsLightGroupFill", "cyclesAOVsLightGroupKey"],
              "the Cycles Light Groups list holds exactly those two groups (%r)" % names)
        for g in GROUPS:
            check(not group_tick(g).get(), "the %s tick starts off" % g)

        opened = yield from open_panel(lights["key"])
        require(opened, "the key USDLight's panel opens")
        yield ("sleep", 600)
        show_tab(lights["key"], "Controls")
        yield ("sleep", 400)
        shot("m781-light-panel.png")

        for g in GROUPS:
            group_tick(g).set(True)
        for g in GROUPS:
            check(group_tick(g).get(), "the %s tick is on after ticking it" % g)

        ok = yield ("until", lambda: all(group_layer_index(layer_combo()[1], g) is not None for g in GROUPS), RENDER_TIMEOUT_S)
        _, items = layer_combo()
        check(ok, "the viewer's layer menu lists a light-group layer for key and for fill with no reconnection (%r)" % items)

        opened = yield from open_panel(settings)
        require(opened, "the USDRenderSettings panel opens")
        yield ("sleep", 600)
        if show_tab(settings, "AOVs"):
            yield ("sleep", 400)
            for aov_group in settings.getParams():
                name = str(aov_group.getScriptName())
                if name.endswith("AOVs") and hasattr(aov_group, "setOpened"):
                    aov_group.setOpened(name == "cyclesAOVs")
            param(settings, "cyclesAOVsLightGroups").setOpened(True)
            QApplication.processEvents()
            yield ("sleep", 600)
            check(param(settings, "cyclesAOVs").getIsOpened(), "the Cycles AOVs group is open")
            check(param(settings, "cyclesAOVsLightGroups").getIsOpened(), "the Cycles Light Groups list is open")
            for g in GROUPS:
                check(group_tick(g).get(), "the %s tick is ticked in the panel" % g)
                check(scroll_to_text(settings, g), "the %s tick's label is on screen in the AOVs tab" % g)
            yield ("sleep", 400)
        else:
            check(False, "the USDRenderSettings panel has an AOVs tab")
        shot("m781-light-groups-list.png")

        for g, own_side in (("key", "left"), ("fill", "right")):
            combo, items = layer_combo()
            index = group_layer_index(items, g)
            if combo is None or index is None:
                check(False, "the Layer menu has the %s light-group layer to show (%r)" % (g, items))
                continue
            target = items[index]
            QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
            QApplication.processEvents()
            ok = yield ("until", steady_viewer(target), RENDER_TIMEOUT_S)
            check(ok, "picking %s sets the viewer's layer and the viewer settles on it (layer %r)" % (target, viewer_layer()))
            image = format_crop()
            if image is None:
                check(False, "the format's area is on screen for the %s layer" % g)
                continue
            left, right, lit = side_means(image)
            own, other = (left, right) if own_side == "left" else (right, left)
            check(lit > 0, "the %s layer has lit pixels (%d)" % (g, lit))
            check(own > 0 and own > MIN_SIDE_RATIO * other,
                  "the %s layer is brighter on the %s, its light's side (%.3f against %.3f)" % (g, own_side, own, other))
            shot("m781-layer-%s.png" % g)

        for label, node in (("USDRender1", render), ("USDRenderSettings1", settings)):
            message = (node.getPersistentMessage() or "")
            report("NOTE %s message: %r" % (label, message))
            check("error" not in message.lower(), "%s carries no error" % label)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
