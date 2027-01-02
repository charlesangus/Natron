"""USDScatterInstances scatters a point instancer of the Prototypes input over a scene's meshes.

Graph: a GeoPrimitive grid 20 units square, raised into hills by GeoMountain and made a mesh by
GeoToUSD, feeds USDScatterInstances' Scene input; a USDCube feeds its Prototypes input. The node
scatters Scatter Count instances of the cube over the terrain (Prim Pattern //*), at Scale 0.8 with
Surface Blend 1, so each cube tilts with the slope under it, and the Viewer shows it.

The view draws shaded, with no grid, framed with A. With the node on and disabled the
images must differ over more than ON_FLOOR percent of the sampled pixels, so the instances are
drawn; that view is the captioned screenshot. Lowering Scatter Count from 300 to 30 must change the
image over more than COUNT_FLOOR percent, so the count reaches the instancer. The node reports no
error throughout.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 90.0
# The HUD lines at the top and bottom of the view name the camera, so they are left out.
HUD_MARGIN = 28
SAMPLE_STEP = 4
# A sample counts as changed when its grey level moves by more than this.
CHANGED_LEVELS = 24
# The terrain fills a small part of the framed view: the instances change about 2.5% of it, and
# Scatter Count 300 against 30 about as much, while an undrawn instancer changes nothing.
ON_FLOOR = 1.0
COUNT_FLOOR = 1.0

GRID_SHAPE = 1
GRID_DIVISIONS = 40
HILL_HEIGHT = 3.0
HILL_SIZE = 6.0

try:
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import OUT, check, plugin_problem, report, require, run, section, widgets_of

    NONE = Qt.NoModifier

    def make(plugin_id, x, y, name=None):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        if name:
            node.setScriptName(name)
        return node

    def connect(node, index, source, label):
        require(node.connectInput(index, source), label)

    grid = make("GeoPrimitive", 0, 0)
    grid.getParam("type").setValue(GRID_SHAPE)
    grid.getParam("gridSize").set(20.0, 20.0)
    grid.getParam("gridRows").setValue(GRID_DIVISIONS)
    grid.getParam("gridColumns").setValue(GRID_DIVISIONS)
    hills = make("GeoMountain", 0, 50)
    hills.getParam("height").setValue(HILL_HEIGHT)
    hills.getParam("elementSize").setValue(HILL_SIZE)
    hills.getParam("direction").setValue(1)
    hills.getParam("directionVector").set(0.0, 1.0, 0.0)
    connect(hills, 0, grid, "connect the grid into GeoMountain")
    ground = make("GeoToUSD", 0, 100)
    connect(ground, 0, hills, "connect the terrain into GeoToUSD")
    cube = make("USDCube", 200, 100)

    scatter = make("USDScatterInstances", 100, 250, "Scatter")
    connect(scatter, 0, ground, "connect the ground into the Scene input")
    connect(scatter, 1, cube, "connect the cube into the Prototypes input")
    scatter.getParam("primPattern").setValue("//*")
    scatter.getParam("scatterCount").setValue(300)
    scatter.getParam("scale").setValue(0.8)
    scatter.getParam("surfaceBlend").setValue(1.0)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(100, 400)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def redrawn():
        """Waits for the view to take up an edit and draw it."""
        yield settle()
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()
        return ok

    def key(v, k, modifiers=NONE):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def captioned_shot(name, caption):
        image = crop()
        path = os.path.join(OUT, name + ".png")
        report("NOTE caption %s: %s" % (name, caption))
        report(("SHOT " if image is not None and image.save(path) else "NOTE could not save ") + path)
        return image

    def grey_samples(image):
        grey = image.convertToFormat(QImage.Format_Grayscale8)
        data = bytes(grey.constBits())
        stride = grey.bytesPerLine()
        return [data[y * stride + x]
                for y in range(HUD_MARGIN, grey.height() - HUD_MARGIN, SAMPLE_STEP)
                for x in range(0, grey.width(), SAMPLE_STEP)]

    def changed_percent(a, b):
        """The percentage of samples whose grey level moves by more than CHANGED_LEVELS."""
        if a is None or b is None or a.size() != b.size():
            return None
        sa, sb = grey_samples(a), grey_samples(b)
        changed = sum(1 for p, q in zip(sa, sb) if abs(p - q) > CHANGED_LEVELS)
        return 100.0 * changed / float(max(len(sa), 1))

    def steps():
        section("USDScatterInstances")
        require(viewer.connectInput(0, scatter), "connect the Viewer to USDScatterInstances")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scatter (%r)" % (v.property("natronSceneError") if v else None))
        if v.property("natronSceneShowGrid") is not False:
            key(v, Qt.Key_G, Qt.ControlModifier)
        if v.property("natronSceneDrawMode") != "shaded":
            key(v, Qt.Key_5, Qt.ControlModifier)
        yield from redrawn()
        key(v, Qt.Key_A)
        yield from redrawn()

        scatter.getParam("disableNode").setValue(True)
        ok = yield from redrawn()
        check(ok, "the view draws the scene with the node disabled")
        off = crop()
        scatter.getParam("disableNode").setValue(False)
        ok = yield from redrawn()
        check(ok, "the view draws the scatter again with the node on")
        on = captioned_shot("m793-scatter-instances",
                            "USDScatterInstances: 300 cubes from the Prototypes input scattered over a 20-unit "
                            "hilly terrain, scaled 0.8 and tilted with its slopes, drawn shaded")
        on_change = changed_percent(on, off)
        report("NOTE node on against disabled: %r%% of samples change" % (on_change,))
        check(on_change is not None and on_change > ON_FLOOR, "the instances are drawn (%r%%)" % (on_change,))

        scatter.getParam("scatterCount").setValue(30)
        ok = yield from redrawn()
        check(ok, "the view draws the scatter after Scatter Count changes")
        fewer = crop()
        count_change = changed_percent(on, fewer)
        report("NOTE Scatter Count 300 against 30: %r%% of samples change" % (count_change,))
        check(count_change is not None and count_change > COUNT_FLOOR,
              "Scatter Count reaches the instancer (%r%%)" % (count_change,))
        check(not (v.property("natronSceneError") or ""), "the view reports no scene error")

    run(steps())
except Exception:
    try:
        from guitest import check, finish
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except (NameError, ImportError):
        traceback.print_exc()
        os._exit(1)
