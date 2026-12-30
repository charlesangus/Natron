"""The per-family node style preferences restyle open graphs live.

Builds an image pair (Constant -> Merge) with a LoopBegin, a USD pair (USDCamera -> USDMerge) and a
geometry pair (GeoPrimitive -> GeoSubdivide) in the main graph, plus the native geometry nodes filed
outside the Geometry menu (a VDB node, a geometry loop and the particle solver), and a
USDMaterialBuilder holding two shader nodes. Checks that each of imageNodeStyle, usdNodeStyle and geometryNodeStyle offers exactly
Classic and Flow, that they sit with Pipe Shape, Vertical Input Names and Shaped Node Icon Placement in one group of the
Node Graph page, and what
Pipe Shape's label and tooltip say. Switches each style preference through Classic and Flow,
and after each switch checks every node's item style, that positions and the selection are kept,
that each connection is still drawn from the source's current item, and that the builder's shader
nodes still show their ports, unchanged. The preferences are restored at the end.
"""

import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
POSITION_TOLERANCE = 0.5
STYLES = ("classic", "vertical")
PREFS = ("imageNodeStyle", "usdNodeStyle", "geometryNodeStyle")
DEFAULTS = {"imageNodeStyle": 0, "usdNodeStyle": 1, "geometryNodeStyle": 1}
GROUP = ("pipeShape",) + PREFS + ("verticalInputNames", "shapedNodeIconPlacement")
SEPARATOR = "nodeStylesSeparator"
PRIVATE_NAMES = ("Nuke", "Houdini", "Higx")
SHADER = "cycles_math"
# Native geometry nodes whose menu is VDB, Loop or Particles rather than Geometry.
GEOMETRY_OUTSIDE_MENU = ("VDBFromPolygons", "GeoForEachBegin", "GeoForEachEnd", "GeoSolverBegin",
                         "ParticleSolverBegin", "ParticleSolverEnd", "ParticleEmit")

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, Qt
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sg
    from guitest import check, plugin_problem, require, run, section

    settings = NatronEngine.natron.getSettings()
    _held = []
    _saved_prefs = {}

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y, group=None):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, group, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def root():
        return hold(sg.root_graph())

    def set_pref(name, value):
        p = settings.getParam(name)
        require(p is not None, "Preferences have a parameter named " + name)
        if name not in _saved_prefs:
            _saved_prefs[name] = p.getValue()
        p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def restore_prefs():
        for name, value in _saved_prefs.items():
            p = settings.getParam(name)
            if p is not None:
                p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def item_state(graph, node):
        """(style, x, y, selected) of node's item in graph, None when it has none."""
        got = QMetaObject.invokeMethod(graph, "nodeItemState", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        if not got:
            return None
        return str(got[0]), float(got[1]), float(got[2]), bool(got[3])

    def style_of(node):
        state = item_state(root(), node)
        return state[0] if state else None

    def edge_state(graph, node, input_nb):
        """(source name, drawn from the source's current item, visible) of node's input edge."""
        got = QMetaObject.invokeMethod(graph, "inputEdgeState", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()), Q_ARG(int, input_nb))
        if not got:
            return None
        return str(got[0]), bool(got[1]), bool(got[2])

    def page_of(param):
        parent = param.getParent()
        return parent.getScriptName() if parent is not None else None

    def steps():
        try:
            yield from checks()
        finally:
            restore_prefs()

    def checks():
        ok = yield ("until", lambda: root() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()

        section("options")
        for pref in PREFS:
            p = settings.getParam(pref)
            require(p is not None, "Preferences have a parameter named " + pref)
            options = [str(o) for o in p.getOptions()]
            check(options == list(STYLES), "%s offers exactly the classic and vertical ids (labels Classic and Flow) (got %r)" % (pref, options))
            check(p.getDefaultValue() == DEFAULTS[pref], "%s keeps its default (got %r)" % (pref, p.getDefaultValue()))

        section("group")
        params = list(settings.getParams())
        names = [str(p.getScriptName()) for p in params]
        require(SEPARATOR in names, "Preferences have the %s separator" % SEPARATOR, repr(names))
        at = names.index(SEPARATOR)
        check(str(params[at].getTypeName()) == "Separator", "%s is a separator (got %s)" % (SEPARATOR, params[at].getTypeName()))
        check(str(params[at].getLabel()) == "Node Styles", "the group is labelled Node Styles (got %r)" % str(params[at].getLabel()))
        grouped = names[at + 1:at + 1 + len(GROUP)]
        check(grouped == list(GROUP), "Pipe Shape, the three style preferences, Vertical Input Names and Shaped Node Icon Placement follow the separator (got %r)" % grouped)
        after = params[at + 1 + len(GROUP)] if at + 1 + len(GROUP) < len(params) else None
        check(after is not None and str(after.getTypeName()) == "Separator",
              "the next separator closes the group (got %r)" % (str(after.getScriptName()) if after is not None else None))
        pages = set(page_of(p) for p in params[at:at + 1 + len(GROUP)])
        check(len(pages) == 1 and None not in pages, "the group sits on one page (got %r)" % pages)
        pipe = settings.getParam("pipeShape")
        label = str(pipe.getLabel())
        check(label == "Pipe Shape", "Pipe Shape keeps its label (got %r)" % label)
        tip = str(pipe.getHelp())
        check("Flow" in tip and "shader or material network" in tip,
              "Pipe Shape's tooltip says it applies to Flow nodes and to network ports (got %r)" % tip)
        check("Classic" in tip and "straight" in tip, "Pipe Shape's tooltip says Classic-to-Classic pipes are straight (got %r)" % tip)
        check(not any(n in tip for n in PRIVATE_NAMES), "Pipe Shape's tooltip names no other application (got %r)" % tip)

        section("setup")
        for name, value in DEFAULTS.items():
            set_pref(name, value)
        yield ("sleep", SETTLE_MS)
        constant = make("Constant", 0, -250)
        merge = make("Merge", 0, 0)
        camera = make("USDCamera", 400, -250)
        usd_merge = make("USDMerge", 400, 0)
        primitive = make("GeoPrimitive", 800, -250)
        subdivide = make("GeoSubdivide", 800, 0)
        builder = make(sg.BUILDER, 1200, 0)
        loop_begin = make("LoopBegin", 0, 250)
        outside_menu = [make(plugin_id, 400 + 200 * i, 250) for i, plugin_id in enumerate(GEOMETRY_OUTSIDE_MENU)]
        require(merge.connectInput(0, constant), "connect Constant to Merge's B")
        require(usd_merge.connectInput(0, camera), "connect USDCamera to USDMerge")
        require(subdivide.connectInput(0, primitive), "connect GeoPrimitive to GeoSubdivide")
        families = {
            "imageNodeStyle": [constant, merge, loop_begin],
            "usdNodeStyle": [camera, usd_merge],
            "geometryNodeStyle": [primitive, subdivide] + outside_menu,
        }
        links = [(merge, 0, constant), (usd_merge, 0, camera), (subdivide, 0, primitive)]
        everyone = [constant, merge, camera, usd_merge, primitive, subdivide, builder, loop_begin] + outside_menu

        shaders = [make(SHADER, -200, 0, builder), make(SHADER, 200, 0, builder)]
        inner = yield from pg.show_builder(app, builder)
        hold(inner)
        yield ("sleep", SETTLE_MS)
        inner_before = [item_state(inner, s) for s in shaders]
        check(all(s is not None and s[0] == "ports" for s in inner_before),
              "the builder's shader nodes show their ports (got %r)" % inner_before)
        require(sg.show_root_graph(app) is not None, "the main graph is shown again")
        yield ("sleep", SETTLE_MS)

        app.clearSelection()
        app.selectNode(merge, True)
        app.selectNode(subdivide, False)
        selected = set([merge.getScriptName(), subdivide.getScriptName()])
        QApplication.processEvents()
        before = dict((n.getScriptName(), item_state(root(), n)) for n in everyone)
        check(all(before.values()), "every node has an item (got %r)" % before)
        current = dict((pref, STYLES[value]) for pref, value in DEFAULTS.items())
        for pref, nodes in families.items():
            for n in nodes:
                check(before[n.getScriptName()][0] == current[pref],
                      "%s starts %s (got %r)" % (n.getScriptName(), current[pref], before[n.getScriptName()]))

        section("switch")
        for pref in PREFS:
            for value, style in enumerate(STYLES):
                set_pref(pref, value)
                current[pref] = style

                def settled():
                    for p, nodes in families.items():
                        for n in nodes:
                            state = item_state(root(), n)
                            if state is None or state[0] != current[p]:
                                return False
                    return True

                ok = yield ("until", settled, POLL_TIMEOUT_S)
                case = "%s = %s" % (pref, style)
                check(ok, "%s: every node has its family's style (got %r)"
                      % (case, dict((n.getScriptName(), item_state(root(), n)) for n in everyone)))
                yield ("sleep", SETTLE_MS)
                for n in everyone:
                    name = n.getScriptName()
                    state = item_state(root(), n)
                    if state is None:
                        check(False, "%s: %s has an item" % (case, name))
                        continue
                    old = before[name]
                    check(abs(state[1] - old[1]) <= POSITION_TOLERANCE and abs(state[2] - old[2]) <= POSITION_TOLERANCE,
                          "%s: %s keeps its position (%g, %g -> %g, %g)" % (case, name, old[1], old[2], state[1], state[2]))
                    check(state[3] == (name in selected), "%s: %s keeps its selection state (got %r)" % (case, name, state[3]))
                for dest, input_nb, source in links:
                    got = edge_state(root(), dest, input_nb)
                    check(got is not None and got[0] == source.getScriptName() and got[1] and got[2],
                          "%s: %s input %d is drawn from %s's current item (got %r)"
                          % (case, dest.getScriptName(), input_nb, source.getScriptName(), got))
                    real = dest.getInput(input_nb)
                    check(real is not None and real.getScriptName() == source.getScriptName(),
                          "%s: %s input %d is still connected" % (case, dest.getScriptName(), input_nb))
                inner_now = [item_state(inner, s) for s in shaders]
                check(inner_now == inner_before, "%s: the builder's graph is unchanged (%r -> %r)" % (case, inner_before, inner_now))
                check(all(s is not None and s[0] == "ports" for s in inner_now),
                      "%s: the builder's shader nodes still show their ports (got %r)" % (case, inner_now))
            set_pref(pref, DEFAULTS[pref])
            current[pref] = STYLES[DEFAULTS[pref]]
            ok = yield ("until", lambda: style_of(families[pref][0]) == current[pref], POLL_TIMEOUT_S)
            check(ok, "%s back to its default restyles its nodes" % pref)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
