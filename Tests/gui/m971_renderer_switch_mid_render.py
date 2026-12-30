"""Renderer switches mid-render: the scene view's Renderer submenu is driven Cycles -> MoonRay ->
Storm -> Cycles, NATRON_M971_ROUNDS times (default 4), each switch landing while the renderer being
left is still refining. Every switch must land and show the new renderer's result, and the render
it replaced must stop.

Graph: USDCube and a USDLight merged into Viewer1, with the Viewer's Max Samples at 1 << 20 so a
render never converges. If the submenu has no available Cycles entry the run is skipped (exit 0); a
MoonRay this build lacks is dropped from the chain with a NOTE.

Before each switch away from a refining renderer the script waits for natronSceneSamples >= 2.
After each switch, within SWITCH_TIMEOUT_S:
  - natronSceneActiveRenderer is the new renderer's id;
  - natronSceneFrameHolds no longer has renderThreadBusy;
  - a refining renderer publishes new frames (natronSceneRefineFrames rises) and draws at least
    one sample (natronSceneDrawnSamples >= 1); Storm reports no samples (natronSceneSamples -1)
    and draws a frame begun after the pick (natronSceneStormPaints rises past its count from before
    the pick);
  - within OLD_RENDER_S of it landing, the HUD stops showing the samples line it showed before the
    switch, so the old render is not what is still on screen.
A switch that does not land reports the view's state, takes a screenshot and dumps the Python
stacks, then ends the run.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SWITCH_TIMEOUT_S = 90.0
MID_RENDER_TIMEOUT_S = 120.0
OLD_RENDER_S = 5.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
MID_RENDER_SAMPLES = 2
LONG_SAMPLES = 1 << 20
# A switch is only started when a stuck one still has time to be reported before the harness ends
# the process.
REPORT_MARGIN_S = 30.0
STORM = ("Storm", "storm", "HdStormRendererPlugin")
CYCLES = ("Cycles", "cycles", "HdCyclesPlugin")
MOONRAY = ("MoonRay", "moonray", "HdMoonrayRendererPlugin")
START = time.time()

try:
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    import faulthandler

    import guitest
    from guitest import check, finish, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    try:
        ROUNDS = max(1, int(os.environ.get("NATRON_M971_ROUNDS", "4")))
    except ValueError:
        ROUNDS = 4

    cube = make("USDCube", 0, 0)
    light = make("USDLight", 200, 0)
    merge = make("USDMerge", 0, 100)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 250)

    # A child widget's wrapper dies with its parent's, and a menu's with the event that made it.
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def num(name, default=-1):
        value = prop(name)
        return default if value is None else value

    def holds():
        return [str(h) for h in (prop("natronSceneFrameHolds") or [])]

    def hud():
        return str(prop("natronSceneHud") or "")

    def samples_line(text):
        """The HUD's samples field, or "" when it has none."""
        for field in text.split(" | "):
            if field.strip().split(" (")[0].endswith("samples"):
                return field.strip()
        return ""

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def state_text():
        return ("Renderer %r, ActiveRenderer %r, FrameHolds %r, PaintsHeld %r, Samples %r, DrawnSamples %r, "
                "RestartCount %r, Hud %r" % (prop("natronSceneRenderer"), prop("natronSceneActiveRenderer"), holds(),
                                             prop("natronScenePaintsHeld"), num("natronSceneSamples"),
                                             num("natronSceneDrawnSamples"), num("natronSceneRestartCount"), hud()))

    def harness_left_s():
        try:
            limit = float(os.environ.get("GUI_TEST_TIMEOUT", "0"))
        except ValueError:
            limit = 0.0
        return float("inf") if limit <= 0 else limit - (time.time() - START)

    def activate_main_window():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            guis[0].activateWindow()
            guis[0].raise_()
        QApplication.processEvents()

    def popup():
        return QApplication.activePopupWidget()

    def post_context_menu(v, state):
        centre = v.rect().center()

        def post():
            press = QMouseEvent(QEvent.MouseButtonPress, QPointF(centre), QPointF(v.mapToGlobal(centre)),
                                Qt.RightButton, Qt.RightButton, Qt.NoModifier)
            QApplication.sendEvent(v, press)
            event = QContextMenuEvent(QContextMenuEvent.Mouse, centre, v.mapToGlobal(centre), Qt.NoModifier)
            QApplication.sendEvent(v, event)
            state["closed"] = True

        QTimer.singleShot(0, post)

    def open_renderer_submenu(state):
        activate_main_window()
        post_context_menu(view(), state)
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        if not ok:
            return None
        menu = popup()
        _held.append(menu)
        found = [a for a in menu.actions() if a.text().replace("&", "") == "Renderer" and a.menu() is not None]
        if not found:
            return None
        _held.append(found[0])
        sub = found[0].menu()
        _held.append(sub)
        menu.setActiveAction(found[0])
        QTest.keyClick(menu, Qt.Key_Right)
        yield ("until", lambda: sub.isVisible(), 5.0)
        return sub

    def finish_menu(state):
        for _ in range(4):
            p = popup()
            if p is None:
                break
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)

    def available(sub, slug):
        found = [a for a in sub.actions() if a.text().replace("&", "").lower().startswith(slug)]
        if not found or not found[0].isEnabled() or "unavailable" in found[0].text():
            return None
        return found[0]

    def pick(renderer):
        """Steps that pick renderer from the Renderer submenu; returns whether its entry was there."""
        label, slug, _ = renderer
        state = {}
        sub = yield from open_renderer_submenu(state)
        require(sub is not None, "the context menu has a Renderer submenu")
        action = available(sub, slug)
        if action is not None:
            action.trigger()
        yield from finish_menu(state)
        return action is not None

    def frame_path_text():
        """What decides whether a Storm frame starts and is shown, for a stuck switch's report."""
        storm_frames = prop("natronSceneStormFrames") or []
        return ("RenderThread %r, Synced %r, Shown %r, Composing %r, EngineHeld %r, EngineDeferred %r, "
                "EngineDeferrals %r, EngineCount %r, EnginesRetired %r, SyncRequests %r, BlankPaints %r, "
                "ComposingPaints %r, StormPaints %r, LastStormFrame %r, RefineFrames %r, Refining %r, "
                "RendererError %r" % (prop("natronSceneRenderThread"), prop("natronSceneSynced"), prop("natronSceneShown"),
                                      prop("natronSceneComposing"), prop("natronSceneEngineHeld"),
                                      prop("natronSceneEngineDeferred"), num("natronSceneEngineDeferrals", 0),
                                      num("natronSceneEngineCount", 0), prop("natronSceneEnginesRetired"),
                                      num("natronSceneSyncRequests", 0), num("natronSceneBlankPaints", 0),
                                      num("natronSceneComposingPaints", 0), num("natronSceneStormPaints", 0),
                                      list(storm_frames[-1]) if storm_frames else None, num("natronSceneRefineFrames", 0),
                                      prop("natronSceneRefining"), prop("natronSceneRendererError")))

    def last_storm_start_s():
        """When the last Storm frame began, in time.time()'s seconds, or 0 if none has."""
        storm_frames = prop("natronSceneStormFrames") or []
        return float(storm_frames[-1][0]) / 1000.0 if storm_frames else 0.0

    def dump_stacks(name):
        """Writes every Python thread's stack to name in the output directory, or the reason it
        could not."""
        path = os.path.join(guitest.OUT, name)
        try:
            with open(path, "w") as f:
                faulthandler.dump_traceback(file=f, all_threads=True)
            return path
        except Exception as e:
            return "not written (%s)" % (e,)

    def stuck(step):
        report("NOTE stuck at %s: %s" % (step, state_text()))
        report("NOTE frame path when stuck: %s" % (frame_path_text(),))
        shot("m971-stuck.png")
        # A paint asked for now shows whether the view still makes no frame when nothing holds it.
        v = view()
        if v is not None:
            v.update()
        yield ("sleep", 3000)
        report("NOTE frame path 3s and a paint later: %s (%s)" % (frame_path_text(), state_text()))
        report("NOTE Python stacks: %s" % (dump_stacks("m971-stacks.txt"),))
        require(False, "the switch gets past %s within %ds (%s)" % (step, SWITCH_TIMEOUT_S, state_text()))

    def wait_mid_render(renderer):
        """Steps that wait until renderer is far enough into a render for a switch to land mid-render."""
        label, _, renderer_id = renderer
        if renderer_id == STORM[2]:
            return
        ok = yield ("until", lambda: num("natronSceneSamples") >= MID_RENDER_SAMPLES and not prop("natronSceneRefineConverged"),
                    MID_RENDER_TIMEOUT_S)
        if not ok:
            yield from stuck("%s reaching %d samples before the switch" % (label, MID_RENDER_SAMPLES))

    def switch(old, new, where):
        """Steps that switch from old, mid-render, to new and check the switch lands and the old
        render stops."""
        label, _, renderer_id = new
        yield from wait_mid_render(old)
        old_line = samples_line(hud())
        report("NOTE %s: %s -> %s at samples %r, HUD %r" % (where, old[0], label, num("natronSceneSamples"), hud()))
        started = time.time()
        # Storm's one frame after a switch can be drawn while the menu is still closing, and a
        # still scene owes no other: the count from before the pick is what it must pass.
        paints = num("natronSceneStormPaints", 0)
        picked = yield from pick(new)
        require(picked, "%s: the Renderer submenu still offers %s" % (where, label))

        def left():
            return max(1.0, SWITCH_TIMEOUT_S - (time.time() - started))

        ok = yield ("until", lambda: prop("natronSceneActiveRenderer") == renderer_id, left())
        if not ok:
            yield from stuck("%s: the active renderer becoming %s" % (where, label))
        ok = yield ("until", lambda: "renderThreadBusy" not in holds(), left())
        if not ok:
            yield from stuck("%s: renderThreadBusy clearing on %s" % (where, label))
        if renderer_id == STORM[2]:
            ok = yield ("until", lambda: (num("natronSceneSamples") == -1 and num("natronSceneStormPaints", 0) > paints
                                          and last_storm_start_s() >= started), left())
            if not ok:
                yield from stuck("%s: Storm drawing a new frame with no samples counter (paints %r -> %r, last frame "
                                 "%.2fs after the pick began)" % (where, paints, num("natronSceneStormPaints", 0),
                                                                 last_storm_start_s() - started))
        else:
            frames = num("natronSceneRefineFrames", 0)
            ok = yield ("until", lambda: num("natronSceneRefineFrames", 0) > frames and num("natronSceneDrawnSamples") >= 1, left())
            if not ok:
                yield from stuck("%s: %s publishing a refined frame (frames %r -> %r)"
                                 % (where, label, frames, num("natronSceneRefineFrames", 0)))
        landed = time.time()
        check(not prop("natronSceneRendererError"), "%s: no renderer error on %s (%r)" % (where, label, prop("natronSceneRendererError")))
        check(True, "%s: %s -> %s lands and shows %s's result (%.1fs)" % (where, old[0], label, label, landed - started))
        if old_line:
            # The new render's count can pass through the old one's, so a single look at the end
            # of the window may find the same text; a frozen old render never shows another.
            def moved_on():
                view().update()
                return samples_line(hud()) != old_line

            ok = yield ("until", moved_on, OLD_RENDER_S)
            check(ok, "%s: within %ds of %s landing the HUD stops showing %s's %r (%s)"
                  % (where, OLD_RENDER_S, label, old[0], old_line, state_text()))

    def steps():
        require(merge.connectInput(0, cube), "connect USDCube1 to USDMerge1")
        require(merge.connectInput(1, light), "connect USDLight1 to USDMerge1")
        require(viewer.connectInput(0, merge), "connect the Viewer to USDMerge1")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the cube (%r)" % (prop("natronSceneError"),))
        yield ("sleep", SETTLE_MS)
        check(prop("natronSceneRenderer") == STORM[2], "the view starts on Storm (%r)" % (prop("natronSceneRenderer"),))
        viewer.getParam("maxSamples").set(LONG_SAMPLES)

        state = {}
        sub = yield from open_renderer_submenu(state)
        require(sub is not None, "the context menu has a Renderer submenu")
        labels = [a.text().replace("&", "") for a in sub.actions() if not a.isSeparator()]
        has_cycles = available(sub, CYCLES[1]) is not None
        has_moonray = available(sub, MOONRAY[1]) is not None
        yield from finish_menu(state)
        report("NOTE Renderer submenu: %r" % (labels,))
        if not has_cycles:
            report("SKIP Cycles is not available in this build (%r)" % (labels,))
            return
        chain = [MOONRAY, STORM, CYCLES] if has_moonray else [STORM, CYCLES]
        if not has_moonray:
            report("NOTE MoonRay is not available in this build: the chain is Cycles -> Storm -> Cycles")
        report("NOTE %d round(s)" % ROUNDS)

        yield from switch(STORM, CYCLES, "start")
        ok = yield ("until", lambda: num("natronSceneMaxSamples") == LONG_SAMPLES, POLL_TIMEOUT_S)
        require(ok, "Cycles refines to Max Samples %d (%r)" % (LONG_SAMPLES, num("natronSceneMaxSamples")))
        current = CYCLES
        for round_index in range(ROUNDS):
            for new in chain:
                if harness_left_s() < SWITCH_TIMEOUT_S + REPORT_MARGIN_S:
                    report("NOTE stopped before round %d's %s -> %s: %.0fs of the harness timeout left"
                           % (round_index + 1, current[0], new[0], harness_left_s()))
                    return
                yield from switch(current, new, "round %d" % (round_index + 1))
                current = new
        shot("m971-final.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
