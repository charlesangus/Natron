"""No grey or partial frame is presented while a knob upstream of native geometry is dragged.

With NATRON_SCENE_RECORD_PRESENTS set, the 3D view records every frame it presents: the fraction of
its pixels of the frame's own background colour (read before the overlays are drawn), and the paint
branch that drew it: fresh (a frame the render thread finished), reuse (the last frame again),
clear and blank (the view cleared to the background) or standin. They are published as
natronScenePresents, a list of [serial, branch, backgroundFraction, epochMs] with the newest last,
and natronScenePresentCount.

Graph: GeoPrimitive (cube) -> GeoTransform -> GeoScatter, the Viewer on the GeoTransform for the
translate drag and on the GeoScatter for the count and radius drags. Each drag is a burst of value
changes with a short wait after each, as a slider drag is (see m559_geo_drag_keeps_frame.py).

The radius drag moves Max Relax Radius with Scale Radii By so large that the cap always binds, so
every point's pscale output is the knob's value while relax is off and the points stay put. Each
step is a full rescatter, not a one-attribute update.

A drag fails when:
  - a frame presented during it, or while it settles, is a clear or blank paint;
  - the geometry coverage g (1 - background fraction) of any such frame is outside the band the frames
    before and after the drag span, widened by a relative slack, so an all-background frame (g = 0) is
    out of it however sparse the scene. A partial frame is caught only when its coverage falls below
    that band: one between the endpoints, as a count drag's partly drawn frame can be, passes;
  - fewer than MIN_FRESH of its frames were fresh, so a drag that only reused the old frame passes nothing;
  - the view does not end on the final value: the published natronGeoBounds are not those of the final
    translate, natronGeoShownPoints is not the final count (or the fixed count during the radius drag),
    the settled radius frame covers no more than the one before the drag, or the frame it settles on
    differs in coverage from the one the final value renders when set again from outside the drag.
Every frame recorded for the drag is written to results.txt, pass or fail.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))
os.environ["NATRON_SCENE_RECORD_PRESENTS"] = "1"

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
STEP_MS = 40
STEPS = 30
CUBE = 2
LOW_FACTOR = 0.6
HIGH_FACTOR = 1.0 / LOW_FACTOR
G_NOISE = 0.005
MIN_FRESH = STEPS // 3
SAME_FRAME_TOL = 0.005
BOUNDS_TOL = 1e-3
TRANSLATE_START = (0.0, 0.0, 0.0)
TRANSLATE_END = (0.6, 0.3, 0.0)
COUNT_START = 100
COUNT_END = 800
RADIUS_FIXED = 0.05
RADIUS_START = 0.04
RADIUS_END = 0.09
SCATTER_COUNT = 200

try:
    from PySide6.QtTest import QTest
    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import QApplication

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(CUBE)
    xform = make("GeoTransform", "Xform", 0, 120)
    require(xform.connectInput(0, cube), "connect Cube into Xform")
    translate = xform.getParam("translate")
    translate.set(*TRANSLATE_START)
    scatter = make("GeoScatter", "Scatter", 200, 120)
    require(scatter.connectInput(0, xform), "connect Xform into Scatter")
    scatter.getParam("generate").setValue(0)
    scatter.getParam("totalCount").setValue(SCATTER_COUNT)
    scatter.getParam("relaxPoints").setValue(False)
    scatter.getParam("useOutputRadiusAttribute").setValue(True)
    scatter.getParam("scaleRadiiBy").setValue(1000.0)
    scatter.getParam("useMaxRelaxRadius").setValue(True)
    scatter.getParam("maxRelaxRadius").setValue(RADIUS_FIXED)
    count_knob = scatter.getParam("totalCount")
    radius_knob = scatter.getParam("maxRelaxRadius")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def caught_up():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and not v.property("natronSceneOutOfDate")
                and not v.property("natronSceneComposing"))

    def records():
        return [list(r) for r in (prop("natronScenePresents") or [])]

    def present_count():
        return int(prop("natronScenePresentCount", 0) or 0)

    def last_record():
        found = records()
        return found[-1] if found else None

    def settle():
        ok = yield ("until", caught_up, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        v = view()
        if v is not None:
            v.update()
        yield ("sleep", SETTLE_MS)
        return ok

    def frame_all():
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A, Qt.NoModifier)
        QApplication.processEvents()

    def show(node):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getScriptName())
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        view().setProperty("natronGeoPublishBounds", True)
        ok = yield from settle()
        require(ok, "the 3D view shows %s (%r)" % (node.getScriptName(), prop("natronSceneError")))
        n = present_count()
        view().update()
        ok = yield ("until", lambda: present_count() > n, POLL_TIMEOUT_S)
        require(ok, "the view records a present (NATRON_SCENE_RECORD_PRESENTS is read at each paint)")

    def drag(label, values, apply, final_ok):
        """Applies each value in turn as a drag does and judges every frame presented from the first
        step until the view has settled; final_ok(): why the view is not on the last value, or ''."""
        section(label)
        before = last_record()
        require(before is not None, label + ": a frame was presented before the drag")
        first = before[0]
        for value in values:
            apply(value)
            yield ("sleep", STEP_MS)
        ok = yield from settle()
        check(ok, label + ": the view settles with no error (%r)" % (prop("natronSceneError"),))
        after = last_record()
        window = [r for r in records() if r[0] > first]
        g_before = 1.0 - before[2]
        g_after = 1.0 - after[2]
        lo = min(g_before, g_after) * LOW_FACTOR - G_NOISE
        hi = max(g_before, g_after) * HIGH_FACTOR + G_NOISE

        def inside(r):
            return lo <= 1.0 - r[2] <= hi

        branches = {}
        for r in window:
            branches[r[1]] = branches.get(r[1], 0) + 1
        fresh = branches.get("fresh", 0)
        cleared = [r for r in window if r[1] in ("clear", "blank")]
        outside = [r for r in window if not inside(r)]
        problems = []
        if fresh < MIN_FRESH:
            problems.append("only %d fresh frames presented, need %d" % (fresh, MIN_FRESH))
        if cleared:
            problems.append("%d frames were cleared to the background" % len(cleared))
        if outside:
            problems.append("%d frames have coverage outside [%.4f, %.4f]" % (len(outside), lo, hi))
        reason = final_ok()
        if reason:
            problems.append(reason)
        check(not problems, "%s: no grey or partial frame presented, and the drag ends on its final value%s"
              % (label, (" (" + "; ".join(problems) + ")") if problems else ""))
        report("NOTE %s: before %r, after %r, %d frames presented, branches %r, coverage band [%.4f, %.4f]" % (
            label, before, after, len(window), branches, lo, hi))
        for r in window:
            report("NOTE %s: frame %d branch %s background %.4f coverage %.4f at %.1f%s" % (
                label, r[0], r[1], r[2], 1.0 - r[2], r[3], "" if inside(r) else "  <- OUT OF BAND"))
        shot("m626-" + label + ".png")
        return after

    def settled_fraction_again(value, apply, other):
        """The background fraction the view settles on when the final value is set from outside a
        drag, after moving away from it."""
        apply(other)
        yield from settle()
        apply(value)
        yield from settle()
        return last_record()[2]

    def steps():
        yield from show(xform)

        def translate_values():
            return [tuple(TRANSLATE_START[i] + (TRANSLATE_END[i] - TRANSLATE_START[i]) * k / STEPS for i in range(3))
                    for k in range(1, STEPS + 1)]

        def bounds_reason():
            b = prop("natronGeoBounds")
            if not b or len(b) != 6:
                return "no natronGeoBounds"
            centre = [(float(b[i]) + float(b[i + 3])) * 0.5 for i in range(3)]
            if any(abs(centre[i] - TRANSLATE_END[i]) > BOUNDS_TOL for i in range(3)):
                return "bounds centre %r is not the final translate %r" % (centre, TRANSLATE_END)
            return ""

        yield from drag("translate", translate_values(), lambda t: translate.set(*t), bounds_reason)

        yield from show(scatter)
        translate.set(*TRANSLATE_START)
        yield from settle()
        frame_all()
        yield from settle()

        counts = [int(COUNT_START + (COUNT_END - COUNT_START) * k / STEPS) for k in range(1, STEPS + 1)]
        count_knob.setValue(COUNT_START)
        yield from settle()

        def shown_points_reason(wanted):
            shown = int(prop("natronGeoShownPoints", -1) or -1)
            if shown != wanted:
                return "the view shows %d points, not %d" % (shown, wanted)
            return ""

        def count_reason():
            return shown_points_reason(COUNT_END)

        after = yield from drag("count", counts, lambda c: count_knob.setValue(c), count_reason)
        again = yield from settled_fraction_again(COUNT_END, lambda c: count_knob.setValue(c), COUNT_START)
        check(abs(after[2] - again) <= SAME_FRAME_TOL,
              "count: the frame the drag ends on (%.4f) is the one the final value renders (%.4f)" % (after[2], again))

        count_knob.setValue(SCATTER_COUNT)
        radius_knob.setValue(RADIUS_START)
        yield from settle()
        scales = [RADIUS_START + (RADIUS_END - RADIUS_START) * k / STEPS for k in range(1, STEPS + 1)]

        start = last_record()

        def radius_reason():
            reason = shown_points_reason(SCATTER_COUNT)
            if reason:
                return reason
            end = last_record()
            g_start = 1.0 - start[2]
            g_end = 1.0 - end[2]
            if g_end <= g_start + G_NOISE:
                return "coverage %.4f did not grow from %.4f as the points widened" % (g_end, g_start)
            return ""

        after = yield from drag("radius", scales, lambda s: radius_knob.setValue(s), radius_reason)
        again = yield from settled_fraction_again(RADIUS_END, lambda s: radius_knob.setValue(s), RADIUS_START)
        check(abs(after[2] - again) <= SAME_FRAME_TOL,
              "radius: the frame the drag ends on (%.4f) is the one the final value renders (%.4f)" % (after[2], again))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
