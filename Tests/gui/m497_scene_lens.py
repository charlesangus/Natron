"""Lens authoring on a scene camera: USDCamera's Lens Distortion group and the USDLensDistortion node.

Graph: USDCamera1 on its own, then USDRead1 (Tests/fixtures/scene-reference.usda, camera /World/Cam)
into USDLensDistortion1 into Viewer1. The Scene Graph panel is docked beside the scene view.

Sections:
  labels        every lens knob of both nodes reads as its script name made readable;
  camera-models USDCamera with Lens Distortion on shows only the knobs the chosen model uses, for
                the Radial, PFBarrel, 3DE Classic and PanoTools models, and turning it off keeps
                the knobs;
  lens-node     USDLensDistortion with a pattern matching /World/Cam adds a NatronLens prim named
                by Lens Name under the camera, shown by the Scene Graph panel; Lens Name renames
                it, and a pattern that matches nothing leaves the scene without it.

Shots: m497_usdcamera_lens_group.png (USDCamera1's settings panel with the group on) and
m497_usdlensdistortion_panel.png (USDLensDistortion1's panel with the Scene Graph panel showing the
lens prim).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
CAMERA = "/World/Cam"
LENS_NAME = "m497lens"
LENS_TYPE = "NatronLens"

PLUGIN_CAMERA = "USDCamera"
PLUGIN_READ = "USDRead"
PLUGIN_LENS = "USDLensDistortion"

LABELS = {
    "lensDistortion": "Lens Distortion",
    "useCameraIntrinsics": "Use Camera Intrinsics",
    "addToLenses": "Add To Lenses",
    "lensName": "Lens Name",
    "referenceSize": "Reference Size",
    "pixelAspectRatio": "Pixel Aspect Ratio",
}
CAMERA_KNOBS = ["lensDistortion", "lensName", "useCameraIntrinsics", "referenceSize", "pixelAspectRatio"]
LENS_KNOBS = ["lensName", "addToLenses", "useCameraIntrinsics", "referenceSize", "pixelAspectRatio"]

# The model menu's labels, with a knob each model uses and the knobs of the other models that must
# be hidden while it is chosen.
RADIAL = ["k1", "k2", "center", "anamorphicSqueeze", "asymmetricDistortion"]
PFBARREL = ["pfC3", "pfC5", "pfP", "pfSqueeze"]
CLASSIC = ["tde4_Distortion"]
PANOTOOLS = ["pt_a", "pt_b", "pt_c", "pt_d", "pt_e", "pt_g", "pt_t"]
MODELS = [
    ("Radial", RADIAL, PFBARREL + CLASSIC + PANOTOOLS),
    ("PFBarrel", PFBARREL, RADIAL + CLASSIC + PANOTOOLS),
    ("3DE Classic", CLASSIC, RADIAL + PFBARREL + PANOTOOLS),
    ("PanoTools", PANOTOOLS, RADIAL + PFBARREL + CLASSIC),
]

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, QModelIndex, Qt
    from PySide6.QtWidgets import QTreeView

    import guitest as gt
    from guitest import FIXTURES, check, plugin_problem, require, run, shot, widgets_of

    PATH_ROLE = Qt.UserRole + 1

    FIXTURE = os.path.join(FIXTURES, "scene-reference.usda")
    require(os.path.isfile(FIXTURE), "fixture exists: " + FIXTURE)

    # Kept for the whole run: a child wrapper dies with a temporary parent wrapper.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def create(plugin, x, y, opened=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)} if opened else {}
        node = app.createNode(plugin, -1, None, props)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def knobs_of(node, names):
        found = {}
        for name in names:
            p = node.getParam(name)
            require(p is not None, "%s has the %s knob" % (node.getScriptName(), name))
            found[name] = p
        return found

    def check_labels(node, found):
        for name, p in found.items():
            check(p.getLabel() == LABELS[name],
                  "%s: %s is labelled %r (got %r)" % (node.getScriptName(), name, LABELS[name], p.getLabel()))

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel():
        panels = widgets_of("SceneGraphPanel")
        return hold(panels[0]) if panels else None

    def tree():
        p = panel()
        try:
            return hold(p.findChild(QTreeView, "sceneGraphTree")) if p is not None else None
        except RuntimeError:
            return None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def rows(parent=QModelIndex()):
        t = tree()
        m = hold(t.model()) if t is not None else None
        if m is None:
            return []
        try:
            while m.canFetchMore(parent):
                m.fetchMore(parent)
            return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]
        except RuntimeError:
            return []

    def find(path):
        """The index of path's row, opening its ancestors on the way; invalid when the row is absent."""
        parent = QModelIndex()
        found = QModelIndex()
        parts = path.strip("/").split("/")
        for depth in range(1, len(parts) + 1):
            prefix = "/" + "/".join(parts[:depth])
            found = QModelIndex()
            for index in rows(parent):
                if str(index.data(PATH_ROLE)) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            tree().expand(found)
            parent = found
        return found

    def type_of(path):
        index = find(path)
        return str(index.siblingAtColumn(1).data()) if index.isValid() else None

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def shown(found, names):
        return {n: bool(found[n].getIsVisible()) for n in names}

    def steps():
        gt.section("labels")
        camera = create(PLUGIN_CAMERA, 0, 0, opened=True)
        camera_knobs = knobs_of(camera, CAMERA_KNOBS + ["model"] + RADIAL + PFBARREL + CLASSIC + PANOTOOLS)
        check_labels(camera, dict((n, camera_knobs[n]) for n in CAMERA_KNOBS))
        check(not camera_knobs["lensDistortion"].getValue(), "USDCamera: Lens Distortion is off by default")
        check(camera_knobs["lensName"].getValue() == "lens", "USDCamera: Lens Name defaults to lens")

        gt.section("camera-models")
        camera_knobs["lensDistortion"].setValue(True)
        yield ("sleep", SETTLE_MS)
        for label, used, unused in MODELS:
            camera_knobs["model"].set(label)
            yield ("sleep", 100)
            visible = shown(camera_knobs, used + unused)
            check(all(visible[n] for n in used), "model %s shows its knobs %r (got %r)" % (label, used, visible))
            check(not any(visible[n] for n in unused),
                  "model %s hides the other models' knobs (got %r)" % (label, [n for n in unused if visible[n]]))
        camera_knobs["model"].set("Radial")
        group = camera.getParam("lensDistortionSettings")
        require(group is not None, "USDCamera has the lensDistortionSettings group")
        group.setOpened(True)
        ok = yield ("until", lambda: bool(group.getIsOpened()) and bool(camera_knobs["k1"].getIsVisible()),
                    POLL_TIMEOUT_S)
        check(ok and group.getIsOpened(), "the Lens Distortion Settings group is open before the shot")
        yield ("sleep", SETTLE_MS)
        for area in widgets_of("QScrollArea"):
            if area.isVisible() and area.verticalScrollBar().maximum() > 0:
                area.verticalScrollBar().setValue(area.verticalScrollBar().maximum())
        yield ("sleep", 100)
        shot("m497_usdcamera_lens_group.png")
        camera_knobs["lensDistortion"].setValue(False)
        yield ("sleep", 100)
        check(shown(camera_knobs, RADIAL) == dict((n, True) for n in RADIAL),
              "turning Lens Distortion off keeps the model's knobs")

        gt.close_all_panels()
        camera.destroy(False)
        camera = None
        camera_knobs = None

        gt.section("lens-node")
        usd = create(PLUGIN_READ, 0, 0)
        usd.getParam("initialDraw").setValue(3)
        usd.getParam("filename").setValue(FIXTURE)
        lens = create(PLUGIN_LENS, 0, 150, opened=True)
        lens_knobs = knobs_of(lens, LENS_KNOBS + ["primPattern", "model"])
        check_labels(lens, dict((n, lens_knobs[n]) for n in LENS_KNOBS))
        require(lens.connectInput(0, usd), "connect USDLensDistortion1 to USDRead1")
        lens_knobs["primPattern"].setValue(CAMERA)
        lens_knobs["lensName"].setValue(LENS_NAME)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 300)
        require(viewer.connectInput(0, lens), "connect the Viewer to USDLensDistortion1")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene view draws the lensed scene with no error")
        require(panel() is not None, "the Scene Graph panel exists")

        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None

        lens_path = "%s/%s" % (CAMERA, LENS_NAME)
        ok = yield ("until", lambda: type_of(lens_path) is not None, POLL_TIMEOUT_S)
        check(ok, "the Scene Graph panel lists the lens prim %s" % lens_path)
        check(type_of(lens_path) == LENS_TYPE, "the lens prim is a %s (got %r)" % (LENS_TYPE, type_of(lens_path)))
        check(type_of(CAMERA) == "Camera", "the camera keeps its type (got %r)" % (type_of(CAMERA),))
        yield ("sleep", SETTLE_MS)
        shot("m497_usdlensdistortion_panel.png")

        lens_knobs["model"].set("PanoTools")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok and type_of(lens_path) == LENS_TYPE, "changing the model keeps the lens prim")

        lens_knobs["lensName"].setValue("renamed")
        ok = yield ("until", lambda: type_of(CAMERA + "/renamed") == LENS_TYPE, POLL_TIMEOUT_S)
        check(ok, "Lens Name renames the lens prim (got %r)" % (type_of(CAMERA + "/renamed"),))
        check(type_of(lens_path) is None, "the old lens prim is gone")

        lens_knobs["primPattern"].setValue("/World/NoSuchPrim")
        ok = yield ("until", lambda: type_of(CAMERA + "/renamed") is None, POLL_TIMEOUT_S)
        check(ok, "a pattern that matches nothing leaves the camera without a lens")
        check(type_of(CAMERA) == "Camera", "the camera is still listed")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
