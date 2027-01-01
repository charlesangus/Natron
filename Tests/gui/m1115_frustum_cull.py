"""GeoFrustumCull and USDFrustumCull cull what a camera does not see, and only that.

Graph, per node: a GeoPrimitive grid 60 units square with 30 by 30 points, a 0.6-unit GeoPrimitive
cube copied onto its points by GeoCopyToPoints, and a USDCamera (CullCam, at (0, 3, 6) tilted 15
degrees down) merged into the scene the Viewer shows.
- GeoFrustumCull: the grid's points are culled through CullCam before the copy, so only the boxes
  in view are made; GeoToUSD carries them into the scene.
- USDFrustumCull: the copy packs and instances the cube, GeoToUSD makes a point instancer of it, and
  USDFrustumCull (Point Instancers //*) adds the instances outside the view to its invisibleIds.
Both use Padding 0.3, so a box whose centre is just outside the frame but which pokes into it is kept.

For each node the view draws unshaded, with no grid. Framed from outside the camera (A), the node
on and off must differ over more than FREE_FLOOR percent of the sampled pixels, so the culled
boxes are gone and the frustum's shape shows; that view, with CullCam's guide, is the node's
captioned screenshot. Looking through CullCam from the context menu, the node on and off must give
the same image inside CullCam's frame: the mean grey-level difference there stays under
THROUGH_LIMIT. The project format is set to CullCam's aperture aspect, so the frame the nodes cull
to is the whole aperture.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 90.0
# The HUD lines at the top and bottom of the view name the camera, so they are left out.
HUD_MARGIN = 28
SAMPLE_STEP = 4
# A sample counts as changed when its grey level moves by more than this.
CHANGED_LEVELS = 24
FREE_FLOOR = 2.0
THROUGH_LIMIT = 1.5

GRID_SHAPE = 1
CUBE_SHAPE = 2

APERTURE = (36.0, 24.0)
FORMAT_NAME = "m1115cull"
FORMAT_SPEC = FORMAT_NAME + " 1500x1000"
FRAME_ASPECT = APERTURE[0] / APERTURE[1]

try:
    from PySide6.QtCore import QTimer, Qt
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import OUT, check, finish, menu_of, plugin_problem, report, require, run, section, widgets_of

    NONE = Qt.NoModifier

    def make(plugin_id, x, y, name=None):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        if name:
            node.setScriptName(name)
        return node

    def connect(node, index, source, label):
        require(node.connectInput(index, source), label)

    def boxes_on_points(x, pack):
        grid = make("GeoPrimitive", x, 0)
        grid.getParam("type").setValue(GRID_SHAPE)
        grid.getParam("gridSize").set(60.0, 60.0)
        grid.getParam("gridRows").setValue(29)
        grid.getParam("gridColumns").setValue(29)
        cube = make("GeoPrimitive", x + 150, 0)
        cube.getParam("type").setValue(CUBE_SHAPE)
        cube.getParam("cubeSize").set(0.6, 0.6, 0.6)
        copy = make("GeoCopyToPoints", x + 75, 200)
        copy.getParam("packAndInstance").setValue(pack)
        connect(copy, 0, cube, "connect the cube into GeoCopyToPoints")
        return grid, copy

    # The nodes fit the camera to the project format with Fill; a format of the aperture's aspect
    # makes that fit crop nothing.
    app.addFormat(FORMAT_SPEC)
    project_format = app.getProjectParam("outputFormat")
    require(project_format is not None, "the project has an outputFormat parameter")
    format_index = next((i for i, o in enumerate(project_format.getOptions()) if FORMAT_NAME in str(o)), None)
    require(format_index is not None, "the %s format is listed" % FORMAT_SPEC)
    project_format.setValue(format_index)
    QApplication.processEvents()

    camera = make("USDCamera", 600, 0, "CullCam")
    camera.getParam("translate").set(0.0, 3.0, 6.0)
    camera.getParam("rotate").set(-15.0, 0.0, 0.0)
    camera.getParam("horizontalAperture").setValue(APERTURE[0])
    camera.getParam("verticalAperture").setValue(APERTURE[1])
    camera_path = camera.getParam("primPath").getValue()

    # GeoFrustumCull culls the points the boxes are copied onto.
    geo_grid, geo_copy = boxes_on_points(0, False)
    geo_cull = make("GeoFrustumCull", 0, 100)
    connect(geo_cull, 0, geo_grid, "connect the grid into GeoFrustumCull")
    connect(geo_cull, 1, camera, "connect CullCam into GeoFrustumCull's Camera input")
    geo_cull.getParam("padding").setValue(0.3)
    connect(geo_copy, 1, geo_cull, "connect the culled points into GeoCopyToPoints")
    geo_scene = make("GeoToUSD", 75, 300)
    connect(geo_scene, 0, geo_copy, "connect the boxes into GeoToUSD")
    geo_merge = make("USDMerge", 300, 400)
    connect(geo_merge, 0, geo_scene, "connect the boxes into the merge")
    connect(geo_merge, 1, camera, "connect CullCam into the merge")

    # USDFrustumCull hides the instances of the instancer GeoToUSD makes.
    usd_grid, usd_copy = boxes_on_points(900, True)
    connect(usd_copy, 1, usd_grid, "connect the grid into the instancing GeoCopyToPoints")
    usd_scene = make("GeoToUSD", 975, 300)
    connect(usd_scene, 0, usd_copy, "connect the instances into GeoToUSD")
    usd_merge = make("USDMerge", 900, 400)
    connect(usd_merge, 0, usd_scene, "connect the instancer into the merge")
    connect(usd_merge, 1, camera, "connect CullCam into the instancer's merge")
    usd_cull = make("USDFrustumCull", 900, 500)
    connect(usd_cull, 0, usd_merge, "connect the merge into USDFrustumCull")
    usd_cull.getParam("pointInstancers").setValue("//*")
    usd_cull.getParam("padding").setValue(0.3)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(600, 700)
    report("NOTE CullCam %r" % camera_path)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def redrawn():
        """Waits for the view to take up an edit and draw it."""
        yield settle()
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()
        return ok

    def key(v, k, modifiers=NONE):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def captioned_shot(name, caption):
        image = crop()
        path = os.path.join(OUT, name + ".png")
        report("NOTE caption %s: %s" % (name, caption))
        report(("SHOT " if image is not None and image.save(path) else "NOTE could not save ") + path)
        return image

    def grey_samples(image, left=0, right=None):
        grey = image.convertToFormat(QImage.Format_Grayscale8)
        data = bytes(grey.constBits())
        stride = grey.bytesPerLine()
        right = grey.width() if right is None else right
        return [data[y * stride + x]
                for y in range(HUD_MARGIN, grey.height() - HUD_MARGIN, SAMPLE_STEP)
                for x in range(left, right, SAMPLE_STEP)]

    def frame_columns(image):
        """The columns of CullCam's frame in a view through it.

        The view keeps the camera's vertical aperture across its height and widens or narrows the
        horizontal one to its own aspect, so a view wider than the frame shows what lies beside it.
        """
        width = min(image.width(), int(round(image.height() * FRAME_ASPECT)))
        left = (image.width() - width) // 2
        return left, left + width

    def changed_percent(a, b):
        """The percentage of samples whose grey level moves by more than CHANGED_LEVELS."""
        if a is None or b is None or a.size() != b.size():
            return None
        sa, sb = grey_samples(a), grey_samples(b)
        changed = sum(1 for p, q in zip(sa, sb) if abs(p - q) > CHANGED_LEVELS)
        return 100.0 * changed / float(max(len(sa), 1))

    def mean_difference_in_frame(a, b):
        if a is None or b is None or a.size() != b.size():
            return None
        left, right = frame_columns(a)
        sa, sb = grey_samples(a, left, right), grey_samples(b, left, right)
        return sum(abs(p - q) for p, q in zip(sa, sb)) / float(max(len(sa), 1))

    # ---- the context menu ----------------------------------------------------------------------
    def find_action(menu, text):
        for a in menu.actions():
            if a.text().replace("&", "") == text:
                return a
            sub = menu_of(a)
            if sub is not None:
                found = find_action(sub, text)
                if found is not None:
                    return found
        return None

    def close_menus():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            QTest.keyClick(popup, Qt.Key_Escape)
            QApplication.processEvents()

    def with_menu(v, action_text):
        """Opens the view's context menu, triggers the action labelled action_text, and closes the menu."""
        state = {}

        def go():
            centre = v.rect().center()
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre), NONE))
            state["closed"] = True

        QTimer.singleShot(0, go)
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        if not check(ok, "the context menu opens"):
            return False
        action = find_action(QApplication.activePopupWidget(), action_text)
        triggered = check(action is not None and action.isEnabled(), "the context menu has an enabled %r" % action_text)
        if triggered:
            action.trigger()
            QApplication.processEvents()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        return triggered

    def look_through(v):
        return str(v.property("natronSceneLookThrough") or "")

    def check_node(label, cull, output):
        section(label)
        # connectInput refuses an input that is already connected.
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, output), "connect the Viewer to the %s branch" % label)
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the %s branch (%r)" % (label, v.property("natronSceneError") if v else None))
        check(not cull.getParam("disableNode").getValue(), "%s starts enabled" % label)
        if v.property("natronSceneShowGrid") is not False:
            key(v, Qt.Key_G, Qt.ControlModifier)
        if v.property("natronSceneDrawMode") != "unshaded":
            key(v, Qt.Key_6, Qt.ControlModifier)
        yield from redrawn()

        key(v, Qt.Key_A)
        yield from redrawn()
        check(look_through(v) == "", "A frames the free camera (%r)" % (look_through(v),))
        cull.getParam("disableNode").setValue(True)
        yield from redrawn()
        free_off = crop()
        cull.getParam("disableNode").setValue(False)
        yield from redrawn()
        free_on = captioned_shot("m1115-%s-free" % label.lower(),
                                 "%s seen from outside CullCam: only the boxes inside its frustum (padded by 0.3) are "
                                 "left, so the frustum's wedge shows on the grid" % label)
        free_change = changed_percent(free_on, free_off)
        report("NOTE %s from outside: %r%% of samples change with the node on" % (label, free_change))
        check(free_change is not None and free_change > FREE_FLOOR,
              "%s culls boxes seen from outside the camera (%r%%)" % (label, free_change))

        ok = yield from with_menu(v, camera_path)
        require(ok, "look through %s" % camera_path)
        ok = yield ("until", lambda: bool(v.property("natronSceneSynced")) and look_through(v) == camera_path, POLL_TIMEOUT_S)
        require(ok, "the view looks through %s (%r)" % (camera_path, look_through(v)))
        yield from redrawn()
        through_on = crop()
        cull.getParam("disableNode").setValue(True)
        yield from redrawn()
        through_off = crop()
        cull.getParam("disableNode").setValue(False)
        yield from redrawn()
        through_difference = mean_difference_in_frame(through_on, through_off)
        report("NOTE %s through CullCam: mean grey difference on and off in its frame %r" % (label, through_difference))
        check(through_difference is not None and through_difference < THROUGH_LIMIT,
              "%s leaves the view through CullCam unchanged (%r)" % (label, through_difference))

        key(v, Qt.Key_A)
        yield from redrawn()

    def steps():
        yield from check_node("GeoFrustumCull", geo_cull, geo_merge)
        yield from check_node("USDFrustumCull", usd_cull, usd_cull)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
