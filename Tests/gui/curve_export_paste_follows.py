"""Export Prefix through the Node Graph's copy and paste, Duplicate, Clone, Cut and Group From
Selection, used at 1920x1080.

Builds Transform1 and a CurveNetwork whose Noise exports translate_x with Export Prefix
"Transform1". Copying the network with Transform1 and pasting, and duplicating the two, make the
pasted Noise name the pasted Transform and drive it, while the original still drives Transform1;
renaming the pasted Transform updates the pasted prefix only. A clone of a pasted pair keeps
naming, and driving, the Transform it was cloned from: renaming the cloned Transform changes no
prefix, and renaming the original updates both. Cutting the original pair and pasting it, and
then making a group of it, keep the prefix naming the Transform beside the network, and renaming
that Transform updates it.

A second network's Export node drives Aim.translate.x through its Targets. Copying that network
with Aim and pasting makes the pasted Export's Targets name the pasted Transform and drive it,
while the original Export still drives Aim.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_export_paste_follows.py <Natron binary>
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 300
SETTLE_MS = 300
FPS = 24.0
FIRST, LAST = 1, 25
CURVE = "translate_x"
AMPLITUDE = 50.0

try:
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    import shader_graph_util as sgu
    import curve_plot_util as cp
    import knob_edit_common as ke
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _keepalive = {}

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        network_id = None
        noise_id = None
        export_id = None
        transform_id = None
        # (network, transform) made by the build, the copy and paste, and the cut and paste.
        original = None
        pasted = None
        cut = None

    S = Session()

    def noise_of(network):
        found = [n for n in network.getChildren() if n.getPluginID() == S.noise_id]
        return found[0] if len(found) == 1 else None

    def prefix_of(network):
        noise = noise_of(network)
        return str(noise.getParam("exportPrefix").getValue()) if noise is not None else "<no Noise>"

    def driver_of(transform):
        return str(transform.getParam("translate").getCurveDriver(0) or "")

    def drives(network, transform):
        """Whether the Noise of network drives translate.x of transform."""
        noise = noise_of(network)
        if noise is None:
            return False
        return driver_of(transform).split(".")[-2:] == [network.getScriptName(), noise.getScriptName()]

    def export_of(network):
        found = [n for n in network.getChildren() if n.getPluginID() == S.export_id]
        return found[0] if len(found) == 1 else None

    def targets_of(network):
        export = export_of(network)
        return str(export.getParam("targets").getValue()) if export is not None else "<no Export>"

    def exports_to(network, transform):
        """Whether the Export node of network drives translate.x of transform."""
        export = export_of(network)
        if export is None:
            return False
        return driver_of(transform).split(".")[-2:] == [network.getScriptName(), export.getScriptName()]

    def root_names():
        return set(n.getScriptName() for n in app.getChildren())

    def pair_among(nodes):
        networks = [n for n in nodes if n.getPluginID() == S.network_id]
        transforms = [n for n in nodes if n.getPluginID() == S.transform_id]
        if len(networks) != 1 or len(transforms) != 1:
            return None
        return networks[0], transforms[0]

    def new_pair(before):
        return pair_among([n for n in app.getChildren() if n.getScriptName() not in before])

    def graph_slot(slot):
        """Runs a slot of the main graph's Edit menu on the nodes selected in it."""
        graph = sgu.show_root_graph(app)
        require(graph is not None, "the main graph is showing")
        _keepalive["graph"] = graph
        QMetaObject.invokeMethod(graph, slot, Qt.DirectConnection)
        QApplication.processEvents()

    def select(nodes):
        app.clearSelection()
        app.setSelection(list(nodes))
        QApplication.processEvents()

    def rename(node, name):
        require(node.setScriptName(name), "renamed %s to %s" % (node.getScriptName(), name))
        QApplication.processEvents()

    def check_retargeted(label, pair):
        """pair, pasted alongside the original pair, names and drives its own Transform, and
        follows its renames alone."""
        network, transform = pair
        original_network, original_transform = S.original
        check(transform.getScriptName() != original_transform.getScriptName(),
              "%s: the pasted Transform has a name of its own (%s)" % (label, transform.getScriptName()))
        check(prefix_of(network) == transform.getScriptName(),
              "%s: the pasted prefix names the pasted Transform (%r, want %r)"
              % (label, prefix_of(network), transform.getScriptName()))
        check(prefix_of(original_network) == original_transform.getScriptName(),
              "%s: the original prefix still names %s (%r)"
              % (label, original_transform.getScriptName(), prefix_of(original_network)))
        ok = yield ("until", lambda: drives(network, transform), cp.WAIT_S)
        check(ok, "%s: the pasted Noise drives the pasted Transform (driver %r)" % (label, driver_of(transform)))
        ok = yield ("until", lambda: drives(original_network, original_transform), cp.WAIT_S)
        check(ok, "%s: the original Noise still drives %s (driver %r)"
              % (label, original_transform.getScriptName(), driver_of(original_transform)))

        renamed = label.replace(" ", "").replace("+", "") + "Target"
        rename(transform, renamed)
        ok = yield ("until", lambda: prefix_of(network) == renamed, cp.WAIT_S)
        check(ok, "%s: renaming the pasted Transform updates the pasted prefix (%r)" % (label, prefix_of(network)))
        check(prefix_of(original_network) == original_transform.getScriptName(),
              "%s: and leaves the original prefix alone (%r)" % (label, prefix_of(original_network)))
        ok = yield ("until", lambda: drives(network, transform), cp.WAIT_S)
        check(ok, "%s: the pasted Noise drives %s after the rename (driver %r)" % (label, renamed, driver_of(transform)))

    def check_follows(label, network, transform, name):
        """The prefix of network names transform, beside it, drives it and follows its rename to name."""
        check(prefix_of(network) == transform.getScriptName(),
              "%s: the prefix names %s (%r)" % (label, transform.getScriptName(), prefix_of(network)))
        ok = yield ("until", lambda: drives(network, transform), cp.WAIT_S)
        check(ok, "%s: the Noise drives %s (driver %r)" % (label, transform.getScriptName(), driver_of(transform)))
        rename(transform, name)
        ok = yield ("until", lambda: prefix_of(network) == name, cp.WAIT_S)
        check(ok, "%s: renaming the Transform updates the prefix (%r)" % (label, prefix_of(network)))
        ok = yield ("until", lambda: drives(network, transform), cp.WAIT_S)
        check(ok, "%s: the Noise drives %s after the rename (driver %r)" % (label, name, driver_of(transform)))

    def state_build():
        gt.section("build")
        transform = sgu.create(app, "Transform", 0, 0)
        require(transform.getScriptName() == "Transform1", "the Transform is Transform1 (%s)" % transform.getScriptName())
        network = sgu.create(app, "CurveNetwork", 300, 0)
        noise = sgu.create(app, "curve_Noise", 0, 0, network)
        S.network_id = network.getPluginID()
        S.noise_id = noise.getPluginID()
        S.transform_id = transform.getPluginID()
        noise.getParam("curveName").setValue(CURVE)
        noise.getParam("amplitude").setValue(AMPLITUDE)
        noise.getParam("exportPrefix").setValue("Transform1")
        noise.getParam("export").setValue(True)
        S.original = (network, transform)
        ok = yield ("until", lambda: drives(network, transform), cp.WAIT_S)
        require(ok, "the Noise drives Transform1.translate.x (driver %r)" % driver_of(transform))

    def state_copy_paste():
        gt.section("copy and paste")
        before = root_names()
        select(S.original)
        graph_slot("copySelectedNodes")
        graph_slot("pasteNodeClipBoards")
        yield ("sleep", SETTLE_MS)
        S.pasted = new_pair(before)
        require(S.pasted is not None, "the paste made a network and a Transform")
        yield from check_retargeted("copy+paste", S.pasted)

    def state_duplicate():
        gt.section("duplicate")
        before = root_names()
        select(S.original)
        graph_slot("duplicateSelectedNodes")
        yield ("sleep", SETTLE_MS)
        pair = new_pair(before)
        require(pair is not None, "Duplicate made a network and a Transform")
        yield from check_retargeted("duplicate", pair)

    def state_export_copy_paste():
        gt.section("export copy and paste")
        transform = sgu.create(app, "Transform", 0, 300)
        rename(transform, "Aim")
        network = sgu.create(app, "CurveNetwork", 300, 300)
        noise = sgu.create(app, "curve_Noise", 0, -200, network)
        export = sgu.create(app, "curve_Export", 0, -100, network)
        S.export_id = export.getPluginID()
        noise.getParam("curveName").setValue(CURVE)
        noise.getParam("amplitude").setValue(AMPLITUDE)
        require(cp.connect(noise, export, "in"), "Export reads Noise")
        export.getParam("targets").setValue("Aim.translate.x")
        ok = yield ("until", lambda: exports_to(network, transform), cp.WAIT_S)
        require(ok, "the Export drives Aim.translate.x (driver %r)" % driver_of(transform))

        before = root_names()
        select((network, transform))
        graph_slot("copySelectedNodes")
        graph_slot("pasteNodeClipBoards")
        yield ("sleep", SETTLE_MS)
        pair = new_pair(before)
        require(pair is not None, "the paste made a network and a Transform")
        pasted_network, pasted_transform = pair
        want = pasted_transform.getScriptName() + ".translate.x"
        check(pasted_transform.getScriptName() != "Aim",
              "export copy+paste: the pasted Transform has a name of its own (%s)" % pasted_transform.getScriptName())
        check(targets_of(pasted_network) == want,
              "export copy+paste: the pasted Targets name the pasted Transform (%r, want %r)" % (targets_of(pasted_network), want))
        check(targets_of(network) == "Aim.translate.x",
              "export copy+paste: the original Targets still name Aim (%r)" % targets_of(network))
        ok = yield ("until", lambda: exports_to(pasted_network, pasted_transform), cp.WAIT_S)
        check(ok, "export copy+paste: the pasted Export drives the pasted Transform (driver %r)" % driver_of(pasted_transform))
        ok = yield ("until", lambda: exports_to(network, transform), cp.WAIT_S)
        check(ok, "export copy+paste: the original Export still drives Aim (driver %r)" % driver_of(transform))

    def state_clone():
        gt.section("clone")
        network, transform = S.pasted
        before = root_names()
        select(S.pasted)
        graph_slot("createLinkedNodes")
        yield ("sleep", SETTLE_MS)
        pair = new_pair(before)
        require(pair is not None, "Clone made a network and a Transform")
        clone_network, clone_transform = pair
        clone_noise = noise_of(clone_network)
        require(clone_noise is not None, "the cloned network holds a Noise")
        name = transform.getScriptName()
        check(prefix_of(clone_network) == name, "the clone's prefix names %s (%r)" % (name, prefix_of(clone_network)))
        ok = yield ("until", lambda: drives(clone_network, transform) or drives(network, transform), cp.WAIT_S)
        check(ok, "%s is still driven (driver %r)" % (name, driver_of(transform)))
        check(not driver_of(clone_transform), "nothing drives the cloned Transform (driver %r)" % driver_of(clone_transform))
        check("There is no node" not in gt.node_error(clone_noise),
              "the clone's Noise finds %s (%r)" % (name, gt.node_error(clone_noise)))

        rename(clone_transform, "ClonedTarget")
        yield ("sleep", SETTLE_MS)
        check(prefix_of(clone_network) == name and prefix_of(network) == name,
              "renaming the cloned Transform changes no prefix (%r, %r)" % (prefix_of(clone_network), prefix_of(network)))
        check(not driver_of(clone_transform), "nothing drives the renamed cloned Transform (driver %r)" % driver_of(clone_transform))

        rename(transform, "CloneSource")
        ok = yield ("until", lambda: prefix_of(network) == "CloneSource" and prefix_of(clone_network) == "CloneSource", cp.WAIT_S)
        check(ok, "renaming the Transform cloned from updates both prefixes (%r, %r)"
              % (prefix_of(network), prefix_of(clone_network)))
        ok = yield ("until", lambda: drives(clone_network, transform) or drives(network, transform), cp.WAIT_S)
        check(ok, "CloneSource is still driven (driver %r)" % driver_of(transform))

    def state_cut_paste():
        gt.section("cut and paste")
        names = [n.getScriptName() for n in S.original]
        before = root_names() - set(names)
        select(S.original)
        graph_slot("cutSelectedNodes")
        ok = yield ("until", lambda: all(app.getNode(n) is None for n in names), cp.WAIT_S)
        check(ok, "the cut takes %r out of the graph" % names)
        S.original = None
        graph_slot("pasteNodeClipBoards")
        yield ("sleep", SETTLE_MS)
        S.cut = new_pair(before)
        require(S.cut is not None, "the paste made a network and a Transform")
        network, transform = S.cut
        report("NOTE the cut pair came back as %s and %s" % (network.getScriptName(), transform.getScriptName()))
        yield from check_follows("cut+paste", network, transform, "CutTarget")

    def state_group_from_selection():
        gt.section("group from selection")
        before = root_names() - set(n.getScriptName() for n in S.cut)
        select(S.cut)
        graph_slot("createGroupFromSelection")
        yield ("sleep", SETTLE_MS)
        made = [n for n in app.getChildren() if n.getScriptName() not in before]
        require(len(made) == 1, "Group From Selection leaves one new node in the main graph (%r)"
                % [n.getScriptName() for n in made])
        pair = pair_among(made[0].getChildren())
        require(pair is not None, "the group holds the network and the Transform")
        network, transform = pair
        yield from check_follows("group from selection", network, transform, "GroupedTarget")

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        ke.use_app(app)
        for name, state in (("build", state_build), ("copy and paste", state_copy_paste), ("duplicate", state_duplicate),
                            ("export copy and paste", state_export_copy_paste), ("clone", state_clone), ("cut and paste", state_cut_paste),
                            ("group from selection", state_group_from_selection)):
            yield from guarded(name, state())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
