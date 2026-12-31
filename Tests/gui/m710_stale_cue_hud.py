"""The 3D view's stale cue keeps clear of the HUD text.

Graph: GeoPrimitive -> GeoScatter -> Viewer1. With the Corner Dot style and no delay, a slow
scatter makes the cue show twice:
  - wide view: the cue sits at the view's top right, beside the HUD;
  - narrow view (the viewer's tool and display bars hidden, its pane split off and narrowed to
    about 200 px, the view filling it): the cue's rect does not intersect the HUD's text rect, and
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
WIDTH_SLACK = 30
VIEWER_TAB = "Viewer1"
SIDE_BAR_TOGGLES = ("viewerToggleToolBar", "viewerToggleDisplayBar")
# natronSceneStaleCueRect pads the cue's drawn area by SceneStaleCue::kCornerPad on every side;
# placement is of the drawn area.
CUE_PAD = 2

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtGui import QAction
    from PySide6.QtWidgets import QApplication, QSplitter, QWidget

    from guitest import check, class_name, finish, plugin_problem, report, require, run, shot, viewer_up

    sphere = app.createNode("GeoPrimitive")
    require(sphere is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    scatter = app.createNode("GeoScatter")
    require(scatter is not None, "create GeoScatter", plugin_problem("GeoScatter"))
    require(scatter.connectInput(0, sphere), "connect the GeoScatter to the GeoPrimitive")
    scatter.getParam("relaxPoints").setValue(False)
    count = scatter.getParam("totalCount")
    require(count is not None, "GeoScatter has a totalCount parameter")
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
        """(the view's geometry, the cue's, the HUD text's), each None when absent, in the view's
        parent. Nothing is held across a call or a yield."""
        try:
            v = view()
            if v is None:
                return (None, None, None)
            corner = v.property("natronSceneStaleCueRect")
            cue = None
            if corner is not None and not corner.isNull() and bool(v.property("natronStaleCueVisible")):
                geometry = v.geometry()
                cue = corner.translated(geometry.left(), geometry.top())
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

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def set_side_bars(shown, names):
        """Sets the view's ViewerTab tool and display bars shown or hidden through their toggles;
        returns the toggles it flipped."""
        flipped = []
        try:
            v = view()
            tab = ancestor_of_class(v, "ViewerTab") if v is not None else None
            if tab is None:
                return flipped
            for name in names:
                action = tab.findChild(QAction, name)
                if action is not None and action.isChecked() != shown:
                    action.trigger()
                    flipped.append(name)
        except RuntimeError:
            pass
        return flipped

    def pane_widths():
        """(the 3D view's width, its ViewerTab's width, its pane's width), or None when absent."""
        try:
            v = view()
            if v is None:
                return None
            tab = ancestor_of_class(v, "ViewerTab")
            pane = ancestor_of_class(v, "TabWidget")
            if tab is None or pane is None:
                return None
            return (v.width(), tab.width(), pane.width())
        except RuntimeError:
            return None

    def narrow_ok():
        widths = pane_widths()
        return widths is not None and abs(widths[0] - NARROW_WIDTH) <= WIDTH_SLACK

    def pane_splitter():
        """(the splitter holding the view's pane, the pane's index in it, its sizes), or None."""
        try:
            v = view()
            pane = ancestor_of_class(v, "TabWidget") if v is not None else None
            if pane is None:
                return None
            child = pane
            w = pane.parentWidget()
            while w is not None:
                if isinstance(w, QSplitter) and w.orientation() == Qt.Orientation.Horizontal:
                    return (w, w.indexOf(child), w.sizes())
                child = w
                w = w.parentWidget()
        except RuntimeError:
            pass
        return None

    def narrow_pane():
        found = pane_splitter()
        if found is None:
            return False
        splitter, index, sizes = found
        total = sum(sizes)
        others = [j for j in range(len(sizes)) if j != index]
        if not others or total <= NARROW_WIDTH:
            return False
        rest = total - NARROW_WIDTH
        new_sizes = list(sizes)
        new_sizes[index] = NARROW_WIDTH
        for j in others:
            new_sizes[j] = rest // len(others)
        splitter.setSizes(new_sizes)
        return True

    def close_pane(name):
        for w in QApplication.allWidgets():
            try:
                if class_name(w) == "TabWidget" and w.objectName() == name:
                    QMetaObject.invokeMethod(w, "closePane")
                    return
            except RuntimeError:
                continue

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
        moved = False
        saved_splitter = None
        hidden_bars = []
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
            home_pane = ancestor_of_class(v, "TabWidget")
            require(home_pane is not None, "the 3D view is in a pane")
            home = home_pane.objectName()
            home_pane = None
            v = None
            # The side bars sit beside the view in the ViewerTab, and with them a 200 px pane
            # leaves the view narrower than the cue, which then stays hidden.
            hidden_bars = set_side_bars(False, SIDE_BAR_TOGGLES)
            before = pane_splitter()
            if before is not None:
                saved_splitter = (before[0], list(before[2]))
            split = app.getTabWidget(home).splitHorizontally()
            require(split is not None, "split the viewer's pane")
            split_name = split.getScriptName()
            require(app.moveTab(VIEWER_TAB, split), "move %s into a pane of its own" % VIEWER_TAB)
            split = None
            moved = True
            yield ("sleep", SETTLE_MS)
            require(narrow_pane(), "narrow the viewer's pane to %d px" % NARROW_WIDTH)
            ok = yield ("until", narrow_ok, POLL_TIMEOUT_S)
            widths = pane_widths()
            check(ok, "the 3D view fills a pane narrowed to %d px: view %s px, ViewerTab %s px, pane %s px (%s)"
                  % (NARROW_WIDTH, widths[0] if widths else None, widths[1] if widths else None,
                     widths[2] if widths else None, describe()))
            check(widths is not None and abs(widths[0] - widths[1]) <= WIDTH_SLACK,
                  "the 3D view's width equals its pane's content width: view %s px, ViewerTab %s px"
                  % (widths[0] if widths else None, widths[1] if widths else None))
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
            if moved:
                app.moveTab(VIEWER_TAB, app.getTabWidget(home))
                yield ("sleep", SETTLE_MS)
                close_pane(split_name)
                yield ("sleep", SETTLE_MS)
                if saved_splitter is not None:
                    try:
                        saved_splitter[0].setSizes(saved_splitter[1])
                    except RuntimeError:
                        pass
            if hidden_bars:
                set_side_bars(True, hidden_bars)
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
