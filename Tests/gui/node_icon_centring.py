"""Checks that non-square node icons are centred in the Filter toolbar button and the Filter menu.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/node_icon_centring.py

Asserts:
  - the bounding-box centre of the opaque pixels (alpha > 8) of the Filter toolbar button's icon is within 1 px of the icon rect's centre;
  - the same holds for the Blur entry's icon in the Filter menu.

Shots: node-icon-centring-toolbar.png (the toolbox), node-icon-centring-filter-menu.png (the Filter menu open).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 120
TOLERANCE_PX = 1.0
ALPHA_THRESHOLD = 8

PROP_OWNED = "natronPluginOwned"
PROP_GROUPING = "natronGrouping"

try:
    import NatronGui
    from PySide6.QtCore import QSize
    from PySide6.QtWidgets import QApplication, QGraphicsView, QMenu, QToolBar

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def graph_up():
        guis = gui_widgets()
        return bool(guis) and any(gt.class_name(g) == "NodeGraph" and g.isVisible()
                                  for g in guis[0].findChildren(QGraphicsView))

    def filter_button(gui):
        bars = gui.findChildren(QToolBar)
        if not bars:
            return None
        for a in bars[0].actions():
            w = bars[0].widgetForAction(a)
            if w is not None and hasattr(w, "menu") and gt.menu_of(w) is not None:
                if gt.menu_of(w).menuAction().property(PROP_GROUPING) == "Filter":
                    return w
        return None

    def bbox_centre_offset(icon, size):
        # The pixmap is rendered at the icon rect's size, so its centre is the icon rect's centre.
        image = icon.pixmap(QSize(size, size)).toImage()
        w, h = image.width(), image.height()
        x0 = y0 = None
        x1 = y1 = -1
        for y in range(h):
            for x in range(w):
                if image.pixelColor(x, y).alpha() > ALPHA_THRESHOLD:
                    if x0 is None or x < x0:
                        x0 = x
                    if y0 is None or y < y0:
                        y0 = y
                    x1 = max(x1, x)
                    y1 = max(y1, y)
        if x0 is None:
            return None
        return ((x0 + x1 + 1) / 2.0 - w / 2.0, (y0 + y1 + 1) / 2.0 - h / 2.0)

    def check_centred(label, icon, size):
        check(not icon.isNull(), label + " has an icon")
        off = bbox_centre_offset(icon, size)
        check(off is not None, label + " icon has opaque pixels")
        if off is not None:
            check(abs(off[0]) <= TOLERANCE_PX and abs(off[1]) <= TOLERANCE_PX,
                  "%s icon bounding-box centre is within %g px of the icon rect centre (offset %.2f, %.2f)" %
                  (label, TOLERANCE_PX, off[0], off[1]))

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("filter toolbar button")
        button = filter_button(gui)
        require(button is not None, "the toolbox has a Filter button")
        check(button.iconSize().width() == button.iconSize().height() and button.iconSize().width() >= 24,
              "the Filter toolbar button has a square icon size of at least 24 px (%dx%d)" %
              (button.iconSize().width(), button.iconSize().height()))
        check_centred("the Filter toolbar button", button.icon(), button.iconSize().width())
        button.grab().save(os.path.join(gt.OUT, "node-icon-centring-button.png"))
        gt.shot("node-icon-centring-toolbar.png")

        gt.section("Blur in the Filter menu")
        menu = gt.menu_of(button)
        blur = None
        for a in menu.actions():
            if a.text().replace("&", "") == "Blur" and gt.menu_of(a) is None:
                blur = a
        require(blur is not None, "the Filter menu lists Blur")
        menu_icon_size = menu.style().pixelMetric(menu.style().PixelMetric.PM_SmallIconSize)
        check_centred("the Blur menu entry", blur.icon(), menu_icon_size)

        menu.popup(button.mapToGlobal(button.rect().bottomLeft()))
        yield ("sleep", SETTLE_MS)
        check(menu.isVisible(), "the Filter menu opens from its button")
        gt.shot("node-icon-centring-filter-menu.png")
        menu.close()
        popup = QApplication.activePopupWidget()
        if isinstance(popup, QMenu):
            popup.close()
        yield ("sleep", SETTLE_MS)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
