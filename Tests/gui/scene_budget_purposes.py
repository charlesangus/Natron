"""The 3D viewer's polygon budget counts exactly the purposes Storm draws, on a small forest.

Graph: USDRead of a generated stage into Viewer1, drawn Geometry under Storm, counting the whole
scene. The stage is a PointInstancer of 40 trees of two prototypes, each a proxy-purpose Proxy of 48
quads and a render-purpose Render (whose proxyPrim is the Proxy) holding Branches and Leaves of some
two thousand triangles; a default-purpose Terrain; a guide-purpose Guide; a render-purpose RenderOnly
with no proxy; and a render-purpose Mixed holding a guide-purpose GuideChild, an unauthored Plain and a default-purpose DefaultChild.

natronSceneBudget publishes the applied budget (counted, drawn, limit, and the demoted, culled and
fractioned units while natronSceneRecordBudget is set, an instance as "instancer[index]");
natronSceneStormCounts publishes Storm's itemsDrawn and totalItemCount after each frame then. The
script computes with pxr the faces each gprim draws, resolving purpose as Hydra does (a prim's own
authored purpose, else its nearest ancestor's, else default), and checks:
  - under the default limit, with every purpose shown (the view starts with proxy alone), Storm
    draws one item per standalone gprim shown and one per tree per prototype gprim shown;
  - for each combination of proxy, render and guide, once the budget is solved under a limit of
    half what is shown: the budget counts the faces of the shown purposes; its drawn faces equal
    those of the gprims and instances its mask leaves; at most the limit is drawn; and Storm's
    itemsDrawn is the item count of what the mask leaves;
  - with every purpose shown, the budget's count is not the purpose-blind count of the proxies and
    the terrain alone.

Screenshots: scene-budget-purposes-all, scene-budget-purposes-proxy.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import itertools
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
STORM_ID = "HdStormRendererPlugin"
GEOMETRY = 3
DEFAULT_LIMIT = 20000000
INSTANCES = 40
ROW = 8
SPACING = 3.0
FOREST = "/World/Forest"
# Per prototype: (name, Branches cells across, down; Leaves cells across, down), two triangles a cell.
PROTOTYPES = [("TreeA", 20, 20, 20, 30), ("TreeB", 10, 20, 20, 30)]
PROXY_CELLS = (6, 8)

try:
    from PySide6.QtGui import QAction
    from pxr import Gf, Sdf, Usd, UsdGeom, Vt

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    _held = []

    def grid(stage, path, across, down, width, height, triangles=False, purpose=None, offset=(0.0, 0.0, 0.0), flat=False):
        """A mesh of across x down cells, in the XY plane standing on its base or, flat, in the XZ plane."""
        mesh = UsdGeom.Mesh.Define(stage, path)
        points = []
        for j in range(down + 1):
            for i in range(across + 1):
                u = -0.5 * width + width * i / across
                v = height * j / down
                if flat:
                    points.append(Gf.Vec3f(u + offset[0], offset[1], -0.5 * height + v + offset[2]))
                else:
                    points.append(Gf.Vec3f(u + offset[0], v + offset[1], offset[2]))
        counts = []
        indices = []
        for j in range(down):
            for i in range(across):
                a = j * (across + 1) + i
                b, c, d = a + 1, a + across + 2, a + across + 1
                if triangles:
                    counts.extend([3, 3])
                    indices.extend([a, b, c, a, c, d])
                else:
                    counts.append(4)
                    indices.extend([a, b, c, d])
        mesh.CreatePointsAttr(Vt.Vec3fArray(points))
        mesh.CreateFaceVertexCountsAttr(Vt.IntArray(counts))
        mesh.CreateFaceVertexIndicesAttr(Vt.IntArray(indices))
        mesh.CreateExtentAttr(UsdGeom.Boundable.ComputeExtentFromPlugins(mesh, Usd.TimeCode.Default()))
        if purpose is not None:
            mesh.CreatePurposeAttr(purpose)
        return mesh

    fixture_dir = os.path.realpath(os.path.join(OUT, "scene_budget_purposes"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "purposes_forest.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    rows = (INSTANCES + ROW - 1) // ROW
    extent_x = ROW * SPACING
    extent_z = rows * SPACING
    grid(stage, "/World/Terrain", 16, 16, extent_x + SPACING, extent_z + SPACING, flat=True,
         offset=(0.5 * (ROW - 1) * SPACING, 0.0, -0.5 * (rows - 1) * SPACING))
    grid(stage, "/World/Guide", 10, 10, 2.0, 2.0, purpose=UsdGeom.Tokens.guide, offset=(-4.0, 0.0, 0.0))
    grid(stage, "/World/RenderOnly", 20, 20, 2.0, 2.0, purpose=UsdGeom.Tokens.render, offset=(-4.0, 0.0, -4.0))
    mixed = UsdGeom.Xform.Define(stage, "/World/Mixed")
    mixed.CreatePurposeAttr(UsdGeom.Tokens.render)
    grid(stage, "/World/Mixed/GuideChild", 6, 6, 2.0, 2.0, purpose=UsdGeom.Tokens.guide, offset=(-4.0, 0.0, -8.0))
    grid(stage, "/World/Mixed/Plain", 8, 8, 2.0, 2.0, offset=(-7.0, 0.0, -8.0))
    grid(stage, "/World/Mixed/DefaultChild", 5, 5, 2.0, 2.0, purpose=UsdGeom.Tokens.default_, offset=(-10.0, 0.0, -8.0))
    instancer = UsdGeom.PointInstancer.Define(stage, FOREST)
    UsdGeom.Scope.Define(stage, FOREST + "/Protos")
    prototype_paths = []
    for name, branch_x, branch_y, leaf_x, leaf_y in PROTOTYPES:
        root = FOREST + "/Protos/" + name
        UsdGeom.Xform.Define(stage, root)
        proxy = grid(stage, root + "/Proxy", PROXY_CELLS[0], PROXY_CELLS[1], 1.0, 2.0, purpose=UsdGeom.Tokens.proxy)
        render = UsdGeom.Xform.Define(stage, root + "/Render")
        render.CreatePurposeAttr(UsdGeom.Tokens.render)
        render.CreateProxyPrimRel().SetTargets([proxy.GetPath()])
        grid(stage, root + "/Render/Branches", branch_x, branch_y, 0.4, 2.0, triangles=True)
        grid(stage, root + "/Render/Leaves", leaf_x, leaf_y, 1.2, 1.6, triangles=True, offset=(0.0, 0.4, 0.0))
        prototype_paths.append(Sdf.Path(root))
    instancer.CreatePrototypesRel().SetTargets(prototype_paths)
    instancer.CreateProtoIndicesAttr(Vt.IntArray([k % len(PROTOTYPES) for k in range(INSTANCES)]))
    instancer.CreatePositionsAttr(Vt.Vec3fArray([Gf.Vec3f((k % ROW) * SPACING, 0.0, -(k // ROW) * SPACING)
                                                 for k in range(INSTANCES)]))
    stage.GetRootLayer().Save()

    def hydra_purpose(prim):
        """The purpose Hydra draws prim under: its own authored one, else its nearest ancestor's. This
        differs from UsdGeomImageable.ComputePurpose(), where an ancestor's authored purpose wins."""
        at = prim
        while at and not at.IsPseudoRoot():
            attribute = UsdGeom.Imageable(at).GetPurposeAttr()
            if attribute and attribute.HasAuthoredValue():
                return attribute.Get()
            at = at.GetParent()
        return UsdGeom.Tokens.default_

    def meshes_under(root):
        """(path, purpose, faces) of every mesh at or below root, in Hydra's purposes."""
        found = []
        for prim in Usd.PrimRange(root):
            if prim.IsA(UsdGeom.Mesh):
                found.append((str(prim.GetPath()), hydra_purpose(prim), len(UsdGeom.Mesh(prim).GetFaceVertexCountsAttr().Get())))
        return found

    proto_indices = list(instancer.GetProtoIndicesAttr().Get())
    PROTOTYPE_MESHES = [meshes_under(stage.GetPrimAtPath(p)) for p in prototype_paths]
    STANDALONE = [m for m in meshes_under(stage.GetPrimAtPath("/World")) if not m[0].startswith(FOREST + "/")]
    stage = None

    def shown(purpose, purposes):
        proxy, render, guide = purposes
        return {UsdGeom.Tokens.default_: True, UsdGeom.Tokens.proxy: proxy, UsdGeom.Tokens.render: render,
                UsdGeom.Tokens.guide: guide}.get(purpose, False)

    def prototype_faces(purposes):
        return [sum(f for _, p, f in meshes if shown(p, purposes)) for meshes in PROTOTYPE_MESHES]

    def prototype_items(purposes):
        return [sum(1 for _, p, _ in meshes if shown(p, purposes)) for meshes in PROTOTYPE_MESHES]

    def standalone_shown(purposes):
        return [(path, faces) for path, p, faces in STANDALONE if shown(p, purposes)]

    def total_faces(purposes):
        per = prototype_faces(purposes)
        return sum(f for _, f in standalone_shown(purposes)) + sum(per[i] for i in proto_indices)

    def largest_unit(purposes):
        per = prototype_faces(purposes)
        return max([f for _, f in standalone_shown(purposes)] + [per[i] for i in proto_indices] + [0])

    def resident(purposes, masked):
        """The faces and Storm items of what the mask leaves: standalone gprims and tree instances."""
        per_faces = prototype_faces(purposes)
        per_items = prototype_items(purposes)
        faces = 0
        items = 0
        for path, f in standalone_shown(purposes):
            if path not in masked:
                faces += f
                items += 1
        whole = FOREST in masked
        kept = [0] * len(PROTOTYPES)
        for k, index in enumerate(proto_indices):
            if not whole and ("%s[%d]" % (FOREST, k)) not in masked:
                kept[index] += 1
        for index in range(len(PROTOTYPES)):
            faces += kept[index] * per_faces[index]
            items += kept[index] * per_items[index]
        return faces, items, sum(kept)

    ALL = (True, True, True)
    PURPOSE_BLIND = (sum(f for path, p, f in STANDALONE if p == UsdGeom.Tokens.default_)
                     + sum(sum(f for _, p, f in PROTOTYPE_MESHES[i] if p == UsdGeom.Tokens.proxy) for i in proto_indices))

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(GEOMETRY)
    usd.setPosition(0, 0)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)
    for name in ("polygonBudget", "polygonLimit", "countWholeScene"):
        require(viewer.getParam(name) is not None, "the Viewer has a %s knob" % name)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        v = views[0]
        if not any(h is v for h in _held):
            _held.append(v)
        if not v.property("natronSceneRecordBudget"):
            v.setProperty("natronSceneRecordBudget", True)
            v.update()
        return v

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def budget():
        value = prop("natronSceneBudget")
        return dict(value) if value else {}

    def storm():
        value = prop("natronSceneStormCounts")
        return dict(value) if value else {}

    def masked_paths():
        b = budget()
        return set(str(p) for key in ("demotedPaths", "culledPaths", "fractionedPaths") for p in (b.get(key) or []))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def solved():
        b = budget()
        return (int(b.get("serial", 0)) > 0 and int(b.get("serial", 0)) >= int(b.get("requested", 0))
                and not b.get("idlePending", False))

    def purposes_shown():
        value = prop("natronScenePurposes")
        return tuple(bool(x) for x in value) if value is not None else None

    def set_purposes(purposes):
        v = view()
        actions = dict((a.objectName(), a) for a in v.findChildren(QAction) if a.objectName() in ("proxy", "render", "guide"))
        require(len(actions) == 3, "the view has the proxy, render and guide purpose actions (%r)" % sorted(actions))
        for name, on in zip(("proxy", "render", "guide"), purposes):
            if actions[name].isChecked() != on:
                actions[name].setChecked(on)
        v.update()

    def label(purposes):
        return "[%s]" % ", ".join("%s %s" % (n, "on" if on else "off") for n, on in zip(("proxy", "render", "guide"), purposes))

    def storm_matches(items):
        """Whether the latest Storm frame drew items, asking for frames until it does."""
        v = view()
        if v is not None:
            v.update()
        counts = storm()
        return bool(counts) and int(counts.get("frames", 0)) > 0 and int(round(float(counts.get("itemsDrawn", -1)))) == items

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the view shows the forest (%r)" % (prop("natronSceneError"),))
        require(prop("natronSceneRenderer") == STORM_ID, "the view renders with Storm (%r)" % (prop("natronSceneRenderer"),))
        report("NOTE the view starts with purposes %r" % (purposes_shown(),))
        set_purposes(ALL)
        require(purposes_shown() == ALL, "every purpose is shown (%r)" % (purposes_shown(),))
        viewer.getParam("countWholeScene").setValue(True)
        viewer.getParam("polygonLimit").setValue(DEFAULT_LIMIT)
        report("NOTE prototype faces %r, items %r; standalone %r; purpose-blind %d" %
               (prototype_faces(ALL), prototype_items(ALL), [(p, pu, f) for p, pu, f in STANDALONE], PURPOSE_BLIND))

        section("Storm draws an item per tree per prototype gprim")
        expected_total = total_faces(ALL)
        ok = yield ("until", lambda: solved() and int(budget().get("counted", 0)) == expected_total and not masked_paths(),
                    POLL_TIMEOUT_S)
        b = budget()
        check(ok, "the default limit counts all %d faces and masks nothing (counted %r, masked %r)" %
              (expected_total, b.get("counted"), sorted(masked_paths())[:5]))
        _, items, trees = resident(ALL, set())
        ok = yield ("until", lambda: storm_matches(items), POLL_TIMEOUT_S)
        counts = storm()
        report("NOTE Storm with every tree resident: %r (expected %d items for %d trees)" % (counts, items, trees))
        check(ok, "Storm draws %d items: %d standalone gprims and %r gprims for each of %d trees (%r)" %
              (items, len(standalone_shown(ALL)), prototype_items(ALL), trees, counts))
        check(float(counts.get("totalItemCount", 0)) > 0, "Storm's totalItemCount is published (%r)" % (counts,))
        check(int(b.get("counted", 0)) != PURPOSE_BLIND,
              "with every purpose shown the budget does not count the proxies and the terrain alone (%r, purpose-blind %d)" %
              (b.get("counted"), PURPOSE_BLIND))
        yield settle()
        shot("scene-budget-purposes-all.png")

        section("the budget matches Storm for each purpose combination")
        combinations = [c for c in itertools.product((True, False), repeat=3) if c != ALL] + [ALL]
        for purposes in combinations:
            name = label(purposes)
            total = total_faces(purposes)
            limit = max(total // 2, largest_unit(purposes))
            # A limit left unchanged requests nothing: the recount the purposes start re-solves on
            # the box worker, which moves serial past requested.
            before = int(budget().get("serial", 0))
            set_purposes(purposes)
            viewer.getParam("polygonLimit").setValue(limit)
            check(purposes_shown() == purposes, "%s: the view shows those purposes (%r)" % (name, purposes_shown()))
            ok = yield ("until", lambda: (int(budget().get("serial", 0)) > before and solved()
                                          and int(budget().get("counted", 0)) == total), POLL_TIMEOUT_S)
            yield settle()
            b = budget()
            check(ok, "%s: the budget is solved and counts the %d faces shown (counted %r, serial %r, requested %r)" %
                  (name, total, b.get("counted"), b.get("serial"), b.get("requested")))
            masked = masked_paths()
            faces, items, trees = resident(purposes, masked)
            report("NOTE %s: limit %d, counted %r, drawn %r, demoted %r, culled %r, %d masked, %d trees resident" %
                   (name, limit, b.get("counted"), b.get("drawn"), b.get("demoted"), b.get("culled"), len(masked), trees))
            check(int(b.get("drawn", -1)) == faces,
                  "%s: the budget's drawn faces are those its mask leaves (%r, computed %d)" % (name, b.get("drawn"), faces))
            check(int(b.get("drawn", limit + 1)) <= limit, "%s: at most the limit is drawn (%r <= %d)" % (name, b.get("drawn"), limit))
            if purposes == ALL:
                check(0 < trees < INSTANCES, "%s: the limit leaves part of the forest resident (%d of %d trees)" %
                      (name, trees, INSTANCES))
            ok = yield ("until", lambda: storm_matches(items), POLL_TIMEOUT_S)
            counts = storm()
            check(ok, "%s: Storm draws the %d items the mask leaves (%r)" % (name, items, counts))
            if purposes == (True, False, False):
                shot("scene-budget-purposes-proxy.png")

        set_purposes(ALL)
        viewer.getParam("polygonLimit").setValue(DEFAULT_LIMIT)
        viewer.getParam("countWholeScene").setValue(False)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
