"""The per-family node style preferences restyle open graphs live.

Builds an image pair (Constant -> Merge), a USD pair (USDCamera -> USDMerge) and a geometry pair
(GeoPrimitive -> GeoSubdivide) in the main graph, and a USDMaterialBuilder holding two shader
nodes. Switches each of imageNodeStyle, usdNodeStyle and geometryNodeStyle through Classic, Ports
and Vertical, and after each switch checks every node's item style, that positions and the
selection are kept, that each connection is still drawn from the source's current item, and that
nothing inside the builder's graph changed. Then, with Image Node Style on Ports, checks that a
Merge lists its B, A and Mask ports with their labels and that connecting and disconnecting from
Python redraws its pipes, that no badge or icon on it covers its title, label or port rows, and
shots the Merge. The preferences are restored at the end.
"""

import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
SHOT_ZOOM = 2.0
POSITION_TOLERANCE = 0.5
STYLES = ("classic", "ports", "vertical")
PREFS = ("imageNodeStyle", "usdNodeStyle", "geometryNodeStyle")
DEFAULTS = {"imageNodeStyle": 0, "usdNodeStyle": 0, "geometryNodeStyle": 2}
SHADER = "cycles_math"
LABEL = "first line\nsecond line"
INK_CONTRAST = 60

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sg
    from guitest import check, plugin_problem, report, require, run, section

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

    def port_rows(graph, node):
        got = QMetaObject.invokeMethod(graph, "portRows", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        return [str(r) for r in got] if got else []

    def decoration_rects(graph, node):
        """[(name, shown, (x, y, w, h))] of node's badges, icons, title, label and rows, in scene coordinates."""
        got = QMetaObject.invokeMethod(graph, "nodeDecorationRects", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        return [(str(r[0]), bool(r[1]), tuple(float(v) for v in r[2:6])) for r in (got or [])]

    def overlap(a, b):
        eps = 0.01
        return (a[0] + eps < b[0] + b[2] and b[0] + eps < a[0] + a[2]
                and a[1] + eps < b[1] + b[3] and b[1] + eps < a[1] + a[3])

    def bands_with_ink(rect, count):
        """Whether each of count equal bands of the scene rect shows text on its background."""
        QApplication.processEvents()
        view = root()
        image = view.viewport().grab().toImage()
        ratio = image.devicePixelRatio()
        tl = view.mapFromScene(QPointF(rect[0], rect[1])) * ratio
        br = view.mapFromScene(QPointF(rect[0] + rect[2], rect[1] + rect[3])) * ratio
        if tl.x() < 0 or tl.y() < 0 or br.x() >= image.width() or br.y() >= image.height():
            return []
        found = []
        for band in range(count):
            y0 = tl.y() + (br.y() - tl.y()) * band // count
            y1 = tl.y() + (br.y() - tl.y()) * (band + 1) // count
            levels = [image.pixelColor(px, py).lightness() for py in range(int(y0), int(y1)) for px in range(int(tl.x()), int(br.x()))]
            found.append(bool(levels) and max(levels) - min(levels) >= INK_CONTRAST)
        return found

    def save_crop(node, name):
        QApplication.processEvents()
        view = root()
        vp = view.viewport()
        origin = vp.mapToGlobal(vp.rect().topLeft())
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), vp.width(), vp.height())
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        tl = view.mapFromScene(QPointF(x - 1.0 * w, y - 2.5 * h))
        br = view.mapFromScene(QPointF(x + 2.0 * w, y + 2.0 * h))
        crop = pix.copy(min(tl.x(), br.x()), min(tl.y(), br.y()), abs(br.x() - tl.x()), abs(br.y() - tl.y()))
        if crop.isNull():
            crop = pix
        path = os.path.join(gt.OUT, name)
        report(("SHOT " if crop.save(path) else "NOTE could not save ") + path)

    def steps():
        try:
            yield from checks()
        finally:
            restore_prefs()

    def checks():
        ok = yield ("until", lambda: root() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()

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
        require(merge.connectInput(0, constant), "connect Constant to Merge's B")
        require(usd_merge.connectInput(0, camera), "connect USDCamera to USDMerge")
        require(subdivide.connectInput(0, primitive), "connect GeoPrimitive to GeoSubdivide")
        families = {
            "imageNodeStyle": [constant, merge],
            "usdNodeStyle": [camera, usd_merge],
            "geometryNodeStyle": [primitive, subdivide],
        }
        links = [(merge, 0, constant), (usd_merge, 0, camera), (subdivide, 0, primitive)]
        everyone = [constant, merge, camera, usd_merge, primitive, subdivide, builder]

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
            set_pref(pref, DEFAULTS[pref])
            current[pref] = STYLES[DEFAULTS[pref]]
            ok = yield ("until", lambda: style_of(families[pref][0]) == current[pref], POLL_TIMEOUT_S)
            check(ok, "%s back to its default restyles its nodes" % pref)

        section("ports for image nodes")
        app.clearSelection()
        set_pref("imageNodeStyle", STYLES.index("ports"))
        ok = yield ("until", lambda: style_of(merge) == "ports", POLL_TIMEOUT_S)
        require(ok, "Merge is drawn with ports")
        rows = port_rows(root(), merge)
        check(rows[0:3] == ["input:B", "input:A", "mask:Mask"], "Merge lists B, A and Mask first (got %r)" % rows)
        check(all(r in ("input:A2", "output:") for r in rows[3:]) and rows[-1:] == ["output:"],
              "Merge lists at most a spare A2, then its output (got %r)" % rows)
        labels = [merge.getInputLabel(i) for i in range(3)]
        check(labels == ["B", "A", "Mask"], "the rows carry Merge's input labels (got %r)" % labels)

        second = make("Constant", -300, -250)
        require(merge.connectInput(1, second), "connect a second Constant to Merge's A")
        ok = yield ("until", lambda: (edge_state(root(), merge, 1) or ("",))[0] == second.getScriptName(), POLL_TIMEOUT_S)
        got = edge_state(root(), merge, 1)
        check(ok and got[1] and got[2], "Merge's A pipe is drawn from the second Constant (got %r)" % (got,))
        got = edge_state(root(), merge, 0)
        check(got is not None and got[0] == constant.getScriptName() and got[2], "Merge's B pipe is still drawn (got %r)" % (got,))
        ok = yield ("until", lambda: "input:A2" in port_rows(root(), merge), POLL_TIMEOUT_S)
        check(ok, "Merge offers A2 once A is connected (got %r)" % port_rows(root(), merge))

        view = root()
        view.resetTransform()
        view.scale(SHOT_ZOOM, SHOT_ZOOM)
        x, y = merge.getPosition()[0:2]
        w, h = merge.getSize()[0:2]
        view.centerOn(x + w / 2.0, y)
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "node_style_ports_merge.png")

        rects = decoration_rects(root(), merge)
        decorations = [(n, r) for n, shown, r in rects
                       if n.startswith("badge:") or (n.startswith("icon:") and shown)]
        covered = [(n, r) for n, shown, r in rects if not n.startswith(("badge:", "icon:")) and shown]
        check(any(n == "icon:preset" for n, _ in decorations), "Merge shows its operator icon (got %r)" % rects)
        check(any(n == "label" for n, _ in covered) and any(n.startswith("row:") for n, _ in covered),
              "the hook reports Merge's label and rows (got %r)" % rects)
        hits = [(d, c) for d, dr in decorations for c, cr in covered if overlap(dr, cr)]
        check(not hits, "no badge or icon on the Ports Merge covers its title, label or rows (got %r)" % hits)
        clashes = [(a, b) for i, (a, ar) in enumerate(decorations) for b, br in decorations[i + 1:] if overlap(ar, br)]
        check(not clashes, "no two badges or icons on the Ports Merge overlap (got %r)" % clashes)

        merge.disconnectInput(1)
        ok = yield ("until", lambda: not (edge_state(root(), merge, 1) or ("", False, False))[2], POLL_TIMEOUT_S)
        check(ok and merge.getInput(1) is None, "disconnecting Merge's A removes its pipe (got %r)" % (edge_state(root(), merge, 1),))
        lone = make("Grade", 0, 900)
        yield ("sleep", SETTLE_MS)
        drawn = [i for i in range(lone.getMaxInputCount()) if (edge_state(root(), lone, i) or ("", False, False))[2]]
        check(not drawn, "an unconnected Ports node draws no dangling input pipe (visible %r)" % drawn)

        section("custom label on a Ports node")
        lone.getParam("label").setValue(LABEL.split("\n")[0])
        yield ("sleep", SETTLE_MS)
        shown = dict((n, r) for n, on, r in decoration_rects(root(), lone) if on)
        require("label" in shown, "a one-line label is shown on the Ports node", repr(shown))
        one_line = shown["label"]
        lone.getParam("label").setValue(LABEL)
        app.clearSelection()
        x, y = lone.getPosition()[0:2]
        w, h = lone.getSize()[0:2]
        root().centerOn(x + w / 2.0, y + h / 2.0)
        yield ("sleep", SETTLE_MS)
        shown = dict((n, r) for n, on, r in decoration_rects(root(), lone) if on)
        require("label" in shown, "a two-line label is shown on the Ports node", repr(shown))
        text = shown["label"]
        check(text[3] >= 1.4 * one_line[3], "the second line makes the label taller (%.1f -> %.1f)" % (one_line[3], text[3]))
        x, y = lone.getPosition()[0:2]
        w, h = lone.getSize()[0:2]
        check(text[0] >= x - 0.5 and text[1] >= y - 0.5 and text[0] + text[2] <= x + w + 0.5 and text[1] + text[3] <= y + h + 0.5,
              "the label lies inside the body (%r in %r)" % (text, (x, y, w, h)))
        hits = [n for n, r in shown.items() if (n == "title" or n.startswith("row:")) and overlap(r, text)]
        check(not hits, "the label is clear of the title and the rows (got %r)" % hits)
        ink = bands_with_ink(text, 2)
        check(ink == [True, True], "both lines of the label are drawn (got %r)" % ink)
        save_crop(lone, "node_style_ports_custom_label.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
