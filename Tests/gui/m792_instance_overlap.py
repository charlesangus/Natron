"""USDInstanceOverlap thinning a dense scatter of rocks, checked on what the 3D viewer draws.

Graph: USDRead of a generated scene (/World/ground, a dark plane in the z = 0 plane, and
/World/rocks, a point instancer of 300 orange rocks of two prototypes, a flattened box and a
flattened sphere, scattered with random positions, turns about Z and scales on that plane) into
Viewer1; later a USDInstanceOverlap between them in Remove mode with a Padding. The camera looks
straight at the z = 0 plane, so the view is a top-down view of the scatter. Guides and the grid
are hidden and the view draws unshaded, so orange on screen is a rock.

Checks:
  - before: the input has many overlapping instance pairs and the rocks drawn form far fewer
    separate blobs than there are instances;
  - after: the node shows no error; the flattened output has fewer instances, all from the input,
    and no two of them closer than the Padding by a box test done here; the view draws fewer rock
    pixels, and its blobs are more numerous and close to one per kept instance; the camera is
    where it was;
  - Push mode with the ground as Collision Pattern: the flattened output keeps every instance,
    leaves them all on the ground plane, moves some and has far fewer overlapping pairs than the
    input; the view draws more blobs than the input's.

The boxes are tested in the plane: every rock is turned about Z only and centred on z = 0, so two
rocks overlap exactly when their rectangles in the plane do.

Screenshots m792_instance_overlap_before.png and m792_instance_overlap_after.png are the same
crop of the viewport under the same camera. Run through Tests/gui/run-gui-test.sh. Screenshots
and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if
every check passed.
"""
import math
import os
import random
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
VIEWER_NAVIGATION_PRESET = 0
INSTANCE_COUNT = 300
FIELD_HALF_WIDTH = 15.0
GROUND_HALF_WIDTH = 17.5
PADDING = 0.3
SCAN_STEP = 3
MODE_REMOVE = 0
MODE_PUSH = 1
LEFTOVER_KEEP = 1
PUSH_ITERATIONS = 60
INSTANCER = "/World/rocks"
GROUND = "/World/ground"
# Half extents of each prototype's bounding box before the instance scale.
PROTOTYPE_HALF = [(0.8, 0.45), (0.55, 0.55)]
EPSILON = 1e-4

try:
    import NatronEngine
    from pxr import Gf, Sdf, Usd, UsdGeom, Vt
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import (OUT, check, finish, node_error, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

    CTRL, SHIFT = Qt.ControlModifier, Qt.ShiftModifier

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(VIEWER_NAVIGATION_PRESET)

    rng = random.Random(792)
    rocks = []
    for _ in range(INSTANCE_COUNT):
        rocks.append((rng.uniform(-FIELD_HALF_WIDTH, FIELD_HALF_WIDTH), rng.uniform(-FIELD_HALF_WIDTH, FIELD_HALF_WIDTH),
                      rng.uniform(0.0, 2.0 * math.pi), rng.uniform(0.8, 1.5), rng.uniform(0.8, 1.5), rng.randrange(2)))

    fixture_dir = os.path.realpath(os.path.join(OUT, "m792_instance_overlap"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "scattered_rocks.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    ground = UsdGeom.Mesh.Define(stage, GROUND)
    h = GROUND_HALF_WIDTH
    ground.CreatePointsAttr(Vt.Vec3fArray([Gf.Vec3f(-h, -h, 0), Gf.Vec3f(h, -h, 0), Gf.Vec3f(h, h, 0), Gf.Vec3f(-h, h, 0)]))
    ground.CreateFaceVertexCountsAttr(Vt.IntArray([4]))
    ground.CreateFaceVertexIndicesAttr(Vt.IntArray([0, 1, 2, 3]))
    ground.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.12, 0.14, 0.18)]))
    ground.CreateDoubleSidedAttr(True)
    instancer = UsdGeom.PointInstancer.Define(stage, INSTANCER)
    orange = Vt.Vec3fArray([Gf.Vec3f(0.9, 0.45, 0.1)])
    box = UsdGeom.Cube.Define(stage, INSTANCER + "/Protos/box")
    box.CreateSizeAttr(1.0)
    box.AddScaleOp().Set(Gf.Vec3f(2 * PROTOTYPE_HALF[0][0], 2 * PROTOTYPE_HALF[0][1], 0.6))
    box.CreateDisplayColorAttr(orange)
    ball = UsdGeom.Sphere.Define(stage, INSTANCER + "/Protos/ball")
    ball.CreateRadiusAttr(0.5)
    ball.AddScaleOp().Set(Gf.Vec3f(2 * PROTOTYPE_HALF[1][0], 2 * PROTOTYPE_HALF[1][1], 0.5))
    ball.CreateDisplayColorAttr(orange)
    instancer.CreatePrototypesRel().SetTargets([Sdf.Path(INSTANCER + "/Protos/box"), Sdf.Path(INSTANCER + "/Protos/ball")])
    instancer.CreateProtoIndicesAttr(Vt.IntArray([r[5] for r in rocks]))
    instancer.CreateIdsAttr(Vt.Int64Array(list(range(INSTANCE_COUNT))))
    instancer.CreatePositionsAttr(Vt.Vec3fArray([Gf.Vec3f(r[0], r[1], 0.0) for r in rocks]))
    instancer.CreateOrientationsAttr(Vt.QuathArray([Gf.Quath(math.cos(r[2] / 2), Gf.Vec3h(0, 0, math.sin(r[2] / 2))) for r in rocks]))
    instancer.CreateScalesAttr(Vt.Vec3fArray([Gf.Vec3f(r[3], r[4], 1.0) for r in rocks]))
    stage.GetRootLayer().Save()
    stage = None

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    viewer.setPosition(0, 450)

    # Kept for the whole run: a child wrapper dies with a temporary parent wrapper.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    probe = app.createNode("USDWrite")
    require(probe is not None, "create the probe USDWrite", plugin_problem("USDWrite"))
    probe.getParam("exportMode").setValue(2)
    probe.setPosition(300, 300)
    probe_count = [0]

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def free_camera():
        v = view()
        value = v.property("natronSceneFreeCamera") if v is not None else None
        return [round(float(x), 6) for x in value] if value else None

    def key(v, k, modifiers=Qt.NoModifier):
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

    def is_rock(c):
        return c.red() > 170 and 70 < c.green() < 170 and c.blue() < 70

    def rock_mask(image):
        """The rock pixels of image on a grid SCAN_STEP pixels apart, as rows of booleans."""
        if image is None:
            return []
        return [[is_rock(image.pixelColor(x, y)) for x in range(0, image.width(), SCAN_STEP)]
                for y in range(0, image.height(), SCAN_STEP)]

    def rock_pixels(mask):
        return sum(sum(1 for c in row if c) for row in mask)

    def blobs(mask):
        """The number of 4-connected groups of rock pixels in mask."""
        seen = set()
        count = 0
        for y, row in enumerate(mask):
            for x, c in enumerate(row):
                if not c or (x, y) in seen:
                    continue
                count += 1
                seen.add((x, y))
                todo = [(x, y)]
                while todo:
                    cx, cy = todo.pop()
                    for nx, ny in ((cx + 1, cy), (cx - 1, cy), (cx, cy + 1), (cx, cy - 1)):
                        if 0 <= ny < len(mask) and 0 <= nx < len(mask[ny]) and mask[ny][nx] and (nx, ny) not in seen:
                            seen.add((nx, ny))
                            todo.append((nx, ny))
        return count

    def save_view(name, image):
        path = os.path.join(OUT, name)
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)

    def read_stage(source):
        """Flattens source to a fresh .usda with the probe writer and opens it with pxr."""
        probe_count[0] += 1
        path = os.path.join(fixture_dir, "probe%d.usda" % probe_count[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def read_instances(flat):
        """The instances of INSTANCER in flat as (id, x, y, z, turn, scale x, scale y, prototype)."""
        prim = flat.GetPrimAtPath(INSTANCER) if flat is not None else None
        if not prim:
            return None
        pi = UsdGeom.PointInstancer(prim)

        def value(attr):
            v = attr.Get()
            return v if v is not None else attr.Get(1)

        positions = value(pi.GetPositionsAttr())
        orientations = value(pi.GetOrientationsAttr())
        scales = value(pi.GetScalesAttr())
        indices = value(pi.GetProtoIndicesAttr())
        ids = value(pi.GetIdsAttr())
        if positions is None or orientations is None or scales is None or indices is None or ids is None:
            return None
        out = []
        for i in range(len(positions)):
            q = orientations[i]
            turn = 2.0 * math.atan2(q.GetImaginary()[2], q.GetReal())
            out.append((int(ids[i]), positions[i][0], positions[i][1], positions[i][2], turn, scales[i][0], scales[i][1],
                        int(indices[i])))
        return out

    def rectangle(inst):
        half = PROTOTYPE_HALF[inst[7]]
        return (inst[1], inst[2], inst[4], half[0] * inst[5], half[1] * inst[6])

    def gap_between(a, b):
        """How far apart the rectangles of instances a and b are along their best separating axis;
        negative when they overlap."""
        ra, rb = rectangle(a), rectangle(b)
        best = -1e9
        for turn in (ra[2], rb[2]):
            for axis in ((math.cos(turn), math.sin(turn)), (-math.sin(turn), math.cos(turn))):
                def reach(r):
                    c, s = math.cos(r[2]), math.sin(r[2])
                    return (abs(axis[0] * c + axis[1] * s) * r[3] + abs(-axis[0] * s + axis[1] * c) * r[4])
                distance = abs((ra[0] - rb[0]) * axis[0] + (ra[1] - rb[1]) * axis[1])
                best = max(best, distance - reach(ra) - reach(rb))
        return best

    def pairs_closer_than(instances, limit):
        count = 0
        for i in range(len(instances)):
            for j in range(i + 1, len(instances)):
                if gap_between(instances[i], instances[j]) < limit:
                    count += 1
        return count

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        key(v, Qt.Key_G, CTRL | SHIFT)
        key(v, Qt.Key_G, CTRL)
        key(v, Qt.Key_6, CTRL)
        key(v, Qt.Key_A)
        # Frame All is computed off the main thread and moves the camera whenever it lands.
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "Frame All is applied (%r)" % (v.property("natronSceneFreeCamera"),))
        yield ("sleep", SETTLE_MS)
        require(v.property("natronSceneDrawMode") == "unshaded",
                "Ctrl+6 draws unshaded (%r)" % v.property("natronSceneDrawMode"))

        section("before")
        start = read_instances(read_stage(usd))
        require(start is not None and len(start) == INSTANCE_COUNT, "the input scene has %d instances (%r)"
                % (INSTANCE_COUNT, None if start is None else len(start)))
        input_overlaps = pairs_closer_than(start, 0.0)
        check(input_overlaps >= INSTANCE_COUNT // 2, "many instance pairs of the input overlap (%d pairs)" % input_overlaps)

        ok = yield ("until", lambda: scene_drawn() and rock_pixels(rock_mask(crop())) > 200, POLL_TIMEOUT_S)
        require(ok, "the rocks are drawn")
        yield ("sleep", SETTLE_MS)
        camera = free_camera()
        before_image = crop()
        before_mask = rock_mask(before_image)
        before_pixels = rock_pixels(before_mask)
        before_blobs = blobs(before_mask)
        check(before_blobs < INSTANCE_COUNT // 3, "the drawn rocks run together into %d blobs, well below the %d instances"
              % (before_blobs, INSTANCE_COUNT))
        save_view("m792_instance_overlap_before.png", before_image)

        section("remove")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        overlap = app.createNode("USDInstanceOverlap", -1, None, props)
        require(overlap is not None, "create USDInstanceOverlap", plugin_problem("USDInstanceOverlap"))
        overlap.setPosition(0, 225)
        instancer_knob = overlap.getParam("instancer")
        mode = overlap.getParam("mode")
        padding = overlap.getParam("padding")
        collision = overlap.getParam("collisionPattern")
        require(all(k is not None for k in (instancer_knob, mode, padding, collision)),
                "USDInstanceOverlap has the instancer, mode, padding and collisionPattern parameters")
        instancer_knob.setValue(INSTANCER)
        mode.setValue(MODE_REMOVE)
        padding.setValue(PADDING)
        require(overlap.connectInput(0, usd), "connect the USDInstanceOverlap to the USDRead")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, overlap), "connect the Viewer to the USDInstanceOverlap")

        def thinned():
            return scene_drawn() and 0 < rock_pixels(rock_mask(crop())) < 0.9 * before_pixels
        ok = yield ("until", thinned, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        after_image = crop()
        after_mask = rock_mask(after_image)
        after_pixels = rock_pixels(after_mask)
        after_blobs = blobs(after_mask)
        check(ok, "the view draws fewer rock pixels (%d, from %d)" % (after_pixels, before_pixels))
        check(node_error(overlap) == "", "USDInstanceOverlap shows no error or warning (%r)" % node_error(overlap))
        check(free_camera() == camera, "the camera is where it was (%r, then %r)" % (camera, free_camera()))
        save_view("m792_instance_overlap_after.png", after_image)
        shot("m792_instance_overlap_window.png")

        section("stage")
        kept = read_instances(read_stage(overlap))
        require(kept is not None, "the probe writer flattened the thinned scene")
        check(0 < len(kept) < INSTANCE_COUNT, "fewer instances remain (%d of %d)" % (len(kept), INSTANCE_COUNT))
        by_id = dict((i[0], i) for i in start)
        check(all(k[0] in by_id and k[7] == by_id[k[0]][7] and all(abs(x - y) < 1e-4 for x, y in zip(k[1:7], by_id[k[0]][1:7]))
                  for k in kept), "every kept instance is an unchanged instance of the input")
        remaining = pairs_closer_than(kept, PADDING - EPSILON)
        check(remaining == 0, "no two kept instances are closer than the Padding %.2f (%d pairs)" % (PADDING, remaining))

        section("after")
        # Blobs cannot outnumber the kept instances, so the gain is bounded by how many Remove keeps.
        check(after_blobs > before_blobs * 1.25, "the drawn rocks fall apart into clearly more blobs (%d, from %d)"
              % (after_blobs, before_blobs))
        check(after_blobs >= 0.7 * len(kept), "the view draws about one blob for each of the %d kept instances (%d blobs)"
              % (len(kept), after_blobs))

        section("push")
        mode.setValue(MODE_PUSH)
        overlap.getParam("iterations").setValue(PUSH_ITERATIONS)
        overlap.getParam("leftoverAction").setValue(LEFTOVER_KEEP)
        collision.setValue(GROUND)

        def pushed():
            return scene_drawn() and rock_pixels(rock_mask(crop())) > after_pixels * 1.2
        ok = yield ("until", pushed, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        push_image = crop()
        push_blobs = blobs(rock_mask(push_image))
        check(ok, "the view draws the pushed rocks, with more rock pixels than the removed scatter (%d)"
              % rock_pixels(rock_mask(push_image)))
        check(push_blobs > before_blobs, "the pushed rocks form more blobs than the input's %d (%d)" % (before_blobs, push_blobs))
        check(node_error(overlap) == "", "Push shows no error or warning (%r)" % node_error(overlap))
        save_view("m792_instance_overlap_push.png", push_image)
        moved = read_instances(read_stage(overlap))
        require(moved is not None, "the probe writer flattened the pushed scene")
        check(len(moved) == INSTANCE_COUNT, "Push keeps every instance (%d)" % len(moved))
        check(all(abs(m[3]) < 1e-3 for m in moved), "every pushed instance stays on the ground plane (largest z %.5f)"
              % max(abs(m[3]) for m in moved))
        displaced = sum(1 for m in moved if abs(m[1] - by_id[m[0]][1]) + abs(m[2] - by_id[m[0]][2]) > 1e-3)
        check(displaced > 0, "Push moved instances (%d)" % displaced)
        left = pairs_closer_than(moved, 0.0)
        check(left < input_overlaps * 0.25, "Push leaves far fewer overlapping pairs (%d, from %d)" % (left, input_overlaps))

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
