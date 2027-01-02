"""Docs screenshot: a USDMaterialBuilder's network of port nodes in its own graph tab, the whole window.

A USDMaterialBuilder in the main graph, its graph opened as a tab. Inside it a cycles image texture
and a cycles math node sit left of a cycles principled BSDF, the texture's color wired into the
BSDF's base_color, so the BSDF's rows show its attributes grouped by knob page, the wired one
drawn as a port.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

TEXTURE = "cycles_image_texture"
MATH = "cycles_math"
BSDF = "cycles_principled_bsdf"
ZOOM = 1.0
GRAPH_SHARE = 0.75

try:
    from PySide6.QtWidgets import QApplication

    import _docshot as ds
    import _uitour as ut
    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sg

    def build(app):
        sg.park_viewer(app)
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", ds.SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        texture = sg.create(app, TEXTURE, -380, 0, builder)
        math = sg.create(app, MATH, -380, 320, builder)
        bsdf = sg.create(app, BSDF, 0, 0, builder)
        yield ("sleep", ds.SETTLE_MS)
        sg.connect(texture, "color", bsdf, "base_color")
        yield ("sleep", ds.SETTLE_MS)
        graph = sg.graph_of(builder)
        gt.require(graph is not None, "the builder's graph is shown")
        ds.enlarge(graph, GRAPH_SHARE)
        yield ("sleep", ds.SETTLE_MS)
        ut.show_nodes(graph, [texture, math, bsdf], ZOOM)
        QApplication.processEvents()
        yield ("sleep", ds.SETTLE_MS)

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
