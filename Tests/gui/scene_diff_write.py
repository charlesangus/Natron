"""USDDiffWrite writes only what Layer changes over Base, and warns when the two are the same.

Graph: USDSphere1 is Base; USDSphere1 -> USDSetAttribute1 (an int attribute on the mesh) is Layer; both feed
a USDDiffWrite.
 1. Rendering the node writes a file whose only authored opinion is an over holding the changed attribute.
 2. The node shows no warning for that render, and it passes Layer through.
 2b. A USDRead of the written file, merged over Base by a USDMerge, composes the changed attribute.
 3. Connecting both inputs to one node and rendering again writes an empty layer and shows the
    "Base and Layer are the same" warning.
 4. An empty File fails the render with an error.

Usage: Tests/gui/run-gui-test.sh Tests/gui/scene_diff_write.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 60.0
# USDSphere authors a Mesh prim.
SPHERE_PATTERN = "//{isa:Mesh}"
ATTRIBUTE = "m578:count"
ATTRIBUTE_VALUE = 7

try:
    from pxr import Sdf, Usd

    import guitest as gt
    from guitest import OUT, check, plugin_problem, require, run

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def set_choice(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return True
        return False

    def message(node):
        return node.getPersistentMessage() or ""

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def render_to(writer, name):
        """Renders the writer to a fresh file called name and returns its path."""
        path = os.path.join(work_dir, name)
        if os.path.isfile(path):
            os.remove(path)
        param(writer, "filename").setValue(path)
        app.renderBlocking(writer, 1, 1)
        return path

    def steps():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "create the Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()

        base = make("USDSphere", 0, 0)
        edit = make("USDSetAttribute", 0, 150)
        writer = make("USDDiffWrite", 300, 300)
        require(edit.connectInput(0, base), "connect the sphere to USDSetAttribute")
        require(set_choice(param(edit, "valueType"), "int"), "author an int attribute")
        param(edit, "primPattern").setValue(SPHERE_PATTERN)
        param(edit, "attributeName").setValue(ATTRIBUTE)
        param(edit, "value").setValue(ATTRIBUTE_VALUE)
        require(writer.connectInput(0, base), "connect Base")
        require(writer.connectInput(1, edit), "connect Layer")
        require(viewer.connectInput(0, writer), "view USDDiffWrite")
        yield ("sleep", SETTLE_MS)

        gt.section("delta file")
        path = render_to(writer, "diff-write-delta.usda")
        check(os.path.isfile(path), "rendering writes " + path)
        layer = Sdf.Layer.FindOrOpen(path) if os.path.isfile(path) else None
        require(layer is not None, "the written file opens as a layer")
        prims = [p for p in layer.rootPrims]
        sphere = None
        stack = list(prims)
        while stack and sphere is None:
            current = stack.pop()
            if ATTRIBUTE in current.properties:
                sphere = current
            stack.extend(current.nameChildren)
        require(sphere is not None, "a prim holds " + ATTRIBUTE)
        check(sphere.specifier == Sdf.SpecifierOver, "the changed prim is an over (got %r)" % (sphere.specifier,))
        attribute = sphere.properties[ATTRIBUTE]
        check(attribute.default == ATTRIBUTE_VALUE, "the over holds %s = %d (got %r)" % (ATTRIBUTE, ATTRIBUTE_VALUE, attribute.default))
        others = [n for n in sphere.properties.keys() if n != ATTRIBUTE]
        check(not others, "the over holds no other property (got %r)" % (others,))
        check(not any(p.specifier == Sdf.SpecifierDef for p in prims), "no prim is written whole")
        check(message(writer) == "", "a render with a difference shows no warning (%r)" % (message(writer),))

        gt.section("read back over Base")
        read = make("USDRead", 600, 0)
        param(read, "filename").setValue(path)
        merge = make("USDMerge", 600, 150)
        require(merge.connectInput(0, base), "connect Base to USDMerge input 0")
        require(merge.connectInput(1, read), "connect the read file to USDMerge input 1")
        require(set_choice(param(merge, "opinionOrder"), "higher"), "higher inputs win in USDMerge")
        probe = make("USDWrite", 600, 300)
        require(set_choice(param(probe, "exportMode"), "flattened"), "the probe writes a flattened stage")
        require(probe.connectInput(0, merge), "connect USDMerge to the probe USDWrite")
        yield ("sleep", SETTLE_MS)
        composed_path = render_to(probe, "diff-write-composed.usda")
        check(os.path.isfile(composed_path), "the probe writes " + composed_path)
        composed = Usd.Stage.Open(composed_path) if os.path.isfile(composed_path) else None
        require(composed is not None, "the composed stage opens")
        values = [prim.GetAttribute(ATTRIBUTE).Get() for prim in composed.Traverse() if prim.HasAttribute(ATTRIBUTE)]
        check(values == [ATTRIBUTE_VALUE],
              "Base with the read file over it composes %s = %d on one prim (got %r)" % (ATTRIBUTE, ATTRIBUTE_VALUE, values))
        check(message(read) == "", "USDRead loads the written file without a message (%r)" % (message(read),))
        composed = None

        gt.section("same inputs")
        require(writer.disconnectInput(1) is not False, "disconnect Layer")
        require(writer.connectInput(1, base), "connect Layer to the same node as Base")
        yield ("sleep", SETTLE_MS)
        same = render_to(writer, "diff-write-same.usda")
        check(os.path.isfile(same), "rendering the same scene twice still writes " + same)
        text = message(writer)
        check("Base and Layer are the same" in text, "the node warns that Base and Layer are the same (%r)" % (text,))
        empty = Sdf.Layer.FindOrOpen(same) if os.path.isfile(same) else None
        check(empty is not None and len(empty.rootPrims) == 0, "the file holds no prims")

        gt.section("no file")
        param(writer, "filename").setValue("")
        app.renderBlocking(writer, 1, 1)
        text = message(writer)
        check("No file to write" in text, "an empty File is refused (%r)" % (text,))
        gt.finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
