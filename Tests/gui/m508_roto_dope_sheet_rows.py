"""Adding many Roto shapes keeps the dope sheet's item rows right and its cost per add flat.

Creates a Roto node with its settings panel open and the dope sheet in front, then adds 200
Beziers keyed at frames 1 and 10, timing each add including the event-loop turn that lets the dope
sheet react. It checks every shape has an item row with a Shape child, in render order (the
reverse of the layer's order) with the right labels, deletes 50 shapes, renames one and raises
one, checking the rows after each step, and saves screenshots of the dope sheet.

It then deletes that node and adds 200 shapes to a fresh Roto node whose settings panel is open
with the dope sheet in front, as in the first pass, but whose dope sheet rows were taken out
through DopeSheetView.removeNodeRows. The Roto panel, curve editor and viewer overlay follow the
shapes as before, so that pass times the adds with everything but the dope sheet's work. The dope
sheet's share of an add is the front time less that time, averaged per 20-add window. The share of the last 20 adds
must be at most twice that of the first 20, or at most half the dope-sheet-free time of the last
20 adds, so a dope sheet that redoes work for every row on every add fails on any host, while the
roto engine's own cost of an add, which grows with the shape count, does not count against it.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup). The
two 200-shape passes outlast the default 300 s timeout:
    docker exec -e NATRON_GUI_TEST_OUT=build/m508-shots/out -e GUI_TEST_TIMEOUT=1800 \\
        -w /home/bosley/git/Natron natron-dev \\
        Tests/gui/run-gui-test.sh Tests/gui/m508_roto_dope_sheet_rows.py build/fast/App/Natron
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 1700
SETTLE_MS = 500
SHAPE_COUNT = 200
DELETE_COUNT = 50
EDGE_WINDOW = 20
MAX_SCALING = 2.0
ENGINE_FRACTION = 0.5
KEY_TIMES = (1.0, 10.0)

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, Q_ARG, Q_RETURN_ARG, Qt
    from PySide6.QtWidgets import QApplication, QMainWindow, QTreeWidget, QWidget

    import guitest as gt
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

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

    def add_shape(ctx, n):
        """One Bezier keyed at KEY_TIMES, timed through the event loop turn that follows."""
        ox = 40.0 * (n % 20)
        oy = 40.0 * (n // 20)
        pts = [(ox, oy), (ox + 30.0, oy), (ox + 30.0, oy + 30.0), (ox, oy + 30.0)]
        started = time.perf_counter()
        bez = ctx.createBezier(pts[0][0], pts[0][1], KEY_TIMES[0])
        if bez is None:
            return None, 0.0
        for p in pts[1:]:
            bez.addControlPoint(p[0], p[1])
        bez.setCurveFinished(True)
        for i, (x, y) in enumerate(pts):
            x += 5.0
            bez.setPointAtIndex(i, KEY_TIMES[1], x, y, x - 8.0, y, x + 8.0, y)
        QApplication.processEvents()
        return bez, time.perf_counter() - started

    def mean(values):
        return sum(values) / len(values)

    def add_shapes(ctx, what):
        """SHAPE_COUNT timed adds; returns the shapes and the time of each add in seconds."""
        shapes = []
        times = []
        for n in range(SHAPE_COUNT):
            bez, dt = add_shape(ctx, n)
            gt.require(bez is not None, "%s: created Bezier %d" % (what, n))
            shapes.append(bez)
            times.append(dt)
            if n % 20 == 19:
                report("NOTE %s: %d shapes added, last 20 adds averaged %.1f ms" % (
                    what, n + 1, 1000.0 * mean(times[-20:])))
                yield ("sleep", 1)
        return shapes, times

    def open_panel(node, what):
        app.selectNode(node, True)
        QMetaObject.invokeMethod(root_graph(), "showSelectedNodeSettingsPanel")
        ok = yield ("until", gt.any_panel_open, 10.0)
        check(ok, "%s: the Roto settings panel opened" % what)

    def series(times):
        return ",".join("%.2f" % (1000.0 * t) for t in times)

    def steps():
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

        gt.section("setup")
        roto = app.createNode("Roto")
        gt.require(roto is not None, "created Roto", gt.plugin_problem("Roto"))
        ctx = roto.getRotoContext()
        gt.require(ctx is not None, "Roto has a roto context")
        layer = ctx.getBaseLayer()
        gt.require(layer is not None, "Roto has a base layer")
        label = roto.getLabel()

        yield from open_panel(roto, "front pass")
        editors = gt.widgets_of("DopeSheetView")
        gt.require(editors, "found the dope sheet")
        gt.require(make_tab_current(editors[0], "dope"), "brought the dope sheet's tab to the front")
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: node_item_rows(label) is not None, 10.0)
        gt.require(ok, "the dope sheet shows the Roto node")

        gt.section("add")
        shapes, front_times = yield from add_shapes(ctx, "front pass")
        report("NOTE front pass add times (ms): " + series(front_times))
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: rows_match(label, layer), 30.0)
        check(ok, "the dope sheet shows all %d shapes" % SHAPE_COUNT)
        check_rows(label, layer, "after adding %d shapes" % SHAPE_COUNT)
        check(all(tuple(b.getKeyframes()) == KEY_TIMES for b in shapes),
              "every shape is keyed at frames 1 and 10")
        gt.shot("m508-dope-sheet-%d-shapes.png" % SHAPE_COUNT)

        gt.section("edits")
        doomed = shapes[10:10 + DELETE_COUNT]
        started = time.perf_counter()
        for bez in doomed:
            layer.removeItem(bez)
        QApplication.processEvents()
        report("NOTE deleting %d shapes took %.1f ms" % (DELETE_COUNT, 1000.0 * (time.perf_counter() - started)))
        shapes = shapes[:10] + shapes[10 + DELETE_COUNT:]
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: rows_match(label, layer), 30.0)
        check(ok, "the rows settle after the deletes")
        check_rows(label, layer, "after deleting %d shapes" % DELETE_COUNT)
        check(len(layer.getChildren()) == SHAPE_COUNT - DELETE_COUNT, "the layer holds %d shapes" % (SHAPE_COUNT - DELETE_COUNT))

        renamed = shapes[len(shapes) // 2]
        renamed.setLabel("Renamed Shape")
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: rows_match(label, layer), 30.0)
        check(ok, "the rows settle after the rename")
        check_rows(label, layer, "after renaming one shape")
        rows = node_item_rows(label) or []
        check(sum(1 for r in rows if r[0] == "Renamed Shape") == 1, "the renamed shape has exactly one row")

        raised = shapes[0]
        report("NOTE raising %s from the bottom of the layer to the top" % raised.getLabel())
        layer.insertItem(len(layer.getChildren()), raised)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: rows_match(label, layer), 30.0)
        check(ok, "the rows settle after the raise")
        check_rows(label, layer, "after raising one shape")
        rows = node_item_rows(label) or []
        check(bool(rows) and rows[0][0] == raised.getLabel(), "the raised shape's row is first in render order")
        gt.shot("m508-dope-sheet-after-edits.png")

        gt.section("hidden pass")
        roto.destroy()
        QApplication.processEvents()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        hidden_roto = app.createNode("Roto")
        gt.require(hidden_roto is not None, "created the second Roto", gt.plugin_problem("Roto"))
        hidden_ctx = hidden_roto.getRotoContext()
        gt.require(hidden_ctx is not None, "the second Roto has a roto context")
        hidden_label = hidden_roto.getLabel()
        editors = gt.widgets_of("DopeSheetView")
        gt.require(editors, "hidden pass: found the dope sheet")
        gt.require(make_tab_current(editors[0], "graph"), "hidden pass: brought the node graph's tab to the front")
        ok = yield ("until", lambda: root_graph() is not None, 10.0)
        gt.require(ok, "hidden pass: the node graph is visible")
        yield from open_panel(hidden_roto, "hidden pass")
        editors = gt.widgets_of("DopeSheetView")
        gt.require(editors, "hidden pass: found the dope sheet")
        gt.require(make_tab_current(editors[0], "dope"), "hidden pass: brought the dope sheet's tab to the front")
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: node_item_rows(hidden_label) is not None, 10.0)
        gt.require(ok, "hidden pass: the dope sheet took the node in when its panel opened")
        editors = [w for w in gt.widgets_of("DopeSheetView") if w.isVisible()]
        gt.require(editors, "hidden pass: the dope sheet is visible")
        removed = QMetaObject.invokeMethod(editors[0], "removeNodeRows", Qt.DirectConnection,
                                           Q_RETURN_ARG("bool"), Q_ARG("QString", hidden_label))
        gt.require(bool(removed), "hidden pass: took the node out of the dope sheet")
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        gt.require(gt.any_panel_open(), "hidden pass: the Roto settings panel is still open")
        gt.require(dope_sheet_tree() is not None, "hidden pass: found the dope sheet's tree")
        gt.require(node_item_rows(hidden_label) is None, "hidden pass: the dope sheet has no row for the node")
        hidden_shapes, hidden_times = yield from add_shapes(hidden_ctx, "hidden pass")
        report("NOTE hidden pass add times (ms): " + series(hidden_times))
        check(len(hidden_shapes) == SHAPE_COUNT, "hidden pass: added %d shapes" % SHAPE_COUNT)
        check(node_item_rows(hidden_label) is None, "hidden pass: the node stayed out of the dope sheet")
        check(gt.any_panel_open(), "hidden pass: the Roto settings panel stayed open")

        gt.section("scaling")
        hidden_last = mean(hidden_times[-EDGE_WINDOW:])
        first_share = mean(front_times[:EDGE_WINDOW]) - mean(hidden_times[:EDGE_WINDOW])
        last_share = mean(front_times[-EDGE_WINDOW:]) - hidden_last
        report("NOTE dope sheet share of an add: first %d adds %.2f ms, last %d adds %.2f ms; "
               "dope-sheet-free last %d adds %.2f ms" % (
                   EDGE_WINDOW, 1000.0 * first_share, EDGE_WINDOW, 1000.0 * last_share,
                   EDGE_WINDOW, 1000.0 * hidden_last))
        check(last_share <= MAX_SCALING * first_share or last_share <= ENGINE_FRACTION * hidden_last,
              "the dope sheet's share of the last %d adds is at most %gx that of the first %d, or at most %g of "
              "the dope-sheet-free add time (%.2f ms vs %.2f ms, free %.2f ms)" % (
                  EDGE_WINDOW, MAX_SCALING, EDGE_WINDOW, ENGINE_FRACTION,
                  1000.0 * last_share, 1000.0 * first_share, 1000.0 * hidden_last))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
