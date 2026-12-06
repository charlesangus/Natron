"""A level-set VDB shows in the 3D viewer as its isosurface, a fog volume as a volume.

Graph: GeoPrimitive (sphere of radius 1) into VDBFromPolygons, whose default output is a level set,
into the Viewer. The script checks:
  - the viewer meshes the level set: natronGeoSdfMeshes reaches 1 with nothing pending;
  - the surface is drawn lit: with the grid hidden and the view framed, the centre pixel differs from the
    background by more than CENTRE_DIFFERENCE levels in some channel (screenshot sdf_viewer);
  - a click at the centre selects the level set's prim and draws no volume guide for it, as the prim is
    shown as a mesh;
  - a VDBConvert turning the SDF to fog after VDBFromPolygons leaves the volume a volume: no mesh, nothing
    pending, and a click at the centre selects it and draws its volume guide (screenshot sdf_viewer_fog).
The viewer draws a volume's guide only while the volume is selected, so each check selects first.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
MESH_TIMEOUT_S = 60.0
SETTLE_MS = 800
CLICK_INTERVAL_S = 0.5
STARTUP_TIMEOUT_S = 60.0
PATCH_RADIUS = 4
CENTRE_DIFFERENCE = 40
FOG_DIFFERENCE = 25
SPHERE = 3
CONVERT_TO_VDB = 1
SDF_TO_FOG = 2

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import (OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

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
    require(viewer.getParam("sdfAdaptivity") is not None, "the Viewer has an sdfAdaptivity parameter")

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
        found = []
        for entry in prop("natronSceneGuides") or []:
            if str(entry[1]) == "volume":
                found.append(str(entry[0]))
        return found

    def selection():
        return [str(p) for p in prop("natronSceneSelection") or []]

    def click_centre(v):
        centre = v.rect().center()
        for kind, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
            QApplication.sendEvent(v, QMouseEvent(kind, QPointF(centre), QPointF(v.mapToGlobal(centre)), Qt.LeftButton,
                                                  buttons, Qt.NoModifier))

    def picks_centre(volume):
        """A poll that clicks the centre of the view until a paint shows what it selected there: true once that is
        a volume with its guide drawn when volume is set, and once it is a prim with no volume guide otherwise.

        It clicks again every CLICK_INTERVAL_S, as a pick the viewer is too busy for, or one made before the scene
        caught up, selects nothing or the prim shown before.
        """
        state = {"at": 0.0, "paints": 0}

        def poll():
            v = view()
            if v is None or not scene_drawn():
                return False
            paints = int(v.property("natronScenePaintCount") or 0)
            picked = selection()
            if state["at"] and picked and paints > state["paints"]:
                if volume == any(path in picked for path in volume_guides()):
                    return True
            if time.time() - state["at"] > CLICK_INTERVAL_S:
                if not state["at"]:
                    state["paints"] = paints
                click_centre(v)
                state["at"] = time.time()
            v.update()
            return False

        return poll

    def poke():
        v = view()
        if v is not None:
            v.update()

    def meshed():
        poke()
        return scene_drawn() and (prop("natronGeoSdfMeshes") or 0) == 1 and (prop("natronGeoSdfPending") or 0) == 0

    def fog_shown():
        poke()
        return scene_drawn() and (prop("natronGeoSdfMeshes") or 0) == 0 and (prop("natronGeoSdfPending") or 0) == 0

    def up_to_date():
        poke()
        v = view()
        return scene_drawn() and not v.property("natronSceneOutOfDate")

    def settle():
        poke()
        return ("sleep", SETTLE_MS)

    def grab(widget):
        QApplication.processEvents()
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), widget.width(), widget.height())

    def save(widget, name):
        shot(name + ".png")
        image = grab(widget)
        path = os.path.join(OUT, name + "_view.png")
        image.save(path)
        report("SHOT " + path)
        return image

    def median(image, cx, cy):
        samples = []
        for y in range(cy - PATCH_RADIUS, cy + PATCH_RADIUS + 1):
            for x in range(cx - PATCH_RADIUS, cx + PATCH_RADIUS + 1):
                c = image.pixelColor(x, y)
                samples.append((c.red(), c.green(), c.blue()))
        return tuple(sorted(s[i] for s in samples)[len(samples) // 2] for i in range(3))

    def show(node, label):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + label)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows %s (%r)" % (label, v.property("natronSceneError") if v else None))
        v.activateWindow()
        v.setFocus()
        if v.property("natronSceneShowGrid"):
            QTest.keyClick(v, Qt.Key_G, Qt.ControlModifier)
        ok = yield ("until", lambda: v.property("natronSceneShowGrid") is False, POLL_TIMEOUT_S)
        require(ok, "Ctrl+G hides the grid")

    def steps():
        section("level set shown as a surface")
        yield from show(to_vdb, "VDBFromPolygons")
        ok = yield ("until", meshed, MESH_TIMEOUT_S)
        report("NOTE meshes %r, pending %r" % (prop("natronGeoSdfMeshes"), prop("natronGeoSdfPending")))
        require(ok, "the level set is meshed for the view")
        v = view()
        QTest.keyClick(v, Qt.Key_A)
        yield settle()
        yield settle()
        image = save(v, "sdf_viewer")
        background = median(image, 8 + PATCH_RADIUS, image.height() - 8 - PATCH_RADIUS)
        centre = median(image, image.width() // 2, image.height() // 2)
        difference = max(abs(a - b) for a, b in zip(centre, background))
        report("NOTE centre %r, background %r" % (centre, background))
        check(difference > CENTRE_DIFFERENCE,
              "the surface covers the centre: it differs from the background by %d levels" % difference)
        ok = yield ("until", picks_centre(False), POLL_TIMEOUT_S)
        check(ok, "the meshed level set, selected, draws no volume guide (selection %r, volume guides %r)"
              % (selection(), volume_guides()))

        section("fog volume stays a volume")
        yield from show(to_fog, "VDBConvert")
        ok = yield ("until", fog_shown, POLL_TIMEOUT_S)
        report("NOTE meshes %r, pending %r" % (prop("natronGeoSdfMeshes"), prop("natronGeoSdfPending")))
        check(ok, "the fog volume is not meshed: no mesh and nothing pending")
        QTest.keyClick(view(), Qt.Key_A)
        yield settle()
        ok = yield ("until", picks_centre(True), POLL_TIMEOUT_S)
        report("NOTE selection %r, volume guides %r" % (selection(), volume_guides()))
        check(ok, "the fog volume is drawn as a volume, not a mesh: selected, it draws its volume guide")
        ok = yield ("until", up_to_date, POLL_TIMEOUT_S)
        check(ok, "the viewer catches up with the fog volume (stale work %r)" % prop("natronSceneStaleWork"))
        yield settle()
        image = save(view(), "sdf_viewer_fog")
        background = median(image, 8 + PATCH_RADIUS, image.height() - 8 - PATCH_RADIUS)
        centre = median(image, image.width() // 2, image.height() // 2)
        difference = max(abs(a - b) for a, b in zip(centre, background))
        report("NOTE fog centre %r, background %r" % (centre, background))
        check(difference > FOG_DIFFERENCE,
              "the fog volume draws over the centre: it differs from the background by %d levels" % difference)

        section("back to the level set")
        yield from show(to_vdb, "VDBFromPolygons")
        ok = yield ("until", meshed, POLL_TIMEOUT_S)
        check(ok, "the level set's mesh comes back from the cache")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
