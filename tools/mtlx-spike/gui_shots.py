"""Opens SPIKE_USD in the scene view and saves one screenshot per renderer once its render settles.

Graph: USDRead of SPIKE_USD into USDRenderSettings (camera /World/Cam, cyclesSamples and
moonrayPixelSamples kept low so a software-GL or small GPU host converges), and Viewer1 on the
USDRenderSettings. Storm is shot first, then each renderer of SPIKE_RENDERERS is picked from the
view's context menu. A renderer this build lacks is reported as SKIP.

Screenshots, one file each, with a _viewer.png crop of the scene view beside each:
<SPIKE_TAG>_<renderer>.png. Results go to $NATRON_GUI_TEST_OUT.

Run through Tests/gui/run-gui-test.sh with NATRON_GUI_TEST_ROOT set to the checkout.
Environment: SPIKE_USD, SPIKE_TAG (default the USD file's stem), SPIKE_RENDERERS (default
storm,cycles,moonray), SPIKE_SETTLE_S (longest wait for a renderer to converge, default 240).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 90.0
STARTUP_TIMEOUT_S = 120.0
SETTLE_MS = 700
CAMERA = "/World/Cam"
KNOBS = (("cyclesSamples", 64), ("moonrayPixelSamples", 4))
# (menu label prefix, renderer plugin id); the label is matched case-insensitively against the
# Renderer submenu's entries.
ALL_RENDERERS = {
    "storm": ("storm", "HdStormRendererPlugin"),
    "cycles": ("cycles", "HdCyclesPlugin"),
    "moonray": ("moonray", "HdMoonrayRendererPlugin"),
}

try:
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication

    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, widgets_of

    USD = os.environ["SPIKE_USD"]
    TAG = os.environ.get("SPIKE_TAG") or os.path.splitext(os.path.basename(USD))[0]
    RENDERERS = [r.strip().lower() for r in os.environ.get("SPIKE_RENDERERS", "storm,cycles,moonray").split(",") if r.strip()]
    SETTLE_S = float(os.environ.get("SPIKE_SETTLE_S", "240"))

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    read = make("USDRead", 0, 0)
    read.getParam("filename").setValue(USD)
    settings = make("USDRenderSettings", 0, 100)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)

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

    def num(name):
        value = prop(name)
        try:
            return int(value)
        except (TypeError, ValueError):
            return -1

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settled():
        if not scene_drawn():
            return False
        if bool(prop("natronSceneRefineConverged")):
            return True
        most = num("natronSceneMaxSamples")
        return most > 0 and num("natronSceneDrawnSamples") >= most

    def state():
        return dict((k, prop(k)) for k in ("natronSceneRenderer", "natronSceneRendererError", "natronSceneError",
                                          "natronSceneSamples", "natronSceneMaxSamples", "natronSceneDrawnSamples",
                                          "natronSceneRefineConverged"))

    def save_shots(name):
        shot(name + ".png")
        v = view()
        if v is None:
            return
        QApplication.processEvents()
        origin = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(origin.x(), origin.y(), v.width(), v.height())
        path = os.path.join(OUT, name + "_viewer.png")
        image.save(path)
        report("SHOT " + path)

    def activate_main_window():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            guis[0].activateWindow()
            guis[0].raise_()
        QApplication.processEvents()

    def popup():
        return QApplication.activePopupWidget()

    def key_click(widget, key):
        for kind in (QEvent.KeyPress, QEvent.KeyRelease):
            QApplication.sendEvent(widget, QKeyEvent(kind, key, Qt.NoModifier))

    def post_context_menu(v, menu_state):
        centre = v.rect().center()

        def post():
            press = QMouseEvent(QEvent.MouseButtonPress, QPointF(centre), QPointF(v.mapToGlobal(centre)),
                                Qt.RightButton, Qt.RightButton, Qt.NoModifier)
            QApplication.sendEvent(v, press)
            event = QContextMenuEvent(QContextMenuEvent.Mouse, centre, v.mapToGlobal(centre), Qt.NoModifier)
            QApplication.sendEvent(v, event)
            menu_state["closed"] = True

        QTimer.singleShot(0, post)

    def open_renderer_submenu(menu_state):
        activate_main_window()
        post_context_menu(view(), menu_state)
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
        key_click(menu, Qt.Key_Right)
        yield ("until", lambda: sub.isVisible(), 5.0)
        return sub

    def finish_menu(menu_state):
        for _ in range(4):
            p = popup()
            if p is None:
                break
            key_click(p, Qt.Key_Escape)
            QApplication.processEvents()
        yield ("until", lambda: menu_state.get("closed", False), POLL_TIMEOUT_S)

    def pick(slug, label_prefix):
        menu_state = {}
        sub = yield from open_renderer_submenu(menu_state)
        require(sub is not None, "the context menu has a Renderer submenu")
        labels = [a.text().replace("&", "") for a in sub.actions()]
        report("NOTE Renderer submenu: %r" % (labels,))
        found = [a for a in sub.actions() if a.text().replace("&", "").lower().startswith(label_prefix)]
        if not found or not found[0].isEnabled() or "unavailable" in found[0].text():
            yield from finish_menu(menu_state)
            report("SKIP %s is not available in this build" % slug)
            return False
        found[0].trigger()
        yield from finish_menu(menu_state)
        return True

    def exercise(slug):
        label_prefix, renderer_id = ALL_RENDERERS[slug]
        if prop("natronSceneRenderer") != renderer_id:
            picked = yield from pick(slug, label_prefix)
            if not picked:
                return
            ok = yield ("until", lambda: prop("natronSceneRenderer") == renderer_id, POLL_TIMEOUT_S)
            check(ok, "picking %s switches the view (%r)" % (slug, prop("natronSceneRenderer")))
            if not ok:
                return
        ok = yield ("until", settled, SETTLE_S)
        check(ok, "%s settles within %.0f s (%r)" % (slug, SETTLE_S, state()))
        yield ("sleep", SETTLE_MS)
        report("NOTE %s state at the shot: %r" % (slug, state()))
        save_shots("%s_%s" % (TAG, slug))

    def steps():
        require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, settings), "connect the Viewer to the USDRenderSettings")
        camera = settings.getParam("camera")
        ok = yield ("until", lambda: CAMERA in [str(o) for o in camera.getOptions()], STARTUP_TIMEOUT_S)
        check(ok, "%s is offered as the render camera" % CAMERA)
        if ok:
            camera.set(CAMERA)
        for name, value in KNOBS:
            p = settings.getParam(name)
            if p is not None:
                p.set(value)
        ok = yield ("until", lambda: view() is not None and scene_drawn(), STARTUP_TIMEOUT_S)
        require(ok, "the scene view draws %s (%r)" % (USD, state()))
        for slug in RENDERERS:
            if slug not in ALL_RENDERERS:
                report("SKIP unknown renderer %s" % slug)
                continue
            yield from exercise(slug)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
