"""Docs screenshot: native geometry in the 3D view with the Geometry Spreadsheet beside it, the whole window.

A GeoPrimitive sphere through a GeoMountain into the Viewer, so the 3D view draws the sphere
roughened by noise. The Geometry Spreadsheet is moved into a split of the Viewer's pane and shows
the points of the viewed node with their attributes.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

SPHERE = 3
ROW = 130
SPREADSHEET = "geometrySpreadsheet"

try:
    from PySide6.QtWidgets import QTableView, QToolButton

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    _held = []

    def sheet():
        found = [w for w in gt.widgets_of("GeoSpreadsheetPanel")]
        if found:
            _held.append(found[0])
            return found[0]
        return None

    def sheet_child(cls, name):
        s = sheet()
        w = s.findChild(cls, name) if s is not None else None
        if w is not None:
            _held.append(w)
        return w

    def table_filled():
        table = sheet_child(QTableView, SPREADSHEET + "Table")
        return table is not None and table.isVisible() and table.model() is not None and table.model().rowCount() > 0

    def build(app):
        sphere = ds.create(app, "GeoPrimitive", 0, 0)
        ds.param(sphere, "type").setValue(SPHERE)
        mountain = ds.create(app, "GeoMountain", 0, ROW)
        ds.connect(mountain, 0, sphere)
        viewer = ds.viewer(app, mountain)
        viewer.setPosition(0, 2 * ROW)
        ds.fit_graph(app)
        yield from ut.show_scene()
        yield from ut.dock_beside_viewer(app, SPREADSHEET, lambda: sheet() is not None and sheet().isVisible())
        points = sheet_child(QToolButton, SPREADSHEET + "Points")
        if points is not None:
            points.click()
        ok = yield ("until", table_filled, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Geometry Spreadsheet lists the points")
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
