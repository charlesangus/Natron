"""Adding 500 Roto shapes with the settings panel open costs the same per add at the end as at the
start, and deleting 50 of them through the panel's remove button is quick.

A first pass adds 500 Beziers to a Roto node with no settings panel open, only to time each call
for comparison. Two passes follow, each on a fresh Roto node whose settings panel is open: in the
first the dope sheet's tab is in front, in the second the node graph's tab is, so the dope sheet is
hidden. Each reports how much of createBezier's growth the open panel adds. Each pass adds
500 Beziers keyed at frames 1 and 10, timing each add through the event-loop turn that follows. It
fails when the last 50 adds average over MAX_SCALING times the first 50, or when the 500th add takes
over MAX_SCALING times the first. It then selects 50 shapes in the panel's curve list, presses the
panel's remove button and checks the time that takes. With NATRON_STALL_LOG naming a file, the
StallMonitor log must show no main-thread stall over 50 ms once the delete call has returned. The
dope sheet's rows must equal the layer's shapes in render order after the adds and after the delete.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec -e NATRON_GUI_TEST_OUT=build/m812-shots/out \\
        -e NATRON_STALL_LOG=build/m812-shots/out/stalls.jsonl -e GUI_TEST_TIMEOUT=900 \\
        -w /home/bosley/git/Natron natron-dev \\
        Tests/gui/run-gui-test.sh Tests/gui/m812_roto_shape_insert_cost.py build/fast/App/Natron
"""
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 850
SHAPE_COUNT = 500
EDGE_WINDOW = 50
DELETE_START = 10
DELETE_COUNT = 50
# A first add well under a millisecond would make twice its time a bound that noise alone breaks.
SINGLE_ADD_FLOOR_S = 0.005
# The target is 700 ms for 50 of 200 shapes. The batched remove still refreshes the tree once over
# every remaining shape, so the bound scales with the shape count.
DELETE_LIMIT_MS = 700.0 * SHAPE_COUNT / 200.0
STALL_LIMIT_MS = 50.0
# The stall a blocking call causes is stamped at the main thread's last heartbeat before the call.
STALL_START_SLACK_MS = 25.0
STALL_LOG = os.environ.get("NATRON_STALL_LOG", "")

try:
    import NatronEngine
    from PySide6.QtCore import QItemSelection, QItemSelectionModel, QMetaObject, Qt
    from PySide6.QtWidgets import QApplication, QTreeWidget

    import guitest as gt
    from guitest import check, report
    from roto_dope_sheet_common import (KEY_TIMES, MAX_SCALING, SETTLE_MS, add_shapes, check_rows,
                                        mean, node_item_rows, open_panel, rows_match, series, show_tab,
                                        startup)

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    held = []

    def hold(obj):
        held.append(obj)
        return obj

    def mono_ms():
        # StallMonitor stamps std::chrono::steady_clock, which is this clock on Linux.
        return time.monotonic() * 1000.0

    def read_stalls():
        out = []
        with open(STALL_LOG) as f:
            for raw in f:
                raw = raw.strip()
                if not raw:
                    continue
                try:
                    s = json.loads(raw)
                    out.append((float(s["start_ms"]), float(s["duration_ms"])))
                except (KeyError, TypeError, ValueError):
                    continue
        return out

    def roto_panel():
        panels = [p for p in gt.widgets_of("RotoPanel") if p.isVisible()]
        return hold(panels[0]) if panels else None

    def curve_tree(panel):
        for tree in panel.findChildren(QTreeWidget):
            if tree.topLevelItemCount() > 0:
                return hold(tree)
        return None

    def model_index(tree, item):
        path = []
        while item is not None:
            parent = item.parent()
            path.append(parent.indexOfChild(item) if parent is not None else tree.indexOfTopLevelItem(item))
            item = parent
        model = tree.model()
        idx = model.index(path.pop(), 0)
        while path:
            idx = model.index(path.pop(), 0, idx)
        return idx

    def select_in_tree(tree, items):
        """Selects all of items in one selection change, as a shift-click over a range does."""
        selection = QItemSelection()
        for item in items:
            found = tree.findItems(item.getLabel(), Qt.MatchExactly | Qt.MatchRecursive, 0)
            if not found:
                return False
            idx = model_index(tree, found[0])
            selection.select(idx, idx)
        tree.selectionModel().select(selection, QItemSelectionModel.ClearAndSelect | QItemSelectionModel.Rows)
        QApplication.processEvents()
        return len(tree.selectedItems()) == len(items)

    def check_scaling(times, what):
        first = mean(times[:EDGE_WINDOW])
        last = mean(times[-EDGE_WINDOW:])
        report("NOTE %s: first %d adds averaged %.2f ms, last %d adds %.2f ms; add 1 took %.2f ms, add %d %.2f ms" % (
            what, EDGE_WINDOW, 1000.0 * first, EDGE_WINDOW, 1000.0 * last,
            1000.0 * times[0], len(times), 1000.0 * times[-1]))
        check(last <= MAX_SCALING * first,
              "%s: the last %d adds average at most %gx the first %d (%.2f ms vs %.2f ms)" % (
                  what, EDGE_WINDOW, MAX_SCALING, EDGE_WINDOW, 1000.0 * last, 1000.0 * first))
        base = max(times[0], SINGLE_ADD_FLOOR_S)
        check(times[-1] <= MAX_SCALING * base,
              "%s: add %d takes at most %gx the first, floored at %.0f ms (%.2f ms vs %.2f ms)" % (
                  what, len(times), MAX_SCALING, 1000.0 * SINGLE_ADD_FLOOR_S,
                  1000.0 * times[-1], 1000.0 * times[0]))

    def delete_through_panel(layer, shapes, what):
        """Removes DELETE_COUNT shapes with the panel's remove button; returns the shapes left."""
        doomed = shapes[DELETE_START:DELETE_START + DELETE_COUNT]
        panel = roto_panel()
        gt.require(panel is not None, "%s: found the Roto panel's curve list" % what)
        tree = curve_tree(panel)
        gt.require(tree is not None, "%s: found the curve list's tree" % what)
        started = time.perf_counter()
        ok = select_in_tree(tree, doomed)
        report("NOTE %s: selecting %d shapes in the curve list took %.1f ms" % (
            what, DELETE_COUNT, 1000.0 * (time.perf_counter() - started)))
        gt.require(ok, "%s: selected %d shapes in the curve list" % (what, DELETE_COUNT))
        # A fresh event-loop turn, so the delete's stall does not run on from the selection's.
        yield ("sleep", SETTLE_MS)

        panel = roto_panel()
        gt.require(panel is not None, "%s: the Roto panel is still open" % what)
        call_start = mono_ms()
        started = time.perf_counter()
        pressed = QMetaObject.invokeMethod(panel, "onRemoveItemButtonClicked")
        QApplication.processEvents()
        delete_ms = 1000.0 * (time.perf_counter() - started)
        call_end = mono_ms()
        gt.require(bool(pressed), "%s: pressed the panel's remove button" % what)
        report("NOTE %s: deleting %d of %d shapes through the panel took %.1f ms" % (
            what, DELETE_COUNT, len(shapes), delete_ms))
        check(delete_ms <= DELETE_LIMIT_MS, "%s: deleting %d of %d shapes takes at most %.0f ms (%.1f ms)" % (
            what, DELETE_COUNT, len(shapes), DELETE_LIMIT_MS, delete_ms))
        left = shapes[:DELETE_START] + shapes[DELETE_START + DELETE_COUNT:]
        check(len(layer.getChildren()) == len(left), "%s: the layer holds %d shapes" % (what, len(left)))
        yield ("sleep", SETTLE_MS)

        if STALL_LOG and os.path.isfile(STALL_LOG):
            stalls = [(s, d) for s, d in read_stalls() if s >= call_start - STALL_START_SLACK_MS]
            own = [d for s, d in stalls if s <= call_end]
            after = [(s - call_end, d) for s, d in stalls if s > call_end and d > STALL_LIMIT_MS]
            report("NOTE %s: stalls during the delete call (ms): %r" % (what, own))
            # The call blocks the main thread for its whole time, which the time bound above covers;
            # what must not stall is the work the delete leaves to later event-loop turns.
            check(not after, "%s: no main-thread stall over %.0f ms after the delete call (got %r)" % (
                what, STALL_LIMIT_MS, after[:5]))
        else:
            report("NOTE %s: NATRON_STALL_LOG does not name a file; stalls were not checked" % what)
        return left

    def report_steps(steps, what):
        for name, durations in steps.items():
            first = mean(durations[:EDGE_WINDOW])
            last = mean(durations[-EDGE_WINDOW:])
            report("NOTE %s step %s: first %d adds averaged %.2f ms, last %d adds %.2f ms (%.2fx)" % (
                what, name, EDGE_WINDOW, 1000.0 * first, EDGE_WINDOW, 1000.0 * last,
                last / first if first > 0.0 else 0.0))

    def create_bezier_growth(steps):
        durations = steps.get("createBezier", [])
        if not durations:
            return 0.0
        return mean(durations[-EDGE_WINDOW:]) - mean(durations[:EDGE_WINDOW])

    def run_closed_pass(what):
        roto = app.createNode("Roto")
        gt.require(roto is not None, "%s: created Roto" % what, gt.plugin_problem("Roto"))
        ctx = roto.getRotoContext()
        gt.require(ctx is not None, "%s: Roto has a roto context" % what)
        check(not gt.any_panel_open(), "%s: no settings panel is open" % what)
        gt.section(what + ": add")
        steps = {}
        yield from add_shapes(ctx, what, SHAPE_COUNT, EDGE_WINDOW, steps)
        report_steps(steps, what)
        roto.destroy()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        return steps

    def report_panel_share(steps, closed_steps, what):
        with_panel = create_bezier_growth(steps)
        without_panel = create_bezier_growth(closed_steps)
        report("NOTE %s: createBezier's last %d adds average %.2f ms over its first %d with the settings "
               "panel open and %.2f ms over with no panel open; the settings panel's widgets account "
               "for %.2f ms of that growth" % (
                   what, EDGE_WINDOW, 1000.0 * with_panel, EDGE_WINDOW, 1000.0 * without_panel,
                   1000.0 * (with_panel - without_panel)))

    def run_pass(what, dope_in_front, previous, closed_steps):
        if previous is not None:
            previous.destroy()
            QApplication.processEvents()
            gt.close_all_panels()
            yield ("sleep", SETTLE_MS)
        roto = app.createNode("Roto")
        gt.require(roto is not None, "%s: created Roto" % what, gt.plugin_problem("Roto"))
        ctx = roto.getRotoContext()
        gt.require(ctx is not None, "%s: Roto has a roto context" % what)
        layer = ctx.getBaseLayer()
        gt.require(layer is not None, "%s: Roto has a base layer" % what)
        label = roto.getLabel()

        gt.require(show_tab("graph"), "%s: brought the node graph's tab to the front" % what)
        yield from open_panel(app, roto, what)
        gt.require(show_tab("dope"), "%s: brought the dope sheet's tab to the front" % what)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: node_item_rows(label) is not None, 10.0)
        gt.require(ok, "%s: the dope sheet took the node in" % what)
        if not dope_in_front:
            gt.require(show_tab("graph"), "%s: hid the dope sheet behind the node graph" % what)
            yield ("sleep", SETTLE_MS)
        visible = [w for w in gt.widgets_of("DopeSheetView") if w.isVisible()]
        gt.require(bool(visible) == dope_in_front, "%s: the dope sheet is %s" % (
            what, "visible" if dope_in_front else "hidden"))

        gt.section(what + ": add")
        steps = {}
        shapes, times = yield from add_shapes(ctx, what, SHAPE_COUNT, EDGE_WINDOW, steps)
        report("NOTE %s add times (ms): %s" % (what, series(times)))
        report_steps(steps, what)
        report_panel_share(steps, closed_steps, what)
        check(gt.any_panel_open(), "%s: the Roto settings panel stayed open" % what)
        check(all(tuple(b.getKeyframes()) == KEY_TIMES for b in shapes),
              "%s: every shape is keyed at frames 1 and 10" % what)
        check_scaling(times, what)
        if not dope_in_front:
            check(show_tab("dope"), "%s: brought the dope sheet's tab to the front" % what)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: rows_match(label, layer), 30.0)
        check(ok, "%s: the dope sheet shows all %d shapes" % (what, SHAPE_COUNT))
        check_rows(label, layer, "%s: after adding %d shapes" % (what, SHAPE_COUNT))
        gt.shot("m812-%s-%d-shapes.png" % (what.replace(" ", "-"), SHAPE_COUNT))

        gt.section(what + ": delete")
        if not dope_in_front:
            check(show_tab("graph"), "%s: hid the dope sheet again" % what)
            yield ("sleep", SETTLE_MS)
        shapes = yield from delete_through_panel(layer, shapes, what)
        if not dope_in_front:
            check(show_tab("dope"), "%s: brought the dope sheet's tab to the front" % what)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: rows_match(label, layer), 30.0)
        check(ok, "%s: the rows settle after the delete" % what)
        check_rows(label, layer, "%s: after deleting %d shapes" % (what, DELETE_COUNT))
        return roto

    def steps():
        yield from startup()
        closed_steps = yield from run_closed_pass("closed pass")
        roto = yield from run_pass("front pass", True, None, closed_steps)
        yield from run_pass("hidden pass", False, roto, closed_steps)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
