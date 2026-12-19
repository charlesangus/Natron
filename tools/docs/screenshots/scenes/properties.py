"""Docs screenshot: the Grade node's panel in the Properties pane, cropped to the panel."""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

try:
    import _docshot as ds
    import guitest as gt

    def build(app):
        wheel = ds.create(app, "ColorWheel", 0, 0)
        grade = ds.create(app, "Grade", 0, 150, panel=True)
        ds.connect(grade, 0, wheel)
        ds.set_values(grade, "multiply", 1.2, 1.0, 0.8, 1.0)
        viewer = ds.viewer(app, grade)
        viewer.setPosition(0, 300)
        ds.fit_graph(app)
        ok = yield ("until", lambda: ds.panel_region() is not None and not ds.panel_region().isEmpty(), ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Grade panel is open and on screen")
        yield from ds.wait_for_viewer()

    ds.run(app, build, ds.panel_region)
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
