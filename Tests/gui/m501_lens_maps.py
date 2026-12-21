"""A scene lens that carries its distortion as maps, with no model, through CardProject25D and USDProject3D.

Graph: CheckerBoard1 feeds LensDistortion1 (Direction Undistort, Output STMap, Radial, K1 -0.2) and
the Source input of CardProject25D1 and the Image input of USDProject3D1. USDCamera1 feeds
USDLensDistortion1 (lens "mapsLens", Model None, LensDistortion1 into its Undistort Map input), which
feeds USDLensDistortion2 (lens "modelLens", Radial, the same K1), which feeds CardProject25D1's
Projection and Render inputs and USDProject3D1's Camera input. USDProject3D1 feeds USDCard1's Material
input; Viewer1 shows CardProject25D1, then USDCard1.

Sections:
  card     CardProject25D1 with Projection Lens and Render Lens None, then mapsLens, then modelLens: each
           renders with no error or warning, the map-only lens differs from None, and the map-only
           output matches the lens authored as a model within a small tolerance;
  project  the same three lenses in USDProject3D1's Lens menu, seen on USDCard1 in the scene view;
  abort    a LensDistortion1 K1 edit followed by a second one while the first is rendering: the edits
           return and the event loop turns around within a generous limit, the viewer ends on the
           final coefficient's picture, matching the model lens at that coefficient, and no node
           keeps an error.

Shots, crops of the viewer: m501_card_maps.png and m501_card_model.png, m501_project3d_maps.png and
m501_project3d_model.png, m501_card_none.png.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 60.0
SETTLE_MS = 500
K1 = -0.2
K1_ABORT = -0.4
K1_FINAL = -0.3
CAMERA_DISTANCE = 5.0
FOCAL_LENGTH = 144.0
CHECKER_BOX_PX = 32
NONE_ID = ":none"
MAPS_LENS = "mapsLens"
MODEL_LENS = "modelLens"
DIFF_MIN = 40
DIFFER_MIN_FRACTION = 0.02
MATCH_MAX_FRACTION = 0.03
SAMPLE_STEP = 3
RESPONSE_LIMIT_S = 5.0
ABORT_DELAY_MS = 40
TICK_MS = 50

try:
    import NatronEngine
    from PySide6.QtCore import QPoint, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report

    held = {}
    keep = []

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        gt.require(node is not None, "create %s" % plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        gt.require(p is not None, "%s has a parameter %s" % (node.getScriptName(), name))
        return p

    def connect(node, index, source):
        gt.require(node.connectInput(index, source), "%s input %d reads %s" % (node.getScriptName(), index, source.getScriptName()))

    def options(p):
        return [str(o) for o in p.getOptions()]

    def chosen(p):
        return str(p.getOption(p.get()))

    def show(node):
        viewer = held["viewer"]
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.require(viewer.connectInput(0, node), "the viewer shows %s" % node.getScriptName())
        QApplication.processEvents()

    def visible(class_name):
        found = [w for w in gt.widgets_of(class_name) if w.isVisible()]
        if found:
            keep.append(found[0])
            return found[0]
        return None

    def grab(class_name):
        w = visible(class_name)
        if w is None:
            return None
        QApplication.processEvents()
        origin = w.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), w.width(), w.height()).toImage()

    def differing_fraction(a, b):
        if a is None or b is None:
            return None
        n = total = 0
        for y in range(0, min(a.height(), b.height()), SAMPLE_STEP):
            for x in range(0, min(a.width(), b.width()), SAMPLE_STEP):
                ca, cb = a.pixelColor(x, y), b.pixelColor(x, y)
                total += 1
                if max(abs(ca.red() - cb.red()), abs(ca.green() - cb.green()), abs(ca.blue() - cb.blue())) > DIFF_MIN:
                    n += 1
        return n / float(total) if total else None

    def differs(a, b):
        f = differing_fraction(a, b)
        return f is not None and f >= DIFFER_MIN_FRACTION

    def matches(a, b):
        f = differing_fraction(a, b)
        return f is not None and f <= MATCH_MAX_FRACTION

    def save(image, name):
        path = os.path.join(gt.OUT, name)
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def no_error(node, label):
        message = gt.node_error(node)
        check(message == "", "%s: %s shows no error or warning (got %r)" % (label, node.getScriptName(), message))

    def scene_drawn():
        v = visible("SceneViewport")
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def scene_error():
        v = visible("SceneViewport")
        return "" if v is None else str(v.property("natronSceneError") or "")

    def steps():
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        gt.close_all_panels()

        app.addFormat("lensMapsPlate 256x256")
        project_format = app.getProjectParam("outputFormat")
        format_options = list(project_format.getOptions())
        project_format.setValue(next((i for i, o in enumerate(format_options) if "lensMapsPlate" in str(o)), len(format_options) - 1))

        camera = create("USDCamera", 0, 0)
        param(camera, "translate").set(0.0, 0.0, CAMERA_DISTANCE)
        param(camera, "focalLength").set(FOCAL_LENGTH)

        checker = create("CheckerBoard", -250, -150)
        param(checker, "boxSize").set(CHECKER_BOX_PX, CHECKER_BOX_PX)

        lens_node = create("LensDistortion", -250, 0)
        connect(lens_node, 0, checker)
        param(lens_node, "model").set("Radial")
        param(lens_node, "direction").set("Undistort")
        param(lens_node, "outputMode").set("STMap")
        lens_k1 = param(lens_node, "k1")
        lens_k1.setValue(K1)
        check(chosen(param(lens_node, "outputMode")) == "stmap", "LensDistortion1 outputs an STMap (got %r)" % chosen(param(lens_node, "outputMode")))
        check(chosen(param(lens_node, "direction")) == "undistort", "LensDistortion1 undistorts (got %r)" % chosen(param(lens_node, "direction")))

        maps = create("USDLensDistortion", 200, 0)
        connect(maps, 0, camera)
        connect(maps, 1, lens_node)
        param(maps, "primPattern").set("/*")
        param(maps, "lensName").setValue(MAPS_LENS)
        param(maps, "model").set("None")
        check(chosen(param(maps, "model")) == "none", "USDLensDistortion1's Model is None (got %r)" % chosen(param(maps, "model")))

        model = create("USDLensDistortion", 400, 0)
        connect(model, 0, maps)
        param(model, "primPattern").set("/*")
        param(model, "lensName").setValue(MODEL_LENS)
        param(model, "model").set("Radial")
        model_k1 = param(model, "k1")
        model_k1.setValue(K1)

        card = create("CardProject25D", 600, 0)
        connect(card, 0, checker)
        connect(card, 1, model)
        connect(card, 2, model)
        param(card, "projectionFrame").set(1.0)

        geo = create("USDCard", 800, 100)
        project = create("USDProject3D", 800, 0)
        connect(project, 0, checker)
        connect(project, 1, model)
        param(project, "crop").set(True)
        param(project, "outside").set(0)
        connect(geo, 0, project)

        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        gt.require(viewer is not None, "the project has a viewer", gt.plugin_problem("Viewer"))
        viewer.setPosition(600, 200)
        held["viewer"] = viewer
        show(card)
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        gt.require(ok, "a viewer is up")
        py_viewer = app.getViewer(viewer.getScriptName())
        gt.require(py_viewer is not None, "the viewer has a Python handle")
        py_viewer.seek(1)
        ok = yield ("until", lambda: app.timelineGetTime() == 1, POLL_TIMEOUT_S)
        gt.require(ok, "the timeline is at frame 1")
        param(card, "placeInFrontOfCamera").trigger()
        QApplication.processEvents()

        projection_lens = param(card, "projectionLens")
        render_lens = param(card, "renderLens")
        project_lens = param(project, "lens")

        gt.section("card")
        for name, p in (("projectionLens", projection_lens), ("renderLens", render_lens)):
            for lens_name in (MAPS_LENS, MODEL_LENS):
                ok = yield ("until", lambda p=p, lens_name=lens_name: any(lens_name in o for o in options(p)), POLL_TIMEOUT_S)
                check(ok, "CardProject25D1: %s lists %r (got %r)" % (name, lens_name, options(p)))

        def pick_card(lens_name):
            projection_lens.set(lens_name)
            render_lens.set(lens_name)
            QApplication.processEvents()

        pick_card(NONE_ID)
        yield ("sleep", SETTLE_MS)
        check(chosen(projection_lens) == NONE_ID and chosen(render_lens) == NONE_ID,
              "CardProject25D1: both lenses are None (got %r, %r)" % (chosen(projection_lens), chosen(render_lens)))
        ok = yield ("until", lambda: grab("ViewerGL") is not None, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        card_none = grab("ViewerGL")
        save(card_none, "m501_card_none.png")
        no_error(card, "lens None")

        pick_card(MAPS_LENS)
        check(MAPS_LENS in chosen(projection_lens) and MAPS_LENS in chosen(render_lens),
              "CardProject25D1: both lenses are %s (got %r, %r)" % (MAPS_LENS, chosen(projection_lens), chosen(render_lens)))
        ok = yield ("until", lambda: differs(card_none, grab("ViewerGL")), POLL_TIMEOUT_S)
        check(ok, "the map-only lens differs from lens None in the viewer (differing fraction %r)" % differing_fraction(card_none, grab("ViewerGL")))
        yield ("sleep", SETTLE_MS)
        card_maps = grab("ViewerGL")
        save(card_maps, "m501_card_maps.png")
        for node in (card, maps, model, lens_node, camera):
            no_error(node, "card maps")

        pick_card(MODEL_LENS)
        ok = yield ("until", lambda: matches(card_maps, grab("ViewerGL")) and differs(card_none, grab("ViewerGL")), POLL_TIMEOUT_S)
        card_model = grab("ViewerGL")
        save(card_model, "m501_card_model.png")
        check(ok, "the map-only output matches the same lens authored as a model (differing fraction %r, at most %g)"
              % (differing_fraction(card_maps, card_model), MATCH_MAX_FRACTION))
        for node in (card, maps, model, lens_node):
            no_error(node, "card model")

        gt.section("project")
        show(geo)
        ok = yield ("until", lambda: scene_drawn(), POLL_TIMEOUT_S)
        gt.require(ok, "the scene view shows USDCard1 (error %r)" % scene_error())
        for lens_name in (MAPS_LENS, MODEL_LENS):
            ok = yield ("until", lambda lens_name=lens_name: any(lens_name in o for o in options(project_lens)), POLL_TIMEOUT_S)
            check(ok, "USDProject3D1: Lens lists %r (got %r)" % (lens_name, options(project_lens)))

        project_lens.set(NONE_ID)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "USDCard1 draws with Lens None (error %r)" % scene_error())
        yield ("sleep", SETTLE_MS)
        project_none = grab("SceneViewport")

        project_lens.set(MAPS_LENS)
        check(MAPS_LENS in chosen(project_lens), "USDProject3D1: Lens is %s (got %r)" % (MAPS_LENS, chosen(project_lens)))
        ok = yield ("until", lambda: scene_drawn() and differs(project_none, grab("SceneViewport")), POLL_TIMEOUT_S)
        check(ok, "the map-only lens reshapes the projection on USDCard1 (differing fraction %r, error %r)"
              % (differing_fraction(project_none, grab("SceneViewport")), scene_error()))
        yield ("sleep", SETTLE_MS)
        project_maps = grab("SceneViewport")
        save(project_maps, "m501_project3d_maps.png")
        for node in (project, geo, maps, model):
            no_error(node, "project maps")

        project_lens.set(MODEL_LENS)
        ok = yield ("until", lambda: scene_drawn() and matches(project_maps, grab("SceneViewport"))
                    and differs(project_none, grab("SceneViewport")), POLL_TIMEOUT_S)
        project_model = grab("SceneViewport")
        save(project_model, "m501_project3d_model.png")
        check(ok, "the map-only projection matches the lens authored as a model (differing fraction %r, at most %g, error %r)"
              % (differing_fraction(project_maps, project_model), MATCH_MAX_FRACTION, scene_error()))
        for node in (project, geo, maps, model):
            no_error(node, "project model")

        gt.section("abort")
        show(card)
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        gt.require(ok, "the image viewer is back")
        pick_card(MAPS_LENS)
        ok = yield ("until", lambda: matches(card_maps, grab("ViewerGL")), POLL_TIMEOUT_S)
        check(ok, "the map-only card render is back before the edit (differing fraction %r)" % differing_fraction(card_maps, grab("ViewerGL")))

        gaps = []
        last = [time.time()]

        def tick():
            now = time.time()
            gaps.append(now - last[0])
            last[0] = now

        ticker = QTimer()
        ticker.setInterval(TICK_MS)
        ticker.timeout.connect(tick)
        keep.append(ticker)
        ticker.start()

        model_k1.setValue(K1_FINAL)
        started = time.time()
        lens_k1.setValue(K1_ABORT)
        first_edit_s = time.time() - started
        QApplication.processEvents()
        yield ("sleep", ABORT_DELAY_MS)
        started = time.time()
        lens_k1.setValue(K1_FINAL)
        second_edit_s = time.time() - started
        check(first_edit_s < RESPONSE_LIMIT_S, "the first K1 edit returns in %.2f s (limit %g s)" % (first_edit_s, RESPONSE_LIMIT_S))
        check(second_edit_s < RESPONSE_LIMIT_S, "the K1 edit during the render returns in %.2f s (limit %g s)" % (second_edit_s, RESPONSE_LIMIT_S))

        fired = []
        scheduled = time.time()
        QTimer.singleShot(0, lambda: fired.append(time.time()))
        ok = yield ("until", lambda: bool(fired), RESPONSE_LIMIT_S)
        check(ok and fired[0] - scheduled < RESPONSE_LIMIT_S,
              "the event loop turns around after the aborted render in %.2f s (limit %g s)" % ((fired[0] - scheduled) if fired else -1.0, RESPONSE_LIMIT_S))

        ok = yield ("until", lambda: differs(card_maps, grab("ViewerGL")), POLL_TIMEOUT_S)
        check(ok, "the viewer shows the new coefficient's picture (differing fraction %r)" % differing_fraction(card_maps, grab("ViewerGL")))
        yield ("sleep", SETTLE_MS)
        final_maps = grab("ViewerGL")
        ticker.stop()
        check(bool(gaps) and max(gaps) < RESPONSE_LIMIT_S, "the event loop never stalled past %g s during the abort (longest gap %.2f s)"
              % (RESPONSE_LIMIT_S, max(gaps) if gaps else -1.0))

        pick_card(MODEL_LENS)
        ok = yield ("until", lambda: matches(final_maps, grab("ViewerGL")) and differs(card_model, grab("ViewerGL")), POLL_TIMEOUT_S)
        check(ok, "the map-only render at K1 %g matches the model lens at K1 %g (differing fraction %r)"
              % (K1_FINAL, K1_FINAL, differing_fraction(final_maps, grab("ViewerGL"))))
        for node in (card, maps, model, lens_node, camera):
            no_error(node, "after the abort")
        check(not gt.viewer_messages(), "the viewer draws no persistent message (got %r)" % (gt.viewer_messages(),))

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
