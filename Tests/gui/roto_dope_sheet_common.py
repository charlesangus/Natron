"""Helpers shared by the Roto dope sheet GUI checks, m508_roto_dope_sheet_rows.py and
m812_roto_shape_insert_cost.py. Not a GUI script itself: it runs no checks and never quits.

The scripts import this after putting Tests/gui on sys.path. Widgets and rows are looked up again on
every call, since a PySide wrapper held across a yield can be marked deleted.
"""
import time

from PySide6.QtCore import QMetaObject, Q_ARG
from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

import guitest as gt
from guitest import check, report

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
MAX_SCALING = 2.0
KEY_TIMES = (1.0, 10.0)


def main_window():
    for w in QApplication.topLevelWidgets():
        if isinstance(w, QMainWindow) and w.isVisible():
            return w
    return None


def root_graph():
    graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
    return graphs[0] if graphs else None


def ancestor_of_class(widget, name):
    w = widget
    while w is not None:
        if gt.class_name(w) == name:
            return w
        w = w.parentWidget()
    return None


def make_tab_current(editor, word):
    pane = ancestor_of_class(editor, "TabWidget")
    if pane is None:
        return False
    bars = [w for w in pane.findChildren(QWidget) if gt.class_name(w) == "TabBar"]
    if not bars:
        return False
    for i in range(bars[0].count()):
        if word in bars[0].tabText(i).lower():
            QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
            QApplication.processEvents()
            return True
    return False


def show_tab(word):
    """Brings the tab of the pane holding the dope sheet whose title has word to the front."""
    editors = gt.widgets_of("DopeSheetView")
    return bool(editors) and make_tab_current(editors[0], word)


def startup():
    """Waits for the node graph, activates the main window and closes every settings panel."""
    ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
    gt.require(ok, "node graph widget is up")
    win = main_window()
    gt.require(win is not None, "found the main window")
    win.activateWindow()
    win.raise_()
    ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
    gt.require(ok, "the main window is active")
    gt.close_all_panels()
    yield ("sleep", SETTLE_MS)


def dope_sheet_tree():
    trees = gt.widgets_of("HierarchyView")
    return trees[0] if trees else None


def node_item_rows(label):
    """The dope sheet's rows for the node's shapes, in tree order: [(label, [child labels])].

    Read through the model into plain data, since a widget wrapper held across a yield is
    marked deleted; a row counts as a shape row when it has a Shape child."""
    tree = dope_sheet_tree()
    if tree is None:
        return None
    model = tree.model()
    root = tree.rootIndex()
    for r in range(model.rowCount(root)):
        idx = model.index(r, 0, root)
        if str(idx.data()) != label:
            continue
        rows = []
        for k in range(model.rowCount(idx)):
            kid = model.index(k, 0, idx)
            kids = [str(model.index(c, 0, kid).data()) for c in range(model.rowCount(kid))]
            if "Shape" in kids:
                rows.append((str(kid.data()), kids))
        return rows
    return None


def expected_labels(layer):
    """Render order lists the layer's items last to first."""
    return [c.getLabel() for c in reversed(layer.getChildren())]


def rows_match(label, layer):
    rows = node_item_rows(label)
    want = expected_labels(layer)
    return rows is not None and [r[0] for r in rows] == want


def check_rows(label, layer, what):
    rows = node_item_rows(label)
    want = expected_labels(layer)
    got = [r[0] for r in rows] if rows is not None else None
    check(rows is not None, "%s: the node has a dope sheet row" % what)
    if rows is None:
        return
    check(len(got) == len(want), "%s: %d item rows for %d shapes" % (what, len(got), len(want)))
    check(all("Shape" in r[1] for r in rows), "%s: every item row has a Shape child" % what)
    check(got == want, "%s: the rows are in render order with the right labels" % what)
    if got != want:
        diff = [i for i in range(min(len(got), len(want))) if got[i] != want[i]]
        report("NOTE %s: first mismatches at %r; got %r ... want %r ..." % (
            what, diff[:5], got[:3], want[:3]))


def add_shape(ctx, n, steps=None):
    """One Bezier keyed at KEY_TIMES, timed through the event loop turn that follows.

    steps, if given, maps each call's name to the list its durations in seconds are appended to.
    """
    ox = 40.0 * (n % 20)
    oy = 40.0 * (n // 20)
    pts = [(ox, oy), (ox + 30.0, oy), (ox + 30.0, oy + 30.0), (ox, oy + 30.0)]
    started = time.perf_counter()
    last = [started]

    def step(name):
        now = time.perf_counter()
        if steps is not None:
            steps.setdefault(name, []).append(now - last[0])
        last[0] = now

    bez = ctx.createBezier(pts[0][0], pts[0][1], KEY_TIMES[0])
    step("createBezier")
    if bez is None:
        return None, 0.0
    for k, p in enumerate(pts[1:]):
        bez.addControlPoint(p[0], p[1])
        step("addControlPoint %d" % (k + 1))
    bez.setCurveFinished(True)
    step("setCurveFinished")
    for i, (x, y) in enumerate(pts):
        x += 5.0
        bez.setPointAtIndex(i, KEY_TIMES[1], x, y, x - 8.0, y, x + 8.0, y)
        step("setPointAtIndex %d" % i)
    QApplication.processEvents()
    step("processEvents")
    return bez, time.perf_counter() - started


def mean(values):
    return sum(values) / len(values)


def add_shapes(ctx, what, count, window=20, steps=None):
    """count timed adds; returns the shapes and the time of each add in seconds.

    steps is passed to add_shape() for every add.
    """
    shapes = []
    times = []
    for n in range(count):
        bez, dt = add_shape(ctx, n, steps)
        gt.require(bez is not None, "%s: created Bezier %d" % (what, n))
        shapes.append(bez)
        times.append(dt)
        if n % window == window - 1:
            report("NOTE %s: %d shapes added, last %d adds averaged %.1f ms" % (
                what, n + 1, window, 1000.0 * mean(times[-window:])))
            yield ("sleep", 1)
    return shapes, times


def open_panel(app, node, what):
    app.selectNode(node, True)
    QMetaObject.invokeMethod(root_graph(), "showSelectedNodeSettingsPanel")
    ok = yield ("until", gt.any_panel_open, 10.0)
    check(ok, "%s: the Roto settings panel opened" % what)


def series(times):
    return ",".join("%.2f" % (1000.0 * t) for t in times)
