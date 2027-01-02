"""Docs screenshot: Knob Edit Mode on a Blur panel, cropped to the panel.

A CheckerBoard through a Blur into the Viewer, the Blur panel open. The panel's pencil button turns
Knob Edit Mode on, a Float and a Color user parameter are added from the palette, and the Color is
left selected, so the panel shows the palette, the new user page and the Color's properties.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

ROW = 130
ENTRIES = ("Float", "Color")

try:
    from PySide6.QtWidgets import QWidget

    import _docshot as ds
    import guitest as gt
    import knob_edit_common as cm

    def palette_shown(name):
        return cm.visible_child(name, QWidget, "KnobEditPalette") is not None

    def build(app):
        cm.use_app(app)
        checker = ds.create(app, "CheckerBoard", 0, 0)
        blur = ds.create(app, "Blur", 0, ROW, panel=True)
        ds.connect(blur, 0, checker)
        viewer = ds.viewer(app, blur)
        viewer.setPosition(0, 2 * ROW)
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()

        name = blur.getScriptName()
        ok = yield ("until", lambda: cm.pencil(name) is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Blur panel has the Knob Edit Mode button")
        gt.require(cm.set_editing(name, True), "the Knob Edit Mode button is enabled")
        ok = yield ("until", lambda: cm.is_editing(name) and palette_shown(name), ds.POLL_TIMEOUT_S)
        gt.require(ok, "Knob Edit Mode is on and the palette shows")
        for entry in ENTRIES:
            before = cm.selected(name)
            gt.require(cm.add(name, entry), "add a %s from the palette" % entry)
            ok = yield ("until", lambda: cm.selected(name) not in (None, "", before), ds.POLL_TIMEOUT_S)
            gt.require(ok, "the new %s is selected (selected %r)" % (entry, cm.selected(name)))
        ok = yield ("until", lambda: cm.properties(name) is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the properties of the selected parameter show")
        ok = yield ("until", lambda: ds.panel_region() is not None and not ds.panel_region().isEmpty(), ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Blur panel is on screen")

    ds.run(app, build, ds.panel_region)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
