"""SDF operations and the VolumeWrangle cook in the graph and reach the 3D viewer and a Storm render.

Graph, SDF chain: two GeoPrimitive spheres, the second moved along X, each into a VDBFromPolygons,
into a VDBCombine (SDF Union), VDBSmoothSDF, VDBReshapeSDF (Dilate) and VDBConvert to polygons, then
a GeoToUSD merged with a USDCamera and a distant USDLight into Viewer1. The viewer's default
Scene Lights lighting draws every lit surface black on a stage without a light.
Graph, wrangle: a third sphere into a VDBFromPolygons that builds a fog grid, into a VolumeWrangle
that multiplies the density by noise; a GeoToUSD of the wrangled volume goes through the merge into a
USDRender (Storm). Two VDBConvert nodes turn the fog before and after the wrangle into polygons.
The script checks:
  - every node of both graphs cooks without an error message and the scene view draws without error;
  - the light shades the SDF chain's mesh: next to no pixel of the scene view is black;
  - VDBFromPolygons reports its grid's active voxels;
  - the stage written for the SDF chain holds a mesh with points, and the union is wider along X than
    one sphere;
  - the wrangled fog still has active voxels, shown by the mesh made from it having points, and its
    values differ from the input's, shown by that mesh differing from the mesh of the unwrangled fog;
  - Storm draws the wrangled volume: the alpha of the render differs between its centre and its corner,
    and the noise shows: the alpha varies across the middle of the volume.
There is no Python reader for a VDB, so a grid's voxels and values are checked through the polygons
made from it.

Screenshots for sign-off: m419-sdf-chain, m419-volume-wrangle.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 60.0
# How far apart two colours must be, summed over the channels, to count as different.
COLOUR_DIFFERENCE = 24
SPHERE = 3
SPHERE_RADIUS = 1.0
SPHERE_SHIFT_X = 1.2
VOXEL_SIZE = 0.08
SMOOTH_ITERATIONS = 2
DILATE_VOXELS = 2.0
# The fog's density after the noise is below the default isovalue over much of the sphere.
FOG_ISOVALUE = 0.1
# noise() stays within about 0.5 +- 0.1 for most points, and a render sums the density along each ray,
# so a soft multiplier evens out to a plain ball. Thresholding a low frequency carves holes through it.
WRANGLE_SNIPPET = "@density *= fit(noise(@P*2), 0.45, 0.55, 0, 1);"
STORM_ID = "HdStormRendererPlugin"
# The Viewer's displayChannels entry that shows the alpha channel.
DISPLAY_ALPHA = 5
# How long the USDRender may take to reach the viewer: its first render also cooks the volume upstream.
RENDER_TIMEOUT_S = 120.0
# Pointing back past the free camera's default view, from +X +Y +Z towards the origin.
LIGHT_ROTATE = (-35.0, 45.0, 0.0)
# The black silhouettes of an unlit mesh covered 5% of the view.
MAX_BLACK_SHARE = 0.01
# Channels summing to less than this count as black; the viewer's background sums to about 180.
BLACK_LEVEL = 30

try:
    import NatronEngine
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication
    from pxr import Usd, UsdGeom

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    counter = [0]

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    def choose(node, name, entry_id):
        p = param(node, name)
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return
        require(False, "%s %s has the choice %s" % (node.getPluginID(), name, entry_id))

    def chain(nodes):
        for upstream, downstream in zip(nodes, nodes[1:]):
            require(downstream.connectInput(0, upstream),
                    "connect %s into %s" % (upstream.getPluginID(), downstream.getPluginID()))

    sphere_a = make("GeoPrimitive", 0, 0)
    param(sphere_a, "type").set(SPHERE)
    param(sphere_a, "sphereRadius").set(SPHERE_RADIUS)
    sphere_b = make("GeoPrimitive", 250, 0)
    param(sphere_b, "type").set(SPHERE)
    param(sphere_b, "sphereRadius").set(SPHERE_RADIUS)
    shift_b = make("GeoTransform", 250, 100)
    param(shift_b, "translate").set(SPHERE_SHIFT_X, 0.0, 0.0)
    chain([sphere_b, shift_b])

    sdf_a = make("VDBFromPolygons", 0, 200)
    param(sdf_a, "voxelSize").set(VOXEL_SIZE)
    chain([sphere_a, sdf_a])
    sdf_b = make("VDBFromPolygons", 250, 200)
    param(sdf_b, "voxelSize").set(VOXEL_SIZE)
    chain([shift_b, sdf_b])
    union = make("VDBCombine", 0, 320)
    require(union.connectInput(0, sdf_a), "connect the first SDF into VDBCombine A")
    require(union.connectInput(1, sdf_b), "connect the second SDF into VDBCombine B")
    choose(union, "operation", "sdfUnion")
    smooth = make("VDBSmoothSDF", 0, 420)
    param(smooth, "iterations").set(SMOOTH_ITERATIONS)
    reshape = make("VDBReshapeSDF", 0, 520)
    choose(reshape, "operation", "dilate")
    param(reshape, "voxelOffset").set(DILATE_VOXELS)
    sdf_mesh = make("VDBConvert", 0, 620)
    choose(sdf_mesh, "convertTo", "polygons")
    chain([union, smooth, reshape, sdf_mesh])
    sdf_usd = make("GeoToUSD", 0, 720)
    require(sdf_usd.connectInput(0, sdf_mesh), "connect the VDBConvert into the GeoToUSD")

    sphere_c = make("GeoPrimitive", 600, 0)
    param(sphere_c, "type").set(SPHERE)
    param(sphere_c, "sphereRadius").set(SPHERE_RADIUS)
    fog = make("VDBFromPolygons", 600, 200)
    param(fog, "voxelSize").set(VOXEL_SIZE)
    param(fog, "distanceVDB").set(False)
    param(fog, "fogVDB").set(True)
    chain([sphere_c, fog])
    wrangle = make("VolumeWrangle", 600, 320)
    param(wrangle, "snippet").setValue(WRANGLE_SNIPPET)
    require(wrangle.connectInput(0, fog), "connect the fog into the VolumeWrangle")
    raw_mesh = make("VDBConvert", 800, 320)
    param(raw_mesh, "fogIsovalue").set(FOG_ISOVALUE)
    require(raw_mesh.connectInput(0, fog), "connect the fog into its VDBConvert")
    wrangled_mesh = make("VDBConvert", 600, 420)
    param(wrangled_mesh, "fogIsovalue").set(FOG_ISOVALUE)
    require(wrangled_mesh.connectInput(0, wrangle), "connect the VolumeWrangle into its VDBConvert")
    raw_usd = make("GeoToUSD", 800, 420)
    require(raw_usd.connectInput(0, raw_mesh), "connect the unwrangled mesh into a GeoToUSD")
    wrangled_usd = make("GeoToUSD", 600, 520)
    require(wrangled_usd.connectInput(0, wrangled_mesh), "connect the wrangled mesh into a GeoToUSD")
    volume_usd = make("GeoToUSD", 400, 420)
    require(volume_usd.connectInput(0, wrangle), "connect the wrangled volume into a GeoToUSD")

    cam = make("USDCamera", 400, 620)
    param(cam, "translate").set(0.0, 0.0, 7.0)
    light = make("USDLight", 200, 720)
    choose(light, "lightType", "distant")
    param(light, "rotate").set(*LIGHT_ROTATE)
    sdf_merge = make("USDMerge", 0, 820)
    require(sdf_merge.connectInput(0, sdf_usd), "connect the SDF chain's GeoToUSD into its merge")
    require(sdf_merge.connectInput(1, cam), "connect the camera into the SDF merge")
    require(sdf_merge.connectInput(2, light), "connect the light into the SDF merge")
    volume_merge = make("USDMerge", 400, 720)
    require(volume_merge.connectInput(0, volume_usd), "connect the wrangled volume's GeoToUSD into its merge")
    require(volume_merge.connectInput(1, cam), "connect the camera into the volume merge")
    render = make("USDRender", 400, 820)
    require(render.connectInput(0, volume_merge), "connect the USDRender to the volume merge")
    # Scene Default resolves to Natron Utility, which does not draw volumes.
    choose(render, "renderer", STORM_ID)
    probe = make("USDWrite", 900, 520)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(200, 920)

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

    def rgb(image, x, y):
        c = image.pixelColor(x, y)
        return (c.red(), c.green(), c.blue())

    def differs(a, b):
        return sum(abs(p - q) for p, q in zip(a, b)) > COLOUR_DIFFERENCE

    def black_share(image):
        w, h = image.width(), image.height()
        black = sum(1 for y in range(0, h, 2) for x in range(0, w, 2) if sum(rgb(image, x, y)) < BLACK_LEVEL)
        return black / float(((w + 1) // 2) * ((h + 1) // 2))

    def middle_range(image):
        """The darkest and brightest pixels in the square of a quarter of the height around the centre."""
        cx, cy, half = image.width() // 2, image.height() // 2, image.height() // 8
        sums = [(sum(rgb(image, x, y)), rgb(image, x, y))
                for y in range(cy - half, cy + half + 1, 2) for x in range(cx - half, cx + half + 1, 2)]
        return min(sums)[1], max(sums)[1]

    def message(node):
        return str(node.getPersistentMessage() or "")

    def cooks_clean(node):
        text = message(node).lower()
        return "error" not in text and "fail" not in text

    def read_stage(to_usd):
        """Flattens the GeoToUSD to a fresh .usda through the probe writer and opens it. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "m419-%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to a GeoToUSD")
        param(probe, "filename").setValue(path)
        param(probe, "exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        require(os.path.isfile(path), "the probe writer wrote " + path)
        return Usd.Stage.Open(path)

    def mesh_points(stage):
        points = []
        for prim in stage.Traverse():
            mesh = UsdGeom.Mesh(prim)
            if mesh:
                points.extend(mesh.GetPointsAttr().Get() or [])
        return points

    def x_extent(points):
        xs = [p[0] for p in points]
        return (max(xs) - min(xs)) if xs else 0.0

    def voxels_reported(node):
        found = re.search(r"(\d+) active voxels", message(node))
        return int(found.group(1)) if found else 0

    def steps():
        section("SDF chain")
        require(viewer.connectInput(0, sdf_merge), "connect the Viewer to the SDF merge")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the stage (%r)" % (v.property("natronSceneError") if v else None,))
        v.activateWindow()
        v.setFocus()
        QTest.keyClick(v, Qt.Key_A)
        yield settle()

        ok = yield ("until", lambda: voxels_reported(sdf_a) > 0, POLL_TIMEOUT_S)
        report("NOTE VDBFromPolygons info %r" % (message(sdf_a),))
        check(ok, "VDBFromPolygons reports active voxels")
        for node in (sdf_a, sdf_b, union, smooth, reshape, sdf_mesh):
            check(cooks_clean(node), "%s cooks without an error (%r)" % (node.getPluginID(), message(node)))
        points = mesh_points(read_stage(sdf_usd))
        report("NOTE SDF chain mesh points %d, x extent %.3f" % (len(points), x_extent(points)))
        check(len(points) > 0, "the converted mesh has points (%d)" % len(points))
        check(x_extent(points) > 2 * SPHERE_RADIUS + 0.5 * SPHERE_SHIFT_X,
              "the union is wider along X than one sphere (%.3f)" % x_extent(points))
        shaded = save(v, "m419-sdf-chain")
        share = black_share(shaded)
        report("NOTE SDF chain view black share %.4f" % share)
        check(share < MAX_BLACK_SHARE, "the light shades the converted mesh: %.2f%% of the view is black" % (100 * share))

        section("VolumeWrangle")
        ok = yield ("until", lambda: voxels_reported(fog) > 0, POLL_TIMEOUT_S)
        report("NOTE fog VDBFromPolygons info %r" % (message(fog),))
        check(ok, "the fog VDBFromPolygons reports active voxels")
        raw_points = mesh_points(read_stage(raw_usd))
        wrangled_points = mesh_points(read_stage(wrangled_usd))
        report("NOTE fog mesh points: unwrangled %d, wrangled %d" % (len(raw_points), len(wrangled_points)))
        for node in (fog, wrangle, raw_mesh, wrangled_mesh):
            check(cooks_clean(node), "%s cooks without an error (%r)" % (node.getPluginID(), message(node)))
        check(len(raw_points) > 0, "the unwrangled fog makes a mesh with points (%d)" % len(raw_points))
        check(len(wrangled_points) > 0, "the wrangled fog still has active voxels: its mesh has points (%d)"
              % len(wrangled_points))
        check(sorted(map(tuple, wrangled_points)) != sorted(map(tuple, raw_points)),
              "the wrangled values differ from the input's: the meshes differ")

        viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield ("until", lambda: any(w.isVisible() for w in widgets_of("ViewerGL")), POLL_TIMEOUT_S)
        require(ok, "the image viewer is up")
        # Without scene lights Storm's default volume only absorbs, so the volume shows in the alpha.
        param(viewer, "displayChannels").set(DISPLAY_ALPHA)
        gl = [w for w in widgets_of("ViewerGL") if w.isVisible()][0]

        def volume_shown():
            shown = grab(gl)
            return differs(rgb(shown, shown.width() // 2, shown.height() // 2),
                           rgb(shown, shown.width() // 2 + shown.width() // 4, shown.height() // 2 + shown.height() // 3))

        ok = yield ("until", volume_shown, RENDER_TIMEOUT_S)
        report("NOTE the render %s the viewer within %.0f s" % ("reached" if ok else "did not reach", RENDER_TIMEOUT_S))
        yield ("sleep", SETTLE_MS)
        check(cooks_clean(render), "USDRender cooks without an error (%r)" % (message(render),))
        image = save(gl, "m419-volume-wrangle")
        mid = rgb(image, image.width() // 2, image.height() // 2)
        corner = rgb(image, image.width() // 2 + image.width() // 4, image.height() // 2 + image.height() // 3)
        report("NOTE render centre %r, off the volume %r" % (mid, corner))
        check(differs(mid, corner), "Storm draws the wrangled volume at the centre of the render")
        darkest, brightest = middle_range(image)
        report("NOTE render middle darkest %r, brightest %r" % (darkest, brightest))
        check(differs(darkest, brightest), "the noise shows: the alpha varies across the middle of the volume")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
