"""LensDistortion reading its lens from a scene camera, and USDLensDistortion copying from it.

Graph: CheckerBoard1 into LensDistortion1's Source input and USDCamera1 into USDLensDistortion1 (Prim Pattern the
camera's path, Add To Lenses Replace, Radial, K1 keyed -0.05 at frame 1 and -0.1 at frame 10) into
LensDistortion1's Scene input, LensDistortion1 into Viewer1; USDLensDistortion2 sits on its own.

Sections:
  labels      the new LensDistortion knobs and the USDLensDistortion copy knobs read as their script
              names made readable;
  scene       Model Source Scene lists the camera in the Camera menu, disables the model knobs and
              shows the camera's K1 at the current frame, following the timeline; back to Knobs the
              knobs are editable again and keep the value they showed;
  copy        USDLensDistortion2 picks LensDistortion1 in Source Node, Copy From Lens Distortion
              gives its K1 the keys LensDistortion1's K1 has;
  overlay     a CornerPin handle viewed through LensDistortion1 with Model Source Scene is drawn where
              it is drawn through a Knobs-mode LensDistortion with the same K1, and follows an edit of
              the camera's K1 without a refresh.

Shot: m498_lensdistortion_scene.png (LensDistortion1's panel with Model Source set to Scene).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
TOLERANCE = 1e-4
KEYS = ((1, -0.05), (10, -0.1))
OWN_KEYS = ((1, -0.2), (10, -0.3))
OVERLAY_K1_FIRST = 0.3
OVERLAY_K1_SECOND = 0.15
OVERLAY_FRAME = 10
FORMAT_SIZE = (1920.0, 1080.0)
SQUARE_OFFSET = 0.25
SQUARE_FRACTION = 0.22
RENDER_MS = 1500
HANDLE_TOL_PX = 2.0
HANDLE_MOVE_MIN_PX = 3.0
HANDLE_SEARCH_PX = 40
HANDLE_WINDOW = 3
HANDLE_MIN_PIXELS = 15
CORNER_RADIUS = 90
DIFF_MIN = 40
BLUE_MIN = 128
EDGE_MODE_BLACK = 1
CORNER = 2

PLUGIN_CAMERA = "USDCamera"
PLUGIN_CHECKER = "CheckerBoard"
PLUGIN_LENS = "LensDistortion"
PLUGIN_USD_LENS = "USDLensDistortion"

LABELS = {
    "modelSource": "Model Source",
    "camera": "Camera",
    "lens": "Lens",
    "sourceNode": "Source Node",
    "copyFromLensDistortion": "Copy From Lens Distortion",
}

try:
    import math

    import NatronEngine
    from PySide6.QtCore import Q_ARG, QMetaObject, QPoint
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, plugin_problem, require, run, shot, widgets_of

    def create(plugin, x, y, opened=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)} if opened else {}
        node = app.createNode(plugin, -1, None, props)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has the %s knob" % (node.getScriptName(), name))
        return p

    def near(a, b):
        return abs(a - b) <= TOLERANCE

    def options(p):
        return [str(o) for o in p.getOptions()]

    def chosen(p):
        return str(p.getOption(p.get()))

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def activate():
        win = main_window()
        if win is not None:
            win.activateWindow()
            win.raise_()
            QApplication.processEvents()

    def mapping(gl):
        value = gl.property("natronCanonicalToWidget")
        if not value or len(value) != 4:
            return None
        m = tuple(float(v) for v in value)
        return m if m[2] != 0. and m[3] != 0. else None

    def grab(gl):
        QApplication.processEvents()
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def toggle_overlays(gl):
        QMetaObject.invokeMethod(gl, "toggleOverlays")
        QApplication.processEvents()

    def choose(combo, text):
        items = [str(i) for i in (combo.property("natronItems") or [])]
        for index, item in enumerate(items):
            if text.lower() in item.lower():
                QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
                QApplication.processEvents()
                return True
        return False

    def view_combo():
        for w in widgets_of("ComboBox"):
            try:
                if w.isVisible() and "View:" in (w.toolTip() or ""):
                    return w
            except RuntimeError:
                continue
        return None

    def render_corner(img, w0, v):
        best, best_dot = None, -1e9
        cx, cy = int(round(w0[0])), int(round(w0[1]))
        for y in range(max(0, cy - CORNER_RADIUS), min(img.height(), cy + CORNER_RADIUS)):
            for x in range(max(0, cx - CORNER_RADIUS), min(img.width(), cx + CORNER_RADIUS)):
                if img.pixelColor(x, y).blue() >= BLUE_MIN:
                    d = (x + 0.5 - w0[0]) * v[0] + (y + 0.5 - w0[1]) * v[1]
                    if d > best_dot:
                        best, best_dot = (x + 0.5, y + 0.5), d
        return best

    def handle_near(drawn, plain, near):
        """Centre of the densest block of pixels that differ between the frame with overlays and the one
        without, near `near`: the handle's filled square is denser than the lines and labels around it."""
        cx, cy = int(round(near[0])), int(round(near[1]))
        changed = set()
        for y in range(max(0, cy - HANDLE_SEARCH_PX), min(drawn.height(), cy + HANDLE_SEARCH_PX)):
            for x in range(max(0, cx - HANDLE_SEARCH_PX), min(drawn.width(), cx + HANDLE_SEARCH_PX)):
                a, b = drawn.pixelColor(x, y), plain.pixelColor(x, y)
                if max(abs(a.red() - b.red()), abs(a.green() - b.green()), abs(a.blue() - b.blue())) > DIFF_MIN:
                    changed.add((x, y))
        best, best_count = None, 0
        for (x, y) in changed:
            block = [(i, j) for i in range(x - HANDLE_WINDOW, x + HANDLE_WINDOW + 1)
                     for j in range(y - HANDLE_WINDOW, y + HANDLE_WINDOW + 1) if (i, j) in changed]
            if len(block) > best_count:
                best, best_count = block, len(block)
        if best is None or best_count < HANDLE_MIN_PIXELS:
            return None
        return (sum(i + 0.5 for i, _ in best) / len(best), sum(j + 0.5 for _, j in best) / len(best))

    def steps():
        gt.section("labels")
        camera = create(PLUGIN_CAMERA, 0, 0)
        camera_path = str(param(camera, "primPath").getValue())
        scene_lens = create(PLUGIN_USD_LENS, 0, 100)
        require(scene_lens.connectInput(0, camera), "connect the authoring USDLensDistortion to the USDCamera")
        param(scene_lens, "primPattern").setValue(camera_path)
        param(scene_lens, "addToLenses").set("Replace")
        param(scene_lens, "model").set("Radial")
        camera_k1 = param(scene_lens, "k1")
        for frame, value in KEYS:
            camera_k1.setValueAtTime(value, frame)

        checker = create(PLUGIN_CHECKER, 200, -150)
        lens = create(PLUGIN_LENS, 200, 0, opened=True)
        model_source = param(lens, "modelSource")
        camera_menu = param(lens, "camera")
        lens_menu = param(lens, "lens")
        k1 = param(lens, "k1")
        model = param(lens, "model")
        for name, p in (("modelSource", model_source), ("camera", camera_menu), ("lens", lens_menu)):
            check(p.getLabel() == LABELS[name], "LensDistortion: %s is labelled %r (got %r)" % (name, LABELS[name], p.getLabel()))
        require(lens.connectInput(0, checker), "connect LensDistortion1 Source to the CheckerBoard")
        require(lens.connectInput(2, scene_lens), "connect LensDistortion1 Scene to the authoring USDLensDistortion")
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(200, 150)
        require(viewer.connectInput(0, lens), "connect the Viewer to LensDistortion1")
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the viewer has a Python handle")

        usd_lens = create(PLUGIN_USD_LENS, 450, 0)
        source_node = param(usd_lens, "sourceNode")
        copy = param(usd_lens, "copyFromLensDistortion")
        for name, p in (("sourceNode", source_node), ("copyFromLensDistortion", copy)):
            check(p.getLabel() == LABELS[name], "USDLensDistortion: %s is labelled %r (got %r)" % (name, LABELS[name], p.getLabel()))

        gt.section("scene")
        check(chosen(model_source) == "knobs", "Model Source defaults to Knobs (got %r)" % chosen(model_source))
        check(bool(k1.getIsEnabled(0)), "K1 is editable with Model Source Knobs")
        py_viewer.seek(1)
        ok = yield ("until", lambda: app.timelineGetTime() == 1, POLL_TIMEOUT_S)
        require(ok, "the timeline is at frame 1")
        model_source.set("Scene")
        ok = yield ("until", lambda: any(camera_path in o for o in options(camera_menu)), POLL_TIMEOUT_S)
        check(ok, "the Camera menu lists %s (got %r)" % (camera_path, options(camera_menu)))
        ok = yield ("until", lambda: near(k1.getValue(), KEYS[0][1]), POLL_TIMEOUT_S)
        check(ok, "K1 shows the camera's value %g at frame 1 (got %r)" % (KEYS[0][1], k1.getValue()))
        check(not k1.getIsEnabled(0), "K1 is disabled with Model Source Scene")
        check(not model.getIsEnabled(0), "Model is disabled with Model Source Scene")
        check(chosen(model) == "nuke", "Model shows Radial (got %r)" % chosen(model))

        py_viewer.seek(10)
        ok = yield ("until", lambda: app.timelineGetTime() == 10, POLL_TIMEOUT_S)
        require(ok, "the timeline is at frame 10")
        ok = yield ("until", lambda: near(k1.getValue(), KEYS[1][1]), POLL_TIMEOUT_S)
        check(ok, "K1 follows the timeline to %g at frame 10 (got %r)" % (KEYS[1][1], k1.getValue()))

        for p in lens.getParams():
            if hasattr(p, "setOpened"):
                p.setOpened(True)
        yield ("sleep", SETTLE_MS)
        for area in widgets_of("QScrollArea"):
            if area.isVisible() and area.verticalScrollBar().maximum() > 0:
                area.verticalScrollBar().setValue(0)
        yield ("sleep", 100)
        shot("m498_lensdistortion_scene.png")

        # A render of LensDistortion1 still running holds these writes, and the knob change that
        # enables the model knobs, until it ends.
        model_source.set("Knobs")
        yield ("until", lambda: bool(k1.getIsEnabled(0)) and bool(model.getIsEnabled(0)), POLL_TIMEOUT_S)
        check(bool(k1.getIsEnabled(0)), "K1 is editable again with Model Source Knobs")
        check(bool(model.getIsEnabled(0)), "Model is editable again with Model Source Knobs")
        check(near(k1.getValue(), KEYS[1][1]), "K1 keeps the shown value %g (got %r)" % (KEYS[1][1], k1.getValue()))

        gt.section("copy")
        for frame, value in OWN_KEYS:
            k1.setValueAtTime(value, frame)
        yield ("until", lambda: k1.getNumKeys(0) == len(OWN_KEYS), POLL_TIMEOUT_S)
        check(k1.getNumKeys(0) == len(OWN_KEYS), "LensDistortion1's K1 has %d keys (got %d)" % (len(OWN_KEYS), k1.getNumKeys(0)))
        ok = yield ("until", lambda: lens.getScriptName() in options(source_node), POLL_TIMEOUT_S)
        check(ok, "Source Node lists %s (got %r)" % (lens.getScriptName(), options(source_node)))
        source_node.set(lens.getScriptName())
        yield ("sleep", 100)
        check(chosen(source_node) == lens.getScriptName(), "Source Node shows %s (got %r)" % (lens.getScriptName(), chosen(source_node)))
        copy.trigger()
        copied = param(usd_lens, "k1")
        ok = yield ("until", lambda: copied.getNumKeys(0) == len(OWN_KEYS), POLL_TIMEOUT_S)
        check(ok, "the copy gives USDLensDistortion2's K1 %d keys (got %d)" % (len(OWN_KEYS), copied.getNumKeys(0)))
        for frame, value in OWN_KEYS:
            got = copied.getValueAtTime(frame, 0)
            check(near(got, value), "the copied K1 is %g at frame %d (got %r)" % (value, frame, got))

        gt.section("overlay")
        py_viewer.seek(OVERLAY_FRAME)
        ok = yield ("until", lambda: app.timelineGetTime() == OVERLAY_FRAME, POLL_TIMEOUT_S)
        require(ok, "the timeline is at frame %d" % OVERLAY_FRAME)
        camera_k1.setValueAtTime(OVERLAY_K1_FIRST, OVERLAY_FRAME)
        constant = create("Constant", -200, -150)
        param(constant, "color").set(0.0, 0.0, 1.0, 1.0)
        pin = create("CornerPin", -200, 0, opened=True)
        require(pin.connectInput(0, constant), "connect the CornerPin to the Constant")
        param(pin, "edgeMode").setValue(EDGE_MODE_BLACK)
        yield ("sleep", RENDER_MS)
        activate()
        gl = [w for w in widgets_of("ViewerGL") if w.isVisible()][0]
        ok = yield ("until", lambda: mapping(gl) is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer publishes natronCanonicalToWidget")
        combo = view_combo()
        require(combo is not None, "found the viewer's View menu")
        check(choose(combo, "Un-tone-mapped") or choose(combo, "Raw"), "the viewer shows the Un-tone-mapped (or Raw) view")

        ox, oy, sx, sy = mapping(gl)
        half = SQUARE_FRACTION * min(gl.width(), gl.height()) / min(abs(sx), abs(sy))
        cx = round(FORMAT_SIZE[0] / 2.0 * (1.0 + SQUARE_OFFSET))
        cy = round(FORMAT_SIZE[1] / 2.0 * (1.0 + SQUARE_OFFSET))
        half = round(half)
        pts = [(cx - half, cy - half), (cx + half, cy - half), (cx + half, cy + half), (cx - half, cy + half)]
        for i, pt in enumerate(pts):
            param(pin, "to%d" % (i + 1)).set(pt[0], pt[1])
        knobs_lens = create(PLUGIN_LENS, 200, 60)
        param(knobs_lens, "k1").set(OVERLAY_K1_FIRST)
        require(knobs_lens.connectInput(0, pin), "connect the Knobs-mode LensDistortion to the CornerPin")
        if lens.getInput(0) is not None:
            lens.disconnectInput(0)
        require(lens.connectInput(0, pin), "connect LensDistortion1 Source to the CornerPin")
        k1.removeAnimation(0)
        model_source.set("Scene")
        ok = yield ("until", lambda: near(k1.getValue(), OVERLAY_K1_FIRST), POLL_TIMEOUT_S)
        require(ok, "LensDistortion1's K1 shows the camera's %g (got %r)" % (OVERLAY_K1_FIRST, k1.getValue()))

        corner_w = (ox + sx * pts[CORNER][0], oy + sy * pts[CORNER][1])
        centre_w = (ox + sx * cx, oy + sy * cy)
        norm = math.hypot(corner_w[0] - centre_w[0], corner_w[1] - centre_w[1]) or 1.0
        direction = ((corner_w[0] - centre_w[0]) / norm, (corner_w[1] - centre_w[1]) / norm)

        def show(node):
            if viewer.getInput(0) is not None:
                viewer.disconnectInput(0)
            require(viewer.connectInput(0, node), "the viewer shows %s" % node.getScriptName())
            QApplication.processEvents()

        def settle():
            yield ("sleep", RENDER_MS)
            ok = yield ("until", lambda: py_viewer.isOverlayPenMapReady(), POLL_TIMEOUT_S)
            check(ok, "the overlay pen map is ready")
            yield ("sleep", SETTLE_MS)

        def drawn_handle():
            with_overlay = grab(gl)
            toggle_overlays(gl)
            yield ("sleep", SETTLE_MS)
            plain = grab(gl)
            toggle_overlays(gl)
            yield ("sleep", SETTLE_MS)
            rendered = render_corner(plain, corner_w, direction)
            if rendered is None:
                return None
            return handle_near(with_overlay, plain, rendered)

        def distance(a, b):
            return math.hypot(a[0] - b[0], a[1] - b[1])

        show(knobs_lens)
        yield from settle()
        first_ref = yield from drawn_handle()
        require(first_ref is not None, "a CornerPin handle is drawn through the Knobs-mode lens with K1 %g" % OVERLAY_K1_FIRST)
        param(knobs_lens, "k1").set(OVERLAY_K1_SECOND)
        yield from settle()
        second_ref = yield from drawn_handle()
        require(second_ref is not None, "a CornerPin handle is drawn through the Knobs-mode lens with K1 %g" % OVERLAY_K1_SECOND)
        check(distance(first_ref, second_ref) >= HANDLE_MOVE_MIN_PX,
              "the two K1 values draw the handle at distinct places (%.1f px apart)" % distance(first_ref, second_ref))

        def wait_match(reference):
            for _ in range(int(POLL_TIMEOUT_S * 1000 / SETTLE_MS)):
                handle = yield from drawn_handle()
                if handle is not None and distance(handle, reference) <= HANDLE_TOL_PX:
                    return handle
                yield ("sleep", SETTLE_MS)
            return handle

        show(lens)
        yield from settle()
        handle = yield from wait_match(first_ref)
        check(handle is not None and distance(handle, first_ref) <= HANDLE_TOL_PX,
              "the handle through the Scene-mode lens lands within %g px of the Knobs-mode handle (%s vs %s)"
              % (HANDLE_TOL_PX, handle, first_ref))

        camera_k1.setValueAtTime(OVERLAY_K1_SECOND, OVERLAY_FRAME)
        handle = yield from wait_match(second_ref)
        check(handle is not None and distance(handle, second_ref) <= HANDLE_TOL_PX,
              "the handle follows the camera's K1 edit to %g within %g px of the Knobs-mode handle (%s vs %s)"
              % (OVERLAY_K1_SECOND, HANDLE_TOL_PX, handle, second_ref))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
