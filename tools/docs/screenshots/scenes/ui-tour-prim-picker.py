"""Docs screenshot: the prim picker open on a USDEditTransform's Prim Pattern, the whole window.

The ui-tour-scene-hierarchy graph (see _uitour.transformed_pair) with a USDEditTransform after the
USDMerge, its panel open and its Prim Pattern set to /Left/Box. The picker button beside the field
opens the Pick Prims window over the node's input scene, with the Box's row checked. The window is
a top-level of its own, so the grab paints it over the screen grab.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

PATTERN = "/Left/Box"
ROW = 120

try:
    from PySide6.QtWidgets import QApplication, QDialog, QPushButton

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    _held = []

    def pickers():
        found = []
        for w in QApplication.topLevelWidgets():
            try:
                if isinstance(w, QDialog) and w.objectName() == "scenePrimPicker" and w.isVisible():
                    found.append(w)
            except RuntimeError:
                continue
        _held.extend(found)
        return found

    def picker_button():
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, QPushButton) and w.objectName() == "knobPrimPicker" and w.isVisible():
                    _held.append(w)
                    return w
            except RuntimeError:
                continue
        return None

    def build(app):
        merge = ut.transformed_pair(app, 0, ROW)
        edit = ds.create(app, "USDEditTransform", merge.getPosition()[0], 3 * ROW, panel=True)
        ds.connect(edit, 0, merge)
        ds.param(edit, "primPattern").setValue(PATTERN)
        viewer = app.getNode("Viewer1")
        viewer.disconnectInput(0)
        ds.connect(viewer, 0, edit)
        viewer.setPosition(merge.getPosition()[0], 4 * ROW)
        ds.fit_graph(app)
        yield from ut.show_scene()

        ok = yield ("until", lambda: picker_button() is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Prim Pattern field has a picker button")
        picker_button().click()
        ok = yield ("until", lambda: bool(pickers()) and bool(pickers()[0].property("natronPickerSynced")), ds.POLL_TIMEOUT_S)
        gt.require(ok, "the picker opens and reads the input scene")
        ok = yield ("until", lambda: bool(pickers()[0].property("natronPickerMatchesRead")), ds.POLL_TIMEOUT_S)
        gt.require(ok, "the picker evaluates the knob's text")
        yield ("sleep", ds.SETTLE_MS)

    ds.run(app, build, overlays=pickers, reactivate=False)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
