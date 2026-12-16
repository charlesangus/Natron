"""Docs screenshot: a keying comp with a busy but tidy node graph, the whole window, the Node Graph
pane enlarged.

Foreground: a Radial subject merged over a green Constant stands in for a green-screen plate, then
ChromaKeyer, Despill, Grade and Transform. Background: a Ramp sky with Noise clouds, Blur and
ColorCorrect. The two are merged, a Text title is laid over them, Glow and a final Grade finish
the picture, which goes to a Write and the Viewer. The ChromaKeyer panel is open.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

TEXT_PLUGIN = "net.fxarena.openfx.Text"
WRITE_FILENAME = "renders/key_comp.####.exr"
ROW = 80
COLUMN = 170
MERGE_INPUT_B = 0
MERGE_INPUT_A = 1
SCREEN_GREEN = (0.12, 0.62, 0.2, 1.0)
GRAPH_SHARE = 0.55
SCREEN_OP = "screen"
PLUS_OP = "plus"

try:
    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import QSplitter

    import _docshot as ds
    import guitest as gt

    _held = []

    def enlarge_graph(share):
        """Gives the Node Graph pane share of the height of the vertical splitter it sits in."""
        child = ds.root_graph()
        parent = child.parentWidget() if child is not None else None
        while parent is not None:
            if isinstance(parent, QSplitter) and parent.orientation() == Qt.Vertical:
                _held.extend((parent, child))
                index = parent.indexOf(child)
                sizes = parent.sizes()
                total = sum(sizes)
                rest = len(sizes) - 1
                new = [int(total * (1.0 - share) / rest)] * len(sizes)
                new[index] = total - rest * new[0]
                parent.setSizes(new)
                return True
            child, parent = parent, parent.parentWidget()
        return False

    def choose(node, name, label):
        p = ds.param(node, name)
        for i in range(p.getNumOptions()):
            if p.getOption(i) == label:
                p.setValue(i)
                return
        gt.require(False, "%s's %s has the option %r" % (node.getScriptName(), name, label))

    def merge(app, x, y, b, a, name=None, operation=None):
        node = ds.create(app, "Merge", x, y, name=name)
        if name:
            node.setLabel(name)
        ds.connect(node, MERGE_INPUT_B, b)
        ds.connect(node, MERGE_INPUT_A, a)
        if operation:
            choose(node, "operation", operation)
        return node

    def build(app):
        gt.require(enlarge_graph(GRAPH_SHARE), "the Node Graph pane sits in a vertical splitter")

        screen = ds.create(app, "Constant", 0, 0, name="GreenScreen")
        ds.param(screen, "color").set(*SCREEN_GREEN)
        subject = ds.create(app, "Radial", COLUMN, 0, name="Subject")
        ds.set_values(subject, "color1", 0.9, 0.45, 0.25, 1.0)
        ds.set_values(subject, "bottomLeft", 560.0, 140.0)
        ds.set_values(subject, "size", 800.0, 800.0)
        ds.param(subject, "softness").setValue(0.15)
        plate = merge(app, 0, ROW, screen, subject, name="Plate")
        key = ds.create(app, "ChromaKeyer", 0, 2 * ROW, name="Key", panel=True)
        ds.connect(key, 0, plate)
        ds.set_values(key, "keyColor", *SCREEN_GREEN[:3])
        despill = ds.create(app, "Despill", 0, 3 * ROW)
        ds.connect(despill, 0, key)
        ds.set_values(despill, "screenColor", *SCREEN_GREEN[:3])
        fg_grade = ds.create(app, "Grade", 0, 4 * ROW, name="FG_Grade")
        ds.connect(fg_grade, 0, despill)
        ds.set_values(fg_grade, "multiply", 1.1, 1.0, 0.92, 1.0)
        fg_move = ds.create(app, "Transform", 0, 5 * ROW, name="FG_Position")
        ds.connect(fg_move, 0, fg_grade)
        ds.set_values(fg_move, "scale", 0.8, 0.8)

        sky = ds.create(app, "Ramp", 3 * COLUMN, 0, name="Sky")
        ds.set_values(sky, "color0", 0.9, 0.55, 0.35, 1.0)
        ds.set_values(sky, "color1", 0.12, 0.2, 0.45, 1.0)
        ds.set_values(sky, "point0", 960.0, 0.0)
        ds.set_values(sky, "point1", 960.0, 1080.0)
        clouds = ds.create(app, "Noise", 4 * COLUMN, 0, name="Clouds")
        ds.param(clouds, "noiseSize").setValue(320.0)
        sky_mix = merge(app, 3 * COLUMN, ROW, sky, clouds, name="SkyMix", operation=SCREEN_OP)
        ds.param(sky_mix, "mix").setValue(0.35)
        bg_blur = ds.create(app, "Blur", 3 * COLUMN, 2 * ROW, name="BG_Defocus")
        ds.connect(bg_blur, 0, sky_mix)
        ds.set_values(bg_blur, "size", 12.0, 12.0)
        bg_cc = ds.create(app, "ColorCorrect", 3 * COLUMN, 3 * ROW, name="BG_Look")
        ds.connect(bg_cc, 0, bg_blur)
        ds.param(bg_cc, "MasterSaturation").setValue(0.8)
        bg_dot = ds.create(app, "Dot", 3 * COLUMN + 40, 6 * ROW + 8)
        ds.connect(bg_dot, 0, bg_cc)

        comp = merge(app, 0, 6 * ROW, bg_dot, fg_move, name="Comp")
        title = ds.create(app, TEXT_PLUGIN, 2 * COLUMN, 6 * ROW, name="Title")
        ds.param(title, "text").set("NATRON")
        ds.param(title, "size").setValue(120)
        ds.param(title, "center").set(1100, 860)
        ds.param(title, "color").set(1.0, 0.97, 0.9, 1.0)
        titled = merge(app, 0, 7 * ROW, comp, title, name="Titles")
        glow = ds.create(app, "Glow", 0, 8 * ROW)
        ds.connect(glow, 0, titled)
        final = ds.create(app, "Grade", 0, 9 * ROW, name="Final_Grade")
        ds.connect(final, 0, glow)
        ds.set_values(final, "gamma", 1.05, 1.05, 1.05, 1.0)
        write = ds.create(app, "Write", 0, 10 * ROW)
        ds.connect(write, 0, final)
        ds.param(write, "filename").set(WRITE_FILENAME)
        viewer = ds.viewer(app, final)
        viewer.setPosition(2 * COLUMN, 10 * ROW)

        ds.fit_graph(app)
        yield from ds.wait_for_viewer()
        ds.fit_graph(app)

    ds.run(app, build)
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
