"""Docs screenshot: the default layout with a small graph, the Grade panel open, the whole window.

ColorWheel -> Grade over a CheckerBoard, with a Text title merged on top, into the Viewer.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

TEXT_PLUGIN = "net.fxarena.openfx.Text"
TITLE = "Natron"
TITLE_SIZE = 96
TITLE_POSITION = (40, 700)
TITLE_COLOUR = (0.05, 0.05, 0.05, 1.0)
ROW = 110
MERGE_INPUT_B = 0
MERGE_INPUT_A = 1

try:
    import _docshot as ds

    def build(app):
        wheel = ds.create(app, "ColorWheel", 0, 0)
        background = ds.create(app, "CheckerBoard", 250, 0)
        title = ds.create(app, TEXT_PLUGIN, 500, 0)
        ds.param(title, "text").set(TITLE)
        ds.param(title, "size").setValue(TITLE_SIZE)
        ds.param(title, "center").set(*TITLE_POSITION)
        ds.param(title, "color").set(*TITLE_COLOUR)
        grade = ds.create(app, "Grade", 0, ROW, panel=True)
        ds.connect(grade, 0, wheel)
        ds.set_values(grade, "multiply", 1.2, 1.0, 0.8, 1.0)
        comp = ds.create(app, "Merge", 0, 2 * ROW)
        ds.connect(comp, MERGE_INPUT_B, background)
        ds.connect(comp, MERGE_INPUT_A, grade)
        top = ds.create(app, "Merge", 0, 3 * ROW)
        ds.connect(top, MERGE_INPUT_B, comp)
        ds.connect(top, MERGE_INPUT_A, title)
        viewer = ds.viewer(app, top)
        viewer.setPosition(0, 4 * ROW)
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()
        ds.fit_graph(app)

    ds.run(app, build)
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
