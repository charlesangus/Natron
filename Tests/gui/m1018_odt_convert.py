"""ODT GamutConvert and ODT LogConvert from the nodes menu, their knobs, and one viewer pixel.

A Constant (0.18, 0.30, 0.05) feeds ODT GamutConvert, then ODT LogConvert, then the viewer. Both
nodes are created by triggering their entries in the nodes menu's Color/Transform submenu, found by
their prefixed labels. Sections:
  - menu: Color/Transform lists "ODT GamutConvert" and "ODT LogConvert", each once and with an icon;
  - knobs: each node has its knobs with their labels and defaults (In Gamut and Out Gamut XYZ,
    Invert off, Chromatic Adaptation CAT02; Curve ACEScc, Invert off);
  - pixel: with ACES 2065-1 to ACEScg under CAT02 and ACEScct encoding, a Ctrl+Alt point pick at
    the viewer centre reads the library's values, within 2e-3; then with LogConvert's Invert on
    (ACEScct decode), and with GamutConvert's Invert on (ACEScg to ACES 2065-1).

Usage: Tests/gui/run-gui-test.sh Tests/gui/m1018_odt_convert.py [natron-binary]
Screenshots (m1018-*.png) and results.txt go to $NATRON_GUI_TEST_OUT.
"""
import math
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 400
RENDER_MS = 1500
POLL_TIMEOUT_S = 20.0
WATCHDOG_S = 240
TOL = 2e-3

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"
MENU_PATH = ["Color", "Transform"]
GAMUT_ID = "ODTGamutConvert"
LOG_ID = "ODTLogConvert"
LABELS = {GAMUT_ID: "ODT GamutConvert", LOG_ID: "ODT LogConvert"}

SOURCE = (0.18, 0.30, 0.05)
# AP0 to AP1 from S-2014-004. Both share the ACES white, so CAT02 leaves the matrix alone.
AP0_TO_AP1 = (
    (1.4514393161, -0.2365107469, -0.2149285693),
    (-0.0765537734, 1.1762296998, -0.0996759264),
    (0.0083161484, -0.0060324498, 0.9977163014),
)

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def acescct_encode(x):
        if x <= 0.0078125:
            return 10.5402377416545 * x + 0.0729055341958355
        return (math.log2(x) + 9.72) / 17.52

    def acescct_decode(y):
        if y <= 0.155251141552511:
            return (y - 0.0729055341958355) / 10.5402377416545
        return 2.0 ** (y * 17.52 - 9.72)

    def expected_acescg():
        return [sum(AP0_TO_AP1[r][c] * SOURCE[c] for c in range(3)) for r in range(3)]

    def owned(action):
        return bool(action.property(PROP_OWNED))

    def submenu_named(menu, grouping):
        for a in menu.actions():
            if owned(a) and a.property(PROP_GROUPING) == grouping and gt.menu_of(a) is not None:
                return gt.menu_of(a)
        return None

    def menu_at(path):
        menu = NatronGui.natron.nodesMenu()
        for grouping in path:
            if menu is None:
                return None
            menu = submenu_named(menu, grouping)
        return menu

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def visible_of(name):
        return [w for w in gt.widgets_of(name) if w.isVisible()]

    def ancestor_of_class(widget, name):
        while widget is not None:
            if gt.class_name(widget) == name:
                return widget
            widget = widget.parentWidget()
        return None

    def nodes_of(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def send_mouse(widget, etype, pos, button, buttons, modifiers):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), widget.mapToGlobal(QPointF(pos)), button, buttons, modifiers))
        QApplication.processEvents()

    def point_pick(widget, pos):
        mods = Qt.ControlModifier
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton, mods)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, mods)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, mods)

    def strip_tags(text):
        return re.sub(r"<[^>]*>", "", text).replace("&nbsp;", " ").strip()

    def info_rgba():
        bars = visible_of("InfoViewerWidget")
        if not bars:
            return None
        for w in QApplication.allWidgets():
            try:
                if gt.class_name(w) != "Label" or not w.isVisible() or ancestor_of_class(w, "InfoViewerWidget") is not bars[0]:
                    continue
                text = w.text()
            except RuntimeError:
                continue
            if "d93232" in text:
                try:
                    return [float(n) for n in re.findall(r"-?\d+\.\d+|-?\d+", strip_tags(text))]
                except ValueError:
                    return None
        return None

    def pick_until(gl, centre, want, label):
        """Picks at the centre until the readout matches want or the render settles elsewhere."""
        rgba = None
        for _ in range(int(POLL_TIMEOUT_S * 1000 / RENDER_MS)):
            yield ("sleep", RENDER_MS)
            point_pick(gl, centre)
            yield ("sleep", SETTLE_MS)
            rgba = info_rgba()
            if rgba is not None and len(rgba) >= 3 and all(abs(rgba[i] - want[i]) <= TOL for i in range(3)):
                break
        report("NOTE %s picked %r, want %r" % (label, rgba, want))
        check(rgba is not None and len(rgba) >= 3 and all(abs(rgba[i] - want[i]) <= TOL for i in range(3)),
              "%s: the picker reads %r (got %r)" % (label, [round(v, 5) for v in want], rgba))

    def create_from_menu(menu, plugin_id):
        entries = [a for a in menu.actions() if owned(a) and a.property(PROP_ID) == plugin_id]
        require(len(entries) == 1, "Color/Transform lists %s once (got %d)" % (plugin_id, len(entries)))
        action = entries[0]
        check(action.text().replace("&", "") == LABELS[plugin_id],
              "the %s entry reads %r (got %r)" % (plugin_id, LABELS[plugin_id], action.text()))
        check(not action.icon().isNull(), "the %s entry has an icon" % plugin_id)
        before = len(nodes_of(plugin_id))
        action.trigger()
        ok = yield ("until", lambda: len(nodes_of(plugin_id)) > before, POLL_TIMEOUT_S)
        require(ok, "triggering the %s entry creates the node" % LABELS[plugin_id])
        node = nodes_of(plugin_id)[-1]
        gt.close_all_panels()
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has %s" % (node.getScriptName(), name))
        return p

    def check_choice(node, name, label, default_id):
        p = param(node, name)
        check(p.getLabel() == label, "%s's %s is labelled %r (got %r)" % (node.getPluginID(), name, label, p.getLabel()))
        option = p.getOption(p.get())
        check(option == default_id, "%s's %s defaults to %r (got %r)" % (node.getPluginID(), name, default_id, option))

    def check_bool(node, name, label):
        p = param(node, name)
        check(p.getLabel() == label, "%s's %s is labelled %r (got %r)" % (node.getPluginID(), name, label, p.getLabel()))
        check(not p.get(), "%s's %s defaults to off" % (node.getPluginID(), name))

    def set_choice(node, name, option_id):
        p = param(node, name)
        p.set(option_id)
        check(p.getOption(p.get()) == option_id, "%s's %s is set to %r" % (node.getPluginID(), name, option_id))

    app = None

    def steps():
        global app
        ok = yield ("until", lambda: bool(gui_widgets()), STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        app = NatronGui.natron.getGuiInstance(0)
        require(app is not None, "natron.getGuiInstance(0) returns the main window's app")
        gt.close_all_panels()
        registered = set(NatronGui.natron.getPluginIDs())
        require(GAMUT_ID in registered and LOG_ID in registered, "both ODT converters are registered")

        gt.section("menu")
        menu = menu_at(MENU_PATH)
        require(menu is not None, "the nodes menu has a Color/Transform submenu")
        gamut = yield from create_from_menu(menu, GAMUT_ID)
        log = yield from create_from_menu(menu, LOG_ID)

        gt.section("knobs")
        check_choice(gamut, "inGamut", "In Gamut", "xyz")
        check_choice(gamut, "outGamut", "Out Gamut", "xyz")
        check_bool(gamut, "invert", "Invert")
        check_choice(gamut, "chromaticAdaptation", "Chromatic Adaptation", "cat02")
        check_choice(log, "curve", "Curve", "acescc")
        check_bool(log, "invert", "Invert")

        gt.section("pixel")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        constant = app.createNode("Constant", -1, None, props)
        require(constant is not None, "create Constant", gt.plugin_problem("Constant"))
        param(constant, "color").set(SOURCE[0], SOURCE[1], SOURCE[2], 1.0)
        # Creating a node from the menu wires it to the selected node, so clear any such link first.
        gamut.disconnectInput(0)
        log.disconnectInput(0)
        require(gamut.connectInput(0, constant), "the Constant feeds ODT GamutConvert")
        require(log.connectInput(0, gamut), "ODT GamutConvert feeds ODT LogConvert")
        set_choice(gamut, "inGamut", "ap0")
        set_choice(gamut, "outGamut", "ap1")
        set_choice(log, "curve", "acescct")

        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer", -1, None, props)
        require(viewer is not None, "a Viewer node exists")
        ok = yield ("until", gt.viewer_up, 60.0)
        require(ok, "the viewer is up")
        gt.close_all_panels()
        require(viewer.connectInput(0, log), "the viewer shows ODT LogConvert")
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python wrapper")
        py_viewer.setAInput(0)

        found = visible_of("ViewerGL")
        require(bool(found), "the viewer is visible")
        gl = found[0]
        centre = QPointF(gl.width() / 2.0, gl.height() / 2.0)

        acescg = expected_acescg()
        yield from pick_until(gl, centre, [acescct_encode(v) for v in acescg], "ACES 2065-1 to ACEScg, ACEScct encode")
        gt.shot("m1018-encode.png")

        param(log, "invert").set(True)
        yield from pick_until(gl, centre, [acescct_decode(v) for v in acescg], "ACES 2065-1 to ACEScg, ACEScct decode")
        param(log, "invert").set(False)
        param(gamut, "invert").set(True)
        ap1_to_ap0 = [[0.6954522414, 0.1406786965, 0.1638690622],
                      [0.0447945634, 0.8596711185, 0.0955343182],
                      [-0.0055258826, 0.0040252103, 1.0015006723]]
        inverted = [sum(ap1_to_ap0[r][c] * SOURCE[c] for c in range(3)) for r in range(3)]
        yield from pick_until(gl, centre, [acescct_encode(v) for v in inverted], "Invert on, ACEScct encode")
        gt.shot("m1018-invert.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
