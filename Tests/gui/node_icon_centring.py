"""Checks that non-square node icons are centred in the Filter toolbar button and the Filter menu.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/node_icon_centring.py

Asserts:
  - the bounding-box centre of the opaque pixels (alpha > 8) of the Filter toolbar button's icon is within 1 px of the icon rect's centre;
  - the same holds for the Blur entry's icon in the Filter menu;
  - the Blur icon pixmap and its drawn slot (icon left edge to text start on the menu grab) are at least MIN_MENU_ICON_PX, and the gap between the icon's visible right edge and the start of the text is at most MAX_ICON_TEXT_GAP_PX (measured on a grab of the menu), and the left margin (menu edge to the icon's visible left edge) differs from that gap by at most MAX_MARGIN_GAP_DIFF_PX.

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
MIN_MENU_ICON_PX = 20
MAX_ICON_TEXT_GAP_PX = 12
MAX_MARGIN_GAP_DIFF_PX = 1
COLOUR_DELTA = 40
GAP_RUN_PX = 3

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

    def row_columns(image, rect):
        # Columns of the row holding something other than the menu background (sampled at the row's right edge).
        bg = image.pixelColor(rect.right() - 2, rect.center().y())
        cols = []
        for x in range(rect.left() + 1, rect.right() - 1):
            hit = False
            for y in range(rect.top() + 2, rect.bottom() - 1):
                c = image.pixelColor(x, y)
                if (abs(c.red() - bg.red()) + abs(c.green() - bg.green()) + abs(c.blue() - bg.blue())) > COLOUR_DELTA:
                    hit = True
                    break
            cols.append(hit)
        return [rect.left() + 1 + i for i, h in enumerate(cols) if h]

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("filter toolbar button")
        button = filter_button(gui)
        require(button is not None, "the toolbox has a Filter button")
        check(button.iconSize().width() == button.iconSize().height(),
              "the Filter toolbar button has a square icon size (%dx%d)" %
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

        gt.section("Blur icon size and gap in the open menu")
        sizes = blur.icon().availableSizes()
        drawn = max([sz.width() for sz in sizes] or [0])
        check(drawn >= MIN_MENU_ICON_PX,
              "the Blur menu icon pixmap is at least %d px (pixmap %d)" % (MIN_MENU_ICON_PX, drawn))
        image = menu.grab().toImage()
        image.save(os.path.join(gt.OUT, "node-icon-centring-filter-menu-grab.png"))
        rect = menu.actionGeometry(blur)
        cols = row_columns(image, rect)
        require(len(cols) > 0, "the Blur row has visible content")
        icon_right = cols[0]
        text_start = None
        for prev, cur in zip(cols, cols[1:]):
            icon_right = prev
            if cur - prev > GAP_RUN_PX:
                text_start = cur
                break
        require(text_start is not None, "the Blur row has an icon followed by text")
        slot = text_start - cols[0]
        check(slot >= MIN_MENU_ICON_PX,
              "the Blur icon is drawn at least %d px wide in the menu row (icon left edge to text start %d px)" %
              (MIN_MENU_ICON_PX, slot))
        gap = text_start - icon_right - 1
        check(gap <= MAX_ICON_TEXT_GAP_PX,
              "the gap between the Blur icon's right edge and its text is at most %d px (%d px)" %
              (MAX_ICON_TEXT_GAP_PX, gap))
        left_margin = cols[0] - rect.left()
        check(left_margin <= MAX_ICON_TEXT_GAP_PX,
              "the Blur icon sits close to the menu's left edge (%d px)" % left_margin)
        check(abs(left_margin - gap) <= MAX_MARGIN_GAP_DIFF_PX,
              "the left margin and the icon-to-text gap differ by at most %d px (margin %d, gap %d)" %
              (MAX_MARGIN_GAP_DIFF_PX, left_margin, gap))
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
