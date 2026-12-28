"""A GUI test of the shader view row of a Viewer inside a USDMaterialBuilder. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1084-gui/row GUI_TEST_TIMEOUT=600 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_view_row.py <AppImage or build/fast/App/Natron>'

The builder's own Viewer, whose tab shows while the builder's graph is open, is fed a MaterialX checkerboard (a pattern), an
open_pbr_surface (a surface), an image Input, a texcoord and a position pattern, one input each.
The row under the viewer's second toolbar row shows only while input A is a shader node: for the
pattern Renderer is enabled and Environment and Environment Rotation are not, for the surface all
three are, and for the image Input the row is hidden. Each control changes the picture: read from a
grid of screen pixels over the viewer, and for Resolution also from the info bar. UDIM All on the
Sphere says it applies to the Tile. The surface on the Sphere shows as a shaded disc on black,
first under the built-in lights and then under an environment image. The settings survive saving
and loading the project, in the viewer's knobs and in the row.

Shots: shader_view_row_pattern.png, shader_view_row_surface.png and
shader_view_row_environment.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 580
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
POLL_TIMEOUT_S = 20.0
RENDER_TIMEOUT_S = 60.0
# The first lit picture compiles the surface's shader, which takes a minute on a software GL.
FIRST_RENDER_TIMEOUT_S = 120.0
# MoonRay starts a process and renders the reloaded Shader Ball at 16 samples on the CPU.
RELOAD_RENDER_TIMEOUT_S = 120.0
GREY_SLACK = 4
# A channel this dark or darker is the black outside the image, not a rendered pixel.
BLACK_SLACK = 8
# The viewer dithers a flat grey by a level or two, so lit pixels must differ by more than this to
# count as shading.
SHADE_SPREAD = 12
# The Sphere's disc, in its own radii from its centre: inside points are on the sphere and the
# diagonal points are past its edge, where a Tile would still be lit.
DISC_INSIDE = 0.5
DISC_OUTSIDE = 0.8
DISC_MIN_RADIUS_PX = 32
DISC_ROUNDNESS = 0.15
ENVIRONMENT_IMAGE = "environment_latlong.png"
# Reads 50 ms apart: the A input must hold for a second.
INPUT_HOLD_READS = 20
CHECKER = "mtlx_checkerboard"
SURFACE = "mtlx_open_pbr_surface"
TEXCOORD = "mtlx_texcoord"
POSITION = "mtlx_position"
IMAGE_INPUT = "Input"
GRID = 7
ROW = "shaderViewRow"
LABELS = {
    "shape": "Shape",
    "renderer": "Renderer",
    "resolution": "Resolution",
    "samples": "Samples",
    "udimTile": "UDIM Tile",
    "size": "Size",
    "environment": "Environment",
    "environmentRotation": "Environment Rotation",
}

try:
    import NatronEngine
    import shiboken6
    from PySide6.QtCore import QMetaObject, Q_ARG
    from PySide6.QtGui import QColor, QGuiApplication, QImage
    from PySide6.QtWidgets import QApplication, QCheckBox, QLabel, QWidget

    import guitest as gt
    from guitest import check, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def address(w):
        return shiboken6.getCppPointer(w)[0]

    def viewer_tabs():
        return gt.widgets_of("ViewerTab")

    _kept = []

    def show_tab(app, tab):
        """Makes tab the current tab of its pane."""
        if tab.isVisible():
            return True
        target = address(tab)
        for i in range(1, sg.MAX_PANES + 1):
            pane = app.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            _kept.append(pane)
            for t in range(pane.count()):
                pane.setCurrentIndex(t)
                QApplication.processEvents()
                current = pane.currentWidget()
                if current is not None and address(current) == target:
                    return True
        return False

    def graph_viewer(builder):
        viewers = [n for n in builder.getChildren() if n.getPluginID().endswith("Viewer")]
        return viewers[0] if viewers else None

    def viewer_tab_of(app, builder, viewer):
        """The viewer tab of the builder's Viewer, or None while no pane holds it."""
        label = "%s/%s" % (builder.getLabel(), viewer.getLabel())
        for i in range(1, sg.MAX_PANES + 1):
            pane = app.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            _kept.append(pane)
            for t in range(pane.count()):
                if pane.getTabLabel(t) == label:
                    pane.setCurrentIndex(t)
                    QApplication.processEvents()
                    tab = pane.currentWidget()
                    if tab is not None:
                        _kept.append(tab)
                    return tab
        return None

    def child(tab, name):
        return tab.findChild(QWidget, name)

    def row_of(tab):
        return child(tab, ROW)

    def gl_of(tab):
        found = [w for w in tab.findChildren(QWidget) if gt.class_name(w) == "ViewerGL"]
        return found[0] if found else None

    def picture(tab):
        """The colours of a grid of screen pixels over the viewer: a screen grab, as a widget grab
        of the GL viewer can come out blank under llvmpipe."""
        gl = gl_of(tab)
        if gl is None or not gl.isVisible():
            return None
        QApplication.processEvents()
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        rect = gl.rect()
        colours = []
        for j in range(GRID):
            for i in range(GRID):
                local = rect.topLeft()
                local.setX(rect.left() + rect.width() * (i + 1) // (GRID + 1))
                local.setY(rect.top() + rect.height() * (j + 1) // (GRID + 1))
                p = gl.mapToGlobal(local)
                c = QColor(image.pixel(p.x(), p.y()))
                colours.append((c.red(), c.green(), c.blue()))
        return tuple(colours)

    def info_text(tab):
        texts = []
        for w in tab.findChildren(QLabel):
            try:
                texts.append(str(w.text()))
            except RuntimeError:
                continue
        return " ".join(texts)

    def settled_picture(tab):
        """A picture that held for two reads in a row. A generator for gt.run()."""
        last = [None]
        held = [None]

        def steady():
            now = picture(tab)
            if now is not None and now == last[0]:
                held[0] = now
                return True
            last[0] = now
            return False

        yield ("sleep", SETTLE_MS)
        ok = yield ("until", steady, RENDER_TIMEOUT_S)
        return held[0] if ok else last[0]

    def patterned(colours):
        return colours is not None and len(set(colours)) > 1

    def lit(c):
        return max(c) > BLACK_SLACK

    def luma(c):
        return (299 * c[0] + 587 * c[1] + 114 * c[2]) // 1000

    def spread(colours):
        lumas = [luma(c) for c in colours if lit(c)]
        return max(lumas) - min(lumas) if lumas else 0

    def shaded(colours):
        """Lit pixels that differ by more than dither: the black outside the image is ignored, so a
        flat render framed by black does not count as a shaded surface."""
        return colours is not None and spread(colours) > SHADE_SPREAD

    def viewer_busy(tab):
        """Whether the viewer's image is out of date: a render of the current settings is still to
        come, and the corner dot says so."""
        gl = gl_of(tab)
        return gl is None or bool(gl.property("natronViewerStale")) or bool(gl.property("natronStaleCueVisible"))

    def disc(tab):
        """What the screen shows of a sphere at the viewer's centre: None, or a description of the
        lit disc found there and whether it is a shaded sphere on black."""
        gl = gl_of(tab)
        if gl is None or not gl.isVisible():
            return None
        QApplication.processEvents()
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        rect = gl.rect()
        top_left = gl.mapToGlobal(rect.topLeft())
        bottom_right = gl.mapToGlobal(rect.bottomRight())
        centre = gl.mapToGlobal(rect.center())

        def inside(x, y):
            return top_left.x() <= x <= bottom_right.x() and top_left.y() <= y <= bottom_right.y()

        def at(x, y):
            c = QColor(image.pixel(int(x), int(y)))
            return (c.red(), c.green(), c.blue())

        def reach(dx, dy):
            x, y = centre.x(), centre.y()
            while inside(x + dx, y + dy) and lit(at(x + dx, y + dy)):
                x += dx
                y += dy
            return abs(x - centre.x()) + abs(y - centre.y())

        if not lit(at(centre.x(), centre.y())):
            return {"sphere": False, "why": "the centre is black"}
        left, right, up, down = reach(-1, 0), reach(1, 0), reach(0, -1), reach(0, 1)
        rx, ry = (left + right) / 2.0, (up + down) / 2.0
        cx, cy = centre.x() + (right - left) / 2.0, centre.y() + (down - up) / 2.0
        found = {"radius": (rx, ry), "centre": (cx, cy)}
        if min(rx, ry) < DISC_MIN_RADIUS_PX or abs(rx - ry) > DISC_ROUNDNESS * max(rx, ry):
            found.update(sphere=False, why="the lit area is not round")
            return found
        corners = [(cx + sx * DISC_OUTSIDE * rx, cy + sy * DISC_OUTSIDE * ry) for sx in (-1, 1) for sy in (-1, 1)]
        if not all(inside(x, y) for x, y in corners):
            found.update(sphere=False, why="the disc's corners are off the viewer")
            return found
        if any(lit(at(x, y)) for x, y in corners):
            found.update(sphere=False, why="the corners around the disc are lit, as a square's are")
            return found
        on_sphere = [at(cx + sx * DISC_INSIDE * rx, cy + sy * DISC_INSIDE * ry) for sx in (-1, 0, 1) for sy in (-1, 0, 1)]
        found["spread"] = spread(on_sphere)
        if not all(lit(c) for c in on_sphere) or found["spread"] <= SHADE_SPREAD:
            found.update(sphere=False, why="the disc is not shaded")
            return found
        found["sphere"] = True
        return found

    def sphere_shown(tab):
        """A shaded sphere on black, rendered for the current settings."""
        found = disc(tab)
        return not viewer_busy(tab) and found is not None and found["sphere"]

    def sphere_picture(tab, what):
        """Waits for a shaded sphere rendered for the current settings and checks that it shows. A
        generator for gt.run()."""
        yield ("until", lambda: sphere_shown(tab), FIRST_RENDER_TIMEOUT_S)
        yield from settled_picture(tab)
        check(sphere_shown(tab), "the viewer shows %s on a shaded sphere (busy %r, %r)" % (what, viewer_busy(tab), disc(tab)))

    def checkered(colours):
        """More than one colour, all grey: the checkerboard, not the coloured input shown before it."""
        return patterned(colours) and all(max(c) - min(c) <= GREY_SLACK for c in colours)

    def patterned_picture(tab, wanted=patterned, timeout=RENDER_TIMEOUT_S):
        """The settled picture once wanted() holds for it. A generator for gt.run(); the viewer
        keeps the last input's picture, or black, while the first render of a new input runs."""
        yield ("until", lambda: wanted(picture(tab)), timeout)
        return (yield from settled_picture(tab))

    def changes_picture(tab, what, edit, also=None):
        """Checks that edit() changes the viewer's picture (or that also() holds after it)."""
        before = yield from settled_picture(tab)
        edit()
        moved = lambda: (picture(tab) not in (None, before)) or (also is not None and also())
        ok = yield ("until", moved, RENDER_TIMEOUT_S)
        check(ok, "%s changes the picture" % what)
        yield from settled_picture(tab)

    def param(viewer, name):
        p = viewer.getParam(name)
        require(p is not None, "the Viewer has the parameter " + name)
        return p

    def show_input(viewer, index):
        """Makes input index the Viewer's A input and waits until it holds. A generator for gt.run();
        the inspector moves A to each input as it is connected, and that can land after a set."""
        knob = param(viewer, "aInput")
        held = [0]

        def holds():
            if knob.getValue() != index:
                knob.setValue(index)
                held[0] = 0
                return False
            held[0] += 1
            return held[0] >= INPUT_HOLD_READS

        ok = yield ("until", holds, POLL_TIMEOUT_S)
        check(ok, "the Viewer's A input stays on input %d" % (index + 1))

    def row_state(tab):
        row = row_of(tab)
        if row is None:
            return None
        return {
            "shown": row.isVisible(),
            "renderer": child(tab, "renderer").isEnabled(),
            "environment": child(tab, "environment").isEnabled(),
            "rotation": child(tab, "environmentRotation").isEnabled(),
        }

    def wait_row(tab, shown):
        ok = yield ("until", lambda: row_state(tab) is not None and row_state(tab)["shown"] == shown, POLL_TIMEOUT_S)
        return ok

    def write_environment(path):
        """A small latlong image: blue sky over a red ground, so rotating or swapping it shows."""
        image = QImage(64, 32, QImage.Format_RGB32)
        for y in range(32):
            for x in range(64):
                if y < 16:
                    image.setPixelColor(x, y, QColor(40, 90 + x * 2, 250))
                else:
                    image.setPixelColor(x, y, QColor(230, 40 + x, 30))
        require(image.save(path), "wrote the environment " + path)

    def check_labels(tab):
        for knob, text in LABELS.items():
            label = child(tab, knob + "Label")
            check(label is not None and str(label.text()) == text, "the row labels %s %r (%r)" % (knob, text, str(label.text()) if label else None))
        udim_all = child(tab, "udimAll")
        check(isinstance(udim_all, QCheckBox) and str(udim_all.text()) == "UDIM All", "the row has the UDIM All checkbox")

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("build")
        for pid in (CHECKER, SURFACE, TEXCOORD, POSITION):
            require(pid in [str(p) for p in NatronEngine.natron.getPluginIDs()], "the plug-in %s is registered" % pid)
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        builder_name = builder.getScriptName()
        checker = sg.create(app, CHECKER, 0, 0, builder)
        surface = sg.create(app, SURFACE, 0, 200, builder)
        image_input = sg.create(app, IMAGE_INPUT, 0, 400, builder)
        texcoord = sg.create(app, TEXCOORD, 0, 600, builder)
        position = sg.create(app, POSITION, 0, 800, builder)
        viewer = graph_viewer(builder)
        require(viewer is not None, "the builder holds its own Viewer")
        viewer_name = viewer.getScriptName()
        ok = yield ("until", lambda: viewer_tab_of(app, builder, viewer) is not None, POLL_TIMEOUT_S)
        require(ok, "the open graph's Viewer has a viewer tab")
        tab = viewer_tab_of(app, builder, viewer)
        for index, node in enumerate((checker, surface, image_input, texcoord, position)):
            require(sg.view(viewer, node, index), "the Viewer takes %s on input %d" % (node.getPluginID(), index + 1))
        require(show_tab(app, tab), "the builder's viewer tab is shown")
        require(row_of(tab) is not None, "the viewer tab has the shader view row")
        check_labels(tab)

        gt.section("pattern")
        yield from show_input(viewer, 0)
        ok = yield from wait_row(tab, True)
        check(ok, "the row shows for a pattern")
        ok = yield ("until", lambda: row_state(tab)["renderer"], POLL_TIMEOUT_S)
        state = row_state(tab)
        check(state["renderer"], "Renderer is enabled for a MaterialX pattern")
        check(not state["environment"] and not state["rotation"], "Environment and Environment Rotation are disabled for an unlit pattern")
        first = yield from patterned_picture(tab, checkered)
        check(checkered(first), "the viewer shows the checkerboard")
        gt.shot("shader_view_row_pattern.png")

        shape_menu = child(tab, "shape")
        yield from changes_picture(tab, "Shape set from the row", lambda: QMetaObject.invokeMethod(shape_menu, "setCurrentIndex", Q_ARG(int, 1)))
        check(param(viewer, "shape").getValue() == 1, "the row's Shape menu sets the shape knob")
        param(viewer, "udimAll").setValue(True)
        ok = yield ("until", lambda: child(tab, "shaderViewUdimNote").isVisible(), POLL_TIMEOUT_S)
        check(ok, "UDIM All on the Sphere says it applies to the Tile")
        check(not child(tab, "udimTile").isEnabled(), "UDIM Tile is disabled while UDIM All is on")
        param(viewer, "shape").setValue(0)
        ok = yield ("until", lambda: not child(tab, "shaderViewUdimNote").isVisible(), POLL_TIMEOUT_S)
        check(ok, "UDIM All on the Tile says nothing more")
        param(viewer, "udimAll").setValue(False)
        yield ("sleep", SETTLE_MS)

        resolution = param(viewer, "resolution")
        check(resolution.getValue() == 1, "Resolution defaults to 1024")
        yield from changes_picture(tab, "Resolution", lambda: resolution.setValue(0), lambda: "512" in info_text(tab))
        resolution.setValue(1)
        yield from settled_picture(tab)

        gt.section("udim and size")
        yield from show_input(viewer, 3)
        ok = yield from wait_row(tab, True)
        check(ok, "the row shows for the texcoord pattern")
        yield from changes_picture(tab, "UDIM Tile", lambda: param(viewer, "udimTile").setValue(1002))
        param(viewer, "udimTile").setValue(1001)
        yield from show_input(viewer, 4)
        yield from settled_picture(tab)
        check(param(viewer, "size").getValue() == 1.0, "Size defaults to 1")
        yield from changes_picture(tab, "Size", lambda: param(viewer, "size").setValue(3.0))
        param(viewer, "size").setValue(1.0)

        gt.section("surface")
        yield from settled_picture(tab)
        yield from show_input(viewer, 1)
        ok = yield from wait_row(tab, True)
        check(ok, "the row shows for a surface")
        ok = yield ("until", lambda: row_state(tab)["environment"], POLL_TIMEOUT_S)
        state = row_state(tab)
        check(state["renderer"], "Renderer is enabled for a MaterialX surface")
        check(state["environment"] and state["rotation"], "Environment and Environment Rotation are enabled for a lit surface")
        yield from settled_picture(tab)
        param(viewer, "shape").setValue(1)
        yield from sphere_picture(tab, "the surface")
        gt.shot("shader_view_row_surface.png")

        environment = os.path.join(os.path.abspath(gt.OUT), ENVIRONMENT_IMAGE)
        write_environment(environment)
        yield from changes_picture(tab, "Environment", lambda: param(viewer, "environment").setValue(environment))
        # The built-in rig has no rotation: it turns only the chosen environment image.
        yield from changes_picture(tab, "Environment Rotation", lambda: param(viewer, "environmentRotation").setValue(90.0))
        yield from sphere_picture(tab, "the surface under the environment")
        gt.shot("shader_view_row_environment.png")

        yield from changes_picture(tab, "Renderer", lambda: param(viewer, "renderer").setValue(1))
        check(param(viewer, "samples").getValue() == 64, "Samples defaults to 64")
        yield from changes_picture(tab, "Samples", lambda: param(viewer, "samples").setValue(1))

        gt.section("image input")
        yield from show_input(viewer, 2)
        ok = yield from wait_row(tab, False)
        check(ok, "the row hides for an image Input")

        gt.section("save and reload")
        yield from show_input(viewer, 1)
        yield from wait_row(tab, True)
        wanted = {"shape": 2, "renderer": 2, "resolution": 2, "samples": 16, "udimTile": 1003, "udimAll": True,
                  "size": 2.5, "environmentRotation": 45.0, "environment": environment}
        for name, value in wanted.items():
            param(viewer, name).setValue(value)
        yield ("sleep", SETTLE_MS)
        path = os.path.join(os.path.abspath(gt.OUT), "shader_view_row.ntpz")
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        viewer = host.getNode("%s.%s" % (builder_name, viewer_name))
        require(viewer is not None, "the builder's Viewer is back")
        for name, value in wanted.items():
            got = param(viewer, name).getValue()
            same = abs(got - value) < 1e-6 if isinstance(value, float) else got == value
            check(same, "%s is %r after reloading (%r)" % (name, value, got))
        graph = yield from pg.show_builder(host, builder)
        ok = yield ("until", lambda: viewer_tab_of(host, builder, viewer) is not None, POLL_TIMEOUT_S)
        require(ok, "the reloaded graph's Viewer has a viewer tab")
        found = [t for t in viewer_tabs() if row_of(t) is not None and child(t, "samples") is not None and child(t, "samples").text() == "16"]
        check(bool(found), "the reloaded row shows Samples 16")
        if found:
            tab = found[0]
            _kept.append(tab)
            check(show_tab(host, tab), "the reloaded viewer tab is shown")
            ok = yield from wait_row(tab, True)
            check(ok, "the reloaded row shows for the surface")
            shape_text = child(tab, "shape").property("natronCurrentText")
            check(shape_text == "Shader Ball", "the reloaded Shape menu reads Shader Ball (%r)" % shape_text)
            check(child(tab, "udimAll").isChecked(), "the reloaded UDIM All box is checked")
            check(child(tab, "shaderViewUdimNote").isVisible(), "the reloaded row says UDIM All applies to the Tile")
            check(str(child(tab, "environment").text()) == environment, "the reloaded Environment shows the file")
            # A blank viewer holds steady before MoonRay's first pass, so a settled picture is not enough.
            ok = yield ("until", lambda: shaded(picture(tab)), RELOAD_RENDER_TIMEOUT_S)
            check(ok, "the reloaded viewer shows the surface")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
