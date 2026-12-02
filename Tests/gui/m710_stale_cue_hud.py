"""The 3D view's stale cue keeps clear of the HUD text.

Graph: GeoPrimitive -> GeoScatter -> Viewer1. With the Corner Dot style and no delay, a slow
scatter makes the cue show twice:
  - wide view: the cue sits at the view's top right, beside the HUD;
  - narrow view (about 200 px wide): the cue's rect does not intersect the HUD's text rect, and
    is still right-aligned, below the HUD block.

The HUD rect is the view's natronSceneHudRect property. The measured rects are in the check text.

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
EDGE_SLACK = 24
# The cue widget pads its drawn area by SceneStaleCueOverlay::kCornerPad on every side;
# placement is of the drawn area.
CUE_PAD = 2

try:
    import NatronEngine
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
        rect = v.property("natronSceneHudRect")
        if rect is None or rect.isNull():
            return None
        geometry = v.geometry()
        return rect.translated(geometry.left(), geometry.top())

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

    def describe_snap(snap):
        return "view %s, cue %s, HUD text %s" % (fmt(snap[0]), fmt(snap[1]), fmt(snap[2]))

    def slow_scatter(value, snap):
        def cue_up():
            state = cue_state()
            if state[1] is not None and state[2] is not None:
                snap[:] = state
                return True
            return False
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
            snap = []
            ok = yield from slow_scatter(SLOW_COUNTS[0], snap)
            if ok:
                shot("m710-stale-cue-wide.png")
                view_rect, cue, hud = snap
                check(True, "wide: the cue shows while the scatter is out of date (%s)" % describe_snap(snap))
                check(view_rect.right() - cue.right() <= EDGE_SLACK and cue.top() - view_rect.top() <= EDGE_SLACK,
                      "wide: the cue stays at the view's top right (%s)" % describe_snap(snap))
                drawn = cue.adjusted(CUE_PAD, CUE_PAD, -CUE_PAD, -CUE_PAD)
                check(not drawn.intersects(hud), "wide: the cue does not cover the HUD (%s)" % describe_snap(snap))
            else:
                check(False, "wide: the cue shows while the scatter is out of date (%s)" % describe())
            ok = yield ("until", lambda: scene_drawn() and cue_state()[1] is None, POLL_TIMEOUT_S)
            check(ok, "wide: the cue goes once the view has caught up")

            v = view()
            require(v is not None, "the 3D view is still there")
            v.setFixedWidth(NARROW_WIDTH)
            ok = yield ("until", lambda: view() is not None and view().width() == NARROW_WIDTH, POLL_TIMEOUT_S)
            check(ok, "the 3D view is narrowed to %d px (%s)" % (NARROW_WIDTH, describe()))
            snap = []
            ok = yield from slow_scatter(SLOW_COUNTS[1], snap)
            if ok:
                shot("m710-stale-cue-narrow.png")
                view_rect, cue, hud = snap
                check(True, "narrow: the cue shows while the scatter is out of date (%s)" % describe_snap(snap))
                drawn = cue.adjusted(CUE_PAD, CUE_PAD, -CUE_PAD, -CUE_PAD)
                check(not drawn.intersects(hud),
                      "narrow: the cue's rect does not intersect the HUD text's rect (%s)" % describe_snap(snap))
                check(drawn.top() > hud.bottom(), "narrow: the cue sits below the HUD block (%s)" % describe_snap(snap))
                check(view_rect.right() - cue.right() <= EDGE_SLACK,
                      "narrow: the cue stays right-aligned (%s)" % describe_snap(snap))
            else:
                check(False, "narrow: the cue shows while the scatter is out of date (%s)" % describe())
            ok = yield ("until", lambda: scene_drawn() and cue_state()[1] is None, POLL_TIMEOUT_S)
            check(ok, "narrow: the cue goes once the view has caught up")
        finally:
            v = view()
            if v is not None:
                v.setMinimumWidth(0)
                v.setMaximumWidth(16777215)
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
