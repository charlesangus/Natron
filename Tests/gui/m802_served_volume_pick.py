"""A fog VDB the viewer serves through its scene index under Storm is picked by a click at its centre.

Graph: GeoPrimitive (sphere of radius 1) into VDBFromPolygons into VDBConvert turning the SDF to fog, into
the Viewer. The script checks:
  - the geometry is served from the scene index, not staged as a layer, and the fog volume is not meshed;
  - with the view framed, a click at the centre selects one path, the volume's, and that path has a volume
    guide drawn for it (screenshot m802_served_volume);
  - a click on the background away from the volume clears the selection.
The viewer draws a volume's guide only while the volume is selected, so the guide check follows the click.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 800
CLICK_INTERVAL_S = 0.5
STARTUP_TIMEOUT_S = 60.0
CORNER_INSET = 6
PATCH_RADIUS = 4
FOG_DIFFERENCE = 25
SPHERE = 3
CONVERT_TO_VDB = 1
SDF_TO_FOG = 2

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    sphere = make("GeoPrimitive", 0, 0)
    sphere.getParam("type").setValue(SPHERE)
    sphere.getParam("sphereRadius").setValue(1.0)
    to_vdb = make("VDBFromPolygons", 0, 120)
    require(to_vdb.connectInput(0, sphere), "connect the sphere into VDBFromPolygons")
    to_fog = make("VDBConvert", 0, 240)
    require(to_fog.connectInput(0, to_vdb), "connect VDBFromPolygons into VDBConvert")
    to_fog.getParam("convertTo").setValue(CONVERT_TO_VDB)
    to_fog.getParam("vdbClass").setValue(SDF_TO_FOG)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(250, 240)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return views[0]

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def volume_guides():
        return [str(entry[0]) for entry in prop("natronSceneGuides") or [] if str(entry[1]) == "volume"]

    def selection():
        return [str(p) for p in prop("natronSceneSelection") or []]

    def click(v, at):
        for kind, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
            QApplication.sendEvent(v, QMouseEvent(kind, QPointF(at), QPointF(v.mapToGlobal(at)), Qt.LeftButton,
                                                  buttons, Qt.NoModifier))

    def clicks_until(at_of, done):
        """A poll that clicks at at_of(view) until a paint after the first click satisfies done().

        It clicks again every CLICK_INTERVAL_S, as a pick the viewer is too busy for, or one made before the scene
        caught up, selects nothing or what was shown before.
        """
        state = {"at": 0.0, "paints": 0}

        def poll():
            v = view()
            if v is None or not scene_drawn():
                return False
            paints = int(v.property("natronScenePaintCount") or 0)
            if state["at"] and paints > state["paints"] and done():
                return True
            if time.time() - state["at"] > CLICK_INTERVAL_S:
                if not state["at"]:
                    state["paints"] = paints
                click(v, at_of(v))
                state["at"] = time.time()
            v.update()
            return False

        return poll

    def volume_picked():
        picked = selection()
        return len(picked) == 1 and picked[0] in volume_guides()

    def served_fog():
        v = view()
        if v is not None:
            v.update()
        return (scene_drawn() and prop("natronGeoLayerStaged") is False and (prop("natronGeoSdfMeshes") or 0) == 0
                and (prop("natronGeoSdfPending") or 0) == 0)

    def up_to_date():
        v = view()
        if v is not None:
            v.update()
        return scene_drawn() and not v.property("natronSceneOutOfDate")

    def grab(widget):
        QApplication.processEvents()
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), widget.width(), widget.height())

    def median(image, cx, cy):
        samples = []
        for y in range(cy - PATCH_RADIUS, cy + PATCH_RADIUS + 1):
            for x in range(cx - PATCH_RADIUS, cx + PATCH_RADIUS + 1):
                c = image.pixelColor(x, y)
                samples.append((c.red(), c.green(), c.blue()))
        return tuple(sorted(s[i] for s in samples)[len(samples) // 2] for i in range(3))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def steps():
        section("the fog volume is served")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, to_fog), "connect the Viewer to VDBConvert")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows VDBConvert (%r)" % (v.property("natronSceneError") if v else None))
        v.activateWindow()
        v.setFocus()
        ok = yield ("until", served_fog, POLL_TIMEOUT_S)
        report("NOTE layer staged %r, meshes %r, pending %r"
               % (prop("natronGeoLayerStaged"), prop("natronGeoSdfMeshes"), prop("natronGeoSdfPending")))
        require(ok, "the fog volume is served from the scene index, not staged, and not meshed")

        section("a click at the centre picks the volume")
        QTest.keyClick(v, Qt.Key_A)
        yield settle()
        ok = yield ("until", clicks_until(lambda w: w.rect().center(), volume_picked), POLL_TIMEOUT_S)
        report("NOTE selection %r, volume guides %r" % (selection(), volume_guides()))
        check(ok, "a click at the centre selects the served volume's path, which draws its volume guide")
        ok = yield ("until", up_to_date, POLL_TIMEOUT_S)
        check(ok, "the viewer catches up with the fog volume (stale work %r)" % prop("natronSceneStaleWork"))
        yield settle()
        image = grab(view())
        background = median(image, CORNER_INSET + PATCH_RADIUS, image.height() - CORNER_INSET - PATCH_RADIUS)
        centre = median(image, image.width() // 2, image.height() // 2)
        difference = max(abs(a - b) for a, b in zip(centre, background))
        report("NOTE fog centre %r, background %r" % (centre, background))
        check(difference > FOG_DIFFERENCE,
              "the fog volume draws over the centre: it differs from the background by %d levels" % difference)
        shot("m802_served_volume.png")

        section("a click on the background clears it")
        ok = yield ("until", clicks_until(lambda w: QPoint(CORNER_INSET, CORNER_INSET), lambda: not selection()),
                    POLL_TIMEOUT_S)
        report("NOTE selection %r, volume guides %r" % (selection(), volume_guides()))
        check(ok, "a click away from the volume selects nothing")
        check(not volume_guides(), "with nothing selected no volume guide is drawn")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
