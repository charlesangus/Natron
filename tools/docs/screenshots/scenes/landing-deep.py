"""Docs screenshot: a deep composite with the DeepSample readout, the whole window.

Three DeepConstants at different depths, the two nearer ones semi-transparent and cropped to
overlapping boxes, are combined by two DeepMerges into a DeepSample shown in the Viewer. The
DeepSample panel is open, its Position (drawn as a handle in the Viewer) where all three overlap, so
its table lists the three samples with their depths and colours.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

ROW = 100
COLUMN = 170
# name, colour, (front, back), crop box as fractions of the frame (x1, y1, x2, y2) or None.
LAYERS = (
    ("Backdrop", (0.08, 0.2, 0.45, 1.0), (40.0, 41.0), None),
    ("Wall", (0.2, 0.7, 0.35, 0.6), (18.0, 22.0), (0.3, 0.15, 0.85, 0.75)),
    ("Glass", (0.95, 0.45, 0.1, 0.5), (6.0, 7.0), (0.12, 0.35, 0.55, 0.9)),
)
PROBE = (0.42, 0.55)
SAMPLE_COUNT = len(LAYERS)

try:
    from PySide6.QtWidgets import QApplication, QLabel

    import _docshot as ds
    import guitest as gt

    _held = []

    def status_text():
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, QLabel) and w.objectName() == "DeepSampleStatus" and w.isVisible():
                    _held.append(w)
                    return str(w.text())
            except RuntimeError:
                continue
        return None

    def build(app):
        frame = None
        layers = []
        for i, (name, colour, (front, back), box) in enumerate(LAYERS):
            node = ds.create(app, "DeepConstant", i * COLUMN, 0, name=name)
            ds.param(node, "colorFront").set(*colour)
            ds.param(node, "colorBack").set(*colour)
            ds.param(node, "samples").setValue(1)
            ds.param(node, "front").setValue(front)
            ds.param(node, "back").setValue(back)
            if frame is None:
                frame = node.getRegionOfDefinition(1, 0)
            if box is not None:
                fw, fh = frame.x2 - frame.x1, frame.y2 - frame.y1
                crop = ds.create(app, "DeepCrop", i * COLUMN, ROW)
                ds.connect(crop, 0, node)
                ds.set_values(crop, "bbox", frame.x1 + box[0] * fw, frame.y1 + box[1] * fh,
                              frame.x1 + box[2] * fw, frame.y1 + box[3] * fh)
                node = crop
            layers.append(node)

        merged = layers[0]
        for i, layer in enumerate(layers[1:]):
            merge = ds.create(app, "DeepMerge", 0, (2 + i) * ROW)
            ds.connect(merge, 0, layer)
            ds.connect(merge, 1, merged)
            merged = merge
        sample = ds.create(app, "DeepSample", 0, (1 + len(layers)) * ROW, panel=True)
        ds.connect(sample, 0, merged)
        fw, fh = frame.x2 - frame.x1, frame.y2 - frame.y1
        ds.param(sample, "position").set(frame.x1 + PROBE[0] * fw, frame.y1 + PROBE[1] * fh)
        viewer = ds.viewer(app, sample)
        viewer.setPosition(0, (2 + len(layers)) * ROW)

        ds.fit_graph(app)
        want = "%d samples" % SAMPLE_COUNT
        ok = yield ("until", lambda: status_text() == want, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the DeepSample table shows %s" % want, "status %r" % (status_text(),))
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
