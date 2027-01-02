"""Checks that a Colour visualiser repaints the viewed surfaces through the 3D view's own draw filter.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/m363_visualisers.py

Graph: a GeoPrimitive 10 x 10 point grid, a point GeoKernel ramping f@ramp from 0 at point 0 to 1
at the last point, and a primitive GeoKernel binding a red UsdPreviewSurface Material referenced
from a file written beside the shots, viewed in Viewer1. The visualiser is set through the
viewer's visualisers JSON knob: a Colour visualiser of the point attribute ramp on the Grey ramp
over the range 0 to 1.

Asserts:
  - with Show Visualisers off no prim is repainted (natronGeoSurfaceColourPrims is 0);
  - turning it on repaints the one grid prim: the surfaceColourAt hook gives point 0 the ramp's
    black end and the last point its white end, as vertex interpolation, and the screen pixel just
    inside the last point's corner is white-ish;
  - moving the range's max to 2 repaints the last point mid grey while the filter sends only
    displayColor dirties: no override is added or removed, no material binding or input prim is
    dirtied, and the geometry is neither refreshed nor dirtied in the index;
  - turning Show Visualisers off again gives a view grab byte-identical to the one taken before it
    was first turned on;
  - with the grid at 1000 x 1000 points the main thread's worst gap stays within STALL_LIMIT_MS
    while the visualiser repaints it, and the last point is white;
  - through the Display Options popup's Visualisers panel and the bar's Show Visualisers toggle: Add
    and the attribute menu make a Colour visualiser of ramp that writes the visualisers knob and
    repaints the grid, its Auto range reads 0 to 1, a second active Colour visualiser shows "not
    painting: another Colour visualiser is active", and undo takes the visualisers away again with
    a view grab byte-identical to the one before;
  - a Vector Marker visualiser of the point attribute v = (0, 1, 0) authors one Visualiser0Vectors
    guide with a segment per point, drawn in its fixed colour; Line Size changes only its width,
    Vector Scale and the vector colour rewrite its points, and a missing attribute, Show
    Visualisers off or the visualiser turned inactive leave no guide;
  - a Text Marker visualiser paints "visualiser" labels, one per point, whose text matches the
    attribute's values; Near Pointer keeps them within the pointer's reach;
  - with the million-point grid the Vector Marker visualiser's guide has a segment per point and
    the main thread's worst gap stays within STALL_LIMIT_MS;
  - under Cycles, when the build has it, the grid's centre reads grey with the visualiser on.

Shots: m363-visualisers.png (the ramped grid on Storm), m363-visualiser-panel.png (the panel),
m363-visualisers-cycles.png.
"""
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
HEAVY_TIMEOUT_S = 120.0
REFINE_TIMEOUT_S = 120.0
SETTLE_MS = 500
WATCHDOG_S = 600
NODE_GAP = 200
GRID = 1
GRID_SEGMENTS = 9
GRID_POINTS = (GRID_SEGMENTS + 1) * (GRID_SEGMENTS + 1)
HEAVY_SEGMENTS = 999
HEAVY_POINTS = (HEAVY_SEGMENTS + 1) * (HEAVY_SEGMENTS + 1)
RUN_OVER_POINTS, RUN_OVER_PRIMITIVES = 0, 1
COLOUR_TOLERANCE = 0.02
# The view is lit, so the white end shows as bright as the lighting allows, not as white: the
# last corner must reflect at least this many times the light the unvisualised grey grid did.
BRIGHTER_MIN = 1.5
GREY_SPREAD = 40
CORNER_INSET = 0.08
CYCLES_SAMPLES = 4
HEARTBEAT_MS = 10
HOVER_SWEEP_MS = 30
HOVER_SWEEP_STEPS = 40
NEAR_POINTER_RADIUS = 60.0
MAGENTA_MIN = 180
MAGENTA_MAX_GREEN = 90
PIXEL_STEP = 3
LINE_SIZE = 3.0
WIDTH_TOLERANCE = 0.05
VECTOR_TEXT = "(0.000, 1.000, 0.000)"
STALL_LIMIT_MS = 100.0
STALL_LOG = os.environ.get("NATRON_STALL_LOG", "")
CYCLES_ID = "HdCyclesPlugin"

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Q_ARG, Q_RETURN_ARG, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMenu, QWidget

    import guitest as gt
    from guitest import check, report, require
    import knob_edit_common as kec

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    material_file = os.path.join(gt.OUT, "m363_visualisers_material.usda")
    with open(material_file, "w") as f:
        f.write('#usda 1.0\n(\n    defaultPrim = "m"\n)\n\n'
                'def Material "m"\n{\n'
                '    token outputs:surface.connect = </m/s.outputs:surface>\n\n'
                '    def Shader "s"\n    {\n'
                '        uniform token info:id = "UsdPreviewSurface"\n'
                '        color3f inputs:diffuseColor = (1, 0, 0)\n'
                '        token outputs:surface\n'
                '    }\n}\n')

    def visualisers_json(range_max):
        return json.dumps([{
            "name": "ramp",
            "active": True,
            "type": "colour",
            "attribute": "ramp",
            "class": "point",
            "colourMode": "ramped",
            "rangeMode": "minMax",
            "min": 0.0,
            "max": range_max,
            "outside": "clamp",
            "ramp": "grey",
        }])

    def marker_json(style, attribute="v", vector_colour="fixed", visibility="always", active=True):
        return json.dumps([{
            "name": "marker",
            "active": active,
            "type": "marker",
            "attribute": attribute,
            "class": "point",
            "markerStyle": style,
            "vectorColour": vector_colour,
            "fixedColour": [1.0, 0.0, 1.0],
            "visibility": visibility,
        }])

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def steps():
        grid = create("GeoPrimitive", 0, 0)
        grid.getParam("type").setValue(GRID)
        grid.getParam("gridRows").setValue(GRID_SEGMENTS)
        grid.getParam("gridColumns").setValue(GRID_SEGMENTS)
        ramp = create("GeoKernel", 0, NODE_GAP)
        require(ramp.connectInput(0, grid), "connect the ramp GeoKernel to the grid")
        ramp.getParam("runOver").setValue(RUN_OVER_POINTS)
        ramp.getParam("snippet").setValue("f@ramp = @ptnum / (@numpt - 1.0); v@v = {0, 1, 0};")
        bound = create("GeoKernel", 0, 2 * NODE_GAP)
        require(bound.connectInput(0, ramp), "connect the material GeoKernel to the ramp")
        bound.getParam("runOver").setValue(RUN_OVER_PRIMITIVES)
        bound.getParam("snippet").setValue('s@usdmaterialreffile = "%s"; s@usdmaterialrefprim = "/m";' % material_file)

        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 3 * NODE_GAP)

        def set_knob(name, value):
            param = viewer.getParam(name)
            require(param is not None, "the Viewer has a %s knob" % name)
            param.setValue(value)

        set_knob("showVisualisers", False)
        set_knob("visualisers", visualisers_json(1.0))
        require(viewer.connectInput(0, bound), "connect the Viewer to the material GeoKernel")

        def scene_view():
            views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
            return views[0] if views else None

        def prop(name, default=None):
            v = scene_view()
            value = v.property(name) if v is not None else None
            return default if value is None else value

        def num(name, default=-1):
            value = prop(name)
            return default if value is None else value

        def scene_drawn():
            return bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not prop("natronSceneError")

        def settle():
            v = scene_view()
            if v is not None:
                v.update()
            return ("sleep", SETTLE_MS)

        def coloured_prims():
            v = scene_view()
            if v is None:
                return []
            paths = QMetaObject.invokeMethod(v, "surfaceColourPrims", Qt.DirectConnection, Q_RETURN_ARG("QStringList"))
            return [str(p) for p in paths] if paths else []

        def colour_at(path, element):
            """[r, g, b, interpolation] of the element as last handed to the draw, or None."""
            v = scene_view()
            if v is None:
                return None
            value = QMetaObject.invokeMethod(v, "surfaceColourAt", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                             Q_ARG(str, path), Q_ARG(int, element))
            return list(value) if value else None

        def colour_is(entry, rgb):
            return (entry is not None and len(entry) == 4
                    and all(abs(float(entry[i]) - rgb[i]) <= COLOUR_TOLERANCE for i in range(3)))

        def draw_stats():
            stats = prop("natronSceneDrawStats", {})
            return {k: int(stats.get(k, 0)) for k in ("displayColorDirtied", "materialBindingsDirtied", "overrideAdded",
                                                      "overrideRemoved", "inputDirtied")}

        def index_dirtied():
            return [int(c) for c in prop("natronGeoIndexDirtied", [])]

        def grab_view():
            """The view's area grabbed from the screen: a widget grab of the GL view can come out blank under llvmpipe."""
            v = scene_view()
            origin = v.mapToGlobal(QPoint(0, 0))
            return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), v.width(), v.height()).toImage()

        def pixel(image, pos):
            c = image.pixelColor(int(round(pos.x())), int(round(pos.y())))
            return (c.red(), c.green(), c.blue())

        def greyish(rgb):
            return max(rgb) - min(rgb) <= GREY_SPREAD

        def linear(rgb):
            def channel(v):
                v = v / 255.0
                return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
            return sum(channel(v) for v in rgb) / 3.0

        def guide(name):
            """The [count, width, version] of a guide prim, or None while it is not authored."""
            entry = prop("natronGeoGuides", {}).get(name)
            return list(entry) if entry else None

        def visualiser_guides():
            return sorted(str(name) for name in prop("natronGeoGuides", {}).keys() if str(name).startswith("Visualiser"))

        def labels(kind):
            return [list(entry) for entry in prop("natronGeoLabelList", []) if entry[0] == kind]

        def mouse(v, kind, pos, button, buttons):
            QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, Qt.NoModifier))

        def hover(pos):
            v = scene_view()
            mouse(v, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
            QApplication.processEvents()

        def magenta_pixels(image):
            found = 0
            for y in range(0, image.height(), PIXEL_STEP):
                for x in range(0, image.width(), PIXEL_STEP):
                    c = image.pixelColor(x, y)
                    if c.red() >= MAGENTA_MIN and c.blue() >= MAGENTA_MIN and c.green() <= MAGENTA_MAX_GREEN:
                        found += 1
            return found

        gt.section("the grid is viewed without visualisers")
        ok = yield ("until", lambda: gt.viewer_up() or scene_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: scene_drawn() and num("natronGeoShownPoints") == GRID_POINTS, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the %d-point grid (%r, %r)" % (GRID_POINTS, prop("natronGeoShownPoints"), prop("natronSceneError")))
        check(coloured_prims() == [] and num("natronGeoSurfaceColourPrims", 0) == 0,
              "with Show Visualisers off no prim is repainted (%r)" % (coloured_prims(),))

        scene_view().setProperty("natronGeoPublishLabels", True)
        set_knob("pointNumbers", True)

        def numbers():
            return {str(entry[1]): QPointF(float(entry[2]), float(entry[3]))
                    for entry in prop("natronGeoLabelList", []) if entry[0] == "pointNumbers"}

        last = str(GRID_POINTS - 1)
        ok = yield ("until", lambda: (scene_view().update() or True) and "0" in numbers() and last in numbers(), POLL_TIMEOUT_S)
        require(ok, "point numbers label the grid's first and last points (%r)" % (sorted(numbers().keys())[:8],))
        first_pos = numbers()["0"]
        last_pos = numbers()[last]
        corner = last_pos + (first_pos - last_pos) * CORNER_INSET
        middle = (first_pos + last_pos) * 0.5
        set_knob("pointNumbers", False)
        ok = yield ("until", lambda: (scene_view().update() or True) and not numbers(), POLL_TIMEOUT_S)
        require(ok, "the point numbers are gone before the grabs")
        yield settle()
        yield settle()
        before = grab_view()
        report("NOTE unvisualised pixel at the last corner %r, centre %r" % (pixel(before, corner), pixel(before, middle)))

        gt.section("a Grey Colour visualiser repaints the grid")
        set_knob("showVisualisers", True)
        ok = yield ("until", lambda: len(coloured_prims()) == 1, POLL_TIMEOUT_S)
        require(ok, "Show Visualisers repaints the one grid prim (%r)" % (coloured_prims(),))
        path = coloured_prims()[0]
        # The property is published as the view paints, which may come after the hook sees the prim.
        ok = yield ("until", lambda: (scene_view().update() or True) and num("natronGeoSurfaceColourPrims", 0) == 1, POLL_TIMEOUT_S)
        check(ok, "natronGeoSurfaceColourPrims counts it (%r)" % (prop("natronGeoSurfaceColourPrims"),))
        low = colour_at(path, 0)
        high = colour_at(path, GRID_POINTS - 1)
        check(colour_is(low, (0.0, 0.0, 0.0)), "point 0, the ramp's min, takes the Grey preset's black end (%r)" % (low,))
        check(colour_is(high, (1.0, 1.0, 1.0)), "the last point, the ramp's max, takes the white end (%r)" % (high,))
        check(high is not None and str(high[3]) == "vertex", "a point attribute repaints at vertex interpolation (%r)" % (high,))
        check(colour_at(path, GRID_POINTS) is None, "the hook gives nothing past the prim's last element")
        yield settle()
        yield settle()
        shown = grab_view()
        at_corner = pixel(shown, corner)
        unvisualised = pixel(before, corner)
        check(greyish(at_corner) and linear(at_corner) >= BRIGHTER_MIN * linear(unvisualised),
              "the screen just inside the last point's corner is a grey brighter than the unvisualised grid's (%r, was %r, at %r)"
              % (at_corner, unvisualised, (corner.x(), corner.y())))
        gt.shot("m363-visualisers.png")

        gt.section("a range edit repaints colours only")
        stats = draw_stats()
        dirtied = index_dirtied()
        refreshes = num("natronGeoRefreshes")
        set_knob("visualisers", visualisers_json(2.0))
        ok = yield ("until", lambda: colour_is(colour_at(path, GRID_POINTS - 1), (0.5, 0.5, 0.5)), POLL_TIMEOUT_S)
        check(ok, "moving the range's max to 2 repaints the last point mid grey (%r)" % (colour_at(path, GRID_POINTS - 1),))
        ok = yield ("until", lambda: draw_stats()["displayColorDirtied"] > stats["displayColorDirtied"], POLL_TIMEOUT_S)
        check(ok, "the filter sends displayColor dirties for the edit (%r -> %r)" % (stats, draw_stats()))
        yield settle()
        after = draw_stats()
        for key in ("materialBindingsDirtied", "overrideAdded", "overrideRemoved", "inputDirtied"):
            check(after[key] == stats[key], "the range edit leaves %s alone (%d -> %d)" % (key, stats[key], after[key]))
        check(index_dirtied() == dirtied, "the range edit dirties no geometry in the index (%r -> %r)" % (dirtied, index_dirtied()))
        check(num("natronGeoRefreshes") == refreshes, "the range edit refreshes no detail (%r -> %r)" % (refreshes, prop("natronGeoRefreshes")))

        gt.section("turning visualisers off restores the view exactly")
        set_knob("showVisualisers", False)
        ok = yield ("until", lambda: coloured_prims() == [] and num("natronGeoSurfaceColourPrims", 0) == 0, POLL_TIMEOUT_S)
        check(ok, "Show Visualisers off drops every repaint (%r)" % (coloured_prims(),))
        yield settle()
        yield settle()
        restored = grab_view()
        same = restored.size() == before.size() and restored == before
        if not same and restored.size() == before.size():
            differing = sum(1 for y in range(0, before.height(), 4) for x in range(0, before.width(), 4)
                            if before.pixel(x, y) != restored.pixel(x, y))
            report("NOTE %d sampled pixels differ from the grab before visualising" % differing)
        check(same, "the view grab is byte-identical to the one before visualising")

        gt.section("the Visualisers panel and the Show Visualisers toggle edit the viewer's knobs")
        bar_wrappers = []

        def bar():
            bars = [w for w in QApplication.allWidgets() if w.objectName() == "sceneDisplayBar"]
            if not bars:
                return None
            # Child wrappers die with their parent wrapper, so the bar's wrapper is kept for the whole run.
            bar_wrappers[:] = [bars[0]]
            return bars[0]

        def control(name):
            b = bar()
            if b is None:
                return None
            found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
            return found[0] if found else None

        def visualiser_knob():
            return json.loads(viewer.getParam("visualisers").get() or "[]")

        def pick(name, text):
            box = control(name)
            if box is None:
                return False
            for i in range(box.count()):
                if box.itemText(i).startswith(text):
                    box.setCurrentIndex(i)
                    box.activated.emit(i)
                    return True
            return False

        def label_text(name):
            w = control(name)
            return w.text() if w is not None else None

        set_knob("visualisers", "[]")
        set_knob("showVisualisers", False)
        toggle = control("sceneShowVisualisers")
        require(toggle is not None and toggle.isCheckable(), "the display bar has the Show Visualisers toggle")
        check(not toggle.isChecked(), "the toggle shows the knob's off state")
        toggle.click()
        ok = yield ("until", lambda: bool(viewer.getParam("showVisualisers").get()), POLL_TIMEOUT_S)
        check(ok, "the toggle sets the showVisualisers knob")
        yield settle()
        yield settle()
        panel_before = grab_view()

        button = control("sceneDisplayOptions")
        menu = [m for m in QApplication.allWidgets() if isinstance(m, QMenu) and m.objectName() == "sceneDisplayOptionsMenu"]
        require(button is not None and bool(menu), "the display bar has the Display Options popup")
        menu[0].popup(button.mapToGlobal(QPoint(0, button.height())))
        yield settle()
        for name in ("visualiserTable", "addVisualiser", "removeVisualiser", "visualiserName", "visualiserType",
                     "visualiserAttribute", "visualiserClass", "visualiserRangeMode"):
            check(control(name) is not None, "the Visualisers panel has a %s control" % name)

        control("addVisualiser").click()
        ok = yield ("until", lambda: len(visualiser_knob()) == 1, POLL_TIMEOUT_S)
        require(ok, "Add writes a visualiser to the knob (%r)" % (visualiser_knob(),))
        added = visualiser_knob()[0]
        check(added.get("type") == "colour" and bool(added.get("active")), "Add makes an active Colour visualiser (%r)" % (added,))
        check(control("visualiserTable").rowCount() == 1, "the table lists it")
        check("attribute" in (label_text("visualiserMessage") or "").lower(),
              "without an attribute the panel says what is missing (%r)" % (label_text("visualiserMessage"),))
        check(pick("visualiserAttribute", "ramp"), "the attribute menu lists the grid's ramp attribute")
        ok = yield ("until", lambda: visualiser_knob() and visualiser_knob()[0].get("attribute") == "ramp", POLL_TIMEOUT_S)
        check(ok, "picking ramp from the attribute menu writes it to the knob (%r)" % (visualiser_knob(),))
        ok = yield ("until", lambda: len(coloured_prims()) == 1, POLL_TIMEOUT_S)
        require(ok, "the picked visualiser repaints the grid (%r)" % (coloured_prims(),))
        painted = coloured_prims()[0]
        ok = yield ("until", lambda: colour_at(painted, GRID_POINTS - 1) is not None and colour_at(painted, 0) is not None
                    and colour_at(painted, GRID_POINTS - 1)[:3] != colour_at(painted, 0)[:3], POLL_TIMEOUT_S)
        check(ok, "the surface colours differ between the first and the last point")
        ok = yield ("until", lambda: "0 to 1" in (label_text("visualiserRangeInUse") or ""), POLL_TIMEOUT_S)
        check(ok, "the Auto range in use reads 0 to 1 (%r)" % (label_text("visualiserRangeInUse"),))
        check(not (label_text("visualiserMessage") or ""), "no message is shown while it paints (%r)" % (label_text("visualiserMessage"),))
        check(not (label_text("visualiserNote") or ""), "no note is shown for the painting visualiser")

        control("addVisualiser").click()
        ok = yield ("until", lambda: len(visualiser_knob()) == 2, POLL_TIMEOUT_S)
        require(ok, "a second Add writes a second visualiser (%r)" % (visualiser_knob(),))
        check(pick("visualiserAttribute", "ramp"), "the second visualiser picks ramp too")
        ok = yield ("until", lambda: "not painting: another Colour visualiser is active" in (label_text("visualiserNote") or ""), POLL_TIMEOUT_S)
        check(ok, "the second active Colour visualiser is marked as not painting (%r)" % (label_text("visualiserNote"),))
        yield settle()
        gt.shot("m363-visualiser-panel.png")

        control("removeVisualiser").click()
        ok = yield ("until", lambda: len(visualiser_knob()) == 1, POLL_TIMEOUT_S)
        check(ok, "Remove drops the selected visualiser (%r)" % (visualiser_knob(),))
        menu[0].hide()
        yield settle()

        undone = 0
        while visualiser_knob() and undone < 10:
            require(kec.undo(), "undo step %d of the visualiser edits" % (undone + 1))
            undone += 1
            yield ("sleep", 100)
        check(visualiser_knob() == [], "undoing the panel's edits removes the visualisers (%d steps)" % undone)
        ok = yield ("until", lambda: coloured_prims() == [], POLL_TIMEOUT_S)
        check(ok, "undo drops the repaint (%r)" % (coloured_prims(),))
        yield settle()
        yield settle()
        panel_after = grab_view()
        check(panel_after.size() == panel_before.size() and panel_after == panel_before,
              "the view grab is byte-identical to the one before the panel's edits")


        gt.section("a Vector Marker visualiser draws a segment per point")
        set_knob("visualisers", marker_json("vector"))
        set_knob("showVisualisers", True)
        ok = yield ("until", lambda: guide("Visualiser0Vectors") is not None and guide("Visualiser0Vectors")[0] == GRID_POINTS, POLL_TIMEOUT_S)
        check(ok, "the vector visualiser authors a segment per point (%r)" % (guide("Visualiser0Vectors"),))
        check(visualiser_guides() == ["Visualiser0Vectors"], "no other visualiser prim is authored (%r)" % (visualiser_guides(),))
        vectors = guide("Visualiser0Vectors")
        check(vectors is not None and float(vectors[1]) > 0.0, "the vectors have a width (%r)" % (vectors,))
        yield settle()
        yield settle()
        check(magenta_pixels(grab_view()) > 0, "the vectors are drawn in their fixed colour")
        check(magenta_pixels(before) == 0, "the view before visualising has no vector colour")
        gt.shot("m363-visualisers-vectors.png")

        gt.section("sizes change widths, scale and colour rewrite points")
        set_knob("lineSize", LINE_SIZE)
        ok = yield ("until", lambda: guide("Visualiser0Vectors") is not None
                    and abs(float(guide("Visualiser0Vectors")[1]) / float(vectors[1]) - LINE_SIZE) <= WIDTH_TOLERANCE * LINE_SIZE, POLL_TIMEOUT_S)
        check(ok, "Line Size scales the vectors' width (%r -> %r)" % (vectors, guide("Visualiser0Vectors")))
        sized = guide("Visualiser0Vectors")
        check(sized is not None and sized[2] == vectors[2], "a Line Size edit rewrites no points (version %r -> %r)" % (vectors[2], sized and sized[2]))
        set_knob("lineSize", 1.0)
        set_knob("vectorScale", 2.0)
        ok = yield ("until", lambda: guide("Visualiser0Vectors") is not None and guide("Visualiser0Vectors")[2] > sized[2], POLL_TIMEOUT_S)
        check(ok, "Vector Scale rewrites the vectors' points (%r -> %r)" % (sized, guide("Visualiser0Vectors")))
        scaled = guide("Visualiser0Vectors")
        check(scaled is not None and scaled[0] == GRID_POINTS, "a scaled vector set still has a segment per point (%r)" % (scaled,))
        set_knob("vectorScale", 1.0)
        yield settle()
        rewritten = guide("Visualiser0Vectors")
        set_knob("visualisers", marker_json("vector", vector_colour="rampedLength"))
        ok = yield ("until", lambda: guide("Visualiser0Vectors") is not None and guide("Visualiser0Vectors")[2] > rewritten[2], POLL_TIMEOUT_S)
        check(ok, "coloured by ramped length the vectors are authored again (%r -> %r)" % (rewritten, guide("Visualiser0Vectors")))
        check(guide("Visualiser0Vectors") is not None and guide("Visualiser0Vectors")[0] == GRID_POINTS,
              "ramped vectors keep a segment per point (%r)" % (guide("Visualiser0Vectors"),))

        gt.section("a Vector Marker visualiser with nothing to draw leaves no guide")
        set_knob("visualisers", marker_json("vector", attribute="missing"))
        ok = yield ("until", lambda: visualiser_guides() == [], POLL_TIMEOUT_S)
        check(ok, "a missing attribute draws nothing (%r)" % (visualiser_guides(),))
        set_knob("visualisers", marker_json("vector"))
        ok = yield ("until", lambda: visualiser_guides() == ["Visualiser0Vectors"], POLL_TIMEOUT_S)
        require(ok, "the vector guide is back (%r)" % (visualiser_guides(),))
        set_knob("visualisers", marker_json("vector", active=False))
        ok = yield ("until", lambda: visualiser_guides() == [], POLL_TIMEOUT_S)
        check(ok, "an inactive visualiser draws nothing (%r)" % (visualiser_guides(),))
        set_knob("visualisers", marker_json("vector"))
        ok = yield ("until", lambda: visualiser_guides() == ["Visualiser0Vectors"], POLL_TIMEOUT_S)
        require(ok, "the vector guide is back again (%r)" % (visualiser_guides(),))
        set_knob("showVisualisers", False)
        ok = yield ("until", lambda: visualiser_guides() == [], POLL_TIMEOUT_S)
        check(ok, "Show Visualisers off removes the vectors (%r)" % (visualiser_guides(),))
        set_knob("showVisualisers", True)

        gt.section("a Text Marker visualiser paints the attribute's values")
        set_knob("visualisers", marker_json("text"))
        ok = yield ("until", lambda: (scene_view().update() or True) and len(labels("visualiser")) == GRID_POINTS, POLL_TIMEOUT_S)
        check(ok, "the text visualiser labels every point (%d labels)" % len(labels("visualiser")))
        check(visualiser_guides() == [], "a Text visualiser authors no guide (%r)" % (visualiser_guides(),))
        wrong = [e for e in labels("visualiser") if str(e[1]) != VECTOR_TEXT]
        check(not wrong, "every label reads the vector %s (%r)" % (VECTOR_TEXT, [str(e[1]) for e in wrong[:3]]))
        check(int(dict(prop("natronGeoLabelKinds", {})).get("visualiser", 0)) == GRID_POINTS,
              "the visualiser kind counts its labels (%r)" % (dict(prop("natronGeoLabelKinds", {})),))
        set_knob("visualisers", marker_json("text", attribute="ramp"))

        def label_near(pos):
            found = [e for e in labels("visualiser") if abs(float(e[2]) - pos.x()) <= 1.0 and abs(float(e[3]) - pos.y()) <= 1.0]
            return str(found[0][1]) if found else None

        ok = yield ("until", lambda: (scene_view().update() or True) and label_near(first_pos) == "0.000" and label_near(last_pos) == "1.000", POLL_TIMEOUT_S)
        check(ok, "a scalar attribute's labels read its value at each point (%r at the first, %r at the last)" %
              (label_near(first_pos), label_near(last_pos)))

        gt.section("Near Pointer keeps the text to the pointer's reach")
        set_knob("visualisers", marker_json("text", visibility="nearPointer"))
        pointer = scene_view().rect().center()
        hover(pointer)
        ok = yield ("until", lambda: (scene_view().update() or True) and 0 < len(labels("visualiser")) < GRID_POINTS, POLL_TIMEOUT_S)
        near = labels("visualiser")
        far = [e for e in near if ((float(e[2]) - pointer.x()) ** 2 + (float(e[3]) - pointer.y()) ** 2) ** 0.5 > NEAR_POINTER_RADIUS + 1.0]
        check(ok, "Near Pointer paints some but not all of the labels (%d of %d)" % (len(near), GRID_POINTS))
        check(not far, "Near Pointer paints no label beyond the pointer's reach (%d of %d)" % (len(far), len(near)))
        QApplication.sendEvent(scene_view(), QEvent(QEvent.Leave))
        QApplication.processEvents()
        ok = yield ("until", lambda: (scene_view().update() or True) and len(labels("visualiser")) == 0, POLL_TIMEOUT_S)
        check(ok, "Near Pointer paints no label once the pointer leaves the view")
        set_knob("visualisers", visualisers_json(1.0))
        ok = yield ("until", lambda: len(coloured_prims()) == 1 and visualiser_guides() == [] and not labels("visualiser"), POLL_TIMEOUT_S)
        require(ok, "the Colour visualiser is back and the Marker one is gone (%r)" % (visualiser_guides(),))

        gt.section("a million-point grid stays interactive")

        def main_thread_waited_ms():
            """The calling thread's total time ready to run without a CPU."""
            with open("/proc/thread-self/schedstat") as f:
                return int(f.read().split()[1]) / 1000000.0

        # The main thread's gaps over a window, from a heartbeat timer, and StallMonitor's log if set.
        # A gap leaves out the time the thread waited for a CPU, which a host busy rendering adds.
        class Window(object):
            def __init__(self):
                self.timer = QTimer()
                self.timer.setInterval(HEARTBEAT_MS)
                self.timer.timeout.connect(self.tick)
                self.worst = 0.0
                self.worst_wall = 0.0
                self.begin = 0.0
                self.last = 0.0
                self.waited = 0.0
                self.view_wait_max = 0.0

            def tick(self):
                now = time.monotonic()
                waited = main_thread_waited_ms()
                wall = (now - self.last) * 1000.0 - HEARTBEAT_MS
                self.worst_wall = max(self.worst_wall, wall)
                self.worst = max(self.worst, wall - (waited - self.waited))
                self.last = now
                self.waited = waited

            def start(self):
                self.worst = 0.0
                self.worst_wall = 0.0
                self.begin = self.last = time.monotonic()
                self.waited = main_thread_waited_ms()
                self.view_wait_max = float(prop("natronSceneMainWaitMaxMs", 0.0) or 0.0)
                self.timer.start()

            def stop(self):
                self.tick()
                self.timer.stop()
                stalls = []
                if STALL_LOG and os.path.isfile(STALL_LOG):
                    with open(STALL_LOG) as f:
                        for raw in f:
                            try:
                                s = json.loads(raw)
                                if float(s["start_ms"]) >= self.begin * 1000.0 and float(s["duration_ms"]) > STALL_LIMIT_MS:
                                    stalls.append((float(s["start_ms"]) - self.begin * 1000.0, float(s["duration_ms"])))
                            except (KeyError, TypeError, ValueError):
                                continue
                return self.worst, stalls

        window = Window()

        def end_window(label):
            worst, stalls = window.stop()
            report("NOTE %s: worst main-thread gap %.1f ms, %.1f ms with waiting for a CPU (budget %.0f ms)%s" %
                   (label, worst, window.worst_wall, STALL_LIMIT_MS, "" if STALL_LOG else "; NATRON_STALL_LOG not set, heartbeat only"))
            report("NOTE %s: viewer main-thread blocking wait max %.1f ms (at window start %.1f ms; the property only ever rises, so a value above the start figure came from this window)" %
                   (label, float(prop("natronSceneMainWaitMaxMs", 0.0) or 0.0), window.view_wait_max))
            check(worst <= STALL_LIMIT_MS, "%s: the main thread's worst gap %.1f ms stays within %.0f ms" % (label, worst, STALL_LIMIT_MS))
            check(not stalls, "%s: StallMonitor logs no stall over %.0f ms (got %r)" % (label, STALL_LIMIT_MS, stalls[:5]))

        set_knob("visualisers", visualisers_json(1.0))
        set_knob("showVisualisers", True)
        ok = yield ("until", lambda: len(coloured_prims()) == 1, POLL_TIMEOUT_S)
        require(ok, "the visualiser repaints the small grid again (%r)" % (coloured_prims(),))
        # The view is looked up once: wrapping every widget each poll would itself stall the thread.
        heavy_view = scene_view()
        _held.append(heavy_view)

        # Moves the pointer back and forth across the view with no button down while a window
        # runs, so the hover picks it asks for are measured with everything else.
        class HoverSweep(object):
            def __init__(self, view):
                self.view = view
                self.timer = QTimer()
                self.timer.setInterval(HOVER_SWEEP_MS)
                self.timer.timeout.connect(self.tick)
                self.step = 0
                self.moves = 0
                self.waits = 0
                self.posted = 0
                self.applied = 0

            def tick(self):
                w, h = self.view.width(), self.view.height()
                phase = self.step % (2 * HOVER_SWEEP_STEPS)
                along = phase if phase < HOVER_SWEEP_STEPS else 2 * HOVER_SWEEP_STEPS - phase
                pos = QPoint(int(w * (0.1 + 0.8 * along / float(HOVER_SWEEP_STEPS))), int(h * (0.3 + 0.4 * along / float(HOVER_SWEEP_STEPS))))
                mouse(self.view, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
                self.step += 1
                self.moves += 1

            def start(self):
                self.step = 0
                self.moves = 0
                self.waits = int(self.view.property("natronSceneHoverPickWaits") or 0)
                self.posted = int(self.view.property("natronSceneHoverPicksPosted") or 0)
                self.applied = int(self.view.property("natronSceneHoverPicksApplied") or 0)
                self.timer.start()

            def stop(self, label):
                self.timer.stop()
                QApplication.sendEvent(self.view, QEvent(QEvent.Leave))
                waits = int(self.view.property("natronSceneHoverPickWaits") or 0)
                posted = int(self.view.property("natronSceneHoverPicksPosted") or 0) - self.posted
                applied = int(self.view.property("natronSceneHoverPicksApplied") or 0) - self.applied
                report("NOTE %s: %d hover moves, %d hover picks posted, %d shown, %d waited on, longest pick so far %d ms" %
                          (label, self.moves, posted, applied, waits - self.waits, int(self.view.property("natronSceneHoverPickLongestMs") or 0)))
                check(self.moves > 0, "%s: the pointer swept the view" % label)
                if bool(self.view.property("natronSceneRenderThread")):
                    check(waits == self.waits, "%s: no hover pick waits on the render thread (%d waits)" % (label, waits - self.waits))
                    check(posted > 0, "%s: hover picks get a turn between frames (%d posted)" % (label, posted))

        sweep = HoverSweep(heavy_view)

        def heavy_painted():
            heavy_view.update()
            if heavy_view.property("natronGeoShownPoints") != HEAVY_POINTS:
                return False
            paths = QMetaObject.invokeMethod(heavy_view, "surfaceColourPrims", Qt.DirectConnection, Q_RETURN_ARG("QStringList"))
            if not paths:
                return False
            entry = QMetaObject.invokeMethod(heavy_view, "surfaceColourAt", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                             Q_ARG(str, str(paths[0])), Q_ARG(int, HEAVY_POINTS - 1))
            return colour_is(list(entry) if entry else None, (1.0, 1.0, 1.0))

        window.start()
        sweep.start()
        grid.getParam("gridRows").setValue(HEAVY_SEGMENTS)
        grid.getParam("gridColumns").setValue(HEAVY_SEGMENTS)
        ok = yield ("until", heavy_painted, HEAVY_TIMEOUT_S)
        sweep.stop("repainting the million-point grid")
        end_window("repainting the million-point grid")
        check(ok, "the million-point grid's last point is repainted white (%r points)" % (prop("natronGeoShownPoints"),))

        grid.getParam("gridRows").setValue(GRID_SEGMENTS)
        grid.getParam("gridColumns").setValue(GRID_SEGMENTS)
        ok = yield ("until", lambda: num("natronGeoShownPoints") == GRID_POINTS and len(coloured_prims()) == 1, HEAVY_TIMEOUT_S)
        require(ok, "the grid is back to %d points (%r)" % (GRID_POINTS, prop("natronGeoShownPoints")))

        gt.section("a million vectors stay interactive")
        set_knob("visualisers", marker_json("vector"))
        ok = yield ("until", lambda: visualiser_guides() == ["Visualiser0Vectors"], POLL_TIMEOUT_S)
        require(ok, "the vector guide is authored on the small grid (%r)" % (visualiser_guides(),))

        def heavy_vectors():
            heavy_view.update()
            entry = (heavy_view.property("natronGeoGuides") or {}).get("Visualiser0Vectors")
            return heavy_view.property("natronGeoShownPoints") == HEAVY_POINTS and bool(entry) and int(entry[0]) == HEAVY_POINTS

        window.start()
        sweep.start()
        grid.getParam("gridRows").setValue(HEAVY_SEGMENTS)
        grid.getParam("gridColumns").setValue(HEAVY_SEGMENTS)
        ok = yield ("until", heavy_vectors, HEAVY_TIMEOUT_S)
        sweep.stop("drawing a million vectors")
        end_window("drawing a million vectors")
        check(ok, "the million-point grid has a segment per point (%r)" % ((heavy_view.property("natronGeoGuides") or {}).get("Visualiser0Vectors"),))

        grid.getParam("gridRows").setValue(GRID_SEGMENTS)
        grid.getParam("gridColumns").setValue(GRID_SEGMENTS)
        ok = yield ("until", lambda: num("natronGeoShownPoints") == GRID_POINTS, HEAVY_TIMEOUT_S)
        require(ok, "the grid is back to %d points after the vectors (%r)" % (GRID_POINTS, prop("natronGeoShownPoints")))
        set_knob("visualisers", visualisers_json(1.0))
        ok = yield ("until", lambda: len(coloured_prims()) == 1 and visualiser_guides() == [], HEAVY_TIMEOUT_S)
        require(ok, "the Colour visualiser is back for Cycles (%r)" % (coloured_prims(),))

        gt.section("Cycles shows the ramp")

        def main_gui():
            guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
            if guis:
                _held.append(guis[0])
                return guis[0]
            return None

        def popup():
            return QApplication.activePopupWidget()

        def post_context_menu(v, state):
            at = v.rect().center()

            def post():
                press = QMouseEvent(QEvent.MouseButtonPress, QPointF(at), QPointF(v.mapToGlobal(at)),
                                    Qt.RightButton, Qt.RightButton, Qt.NoModifier)
                QApplication.sendEvent(v, press)
                QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Mouse, at, v.mapToGlobal(at), Qt.NoModifier))
                state["closed"] = True

            QTimer.singleShot(0, post)

        def close_menus():
            for _ in range(4):
                p = popup()
                if p is None:
                    break
                QTest.keyClick(p, Qt.Key_Escape)
                QApplication.processEvents()

        def open_renderer_submenu(state):
            """Steps that post the view's context menu and open its Renderer submenu; returns the submenu, or None."""
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            QApplication.processEvents()
            post_context_menu(scene_view(), state)
            ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
            if not ok:
                return None
            menu = popup()
            _held.append(menu)
            actions = [a for a in menu.actions() if a.text().replace("&", "") == "Renderer" and a.menu() is not None]
            if not actions:
                return None
            # The submenu's wrapper lives only as long as the action's.
            action = actions[0]
            _held.append(action)
            sub = action.menu()
            _held.append(sub)
            menu.setActiveAction(action)
            QTest.keyClick(menu, Qt.Key_Right)
            yield ("until", lambda: sub.isVisible(), 5.0)
            return sub

        def finish_menu(state):
            close_menus()
            yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)

        state = {}
        sub = yield from open_renderer_submenu(state)
        cycles = [a for a in sub.actions() if a.text().replace("&", "").startswith("Cycles")] if sub is not None else []
        if not cycles or not cycles[0].isEnabled() or "unavailable" in cycles[0].text():
            yield from finish_menu(state)
            report("SKIP Cycles is not available in this build")
        else:
            cycles[0].trigger()
            yield from finish_menu(state)
            ok = yield ("until", lambda: prop("natronSceneRenderer") == CYCLES_ID, POLL_TIMEOUT_S)
            require(ok, "picking Cycles switches the view (%r)" % (prop("natronSceneRenderer"),))
            ok = yield ("until", lambda: num("natronSceneSamples") >= CYCLES_SAMPLES and num("natronSceneDrawnSamples") >= CYCLES_SAMPLES,
                        REFINE_TIMEOUT_S)
            require(ok, "Cycles refines the visualised grid (%r samples)" % (prop("natronSceneSamples"),))
            check(len(coloured_prims()) == 1, "Cycles is handed the grid's repaint (%r)" % (coloured_prims(),))
            yield settle()
            at_middle = pixel(grab_view(), middle)
            report("NOTE Cycles pixel at the grid's centre %r" % (at_middle,))
            check(greyish(at_middle) and max(at_middle) > 0,
                  "under Cycles the grid's centre reads grey from the ramp, not the red material (%r)" % (at_middle,))
            gt.shot("m363-visualisers-cycles.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
