"""Docs screenshot: a close-up of a colour-managed result, the whole window with the Viewer pane
enlarged and zoomed in until the picture fills it.

A ColorWheel dimmed by a Grade, Radial highlights well above 1.0 added on top and a Glow, over a
Ramp backdrop, so that the Viewer's ACES 2.0 SDR view has highlights to roll off. The view is
picked by name rather than left at the project default, so the toolbar shows it.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

VIEW_NAME = "ACES 2.0 - SDR 100 nits (Rec.709)"
ROW = 100
COLUMN = 170
VIEWER_SHARE = 0.78
ZOOM_NOTCHES = 3
GLOW_SIZE = 60.0
# Fully saturated wheel colours fall outside the display gamut and band where the view compresses them.
WHEEL_SATURATION = 0.7
HIGHLIGHTS = (
    ((760.0, 600.0), 240.0, (5.0, 2.2, 0.6, 1.0)),
    ((1180.0, 420.0), 200.0, (0.5, 1.8, 6.0, 1.0)),
    ((1060.0, 760.0), 150.0, (4.5, 0.5, 3.0, 1.0)),
)

try:
    import _docshot as ds
    import guitest as gt

    _held = []

    def viewer_gl():
        visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        if visible:
            _held.append(visible[0])
            return visible[0]
        return None

    def build(app):
        backdrop = ds.create(app, "Ramp", 0, 0)
        ds.set_values(backdrop, "color0", 0.02, 0.03, 0.06, 1.0)
        ds.set_values(backdrop, "color1", 0.25, 0.12, 0.3, 1.0)
        ds.set_values(backdrop, "point0", 960.0, 0.0)
        ds.set_values(backdrop, "point1", 960.0, 1080.0)
        wheel = ds.create(app, "ColorWheel", COLUMN, 0)
        ds.param(wheel, "edgeSaturation").setValue(WHEEL_SATURATION)
        dim = ds.create(app, "Grade", COLUMN, ROW)
        ds.connect(dim, 0, wheel)
        ds.set_values(dim, "multiply", 0.8, 0.8, 0.8, 1.0)
        comp = ds.create(app, "Merge", 0, 2 * ROW)
        ds.connect(comp, ds.MERGE_INPUT_B, backdrop)
        ds.connect(comp, ds.MERGE_INPUT_A, dim)
        for i, (centre, radius, colour) in enumerate(HIGHLIGHTS):
            spot = ds.create(app, "Radial", (2 + i) * COLUMN, ROW)
            ds.set_values(spot, "bottomLeft", centre[0] - radius, centre[1] - radius)
            ds.set_values(spot, "size", 2 * radius, 2 * radius)
            ds.param(spot, "softness").setValue(radius)
            ds.choose(spot, "falloff", "smooth")
            ds.set_values(spot, "color1", *colour)
            added = ds.create(app, "Merge", 0, (3 + i) * ROW)
            ds.connect(added, ds.MERGE_INPUT_B, comp)
            ds.connect(added, ds.MERGE_INPUT_A, spot)
            ds.choose(added, "operation", "plus")
            comp = added
        glow = ds.create(app, "Glow", 0, (3 + len(HIGHLIGHTS)) * ROW)
        ds.connect(glow, 0, comp)
        ds.set_values(glow, "size", GLOW_SIZE, GLOW_SIZE)
        viewer = ds.viewer(app, glow)
        viewer.setPosition(0, (4 + len(HIGHLIGHTS)) * ROW)
        ds.choose(viewer, "view", VIEW_NAME)

        gl = viewer_gl()
        gt.require(gl is not None, "the viewer is visible")
        gt.require(ds.enlarge(gl, VIEWER_SHARE), "the Viewer pane sits in a vertical splitter")
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()
        ds.wheel(viewer_gl(), ZOOM_NOTCHES)
        yield from ds.wait_for_viewer()
        ds.fit_graph(app)

    ds.run(app, build)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
