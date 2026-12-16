"""Docs screenshot: the default layout with a small graph, the Grade panel open, the whole window.

ColorWheel -> Grade over a CheckerBoard, with a Text title merged on top, into the Viewer.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

TEXT_PLUGIN = "net.fxarena.openfx.Text"
TITLE = "Hello"
MERGE_INPUT_B = 0
MERGE_INPUT_A = 1

try:
    import _docshot as ds

    def build(app):
        wheel = ds.create(app, "ColorWheel", 0, 0)
        background = ds.create(app, "CheckerBoard", 300, 0)
        title = ds.create(app, TEXT_PLUGIN, 600, 150)
        ds.param(title, "text").set(TITLE)
        grade = ds.create(app, "Grade", 0, 150, panel=True)
        ds.connect(grade, 0, wheel)
        ds.set_values(grade, "multiply", 1.2, 1.0, 0.8, 1.0)
        comp = ds.create(app, "Merge", 0, 300)
        ds.connect(comp, MERGE_INPUT_B, background)
        ds.connect(comp, MERGE_INPUT_A, grade)
        top = ds.create(app, "Merge", 0, 450)
        ds.connect(top, MERGE_INPUT_B, comp)
        ds.connect(top, MERGE_INPUT_A, title)
        viewer = ds.viewer(app, top)
        viewer.setPosition(0, 600)
        ds.fit_graph()
        yield from ds.wait_for_viewer()
        ds.fit_graph()

    ds.run(app, build)
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
