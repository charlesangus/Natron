"""CardProject25D and USDProjectUV taking their lens distortion from a scene camera.

Graph: USDCamera1 into USDLensDistortion1 (Prim Pattern the camera's path, Add To Lenses Replace,
Radial, K1 -0.05) into CardProject25D1's Render and Projection inputs and USDProjectUV1's Camera input; CheckerBoard1 into CardProject25D1's Source input; USDCard1
(moved in front of the camera) into USDProjectUV1's Scene input, Prim Pattern /*.

Sections:
  labels   the lens menus read as their script names made readable: projectionLens "Projection Lens",
           renderLens "Render Lens", USDProjectUV1's lens "Lens";
  menus    each lens menu lists the camera's lens once the menus refresh from the camera's scene; the
           lens is picked in all three;
  render   USDProjectUV1 and CardProject25D1 each render in the viewer with no error or warning;
  panel    CardProject25D1's properties panel has the pages Controls, Card, Lens Maps and Output in that
           order, each fitting without scrolling with the Undistort and Redistort groups open;
  shots    CardProject25D1 in the viewer with Projection Lens None and Render Lens None, then with
           Render Lens the camera's lens: the two differ.

Shots: m499_render_lens_none.png (before), m499_render_lens_scene.png (after);
m499_cardproject25d_controls.png, _card.png, _lens_maps.png and _output.png, the whole screen with
CardProject25D1's panel on that page.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
RENDER_MS = 2000
K1 = -0.05
CARD_DEPTH = -5.0
NONE_ID = ":none"
DIFF_MIN = 40
CHANGED_MIN = 50
PANEL_PAGES = (
    ("Controls", "m499_cardproject25d_controls.png"),
    ("Card", "m499_cardproject25d_card.png"),
    ("Lens Maps", "m499_cardproject25d_lens_maps.png"),
    ("Output", "m499_cardproject25d_output.png"),
)
SCREEN_SIZE = (1920, 1080)

LABELS = {
    "projectionLens": "Projection Lens",
    "renderLens": "Render Lens",
    "lens": "Lens",
}

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, QPoint
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QScrollArea, QTabWidget

    import guitest as gt
    from guitest import check, report

    held = {}

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        gt.require(node is not None, "create %s" % plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        gt.require(p is not None, "%s has a parameter %s" % (node.getScriptName(), name))
        return p

    def connect(node, index, source):
        gt.require(node.connectInput(index, source), "%s input %d reads %s" % (node.getScriptName(), index, source.getScriptName()))

    def options(p):
        return [str(o) for o in p.getOptions()]

    def chosen(p):
        return str(p.getOption(p.get()))

    def show(node):
        viewer = held["viewer"]
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.require(viewer.connectInput(0, node), "the viewer shows %s" % node.getScriptName())
        QApplication.processEvents()

    def grab():
        QApplication.processEvents()
        gl = held["gl"]
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def changed_pixels(a, b):
        n = 0
        for y in range(0, min(a.height(), b.height()), 2):
            for x in range(0, min(a.width(), b.width()), 2):
                ca, cb = a.pixelColor(x, y), b.pixelColor(x, y)
                if max(abs(ca.red() - cb.red()), abs(ca.green() - cb.green()), abs(ca.blue() - cb.blue())) > DIFF_MIN:
                    n += 1
        return n

    def no_error(node, label):
        message = gt.node_error(node)
        check(message == "", "%s: %s shows no error or warning (got %r)" % (label, node.getScriptName(), message))

    keep = []

    def hold(w):
        if w is not None:
            keep.append(w)
        return w

    def card_panel(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def panel_tabs(node):
        panel = card_panel(node)
        if panel is None:
            return None
        tabs = [t for t in panel.findChildren(QTabWidget) if t.count() > 0]
        return hold(tabs[0]) if tabs else None

    def tab_names(node):
        tabs = panel_tabs(node)
        return [tabs.tabText(i).replace("&", "") for i in range(tabs.count())] if tabs is not None else []

    def show_tab(node, name):
        tabs = panel_tabs(node)
        if tabs is None:
            return False
        for i in range(tabs.count()):
            if tabs.tabText(i).replace("&", "") == name:
                tabs.setCurrentIndex(i)
                QApplication.processEvents()
                return True
        return False

    def scroll_range(node):
        w = card_panel(node)
        while w is not None and not isinstance(w, QScrollArea):
            w = hold(w).parentWidget()
        if w is None or not w.isVisible():
            return None
        return w.verticalScrollBar().maximum()

    def open_card_panel(node):
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            graphs = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
            app.selectNode(node, True)
            QApplication.processEvents()
            if graphs:
                QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: card_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
        return False

    def steps():
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        gt.close_all_panels()

        gt.section("labels")
        camera = create("USDCamera", 0, 0)
        lens_node = create("USDLensDistortion", 0, 100)
        connect(lens_node, 0, camera)
        param(lens_node, "primPattern").set(str(param(camera, "primPath").getValue()))
        param(lens_node, "addToLenses").set("Replace")
        param(lens_node, "model").set("Radial")
        param(lens_node, "k1").set(K1)
        lens_name = str(param(lens_node, "lensName").getValue())
        gt.require(lens_name != "", "USDLensDistortion1 names its lens")

        checker = create("CheckerBoard", 200, -150)
        card = create("CardProject25D", 200, 0)
        connect(card, 0, checker)
        connect(card, 1, lens_node)
        connect(card, 2, lens_node)
        param(card, "projectionFrame").set(1.0)

        geo = create("USDCard", 450, -150)
        param(geo, "translate").set(0.0, 0.0, CARD_DEPTH)
        project_uv = create("USDProjectUV", 450, 0)
        connect(project_uv, 0, geo)
        connect(project_uv, 1, lens_node)
        param(project_uv, "primPattern").set("/*")

        menus = (
            ("projectionLens", card, param(card, "projectionLens")),
            ("renderLens", card, param(card, "renderLens")),
            ("lens", project_uv, param(project_uv, "lens")),
        )
        for name, node, p in menus:
            check(p.getLabel() == LABELS[name], "%s: %s is labelled %r (got %r)" % (node.getScriptName(), name, LABELS[name], p.getLabel()))

        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        gt.require(viewer is not None, "the project has a viewer", gt.plugin_problem("Viewer"))
        viewer.setPosition(200, 150)
        held["viewer"] = viewer
        show(card)
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        gt.require(ok, "a viewer is up")
        held["gl"] = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()][0]
        held["pyviewer"] = app.getViewer(viewer.getScriptName())
        gt.require(held["pyviewer"] is not None, "the viewer has a Python handle")
        held["pyviewer"].seek(1)
        ok = yield ("until", lambda: app.timelineGetTime() == 1, POLL_TIMEOUT_S)
        gt.require(ok, "the timeline is at frame 1")
        param(card, "placeInFrontOfCamera").trigger()
        QApplication.processEvents()

        gt.section("menus")
        for name, node, p in menus:
            ok = yield ("until", lambda p=p: any(lens_name in o for o in options(p)), POLL_TIMEOUT_S)
            check(ok, "%s: %s lists the camera's lens %r (got %r)" % (node.getScriptName(), name, lens_name, options(p)))
            p.set(lens_name)
            yield ("sleep", 100)
            check(lens_name in chosen(p), "%s: %s picks %r (got %r)" % (node.getScriptName(), name, lens_name, chosen(p)))

        gt.section("render")
        show(project_uv)
        yield ("sleep", RENDER_MS)
        no_error(project_uv, "render")
        show(card)
        yield ("sleep", RENDER_MS)
        no_error(card, "render")
        no_error(camera, "render")

        gt.section("shots")
        projection_lens = menus[0][2]
        render_lens = menus[1][2]
        projection_lens.set(NONE_ID)
        render_lens.set(NONE_ID)
        yield ("sleep", 100)
        check(chosen(projection_lens) == NONE_ID and chosen(render_lens) == NONE_ID,
              "CardProject25D1: both lenses are None (got %r, %r)" % (chosen(projection_lens), chosen(render_lens)))
        yield ("sleep", RENDER_MS)
        before = grab()
        gt.shot("m499_render_lens_none.png")
        render_lens.set(lens_name)
        yield ("sleep", RENDER_MS)
        after = grab()
        gt.shot("m499_render_lens_scene.png")
        no_error(card, "shots")
        changed = changed_pixels(before, after)
        report("NOTE the render lens changed %d sampled viewer pixels" % changed)
        check(changed >= CHANGED_MIN, "the Render Lens distorts the viewed output (%d changed pixels, at least %d)" % (changed, CHANGED_MIN))

        gt.section("panel")
        guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
        if guis:
            guis[0].resize(*SCREEN_SIZE)
        opened = yield from open_card_panel(card)
        check(opened, "CardProject25D1's panel opens")
        if opened:
            yield ("sleep", SETTLE_MS)
            wanted = [name for name, _ in PANEL_PAGES]
            names = tab_names(card)
            check([n for n in names if n in wanted] == wanted,
                  "CardProject25D1's pages include %r in that order (got %r)" % (wanted, names))
            param(card, "undistort").setOpened(True)
            param(card, "redistort").setOpened(True)
            for name, png in PANEL_PAGES:
                shown = show_tab(card, name)
                check(shown, "CardProject25D1's panel shows the %s page" % name)
                if not shown:
                    continue
                yield ("sleep", SETTLE_MS)
                span = scroll_range(card)
                check(span in (None, 0), "the %s page fits its panel without scrolling (scroll range %r)" % (name, span))
                gt.shot(png)


    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
