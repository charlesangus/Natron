"""M635 - Layered Flatten Clipping And Groups: a layered PSD read whose composite is synthesized from
its layers matches the same PSD read through its stored composite.

Fixtures (Tests/fixtures/layered/app-saved): clip-run.psd (bg, base and one clipped layer) and
pass-through-group.psd (a pass-through group over Background). Each also exists under stripped/ with
the composite marked absent, so the reader flattens the layers itself.

Graph per document: Read(stored) and Read(stripped) each -> Reformat (impulse, black edge, scaled
up) ; the stripped one -> Transform (impulse, black edge, moved right) ; both -> Merge -> Viewer.
The scale-up is part of the comp, not a viewer transform. The viewer does not clip to the Merge's
format, which is B's. The unscaled Reads are rendered to .pfm for the numeric checks.

Checks, per document:
 1. both Reads create and render a .pfm of the same size.
 2. every channel of every pixel of the synthesized flatten is within 1/255 of the stored composite.
 3. the stored composite holds at least three distinct colours, so the clipped layer or the group
    is visible in it and the comparison is not between two flat images.
 4. the stored Read reports a stored composite and the stripped Read a flattened one, so the
    comparison cannot pass by reading the stored composite twice. The flatten is decoded to the
    layers' 8-bit type like the stored composite, so a flatten within half a step of it rounds to
    the same bytes and an exact match is expected.
 5. the viewer, set to the colour plane, shows the side-by-side comp: two coloured regions, one in
    each half.

Screenshots: m635_flatten_side_by_side.png (clip-run) and m635_flatten_pass_through.png
(pass-through-group), both crops of the viewer.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback
from array import array

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
VIEWER_TIMEOUT_S = 40.0
STEADY_S = 0.75
SETTLE_MS = 500
TOLERANCE = 1.0 / 255.0
TARGET_HEIGHT = 384
GAP = 16
MIN_COLOURS = 3
MIN_VIEWER_COLUMNS = 400
MENU_TIMEOUT_S = 40.0
NO_LAYER_ITEM = "-"
COLOUR_PLANE_ITEM = "rgba"
COMPOSITE_KEY = "layered/composite"
DOCUMENTS = (
    ("clip-run.psd", "m635_flatten_side_by_side"),
    ("pass-through-group.psd", "m635_flatten_pass_through"),
)

try:
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import FIXTURES, OUT, check, plugin_problem, report, require

    layered_dir = os.path.join(FIXTURES, "layered", "app-saved")
    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def connect(node, input_nb, source):
        require(node.connectInput(input_nb, source), "connect %s to %s" % (node.getLabel(), source.getLabel()))

    def set_choice(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return True
        return False

    def read_pfm(path):
        """(width, height, floats) of a colour .pfm, or None."""
        with open(path, "rb") as f:
            data = f.read()
        fields = []
        pos = 0
        while len(fields) < 4:
            while data[pos:pos + 1].isspace():
                pos += 1
            end_pos = pos
            while end_pos < len(data) and not data[end_pos:end_pos + 1].isspace():
                end_pos += 1
            if end_pos == pos:
                return None
            fields.append(data[pos:end_pos])
            pos = end_pos + 1
        if fields[0] != b"PF":
            return None
        width, height = int(fields[1]), int(fields[2])
        values = array("f")
        values.frombytes(data[pos:pos + 12 * width * height])
        if len(values) != 3 * width * height:
            return None
        if (float(fields[3]) < 0) != (sys.byteorder == "little"):
            values.byteswap()
        return width, height, values

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 700)
    writer = app.createWriter(os.path.join(work_dir, "m635-0.pfm"))
    require(writer is not None, "create a .pfm writer")
    writer.setPosition(600, 300)
    counter = [0]

    def render_pfm(source):
        """Renders source through the writer to a fresh .pfm and returns its contents."""
        counter[0] += 1
        path = os.path.join(work_dir, "m635-%d.pfm" % counter[0])
        param(writer, "filename").setValue(path)
        writer.disconnectInput(0)
        connect(writer, 0, source)
        app.renderBlocking(writer, 1, 1)
        require(os.path.isfile(path), "the writer wrote " + path)
        image = read_pfm(path)
        require(image is not None, "%s rendered a colour .pfm" % source.getLabel())
        return image

    def viewer_widget():
        views = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return views[0] if views else None

    def viewer_image():
        """The visible viewer's pixels as a QImage, from a screen grab since a widget grab of the GL
        viewer can come out blank under llvmpipe."""
        w = viewer_widget()
        if w is None:
            return None
        QApplication.processEvents()
        origin = w.mapToGlobal(w.rect().topLeft())
        grab = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return grab.copy(origin.x(), origin.y(), w.width(), w.height()).convertToFormat(QImage.Format_RGB888)

    def layer_combo():
        for w in gt.widgets_of("ComboBox"):
            try:
                if w.isVisible() and "Layer:" in (w.toolTip() or ""):
                    items = [str(i) for i in (w.property("natronItems") or [])]
                    if items and items[0] == NO_LAYER_ITEM:
                        return w, items
            except RuntimeError:
                continue
        return None, []

    def current_layer():
        combo, _items = layer_combo()
        return None if combo is None else str(combo.property("natronCurrentText"))

    def choose_colour_plane():
        combo, items = layer_combo()
        if combo is None or COLOUR_PLANE_ITEM not in items:
            return False
        QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, items.index(COLOUR_PLANE_ITEM)))
        QApplication.processEvents()
        return True

    def fit_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            if tab.isVisible():
                QMetaObject.invokeMethod(tab, "centerViewer")
                break
        QApplication.processEvents()

    def coloured_columns(image):
        """The viewer columns that hold a clearly coloured pixel on the middle row band."""
        columns = set()
        data = bytes(image.constBits())
        stride = image.bytesPerLine()
        for y in range(image.height() // 3, 2 * image.height() // 3, 4):
            row = y * stride
            for x in range(image.width()):
                r, g, b = data[row + 3 * x:row + 3 * x + 3]
                if max(r, g, b) - min(r, g, b) > 24 or max(r, g, b) > 40:
                    columns.add(x)
        return columns

    def compare(name, stored, stripped):
        sw, sh, sv = stored
        tw, th, tv = stripped
        check((sw, sh) == (tw, th), "%s: both flattens are %dx%d (stripped %dx%d)" % (name, sw, sh, tw, th))
        if (sw, sh) != (tw, th):
            return
        worst = max(abs(a - b) for a, b in zip(sv, tv))
        check(worst <= TOLERANCE + 1e-6,
              "%s: the synthesized flatten is within 1/255 of the stored composite (worst %.5f)" % (name, worst))
        colours = set()
        for i in range(0, len(sv), 3):
            colours.add((round(sv[i], 3), round(sv[i + 1], 3), round(sv[i + 2], 3)))
        check(len(colours) >= MIN_COLOURS,
              "%s: the stored composite holds %d distinct colours (at least %d)" % (name, len(colours), MIN_COLOURS))

    def steps():
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "a viewer is up")
        yield ("sleep", 1000)

        for index, (filename, shot_name) in enumerate(DOCUMENTS):
            stored_path = os.path.join(layered_dir, filename)
            stripped_path = os.path.join(layered_dir, "stripped", filename)
            require(os.path.isfile(stored_path), "fixture exists: " + stored_path)
            require(os.path.isfile(stripped_path), "fixture exists: " + stripped_path)
            y = 120 * index * 4

            stored = app.createReader(stored_path)
            require(stored is not None, "%s: create a Read for the stored composite" % filename)
            stored.setPosition(0, y)
            stripped = app.createReader(stripped_path)
            require(stripped is not None, "%s: create a Read for the stripped file" % filename)
            stripped.setPosition(200, y)

            # Both Reads convert the file's values the same way, but the 1/255 bound is on the file's
            # values, so a Read that offers the writer's colour space is set to it.
            out_space = writer.getParam("colorspace")
            for read in (stored, stripped):
                space = read.getParam("colorspace")
                if space is not None and out_space is not None:
                    set_choice(space, out_space.getOption(out_space.getValue()))

            stored_pixels = render_pfm(stored)
            stripped_pixels = render_pfm(stripped)
            stored_kind = stored.metadata(COMPOSITE_KEY)
            stripped_kind = stripped.metadata(COMPOSITE_KEY)
            check(stored_kind == "stored",
                  "%s: the Read of the original file uses its stored composite (%s is %r)" % (filename, COMPOSITE_KEY, stored_kind))
            check(stripped_kind == "flattened",
                  "%s: the Read of the stripped file flattens the layers (%s is %r)" % (filename, COMPOSITE_KEY, stripped_kind))
            compare(filename, stored_pixels, stripped_pixels)

            width, height = stored_pixels[0], stored_pixels[1]
            factor = max(1, TARGET_HEIGHT // height)
            shift = width * factor + GAP

            left = make("Reformat", 0, y + 120)
            right = make("Reformat", 200, y + 120)
            move = make("Transform", 200, y + 240)
            merge = make("Merge", 100, y + 360)
            # A Read's image repeats its edge outside its region: under the Merge the moved copy would
            # smear its left column across the stored composite, and the unclipped viewer would
            # stretch both edges across the gap and the margins.
            for scaler in (left, right):
                param(scaler, "type").set("scale")
                param(scaler, "scale").set(float(factor), float(factor))
                require(set_choice(param(scaler, "filter"), "impulse"), "%s: the Reformat offers the impulse filter" % filename)
                require(set_choice(param(scaler, "edgeMode"), "black"), "%s: the Reformat offers the black edge mode" % filename)
            param(move, "translate").set(float(shift), 0.0)
            require(set_choice(param(move, "filter"), "impulse"), "%s: the Transform offers the impulse filter" % filename)
            require(set_choice(param(move, "edgeMode"), "black"), "%s: the Transform offers the black edge mode" % filename)
            connect(left, 0, stored)
            connect(right, 0, stripped)
            connect(move, 0, right)
            connect(merge, 0, left)
            connect(merge, 1, move)

            viewer.disconnectInput(0)
            connect(viewer, 0, merge)
            # The Merge takes B's format, which ends where the moved copy begins.
            param(viewer, "clipToFormat").setValue(False)
            # The layered Reads put every document layer out as a plane beside the colour plane,
            # and the viewer may open on one of those layers instead of the composite.
            ok = yield ("until", lambda: COLOUR_PLANE_ITEM in layer_combo()[1], MENU_TIMEOUT_S)
            check(ok and choose_colour_plane(), "%s: the viewer's layer menu offers %r (%r)" % (filename, COLOUR_PLANE_ITEM, layer_combo()[1]))
            yield ("sleep", SETTLE_MS)
            check(current_layer() == COLOUR_PLANE_ITEM,
                  "%s: the viewer shows the %r plane (got %r)" % (filename, COLOUR_PLANE_ITEM, current_layer()))
            fit_viewer()
            seen = {"count": -1, "since": time.time()}

            def steady():
                now = time.time()
                image = viewer_image()
                count = len(coloured_columns(image)) if image is not None else 0
                if count != seen["count"]:
                    seen["count"] = count
                    seen["since"] = now
                return count >= MIN_VIEWER_COLUMNS and now - seen["since"] >= STEADY_S

            ok = yield ("until", steady, VIEWER_TIMEOUT_S)
            yield ("sleep", SETTLE_MS)
            image = viewer_image()
            check(ok and image is not None, "%s: the viewer shows the side-by-side comp (%d coloured columns)" % (filename, seen["count"]))
            if image is not None:
                columns = coloured_columns(image)
                middle = image.width() // 2
                check(any(c < middle for c in columns) and any(c >= middle for c in columns),
                      "%s: both halves of the viewer hold picture" % filename)
                path = os.path.join(OUT, shot_name + ".png")
                if image.save(path):
                    report("SHOT " + path)
                else:
                    report("NOTE could not save screenshot " + path)

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
