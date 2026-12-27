"""A GUI test of the whole workflow of viewing shader nodes in a material builder. It is driven by
Tests/gui/run-gui-test.sh (1920x1080) on a release AppImage, not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1084-gui/workflow GUI_TEST_TIMEOUT=900 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_view_workflow.py <AppImage>'

The nodes menu makes a MaterialX OpenPBR builder, which holds its own Viewer wired to its Output.
The Viewer's tab is placed only when the script dives in. A noise, a mix of it, an Oren-Nayar BSDF and the Output are each shown by
the Viewer on the Tile, the Sphere and the Shader Ball; every switch of node or shape must change
the picture, read from a grid of screen pixels over the viewer. The Renderer is switched on the
lit Output. A Preview texture reads three tiny PNG tiles (1001, 1002, 1011) through a <UDIM> path,
as Storm cannot draw a UDIM texture a MaterialX image reads:
the Tile shows 1001 alone until UDIM All lays the three out in a grid with the fourth cell empty.
The project is then saved and loaded: the builder's Viewer, its settings, what it shows and its
viewer tab come back.

Shots: shader_view_workflow_tile.png, shader_view_workflow_sphere.png,
shader_view_workflow_ball.png and shader_view_workflow_udim.png.
"""
import os
import sys
import tempfile
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 880
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 60.0
# The first picture compiles the Output's lit surface, which takes a minute on a software GL, and a
# view of another node waits behind it.
FIRST_RENDER_TIMEOUT_S = 120.0
# Cycles renders the reloaded Shader Ball at 16 samples on the CPU.
RELOAD_RENDER_TIMEOUT_S = 120.0
MAX_STALLED_WAITS = 3
GRID = 7
FINE_GRID = 41
BUILDER = "USDMaterialBuilder"
PRESET = "USDMaterialXOpenPBRBuilder"
PRESET_PATH = ["USD", "Materials"]
PROP_GROUPING = "natronGrouping"
OUTPUT = "ShaderOutput"
NOISE = "mtlx_noise2d"
MIX = "mtlx_mix"
BSDF = "mtlx_oren_nayar_diffuse_bsdf"
IMAGE = "preview_UsdUVTexture"
ST_READER = "preview_UsdPrimvarReader_float2"
ROW = "shaderViewRow"
TILE, SPHERE, BALL = 0, 1, 2
STORM, CYCLES = 0, 1
SHAPES = ((TILE, "tile"), (SPHERE, "sphere"), (BALL, "ball"))
TILE_COLOURS = {1001: (230, 30, 30), 1002: (30, 230, 30), 1011: (30, 30, 230)}
TILE_SIZE = 8

try:
    import NatronGui
    import NatronEngine
    import shiboken6
    from PySide6.QtGui import QColor, QGuiApplication, QImage
    from PySide6.QtWidgets import QApplication, QLabel, QWidget

    import guitest as gt
    from guitest import check, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _kept = []

    def address(w):
        return shiboken6.getCppPointer(w)[0]

    def child(tab, name):
        return tab.findChild(QWidget, name)

    def row_of(tab):
        return child(tab, ROW)

    def gl_of(tab):
        found = [w for w in tab.findChildren(QWidget) if gt.class_name(w) == "ViewerGL"]
        return found[0] if found else None

    def show_tab(host, tab):
        """Makes tab the current tab of its pane."""
        if tab.isVisible():
            return True
        target = address(tab)
        for i in range(1, sg.MAX_PANES + 1):
            pane = host.getTabWidget("pane%d" % i)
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

    def picture(tab, grid=GRID):
        """The colours of a grid of screen pixels over the viewer: a screen grab, as a widget grab
        of the GL viewer can come out blank under llvmpipe."""
        gl = gl_of(tab)
        if gl is None or not gl.isVisible():
            return None
        QApplication.processEvents()
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        rect = gl.rect()
        colours = []
        for j in range(grid):
            for i in range(grid):
                local = rect.topLeft()
                local.setX(rect.left() + rect.width() * (i + 1) // (grid + 1))
                local.setY(rect.top() + rect.height() * (j + 1) // (grid + 1))
                p = gl.mapToGlobal(local)
                c = QColor(image.pixel(p.x(), p.y()))
                colours.append((c.red(), c.green(), c.blue()))
        return tuple(colours)

    def settled_picture(tab, grid=GRID):
        """A picture that held for two reads in a row. A generator for gt.run()."""
        last = [None]
        held = [None]

        def steady():
            now = picture(tab, grid)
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

    def patterned_picture(tab, timeout=RENDER_TIMEOUT_S, wanted=patterned):
        """The settled picture once wanted() holds for it. A generator for gt.run(); the viewer
        keeps the last input's picture, or black, while the first render of a new input runs."""
        yield ("until", lambda: wanted(picture(tab)), timeout)
        return (yield from settled_picture(tab))

    def shows_rod(tab, rod):
        """Whether the viewer's info bar gives rod as the shown picture's region of definition."""
        texts = []
        for w in tab.findChildren(QLabel):
            try:
                texts.append(str(w.text()))
            except RuntimeError:
                continue
        return ("RoD: " + rod) in " ".join(texts)

    stalled = [0]

    def changes_picture(tab, what, edit):
        """Checks that edit() changes the viewer's picture and returns the settled new one."""
        before = yield from settled_picture(tab)
        edit()
        ok = yield ("until", lambda: picture(tab) not in (None, before), RENDER_TIMEOUT_S)
        check(ok, "%s changes the picture" % what)
        if not ok:
            stalled[0] += 1
            require(stalled[0] < MAX_STALLED_WAITS, "%d edits left the picture unchanged, so the run stops here" % stalled[0])
        return (yield from settled_picture(tab))

    def hues(tab):
        """Which of red, green and blue dominate some pixel of a fine grid over the viewer."""
        seen = set()
        for r, g, b in picture(tab, FINE_GRID) or ():
            top = max(r, g, b)
            if top < 120 or top - sorted((r, g, b))[1] < 80:
                continue
            seen.add("red" if r == top else "green" if g == top else "blue")
        return seen

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has the parameter %s" % (node.getScriptName(), name))
        return p

    def write_tiles(directory):
        for tile, rgb in TILE_COLOURS.items():
            image = QImage(TILE_SIZE, TILE_SIZE, QImage.Format_RGB32)
            image.fill(QColor(*rgb))
            path = os.path.join(directory, "tile.%d.png" % tile)
            require(image.save(path), "wrote the tile " + path)
        return os.path.join(directory, "tile.<UDIM>.png")

    def find_action(menu, matches, path=()):
        if menu is None:
            return None, []
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None:
                found, where = find_action(sub, matches, path + (a.property(PROP_GROUPING) or a.text(),))
                if found is not None:
                    return found, where
            elif matches(a):
                return a, list(path)
        return None, []

    def root_names():
        return set(n.getScriptName() for n in app.getChildren())

    def graph_viewers(builder):
        return [n for n in builder.getChildren() if "Viewer" in n.getPluginID()]

    def find_tab(host, label):
        """The (pane, index) of the tab labelled label, (None, -1) when no pane holds it."""
        for i in range(1, sg.MAX_PANES + 1):
            pane = host.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            _kept.append(pane)
            for t in range(pane.count()):
                if pane.getTabLabel(t) == label:
                    return pane, t
        return None, -1

    def builder_tab(host, builder, viewer):
        """Waits for the Viewer's tab to be placed once the graph is open and returns it, current.
        A generator for gt.run()."""
        label = "%s/%s" % (builder.getLabel(), viewer.getLabel())
        ok = yield ("until", lambda: find_tab(host, label)[0] is not None, POLL_TIMEOUT_S)
        require(ok, "opening the builder's graph places its Viewer's tab")
        pane, index = find_tab(host, label)
        check(pane.getCurrentIndex() == index, "the Viewer's tab is current")
        tab = pane.currentWidget()
        _kept.append(tab)
        require(tab is not None and gt.class_name(tab) == "ViewerTab", "the current tab is a viewer tab")
        return tab

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        size = QGuiApplication.primaryScreen().size()
        check((size.width(), size.height()) == (1920, 1080), "the screen is 1920x1080 (got %dx%d)" % (size.width(), size.height()))

        gt.section("builder")
        ok = yield ("until", lambda: find_action(NatronGui.natron.nodesMenu(), lambda a: a.objectName() == PRESET)[0] is not None, POLL_TIMEOUT_S)
        require(ok, "the nodes menu holds " + PRESET)
        action, where = find_action(NatronGui.natron.nodesMenu(), lambda a: a.objectName() == PRESET)
        check(where == PRESET_PATH, "the preset sits under %s (got %r)" % ("/".join(PRESET_PATH), where))
        root = sg.show_root_graph(app)
        require(root is not None, "the main graph is shown")
        focused = yield from sg.focus_graph(root)
        check(focused, "the main graph has focus")
        app.clearSelection()
        before = root_names()
        action.trigger()
        ok = yield ("until", lambda: any(n.getScriptName() not in before for n in app.getChildren()), POLL_TIMEOUT_S)
        require(ok, "the preset created a builder")
        builder = [n for n in app.getChildren() if n.getScriptName() not in before][0]
        builder_name = builder.getScriptName()
        require(builder.getPluginID() == BUILDER, "the preset creates a " + BUILDER)
        graph_viewer_nodes = graph_viewers(builder)
        require(len(graph_viewer_nodes) == 1, "the new builder holds one Viewer (got %d)" % len(graph_viewer_nodes))
        # The tab widget is made with the Viewer but kept out of every pane until the graph opens.
        made_label = "%s/%s" % (builder.getLabel(), graph_viewer_nodes[0].getLabel())
        check(find_tab(app, made_label)[0] is None, "making the builder places no viewer tab")
        graph = yield from pg.show_builder(app, builder)
        output = [n for n in builder.getChildren() if n.getPluginID() == OUTPUT][0]
        bsdf_surface = [n for n in builder.getChildren() if n.getPluginID() == "mtlx_open_pbr_surface"]
        require(len(bsdf_surface) == 1, "the builder holds the open_pbr_surface")
        viewers = graph_viewers(builder)
        require(len(viewers) == 1, "the new builder holds one Viewer (got %d)" % len(viewers))
        viewer = viewers[0]
        viewer_name = viewer.getScriptName()
        check(viewer.getInput(0) is not None and viewer.getInput(0).getScriptName() == output.getScriptName(),
              "the builder's Viewer is wired to its Output")

        tab = yield from builder_tab(app, builder, viewer)
        check(row_of(tab) is not None, "the builder's viewer tab has the shader view row")
        require(show_tab(app, tab), "the builder's viewer tab is shown")
        ok = yield ("until", lambda: patterned(picture(tab)), FIRST_RENDER_TIMEOUT_S)
        check(ok, "the builder's viewer shows its Output")

        noise = sg.create(app, NOISE, 0, 0, builder)
        mix = sg.create(app, MIX, 300, 0, builder)
        bsdf = sg.create(app, BSDF, 0, 300, builder)
        yield ("sleep", SETTLE_MS)
        sg.connect(noise, "out", mix, "fg")
        param(mix, "mix").setValue(0.5)
        nodes = (("noise", noise), ("mix", mix), ("BSDF", bsdf), ("Output", output))
        yield ("sleep", SETTLE_MS)

        gt.section("every node on every shape")
        param(viewer, "resolution").setValue(0)
        require(sg.view(viewer, noise), "the builder's Viewer shows the noise")
        first = yield from patterned_picture(tab, wanted=lambda shown: shows_rod(tab, "0 0 512 512") and patterned(shown))
        check(shows_rod(tab, "0 0 512 512") and patterned(first), "the noise shows on the Tile")
        shots = {(TILE, "mix"): "shader_view_workflow_tile.png",
                 (SPHERE, "Output"): "shader_view_workflow_sphere.png",
                 (BALL, "Output"): "shader_view_workflow_ball.png"}
        for shape, shape_name in SHAPES:
            if shape != TILE:
                yield from changes_picture(tab, "the %s shape" % shape_name, lambda s=shape: param(viewer, "shape").setValue(s))
            for label, node in nodes:
                if not (shape == TILE and label == "noise"):
                    yield from changes_picture(tab, "%s on the %s" % (label, shape_name), lambda n=node: sg.view(viewer, n))
                if (shape, label) in shots:
                    gt.shot(shots[(shape, label)])

        gt.section("renderer")
        check(param(viewer, "renderer").getValue() == STORM, "a MaterialX node shows through Storm by default")
        yield from changes_picture(tab, "Cycles for the lit Output", lambda: param(viewer, "renderer").setValue(CYCLES))
        yield from changes_picture(tab, "Storm for the lit Output", lambda: param(viewer, "renderer").setValue(STORM))

        gt.section("udim all")
        directory = tempfile.mkdtemp(prefix="shader_view_workflow_")
        pattern = write_tiles(directory)
        reader = sg.create(app, ST_READER, 200, 300, builder)
        image = sg.create(app, IMAGE, 300, 300, builder)
        yield ("sleep", SETTLE_MS)
        param(reader, "varname").setValue("st")
        sg.connect(reader, "result", image, "st")
        param(image, "file").setValue(pattern)
        param(viewer, "shape").setValue(TILE)
        sg.view(viewer, image)
        yield from settled_picture(tab, FINE_GRID)
        ok = yield ("until", lambda: hues(tab) == {"red"}, RENDER_TIMEOUT_S)
        check(ok, "the Tile shows tile 1001 alone, red (saw %r)" % sorted(hues(tab)))
        yield from changes_picture(tab, "UDIM Tile 1002", lambda: param(viewer, "udimTile").setValue(1002))
        ok = yield ("until", lambda: hues(tab) == {"green"}, RENDER_TIMEOUT_S)
        check(ok, "UDIM Tile 1002 shows the green tile (saw %r)" % sorted(hues(tab)))
        param(viewer, "udimTile").setValue(1001)
        yield from settled_picture(tab)
        param(viewer, "udimAll").setValue(True)
        ok = yield ("until", lambda: hues(tab) == {"red", "green", "blue"}, RENDER_TIMEOUT_S)
        check(ok, "UDIM All lays out tiles 1001, 1002 and 1011 (saw %r)" % sorted(hues(tab)))
        yield from settled_picture(tab, FINE_GRID)
        gt.shot("shader_view_workflow_udim.png")

        gt.section("save and reload")
        wanted = {"shape": BALL, "renderer": CYCLES, "resolution": 2, "samples": 16, "udimTile": 1011,
                  "udimAll": True, "size": 2.0, "environmentRotation": 30.0}
        for name, value in wanted.items():
            param(viewer, name).setValue(value)
        sg.view(viewer, bsdf)
        bsdf_name = bsdf.getScriptName()
        yield ("sleep", SETTLE_MS)
        path = os.path.join(os.path.abspath(gt.OUT), "shader_view_workflow.ntpz")
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        viewers = graph_viewers(builder)
        check(len(viewers) == 1, "the loaded builder holds its one Viewer (got %d)" % len(viewers))
        require(viewers, "the builder's Viewer is back")
        viewer = viewers[0]
        check(viewer.getScriptName() == viewer_name, "the Viewer keeps its name")
        for name, value in wanted.items():
            got = param(viewer, name).getValue()
            same = abs(got - value) < 1e-6 if isinstance(value, float) else got == value
            check(same, "%s is %r after reloading (%r)" % (name, value, got))
        shown = viewer.getInput(0)
        check(shown is not None and shown.getScriptName() == bsdf_name, "the Viewer still shows the BSDF")

        graph = yield from pg.show_builder(host, builder)
        tab = yield from builder_tab(host, builder, viewer)
        check(show_tab(host, tab), "the reloaded viewer tab is shown")
        check(child(tab, "samples") is not None and child(tab, "samples").text() == "16", "the reloaded row shows Samples 16")
        picture_now = yield from patterned_picture(tab, RELOAD_RENDER_TIMEOUT_S)
        check(patterned(picture_now), "the reloaded viewer shows the BSDF")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
