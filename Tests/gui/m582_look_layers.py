"""M582 - Look Layers: a look baked in a lookdev graph, written to a file, and applied in a lighting
graph in each USDApplyLook mode.

Fixtures: Tests/fixtures/look-layers-asset.usda (/chair with seat, legs and back, and the Cloth and Wood
materials) and Tests/fixtures/look-layers-shot.usda (three chairs referencing the asset, one of them
instanceable).

Lookdev graph: USDRead(asset) -> USDAssignMaterial (Cloth on seat) -> USDAssignMaterial (Cloth on back)
-> USDAssignMaterial (Wood on legs, preview purpose) -> USDLayerBreak -> USDBakeLook(/chair) ->
USDWrite(look.usda).
Lighting graph: USDRead(shot) -> USDApplyLook(look.usda) -> USDWrite, once per mode.

Checks:
 1. Every knob of USDBakeLook and USDApplyLook exists, reads back what was set, and its label is
    the readable form of its script name.
 2. USDBakeLook warns while nothing above it is marked by a USDLayerBreak and the warning clears
    once one is.
 3. The written look holds the bindings of the lookdev chair.
 4. Layer mode binds the plain and the variant chair, but not the instanceable one; Sublayer mode
    binds none of the shot's chairs and binds the asset's own /chair; Reference mode binds all three.
    Each bound material is the lookdev one moved with the chair.

Run through Tests/gui/run-gui-test.sh. results.txt goes to $NATRON_GUI_TEST_OUT (default
build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

try:
    from pxr import Sdf, Usd, UsdShade

    from guitest import FIXTURES, OUT, check, finish, plugin_problem, report, require, run, section

    asset_path = os.path.join(FIXTURES, "look-layers-asset.usda")
    shot_path = os.path.join(FIXTURES, "look-layers-shot.usda")
    require(os.path.isfile(asset_path), "fixture exists: " + asset_path)
    require(os.path.isfile(shot_path), "fixture exists: " + shot_path)
    # A fresh directory per run, so that files an earlier run wrote are never read back.
    out_dir = os.path.join(OUT, "work", "m582-%d" % int(time.time() * 1000))
    if not os.path.isdir(out_dir):
        os.makedirs(out_dir)
    look_path = os.path.join(out_dir, "look.usda")
    scratch_path = os.path.join(out_dir, "scratch.usda")

    CHAIRS = ["/set/chairs/chair_01", "/set/chairs/chair_02", "/set/chairs/chair_03"]
    INSTANCEABLE = "/set/chairs/chair_02"
    PARTS = ["seat", "legs", "back"]

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    def choice_index(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                return i
        return -1

    def set_choice(p, entry_id):
        i = choice_index(p, entry_id)
        require(i >= 0, "%s offers %s" % (p.getScriptName(), entry_id))
        p.setValue(i)

    def choice_id(p):
        return p.getOption(p.getValue())

    def connect(node, input_node, index=0):
        require(node.connectInput(index, input_node),
                "connect %s to input %d of %s" % (input_node.getScriptName(), index, node.getScriptName()))

    # Every node is held in a variable for the whole run, since PySide child wrappers die with
    # temporary parents.
    asset_read = make("USDRead", 0, 0)
    param(asset_read, "filename").setValue(asset_path)

    def assign(input_node, pattern, material, purpose, y):
        node = make("USDAssignMaterial", 0, y)
        param(node, "primPattern").setValue(pattern)
        param(node, "materialPath").setValue(material)
        set_choice(param(node, "purpose"), purpose)
        connect(node, input_node)
        return node

    seat = assign(asset_read, "/chair/seat", "/materials/Cloth", "all", 100)
    back = assign(seat, "/chair/back", "/materials/Cloth", "all", 200)
    legs = assign(back, "/chair/legs", "/materials/Wood", "preview", 300)
    layer_break = make("USDLayerBreak", 0, 400)
    bake = make("USDBakeLook", 0, 500)
    connect(bake, legs)
    look_writer = make("USDWrite", 0, 600)
    connect(look_writer, bake)

    shot_read = make("USDRead", 300, 0)
    param(shot_read, "filename").setValue(shot_path)
    probe = make("USDWrite", 600, 600)

    def render(writer, path):
        param(writer, "filename").setValue(path)
        set_choice(param(writer, "exportMode"), "layered")
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(writer, 1, 1)
        require(os.path.isfile(path), "the write produces " + os.path.basename(path),
                writer.getPersistentMessage() or "")
        return Usd.Stage.Open(path)

    def bound(stage, path, purpose):
        prim = stage.GetPrimAtPath(path)
        if not prim:
            return "<no prim %s>" % path
        material = UsdShade.MaterialBindingAPI(prim).ComputeBoundMaterial(purpose)[0]
        return str(material.GetPath()) if material else ""

    PURPOSES = [UsdShade.Tokens.allPurpose, UsdShade.Tokens.full, UsdShade.Tokens.preview]

    def bindings(stage, root):
        return dict(("%s:%s" % (part, purpose), bound(stage, root + "/" + part, purpose))
                    for part in PARTS for purpose in PURPOSES)

    def moved(material, target):
        return str(Sdf.Path(material).ReplacePrefix(Sdf.Path("/chair"), Sdf.Path(target))) if material else ""

    def check_chair(stage, target, lookdev, reached, what):
        actual = bindings(stage, target)
        expected = dict((key, moved(value, target) if reached else "") for key, value in lookdev.items())
        check(actual == expected, "%s: %s %s (%r, expected %r)" %
              (what, target, "binds the lookdev materials" if reached else "binds nothing", actual, expected))

    def steps():
        # 1. Knobs and labels.
        section("knobs")
        labels = [
            (bake, "rootPrim", "Root Prim"),
            (bake, "materialsLocation", "Materials Location"),
            (bake, "materialsScope", "Materials Scope"),
            (bake, "includeUnboundMaterials", "Include Unbound Materials"),
        ]
        apply_probe = make("USDApplyLook", 300, 100)
        labels += [
            (apply_probe, "file", "File"),
            (apply_probe, "mode", "Mode"),
            (apply_probe, "sourceRoot", "Source Root"),
            (apply_probe, "primPattern", "Prim Pattern"),
            (apply_probe, "matchBy", "Match By"),
        ]
        for node, name, label in labels:
            check(param(node, name).getLabel() == label,
                  "%s %s is labelled %r (%r)" % (node.getScriptName(), name, label, param(node, name).getLabel()))
        check(param(apply_probe, "reload") is not None, "USDApplyLook has a reload parameter")

        root = param(bake, "rootPrim")
        root.setValue("/chair")
        check(root.getValue() == "/chair", "Root Prim reads back (%r)" % (root.getValue(),))
        location = param(bake, "materialsLocation")
        set_choice(location, "keepPaths")
        check(choice_id(location) == "keepPaths", "Materials Location reads back Keep Paths")
        set_choice(location, "underRoot")
        check(choice_id(location) == "underRoot", "Materials Location reads back Under Root")
        scope = param(bake, "materialsScope")
        scope.setValue("looks")
        check(scope.getValue() == "looks", "Materials Scope reads back (%r)" % (scope.getValue(),))
        scope.setValue("materials")
        unbound = param(bake, "includeUnboundMaterials")
        unbound.setValue(False)
        check(unbound.getValue() is False, "Include Unbound Materials reads back off")
        unbound.setValue(True)
        check(unbound.getValue() is True, "Include Unbound Materials reads back on")

        apply_file = param(apply_probe, "file")
        apply_file.setValue(look_path)
        check(apply_file.getValue() == look_path, "File reads back (%r)" % (apply_file.getValue(),))
        for mode_id in ("layer", "sublayer", "reference"):
            mode = param(apply_probe, "mode")
            set_choice(mode, mode_id)
            check(choice_id(mode) == mode_id, "Mode reads back " + mode_id)
        source_root = param(apply_probe, "sourceRoot")
        source_root.setValue("/chair")
        check(source_root.getValue() == "/chair", "Source Root reads back (%r)" % (source_root.getValue(),))
        pattern = param(apply_probe, "primPattern")
        pattern.setValue("/set/chairs/*")
        check(pattern.getValue() == "/set/chairs/*", "Prim Pattern reads back (%r)" % (pattern.getValue(),))
        match_by = param(apply_probe, "matchBy")
        check(choice_id(match_by) == "path", "Match By defaults to Path (%r)" % (choice_id(match_by),))
        set_choice(match_by, "name")
        check(choice_id(match_by) == "name", "Match By reads back Name")
        set_choice(match_by, "path")

        # 2. The warning without a LayerBreak, and its clearing.
        section("warning")
        connect(probe, bake)
        render(probe, scratch_path)
        message = bake.getPersistentMessage() or ""
        check(bool(message), "USDBakeLook warns with no USDLayerBreak above it (%r)" % (message,))
        connect(layer_break, legs)
        bake.disconnectInput(0)
        connect(bake, layer_break)
        render(probe, scratch_path)
        message = bake.getPersistentMessage() or ""
        check(not message, "the warning clears once a USDLayerBreak is above (%r)" % (message,))

        # 3. The written look.
        section("look file")
        look_stage = render(look_writer, look_path)
        allp = str(UsdShade.Tokens.allPurpose)
        preview = str(UsdShade.Tokens.preview)
        full = str(UsdShade.Tokens.full)

        def collection_bindings(root):
            """Maps (material name, purpose) to the prim paths the collection binding on root includes."""
            prim = look_stage.GetPrimAtPath(root)
            found = {}
            if not prim:
                return found
            prefix = "material:binding:collection:"
            for rel in prim.GetRelationships():
                if not rel.GetName().startswith(prefix):
                    continue
                rest = rel.GetName()[len(prefix):]
                purpose = preview if rest.startswith(preview + ":") else allp
                collection = rest.split(":")[-1]
                targets = [str(t) for t in rel.GetTargets()]
                materials = [t for t in targets if "/materials/" in t]
                includes_rel = prim.GetRelationship("collection:%s:includes" % collection)
                includes = sorted(str(t) for t in includes_rel.GetTargets()) if includes_rel else []
                for material in materials:
                    found[(material.rsplit("/", 1)[-1], purpose)] = found.get((material.rsplit("/", 1)[-1], purpose), []) + includes
            return found

        chair_bindings = collection_bindings("/chair")
        cloth_all = sorted(chair_bindings.get(("Cloth", allp), []))
        check("/chair/seat" in cloth_all,
              "the look binds /chair/seat to Cloth for every purpose through a collection on /chair (%r)" % (chair_bindings,))
        check("/chair/back" in cloth_all,
              "the look binds /chair/back to Cloth for every purpose through a collection on /chair (%r)" % (chair_bindings,))
        check(chair_bindings.get(("Wood", preview)) == ["/chair/legs"] and ("Wood", allp) not in chair_bindings,
              "the look binds /chair/legs to Wood for the preview purpose only through a collection on /chair (%r)" % (chair_bindings,))

        # The look holds only materials and binding overs, so its bindings resolve over the asset.
        composed_root = Sdf.Layer.CreateAnonymous("m582-lookdev.usda")
        composed_root.subLayerPaths = [look_path, asset_path]
        lookdev = bindings(Usd.Stage.Open(composed_root), "/chair")
        check(bool(lookdev["seat:" + allp]) and bool(lookdev["back:" + allp]),
              "the look binds seat and back for every purpose (%r)" % (lookdev,))
        check(bool(lookdev["legs:" + preview]) and not lookdev["legs:" + allp] and not lookdev["legs:" + full],
              "the look binds legs for the preview purpose only (%r)" % (lookdev,))
        check(lookdev["seat:" + allp] != lookdev["legs:" + preview], "seat and legs bind different materials")

        # 4. Each mode in the lighting graph.
        section("apply modes")
        lighting_writer = make("USDWrite", 300, 400)
        appliers = {}
        y = 100
        for mode_id in ("layer", "sublayer", "reference"):
            node = make("USDApplyLook", 300, y)
            y += 100
            connect(node, shot_read)
            param(node, "file").setValue(look_path)
            set_choice(param(node, "mode"), mode_id)
            param(node, "sourceRoot").setValue("/chair")
            param(node, "primPattern").setValue("/set/chairs/*")
            appliers[mode_id] = node

        reached_by_mode = {
            "layer": lambda chair: chair != INSTANCEABLE,
            "sublayer": lambda chair: False,
            "reference": lambda chair: True,
        }
        for mode_id in ("layer", "sublayer", "reference"):
            lighting_writer.disconnectInput(0)
            connect(lighting_writer, appliers[mode_id])
            stage = render(lighting_writer, os.path.join(out_dir, "shot_%s.usda" % mode_id))
            for chair in CHAIRS:
                check(bool(stage.GetPrimAtPath(chair)), "%s mode keeps %s" % (mode_id, chair))
                check_chair(stage, chair, lookdev, reached_by_mode[mode_id](chair), mode_id + " mode")
            check(stage.GetPrimAtPath(INSTANCEABLE).IsInstance(), mode_id + " mode keeps " + INSTANCEABLE + " instanceable")

        # The asset holds the look's own paths, which a stacked look reaches.
        asset_apply = make("USDApplyLook", 600, 100)
        connect(asset_apply, asset_read)
        param(asset_apply, "file").setValue(look_path)
        set_choice(param(asset_apply, "mode"), "sublayer")
        param(asset_apply, "sourceRoot").setValue("/chair")
        lighting_writer.disconnectInput(0)
        connect(lighting_writer, asset_apply)
        stage = render(lighting_writer, os.path.join(out_dir, "asset_sublayer.usda"))
        check_chair(stage, "/chair", lookdev, True, "sublayer mode on the asset")
        yield ("sleep", 100)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
