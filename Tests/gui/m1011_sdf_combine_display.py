"""Regression for the 3D viewer's display of SDF combines: after every kind of edit the drawn isosurface must be the
one VDB Convert makes of the same node. On a divergence it names the first stage between the grid and the screen where
the drawn isosurface goes wrong.

Graph: sphere A (GeoPrimitive, radius 1, at the origin) into VDBFromPolygons A; sphere B (radius 1) moved by a
GeoTransform to x = OFFSET into VDBFromPolygons B; three VDBCombines of A with B: SDF union, intersection and
difference. A VDBConvert to polygons, rewired to whichever node is checked, gives the reference picture.

The viewer meshes at adaptivity 0, as VDB Convert does, so the drawn point and polygon counts must equal those of
geoSdfToPolygons of the same grids exactly, and the bounds must agree.

Steps, each ending with the viewer idle on one node:
  initial_<node>        view each of from_polygons, union, intersection, difference in turn;
  union_move_b          view the union and, while it meshes, move sphere B;
  difference_voxel      view the difference and, while it meshes, change VDBFromPolygons A's voxel size;
  switch_operation      view the intersection and, while it meshes, switch its operation to union then difference;
  toggle                switch the viewer between the SDF nodes every TOGGLE_MS, ending on the union;
  toggle_edit           the same with sphere B moved back mid-way, ending on the difference;
  from_polygons, union, intersection, difference
                        with the intersection's operation restored, switch the viewer quickly between the nodes
                        several times, end on each node in turn and compare it again after idle.

After each step, once the viewer has stayed idle for STABLE_S, natronGeoSdfProbe is read: per isosurface, the grids,
the mesher's cached meshes, surfaceArrays() of them, the meshes last authored, the arrays the overlay prim serves and
the versions of them the renderer last read, and geoSdfToPolygons() of the same grids at the viewer's adaptivity. The
stages are checked in order, and the first that diverges is named on a DIVERGENCE line:
  grid             the reference mesh's bounds are not those of the CSG of the two spheres;
  mesher           a cached mesh is missing, inconsistent, or differs from the reference in point or polygon count or
                   bounds;
  surfaceArrays    the flattened arrays are inconsistent or differ from the cached meshes in size or bounds;
  overlay hand-off nothing is served, the served arrays are inconsistent or not byte-equal to surfaceArrays() of the
                   cached meshes, the meshes last authored are others, or the renderer's last reads of the points and
                   of the topology were of different versions of the arrays;
  only-Storm       all of that holds, but what the view draws covers other pixels than the VDBConvert polygons of
                   the same node do from the same camera.
A step with no divergence reports one. Exit status 0 only if no step diverged, so on a build that draws junk the
script fails.

Screenshots in $NATRON_GUI_TEST_OUT: m1011_<step>.png (screen), m1011_<step>_view.png (the SDF in the view) and
m1011_<step>_ref_view.png (the reference polygons in the view). The union, intersection and difference steps come
after all the edit steps, so m1011_<op>_view.png and m1011_<op>_ref_view.png are the pair to compare.
"""
import math
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
MESH_TIMEOUT_S = 120.0
MESHING_START_TIMEOUT_S = 10.0
PROBE_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
STABLE_S = 1.5
SETTLE_MS = 800
TOGGLE_MS = 120
TOGGLE_ROUNDS = 3
SPHERE = 3
SPHERE_DIVISIONS = 48
CONVERT_TO_POLYGONS = 0
SDF_UNION = 11
SDF_INTERSECTION = 12
SDF_DIFFERENCE = 13
OFFSET = 1.0
MOVED_OFFSET = 0.6
VOXEL_SIZE = 0.04
EDITED_VOXEL_SIZE = 0.03
# The polygon spheres sit inside the true ones by up to their tessellation's sagitta.
GRID_TOLERANCE = 0.08
MASK_LEVELS = 20
MASK_STRIDE = 4
MASK_MISMATCH = 0.08
BOUNDS_TOLERANCE = 1e-3

try:
    import NatronEngine
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of
    from view_pixels_util import CORNER_INSET, PATCH_RADIUS, grab, median

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    def sphere_source(x):
        node = make("GeoPrimitive", x, 0)
        param(node, "type").setValue(SPHERE)
        param(node, "sphereRadius").setValue(1.0)
        param(node, "sphereRows").setValue(SPHERE_DIVISIONS)
        param(node, "sphereColumns").setValue(SPHERE_DIVISIONS)
        return node

    def to_sdf(source, x, y):
        node = make("VDBFromPolygons", x, y)
        require(node.connectInput(0, source), "connect %s into %s" % (source.getScriptName(), node.getScriptName()))
        param(node, "voxelSize").setValue(VOXEL_SIZE)
        return node

    sphere_a = sphere_source(0)
    sphere_b = sphere_source(300)
    move_b = make("GeoTransform", 300, 120)
    require(move_b.connectInput(0, sphere_b), "connect sphere B into the GeoTransform")
    translate_b = param(move_b, "translate")
    translate_b.set(OFFSET, 0.0, 0.0)
    sdf_a = to_sdf(sphere_a, 0, 240)
    sdf_b = to_sdf(move_b, 300, 240)

    combines = {}
    for i, (label, op) in enumerate((("union", SDF_UNION), ("intersection", SDF_INTERSECTION),
                                     ("difference", SDF_DIFFERENCE))):
        node = make("VDBCombine", i * 200, 400)
        require(node.connectInput(0, sdf_a), "connect VDBFromPolygons A into the %s's A input" % label)
        require(node.connectInput(1, sdf_b), "connect VDBFromPolygons B into the %s's B input" % label)
        param(node, "operation").setValue(op)
        combines[label] = node

    ref = make("VDBConvert", 0, 560)
    param(ref, "convertTo").setValue(CONVERT_TO_POLYGONS)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(250, 700)

    state = {"offset": OFFSET, "voxel": VOXEL_SIZE,
             "ops": {"union": SDF_UNION, "intersection": SDF_INTERSECTION, "difference": SDF_DIFFERENCE}}
    ORDER = ("from_polygons", "union", "intersection", "difference")
    nodes = {"from_polygons": sdf_a}
    nodes.update(combines)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def poke():
        v = view()
        if v is not None:
            v.update()

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def up_to_date():
        return scene_drawn() and not prop("natronSceneOutOfDate")

    def sdf_idle(shown):
        """Whether the view is up to date with nothing pending, showing isosurfaces if shown and none otherwise."""
        poke()
        meshes = prop("natronGeoSdfMeshes") or 0
        return up_to_date() and (prop("natronGeoSdfPending") or 0) == 0 and (meshes > 0) == shown

    def stays(predicate):
        """A poll true once predicate has held for STABLE_S: the viewer reads as idle for a moment after an edit,
        before the node's new output reaches it."""
        since = [None]

        def poll():
            if not predicate():
                since[0] = None
                return False
            if since[0] is None:
                since[0] = time.time()
            return time.time() - since[0] >= STABLE_S

        return poll

    def meshing():
        poke()
        return (prop("natronGeoSdfPending") or 0) > 0

    def settle():
        poke()
        return ("sleep", SETTLE_MS)

    def connect_viewer(node):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getScriptName())

    def first_show(node):
        connect_viewer(node)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows %s (%r)" % (node.getScriptName(), v.property("natronSceneError") if v else None))
        v.activateWindow()
        v.setFocus()
        if v.property("natronSceneShowGrid"):
            QTest.keyClick(v, Qt.Key_G, Qt.ControlModifier)
        ok = yield ("until", lambda: view().property("natronSceneShowGrid") is False, POLL_TIMEOUT_S)
        require(ok, "Ctrl+G hides the grid")

    def wait_meshing(label):
        ok = yield ("until", meshing, MESHING_START_TIMEOUT_S)
        report("NOTE %s: meshing %s when the edit was made (pending %r)"
               % (label, "was running" if ok else "was not seen running", prop("natronGeoSdfPending")))

    probe_token = [0]

    def probe():
        probe_token[0] += 1
        token = probe_token[0]
        v = view()
        v.setProperty("natronGeoSdfProbeReference", True)
        v.setProperty("natronGeoSdfProbeRequest", token)

        def answered():
            poke()
            return prop("natronGeoSdfProbeToken") == token

        ok = yield ("until", answered, PROBE_TIMEOUT_S)
        return list(prop("natronGeoSdfProbe") or []) if ok else None

    def expected_bounds(label):
        d = state["offset"]
        if label == "from_polygons":
            return [-1.0, -1.0, -1.0, 1.0, 1.0, 1.0]
        op = state["ops"][label]
        if op == SDF_UNION:
            return [min(-1.0, d - 1.0), -1.0, -1.0, max(1.0, d + 1.0), 1.0, 1.0]
        if op == SDF_INTERSECTION:
            r = math.sqrt(max(0.0, 1.0 - d * d / 4.0))
            return [d - 1.0, -r, -r, 1.0, r, r]
        return [-1.0, -1.0, -1.0, d / 2.0, 1.0, 1.0]

    def bounds_apart(a, b):
        if not a or not b:
            return float("inf")
        return max(abs(x - y) for x, y in zip(a, b))

    def fmt(b):
        return "[%s]" % ", ".join("%.3f" % x for x in b) if b else "none"

    def inconsistent(arrays, label):
        problems = []
        if arrays["badIndices"]:
            problems.append("%s: %d indices outside its %d points" % (label, arrays["badIndices"], arrays["points"]))
        if arrays["badFaces"]:
            problems.append("%s: %d faces of fewer than 3 vertices" % (label, arrays["badFaces"]))
        if arrays["countSum"] != arrays["indices"]:
            problems.append("%s: face counts sum to %d for %d indices" % (label, arrays["countSum"], arrays["indices"]))
        if arrays["normals"] != arrays["points"]:
            problems.append("%s: %d normals for %d points" % (label, arrays["normals"], arrays["points"]))
        if not arrays["faces"]:
            problems.append("%s: no faces" % label)
        return problems

    def same_digests(a, b):
        return all(a[k] == b[k] for k in ("pointsDigest", "countsDigest", "indicesDigest"))

    def staged_problems(label, entry):
        """The problems found at each stage, in pipeline order."""
        voxel = entry["voxelSize"] or state["voxel"]
        mesher, flat, authored, served = entry["mesher"], entry["surfaceArrays"], entry["authored"], entry["servedArrays"]
        stages = []

        grid = []
        if entry["grids"] != 1:
            grid.append("%d level-set grids on the volume, meshed into one surface, expected 1" % entry["grids"])
        if not entry["referenceMeshed"]:
            grid.append("geoSdfToPolygons failed: %s" % entry["referenceError"])
        else:
            want = expected_bounds(label)
            apart = bounds_apart(entry["referenceBounds"], want)
            if apart > 2 * voxel + GRID_TOLERANCE:
                grid.append("reference bounds %s, expected %s (%.3f apart)"
                            % (fmt(entry["referenceBounds"]), fmt(want), apart))
        stages.append(("grid", grid))

        mesh = []
        if not entry["ready"] or not entry["cached"]:
            mesh.append("mesh not ready (ready %r, cached %r)" % (entry["ready"], entry["cached"]))
        else:
            mesh.extend(inconsistent(mesher, "cached mesh"))
            if entry["referenceMeshed"]:
                if (mesher["points"], mesher["faces"]) != (entry["referencePoints"], entry["referencePolygons"]):
                    mesh.append("cached mesh has %d points and %d faces, geoSdfToPolygons %d and %d"
                                % (mesher["points"], mesher["faces"], entry["referencePoints"],
                                   entry["referencePolygons"]))
                apart = bounds_apart(mesher["bounds"], entry["referenceBounds"])
                if apart > BOUNDS_TOLERANCE:
                    mesh.append("cached mesh bounds %s, geoSdfToPolygons %s"
                                % (fmt(mesher["bounds"]), fmt(entry["referenceBounds"])))
        stages.append(("mesher", mesh))

        arrays = inconsistent(flat, "surfaceArrays")
        if (flat["points"], flat["faces"], flat["indices"]) != (mesher["points"], mesher["faces"], mesher["indices"]):
            arrays.append("surfaceArrays has %d/%d/%d points/faces/indices, the cached meshes %d/%d/%d"
                          % (flat["points"], flat["faces"], flat["indices"], mesher["points"], mesher["faces"],
                             mesher["indices"]))
        if bounds_apart(flat["bounds"], mesher["bounds"]) > 1e-5:
            arrays.append("surfaceArrays bounds %s, cached meshes %s" % (fmt(flat["bounds"]), fmt(mesher["bounds"])))
        stages.append(("surfaceArrays", arrays))

        hand = []
        if not entry["served"]:
            hand.append("no isosurface prim is served")
        else:
            hand.extend(inconsistent(served, "served prim"))
            if not same_digests(served, flat):
                hand.append("served arrays (%d points, %d faces, %d indices) are not those of the cached meshes "
                            "(%d, %d, %d)" % (served["points"], served["faces"], served["indices"], flat["points"],
                                              flat["faces"], flat["indices"]))
            if entry["referenceMeshed"]:
                if (served["points"], served["faces"]) != (entry["referencePoints"], entry["referencePolygons"]):
                    hand.append("the viewer draws %d points and %d polygons, VDB Convert makes %d and %d"
                                % (served["points"], served["faces"], entry["referencePoints"],
                                   entry["referencePolygons"]))
                if bounds_apart(flat["bounds"], entry["referenceBounds"]) > BOUNDS_TOLERANCE:
                    hand.append("the viewer draws bounds %s, VDB Convert makes %s"
                                % (fmt(flat["bounds"]), fmt(entry["referenceBounds"])))
            if not same_digests(authored, flat):
                hand.append("the meshes last authored (%d points, %d faces) are not the cached ones"
                            % (authored["points"], authored["faces"]))
            version = entry["servedVersion"]
            points_read, topology_read = entry["pointsReadVersion"], entry["topologyReadVersion"]
            if version and (points_read or topology_read) and not (points_read == topology_read == version):
                hand.append("the renderer last read points of version %d and topology of version %d of %d"
                            % (points_read, topology_read, version))
        stages.append(("overlay hand-off", hand))
        return stages

    def coverage(image):
        """The sampled pixels of the inner part of image that differ from the background at their row's right end
        by more than MASK_LEVELS in some channel."""
        w, h = image.width(), image.height()
        drawn = set()
        for y in range(h // 10, h - h // 10, MASK_STRIDE):
            background = median(image, w - CORNER_INSET - PATCH_RADIUS, y)
            for x in range(w // 10, w - w // 10, MASK_STRIDE):
                c = image.pixel(x, y)
                rgb = ((c >> 16) & 255, (c >> 8) & 255, c & 255)
                if max(abs(a - b) for a, b in zip(rgb, background)) > MASK_LEVELS:
                    drawn.add((x, y))
        return drawn

    def save(name):
        shot(name + ".png")
        image = grab(view())
        path = os.path.join(OUT, name + "_view.png")
        image.save(path)
        report("SHOT " + path)
        return image

    def verify(step, label):
        node = nodes[label]
        section(step)
        ok = yield ("until", stays(lambda: sdf_idle(True)), MESH_TIMEOUT_S)
        report("NOTE %s: meshes %r, pending %r, stale work %r" % (step, prop("natronGeoSdfMeshes"),
                                                                  prop("natronGeoSdfPending"),
                                                                  prop("natronSceneStaleWork")))
        if not ok:
            save("m1011_" + step)
            report("DIVERGENCE %s on %s: mesher (the viewer never went idle with an isosurface shown)" % (step, label))
            check(False, "the viewer goes idle with %s's isosurface shown" % label)
            return
        yield settle()
        yield settle()
        sdf_image = save("m1011_" + step)
        entries = yield from probe()
        if entries is None:
            report("DIVERGENCE %s on %s: overlay hand-off (no probe of the isosurfaces came back)" % (step, label))
            check(False, "the isosurface probe answers")
            return
        report("NOTE %s probe: %r" % (step, entries))
        first = None
        if len(entries) != 1:
            first = ("grid", ["%d volumes shown as isosurfaces, expected 1" % len(entries)])
        else:
            for stage, problems in staged_problems(label, entries[0]):
                for p in problems:
                    report("NOTE %s %s: %s" % (step, stage, p))
                if problems and first is None:
                    first = (stage, problems)

        ref.disconnectInput(0)
        require(ref.connectInput(0, node), "connect %s into the reference VDBConvert" % label)
        connect_viewer(ref)
        yield settle()
        ref_ok = yield ("until", stays(lambda: sdf_idle(False)), POLL_TIMEOUT_S)
        check(ref_ok, "the viewer shows the reference polygons of %s" % label)
        yield settle()
        ref_image = grab(view())
        path = os.path.join(OUT, "m1011_%s_ref_view.png" % step)
        ref_image.save(path)
        report("SHOT " + path)
        drawn, wanted = coverage(sdf_image), coverage(ref_image)
        mismatch = len(drawn ^ wanted) / float(max(1, len(drawn | wanted)))
        report("NOTE %s: the SDF covers %d sampled pixels, the reference %d; %.3f of their union differs"
               % (step, len(drawn), len(wanted), mismatch))
        if first is None and ref_ok and mismatch > MASK_MISMATCH:
            first = ("only-Storm", ["served arrays consistent, but %.3f of the drawn pixels differ from the reference"
                                    % mismatch])

        if first is None:
            report("DIVERGENCE %s on %s: none" % (step, label))
        else:
            report("DIVERGENCE %s on %s: %s (%s)" % (step, label, first[0], "; ".join(first[1])))
        check(first is None, "%s's isosurface matches at every stage%s"
              % (label, "" if first is None else ", first divergence: " + first[0]))

    def view_node(label):
        connect_viewer(nodes[label])

    def toggle_rounds(edit_after_first=False):
        for i in range(TOGGLE_ROUNDS):
            for label in ORDER:
                view_node(label)
                yield ("sleep", TOGGLE_MS)
            if edit_after_first and i == 0:
                translate_b.set(OFFSET, 0.0, 0.0)
                state["offset"] = OFFSET

    def steps():
        yield from first_show(sdf_a)
        yield from verify("initial_from_polygons", "from_polygons")

        view_node("union")
        ok = yield ("until", stays(lambda: sdf_idle(True)), MESH_TIMEOUT_S)
        if ok:
            QTest.keyClick(view(), Qt.Key_A)
            yield settle()
        yield from verify("initial_union", "union")

        for label in ("intersection", "difference"):
            view_node(label)
            yield from verify("initial_" + label, label)

        view_node("union")
        yield from wait_meshing("union_move_b")
        translate_b.set(MOVED_OFFSET, 0.0, 0.0)
        state["offset"] = MOVED_OFFSET
        yield from verify("union_move_b", "union")

        view_node("difference")
        yield from wait_meshing("difference_voxel")
        param(sdf_a, "voxelSize").setValue(EDITED_VOXEL_SIZE)
        state["voxel"] = EDITED_VOXEL_SIZE
        yield from verify("difference_voxel", "difference")

        view_node("intersection")
        yield from wait_meshing("switch_operation")
        operation = param(combines["intersection"], "operation")
        operation.setValue(SDF_UNION)
        yield ("sleep", TOGGLE_MS)
        operation.setValue(SDF_DIFFERENCE)
        state["ops"]["intersection"] = SDF_DIFFERENCE
        yield from verify("switch_operation", "intersection")

        yield from toggle_rounds()
        view_node("union")
        yield from verify("toggle", "union")

        yield from toggle_rounds(edit_after_first=True)
        view_node("difference")
        yield from verify("toggle_edit", "difference")

        operation.setValue(SDF_INTERSECTION)
        state["ops"]["intersection"] = SDF_INTERSECTION
        for label in ORDER:
            yield from toggle_rounds()
            view_node(label)
            yield from verify(label, label)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
