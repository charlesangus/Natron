"""Screenshots of the port group styles, side by side for choosing one. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m516-gui/group-styles GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/port_graph_group_styles.py <AppImage or build/fast/App/Natron>'

A Principled BSDF in a USD Material Builder shows ports in several groups: Base, Sheen and
Specular open, Coat and Emission collapsed. One texture feeds base_color in the open Base group,
another emission_color in the collapsed Emission group. The NodeGraph::setPortGroupStyle test hook
switches the style; for each one the script checks that the ports keep their places on the node's
left side and that both pipes still land, then saves port_graph_group_style_<style>.png cropped to
the node and the pipes' last stretch.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
TEXTURE = "cycles_image_texture"
BSDF = "cycles_principled_bsdf"
STYLES = ("default", "indent", "raised", "sunken")
EXTRA_PORTS = ("coat_weight", "coat_roughness", "emission_strength", "sheen_weight", "sheen_tint", "specular_tint")
COLLAPSED = ("Coat", "Emission")
EXPANDED = ("Base", "Sheen", "Specular")
# Scene units of pipe kept left of the node, and margin on the other sides, in the crop.
PIPE_MARGIN = 80
MARGIN = 12

try:
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QRect, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def set_style(graph, style):
        ok = QMetaObject.invokeMethod(graph, "setPortGroupStyle", Qt.DirectConnection,
                                      Q_RETURN_ARG("bool"), Q_ARG(str, style))
        QApplication.processEvents()
        return ok

    def body_rect(graph, name):
        found = pg.items(graph, "body", name)
        return found[0].sceneBoundingRect() if found else None

    def fit(graph, scene_rect):
        """Zoom 1 when the crop fits the graph's viewport, else the zoom that fits it."""
        viewport = graph.viewport()
        zoom = min(1.0, (viewport.width() - 2 * MARGIN) / scene_rect.width(),
                   (viewport.height() - 2 * MARGIN) / scene_rect.height())
        graph.resetTransform()
        graph.scale(zoom, zoom)
        graph.centerOn(scene_rect.center())
        QApplication.processEvents()
        return zoom

    def crop_shot(graph, name, filename):
        body = body_rect(graph, name)
        require(body is not None, "the BSDF has a body item")
        scene_rect = body.adjusted(-PIPE_MARGIN, -MARGIN, MARGIN, MARGIN)
        zoom = fit(graph, scene_rect)
        if zoom < 1.0:
            report("NOTE %s: zoomed to %.2f to fit the node" % (filename, zoom))
        QApplication.processEvents()
        viewport = graph.viewport()
        view_rect = graph.mapFromScene(scene_rect).boundingRect().intersected(viewport.rect())
        top_left = viewport.mapToGlobal(view_rect.topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        path = os.path.join(gt.OUT, filename)
        cropped = image.copy(QRect(top_left.x(), top_left.y(), view_rect.width(), view_rect.height()))
        if check(not cropped.isNull() and cropped.save(path), "saved " + filename):
            report("SHOT " + path)

    def port_x(graph, name, port):
        item = pg.item_named(graph, "input", name, port)
        return item.scenePos().x() if item is not None else None

    def check_pipes(style, graph, bsdf, name):
        port = pg.item_named(graph, "input", name, "base_color")
        end = pg.pipe_end(graph, bsdf, "base_color")
        check(end is not None and port is not None and pg.near(end, port.scenePos()),
              "%s: the base_color pipe ends on its port (end %r, port %r)"
              % (style, end, port.scenePos() if port is not None else None))
        row = pg.item_named(graph, "group", name, "Emission")
        end = pg.pipe_end(graph, bsdf, "emission_color")
        check(end is not None and row is not None and pg.near(end, row.scenePos()),
              "%s: the emission_color pipe ends on the Emission row (end %r, row %r)"
              % (style, end, row.scenePos() if row is not None else None))

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("build")
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        base_texture = sg.create(app, TEXTURE, -400, 0, builder)
        emission_texture = sg.create(app, TEXTURE, -400, 250, builder)
        bsdf = sg.create(app, BSDF, 0, 0, builder)
        yield ("sleep", SETTLE_MS)
        bsdf.getParam("portFold").setValue(pg.FOLDS.index("all"))
        for port in EXTRA_PORTS:
            if port not in list(bsdf.getPorts()):
                require(bsdf.showPort(port), "show " + port)
        sg.connect(base_texture, "color", bsdf, "base_color")
        sg.connect(emission_texture, "color", bsdf, "emission_color")
        bsdf.getParam("collapsedGroups").setValue("\n".join(COLLAPSED))
        yield ("sleep", SETTLE_MS)
        name = pg.full_name(builder, bsdf)
        graph = sg.graph_of(builder)
        for page in COLLAPSED + EXPANDED:
            item = pg.item_named(graph, "group", name, page)
            state = item.data(9) if item is not None else None
            check(state == ("collapsed" if page in COLLAPSED else "expanded"),
                  "the %s row is %s (got %r)" % (page, "collapsed" if page in COLLAPSED else "expanded", state))
        check(not set_style(graph, "nonsense"), "an unknown style name is refused")

        gt.section("styles")
        default_x = None
        for style in STYLES:
            require(set_style(graph, style), "the %s style is accepted" % style)
            yield ("sleep", SETTLE_MS)
            x = port_x(graph, name, "base_color")
            if default_x is None:
                default_x = x
            check(x is not None and default_x is not None and abs(x - default_x) < 0.5,
                  "%s: base_color's port keeps its column (x %r, default %r)" % (style, x, default_x))
            check_pipes(style, graph, bsdf, name)
            crop_shot(graph, name, "port_graph_group_style_%s.png" % style)
        set_style(graph, "default")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
