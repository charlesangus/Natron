"""The 3D view's stale cue keeps clear of the HUD text.

Graph: GeoPrimitive -> GeoScatter -> Viewer1. With the Corner Dot style and no delay, a slow
scatter makes the cue show twice:
  - wide view: the cue sits at the view's top right, beside the HUD;
  - narrow view (about 200 px wide): the cue's rect does not intersect the HUD's text rect, and
    is still right-aligned, below the HUD block.

The HUD rect is rebuilt from the view's published HUD lines and its font, from the view's top
left at (8, 6) as the view draws them. The measured rects are in the check text.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m710-stale-cue-wide.png,
m710-stale-cue-narrow.png) and results.txt go to $NATRON_GUI_TEST_OUT (default
build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
SCATTER_COUNT = 20000
SLOW_COUNTS = (2000000, 2100000)
STYLE_CORNER_DOT = 2
NARROW_WIDTH = 200
HUD_LEFT = 8
HUD_TOP = 6
EDGE_SLACK = 24

try:
    import NatronEngine
    from PySide6.QtCore import QRect
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, shot, viewer_up

    sphere = app.createNode("GeoPrimitive")
    require(sphere is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    scatter = app.createNode("GeoScatter")
    require(scatter is not None, "create GeoScatter", plugin_problem("GeoScatter"))
    require(scatter.connectInput(0, sphere), "connect the GeoScatter to the GeoPrimitive")
    count = scatter.getParam("count")
    require(count is not None, "GeoScatter has a count parameter")
    count.setValue(SCATTER_COUNT)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    sphere.setPosition(0, 0)
    scatter.setPosition(0, 100)
    viewer.setPosition(0, 240)

    def view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and not v.property("natronSceneComposing"))

    def hud_rect(v):
        metrics = v.fontMetrics()
        lines = [str(v.property(name) or "") for name in ("natronSceneHud", "natronSceneBudgetHud", "natronSceneLoadsHeldHud")]
        shown = [line for line in lines if line]
        if not shown:
            return None
        widest = max(metrics.horizontalAdvance(line) for line in shown)
        geometry = v.geometry()
        return QRect(geometry.left() + HUD_LEFT, geometry.top() + HUD_TOP,
                     min(widest, max(0, geometry.width() - 2 * HUD_LEFT)), len(shown) * metrics.height())

    def cue_state():
        """(the view's geometry, the cue's, the HUD text's), each None when absent. Nothing is held
        across a call or a yield: a cue part's wrapper dies with its C++ widget."""
        try:
            v = view()
            if v is None:
                return (None, None, None)
            corner = None
            for w in QApplication.allWidgets():
                if w.objectName() == "natronSceneStaleCue":
                    corner = w
                    break
            cue = corner.geometry() if corner is not None and corner.isVisible() and bool(v.property("natronStaleCueVisible")) else None
            return (v.geometry(), cue, hud_rect(v))
        except RuntimeError:
            return (None, None, None)

    def fmt(rect):
        return "none" if rect is None else "(%d,%d %dx%d)" % (rect.x(), rect.y(), rect.width(), rect.height())

    def describe():
        view_rect, cue, hud = cue_state()
        return "view %s, cue %s, HUD text %s" % (fmt(view_rect), fmt(cue), fmt(hud))

    def cue_up():
        view_rect, cue, hud = cue_state()
        return cue is not None and hud is not None

    def cue_clear_of_hud():
        view_rect, cue, hud = cue_state()
        return cue is not None and hud is not None and not cue.intersects(hud)

    def slow_scatter(value):
        count.setValue(value)
        ok = yield ("until", cue_up, POLL_TIMEOUT_S)
        return ok

    def steps():
        require(viewer.connectInput(0, scatter), "connect the Viewer to the GeoScatter")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the scatter (%r)" % (view().property("natronSceneError") if view() else None,))
        yield ("sleep", SETTLE_MS)

        settings = NatronEngine.natron.getSettings()
        style = settings.getParam("staleCueStyle")
        delay = settings.getParam("staleCueDelay")
        require(style is not None and delay is not None, "Settings has staleCueStyle and staleCueDelay")
        saved = (style.getValue(), delay.getValue())
        style.setValue(STYLE_CORNER_DOT)
        delay.setValue(0)
        try:
            ok = yield from slow_scatter(SLOW_COUNTS[0])
            check(ok, "wide: the cue shows while the scatter is out of date (%s)" % describe())
            if ok:
                view_rect, cue, hud = cue_state()
                if cue is not None and view_rect is not None:
                    check(view_rect.right() - cue.right() <= EDGE_SLACK and cue.top() - view_rect.top() <= EDGE_SLACK,
                          "wide: the cue stays at the view's top right (%s)" % describe())
                    check(hud is None or not cue.intersects(hud), "wide: the cue does not cover the HUD (%s)" % describe())
                shot("m710-stale-cue-wide.png")
            ok = yield ("until", lambda: scene_drawn() and cue_state()[1] is None, POLL_TIMEOUT_S)
            check(ok, "wide: the cue goes once the view has caught up")

            v = view()
            require(v is not None, "the 3D view is still there")
            v.setFixedWidth(NARROW_WIDTH)
            ok = yield ("until", lambda: view() is not None and view().width() == NARROW_WIDTH, POLL_TIMEOUT_S)
            check(ok, "the 3D view is narrowed to %d px (%s)" % (NARROW_WIDTH, describe()))
            ok = yield from slow_scatter(SLOW_COUNTS[1])
            check(ok, "narrow: the cue shows while the scatter is out of date (%s)" % describe())
            if ok:
                ok = yield ("until", cue_clear_of_hud, POLL_TIMEOUT_S)
                check(ok, "narrow: the cue's rect does not intersect the HUD text's rect (%s)" % describe())
                view_rect, cue, hud = cue_state()
                if cue is not None and view_rect is not None and hud is not None:
                    check(cue.top() > hud.bottom(), "narrow: the cue sits below the HUD block (%s)" % describe())
                    check(view_rect.right() - cue.right() <= EDGE_SLACK,
                          "narrow: the cue stays right-aligned (%s)" % describe())
                shot("m710-stale-cue-narrow.png")
            ok = yield ("until", lambda: scene_drawn() and cue_state()[1] is None, POLL_TIMEOUT_S)
            check(ok, "narrow: the cue goes once the view has caught up")
            v = view()
            if v is not None:
                v.setMinimumWidth(0)
                v.setMaximumWidth(16777215)
        finally:
            style.setValue(saved[0])
            delay.setValue(saved[1])
            count.setValue(SCATTER_COUNT)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
