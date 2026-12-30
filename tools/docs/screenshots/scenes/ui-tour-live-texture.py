"""Docs screenshot: a compositing branch textured live onto a USD card in the 3D view, the whole window.

A ColorWheel through a Grade, its panel open, into a USDEmissiveMaterial's Emissive input; the
material into a USDCard's Material input, and the card into the Viewer, so the 3D view draws the
graded wheel on the card. The scene has no light, and an emissive material shows the image as it
is. The Grade's Gain is warmed after the card first draws, so the shot is of the card re-synced to
an upstream edit. The chain runs left to right: the strip a 3D view leaves the Node Graph is too
short for a column of five nodes at a readable size.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

COLUMN = 220
GAIN = (1.3, 1.0, 0.7, 1.0)

try:
    import _docshot as ds
    import _uitour as ut

    def build(app):
        wheel = ds.create(app, "ColorWheel", 0, 0)
        grade = ds.create(app, "Grade", COLUMN, 0, panel=True)
        ds.connect(grade, 0, wheel)
        material = ds.create(app, "USDEmissiveMaterial", 2 * COLUMN, 0)
        ds.connect(material, 0, grade)
        card = ds.create(app, "USDCard", 3 * COLUMN, 0)
        ds.connect(card, 0, material)
        viewer = ds.viewer(app, card)
        viewer.setPosition(4 * COLUMN, 0)
        ds.fit_graph(app)
        yield from ut.show_scene()
        ds.set_values(grade, "gain", *GAIN)
        yield ("sleep", ds.SETTLE_MS)
        yield from ut.show_scene()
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
