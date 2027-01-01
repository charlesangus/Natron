"""The follow layer of a Roto shape, in the app, on the panning plate of m219_follow_common.py.

A follow writes its motion into the shape's follow layer, a Keyed Curves node in the visible
<Host>FollowLayer Curve Network, which an Export in Add mode adds to the shape's own keys. This
script checks, on a plate whose motion is known:
  per-point    a Per Point follow keys the layer and leaves the shape's own key alone, the composed
               shape is on the known track, and past the followed range it holds the last offset;
  buttons      the viewer's top bar shows Follow Layer Enabled, Clear Follow Layer and Bake Follow
               Layer, icon-only and enabled for the selected shape with a layer;
  graph        the main Node Graph shows the <Host>FollowLayer network and its line, in the driven
               colour, to the Roto node;
  drag         dragging a point at a mid frame puts the composed point where it was dropped, leaves
               the layer unchanged and keys the point's own position, the drop less the layer; undo
               and redo;
  reduce       Reduce Keyframes on the layer (Reduce Target's default) removes layer keys within
               Reduce Tolerance and leaves the own keys; one undo restores it;
  toggle       Follow Layer Enabled off shows the own keys exactly and keeps the layer's keys, on
               shows the composed shape again; undo of each;
  bake         Bake Follow Layer keys the own keys with the composed shape at every key of the layer
               and of the shape, and clears the layer; undo;
  translate    a Translate follow keys translate in the layer only, undo and redo of the follow, then
               bake and undo as above, leaving the other shape's layer alone;
  save-load    saving, resetting and reloading the project gives back both shapes' own keys, layer
               keys and composed values.

Shots (in the output directory, each under a caption strip with the measured state):
  follow-layer-viewer-buttons.png  the viewer's top bar with the three follow layer buttons;
  follow-layer-node-graph.png      the main Node Graph framing Roto1, its FollowLayer network and
                                   the network's drive line to the Roto.

Usage (natron-dev image; see Tests/gui/run-gui-test.sh for the GL/Xvfb setup):
    Tests/gui/run-gui-test.sh Tests/gui/follow_animation_layer.py <Natron AppImage>
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 1500

try:
    import faulthandler
    import html
    import re

    import NatronEngine
    from PySide6.QtCore import QPointF, QRectF, Qt
    from PySide6.QtGui import QColor
    from PySide6.QtWidgets import QAbstractButton, QApplication

    import guitest as gt
    import roto_gui as rg
    import shader_graph_util as sgu
    from guitest import check, report, require
    from m219_follow_common import *
    import m219_follow_common

    m219_follow_common.bind(app)

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    FRAMES = list(range(START, MAIN_LAST + 1))
    MID = START + (MAIN_LAST - START) // 2
    PAST = MAIN_LAST + 3
    SQ3_X, SQ3_Y = 40.0, 40.0
    DRAG_INDEX = 2
    DRAG_PX = (30.0, -20.0)
    DRAG_TOL = 0.05
    LOAD_TIMEOUT_S = 60.0
    MAX_GRAPH_ZOOM = 1.5
    PROJECT_PATH = os.path.join(gt.OUT, "follow_animation_layer.ntpz")

    LAYER_HINTS = {
        "enabled": "Whether the follow layers",
        "clear": "Removes the follow layers",
        "bake": "Moves the follow layers",
    }
    LAYER_LABELS = {"enabled": "Follow Layer Enabled", "clear": "Clear Follow Layer", "bake": "Bake Follow Layer"}

    class State(object):
        pass

    S = State()

    # ---- reading the shapes ------------------------------------------------------------------

    def plain(text):
        return re.sub(r"\s+", " ", html.unescape(re.sub(r"<[^>]*>", " ", text or ""))).strip()

    def layer_params(bez):
        layer = follow_layer(bez, S.roto)
        if layer is None:
            return []
        return [p for p in layer.getParams() if hasattr(p, "getNumKeys") and p.getNumKeys(0) > 0]

    def layer_values(bez, frames):
        return {str(p.getScriptName()): [p.getValueAtTime(t, 0) for t in frames] for p in layer_params(bez)}

    def layer_offset(bez, i, t):
        """What the layer adds to control point i at t, read from its Keyed Curves curves."""
        found = [0.0, 0.0]
        for p in layer_params(bez):
            name = str(p.getScriptName())
            for c, axis in enumerate(("x", "y")):
                if name.endswith("_p%d_%s" % (i, axis)):
                    found[c] = p.getValueAtTime(t, 0)
        return tuple(found)

    def minus_offset(p, off):
        return shifted(p, -off[0], -off[1])

    def own_param_keys(p, dim=0):
        times = []
        for k in range(p.getNumKeys(dim)):
            ok, t = p.getKeyTime(k, dim)
            if ok:
                times.append(float(t))
        return sorted(times)

    def translate_of(bez):
        p = bez.getParam("translate")
        require(p is not None, "%s has a translate parameter" % bez.getScriptName())
        return keep(p)

    def translate_values(bez, frames):
        p = translate_of(bez)
        return {t: (p.getValueAtTime(t, 0), p.getValueAtTime(t, 1)) for t in frames}

    def worst_of(a, b):
        worst = 0.0
        for t in a:
            for i in range(len(a[t])):
                worst = max(worst, max(abs(x - y) for x, y in zip(a[t][i], b[t][i])))
        return worst

    def worst_translate(a, b):
        return max(max(abs(a[t][0] - b[t][0]), abs(a[t][1] - b[t][1])) for t in a)

    def layer_enabled(bez):
        return bool(S.ctx.isFollowLayerEnabled(bez))

    # ---- viewer and graph widgets ------------------------------------------------------------

    def layer_buttons():
        found = {}
        for w in QApplication.allWidgets():
            try:
                if not isinstance(w, QAbstractButton) or not w.isVisible() or rg.ancestor_of_class(w, "ViewerTab") is None:
                    continue
                tip = plain(w.toolTip())
                for key, hint in LAYER_HINTS.items():
                    if hint in tip and key not in found:
                        found[key] = w
            except RuntimeError:
                continue
        return found

    def layer_buttons_ready():
        found = layer_buttons()
        return len(found) == len(LAYER_HINTS) and all(w.isEnabled() for w in found.values())

    def click_layer_button(key, label):
        ok = yield ("until", layer_buttons_ready, POLL_TIMEOUT_S)
        found = layer_buttons()
        require(ok and key in found, "%s: the viewer shows an enabled %s button (found %r)" % (label, LAYER_LABELS[key], sorted(found)))
        found[key].click()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def button_checked():
        w = layer_buttons().get("enabled")
        return w is not None and w.isChecked()

    def root_graph():
        found = [v for v in gt.widgets_of("NodeGraph") if not v.objectName()]
        return keep(found[0]) if found else None

    def drive_lines():
        """(tool tip, pen colour) of each visible line of the main graph drawn for an export."""
        graph = root_graph()
        out = []
        for item in (graph.items() if graph is not None else []):
            try:
                if not item.isVisible():
                    continue
                tip = plain(item.toolTip())
                if "(driven)" in tip:
                    out.append((tip, item.pen().color()))
            except (RuntimeError, AttributeError):
                continue
        return out

    def network_lines():
        name = S.network.getScriptName()
        target = ("------->" + S.roto.getLabel() + ".").replace(" ", "")
        return [(tip, colour) for tip, colour in drive_lines() if name in tip and target in tip.replace(" ", "")]

    def node_box(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return QRectF(x, y, w, h)

    def check_layer_layout(label):
        """No two nodes of the follow layer network overlap, and each export sits right of its Keyed node."""
        if S.network is None:
            check(False, "%s: there is a follow layer network to lay out" % label)
            return
        nodes = [keep(n) for n in S.network.getChildren()]
        boxes = [(n.getScriptName(), node_box(n)) for n in nodes]
        check(all(r.width() > 0 and r.height() > 0 for _n, r in boxes),
              "%s: every node of %s has a size (%r)" % (label, S.network.getScriptName(), [(n, r.width(), r.height()) for n, r in boxes]))
        overlaps = [(a[0], b[0]) for i, a in enumerate(boxes) for b in boxes[i + 1:] if a[1].intersects(b[1])]
        check(not overlaps, "%s: no two nodes of %s overlap (overlapping %r)" % (label, S.network.getScriptName(), overlaps))
        exports = [n for n in nodes if n.getPluginID().endswith("curve_Export")]
        left_of = []
        for e in exports:
            keyed = e.getInput(0)
            if keyed is None or not node_box(e).left() >= node_box(keyed).right():
                left_of.append(e.getScriptName())
        check(exports and not left_of, "%s: each of the %d export(s) sits right of its Keyed node (not right of it: %r)" % (label, len(exports), left_of))

    def to_widget(gl, p):
        origin_x, origin_y, scale_x, scale_y = [float(v) for v in gl.property("natronCanonicalToWidget")]
        return QPointF(origin_x + p[0] * scale_x, origin_y + p[1] * scale_y)

    def widget_scale(gl):
        values = [float(v) for v in gl.property("natronCanonicalToWidget")]
        return values[2], values[3]

    # ---- sections ----------------------------------------------------------------------------

    def section_per_point(scene):
        gt.section("per-point")
        set_project_range(START, MAIN_LAST)
        set_choice(scene.roto, "followRange", "project")
        reset_shapes(scene.ctx)
        yield from ensure_source(scene.roto, scene.gen)
        set_choice(scene.roto, "followModel", MODEL_IDS["Per Point"])
        bez = new_shape(scene.ctx)
        S.bez = bez
        S.p0 = [pos(bez, i, START) for i in range(POINTS)]
        select_shapes([bez])
        yield from go_to(START)
        yield from run_follow(scene, "followForwardToEnd", "per point, forward to the end")

        S.network = None
        for node in app.getChildren():
            if node.getScriptName().startswith(scene.roto.getScriptName() + "FollowLayer"):
                S.network = keep(node)
        check(S.network is not None, "per point: the follow made a %sFollowLayer network in the project" % scene.roto.getScriptName())
        check(follow_layer(bez, scene.roto) is not None, "per point: the network holds the shape's Keyed Curves node")
        check(keys_of(bez) == [float(START)], "per point: the shape keeps its own key only (keys %r)" % (keys_of(bez),))
        layer = layer_keys(bez, scene.roto)
        check(layer == [float(t) for t in FRAMES], "per point: the layer is keyed on every frame of the range (keys %r)" % (layer,))
        check(layer_enabled(bez), "per point: the layer shows on the shape")
        worst = max_deviation(bez, FRAMES, lambda t, i: shifted(S.p0[i], *known_shift(t)))
        check(worst <= POS_TOL, "per point: the composed shape is within %.2f px of the known track (largest error %.4f)" % (POS_TOL, worst))
        held = max_deviation(bez, [PAST], lambda t, i: pos(bez, i, MAIN_LAST))
        check(held <= UNCHANGED_TOL, "per point: past the followed range, at frame %d, the shape holds the last offset (moved %.2e from frame %d)" % (PAST, held, MAIN_LAST))
        report("NOTE per point: layer keys %r, largest error %.4f px" % (layer, worst))
        check_layer_layout("per point layout")

    def section_buttons(scene):
        gt.section("buttons")
        select_shapes([S.bez])
        yield from go_to(MAIN_LAST)
        ok = yield ("until", layer_buttons_ready, POLL_TIMEOUT_S)
        found = layer_buttons()
        missing = sorted(set(LAYER_HINTS) - set(found))
        check(ok and not missing, "buttons: the viewer shows the three follow layer buttons, enabled for the selected shape (missing %r, disabled %r)"
              % (missing, sorted(k for k, w in found.items() if not w.isEnabled())))
        off_screen = sorted(k for k, w in found.items() if not on_screen(w))
        check(not off_screen, "buttons: every follow layer button is on screen (off screen %r)" % off_screen)
        texts = {k: str(w.text()) for k, w in found.items() if w.text()}
        check(not texts, "buttons: the follow layer buttons show icons, no text (%r)" % texts)
        for key, w in found.items():
            tip = plain(w.toolTip())
            check(LAYER_LABELS[key] in tip, "buttons: the %s tool tip names the action (%r)" % (key, tip))
        enabled = found.get("enabled")
        check(enabled is not None and enabled.isCheckable() and enabled.isChecked(),
              "buttons: Follow Layer Enabled is a toggle, on for a shape whose layer shows")
        yield from settle()
        shot("follow-layer-viewer-buttons.png", "Roto viewer top bar at frame %d: Follow Layer Enabled (on), Clear Follow Layer and Bake Follow Layer for %s, %d of %d buttons found"
             % (MAIN_LAST, S.bez.getLabel(), len(found), len(LAYER_HINTS)))

    def section_graph(scene):
        gt.section("graph")
        if S.network is None:
            check(False, "graph: there is a follow layer network to show")
            return
        graph = sgu.show_root_graph(app)
        require(graph is not None, "graph: the main Node Graph is showing")
        ok = yield ("until", lambda: bool(network_lines()), POLL_TIMEOUT_S)
        lines = network_lines()
        check(ok, "graph: the Node Graph draws a line from %s to %s (export lines %r)"
              % (S.network.getScriptName(), scene.roto.getScriptName(), [tip for tip, _c in drive_lines()]))
        driven = NatronEngine.natron.getSettings().getParam("drivenColor")
        want = QColor.fromRgbF(*[driven.getValue(d) for d in range(3)])
        colours = [c for _tip, c in lines]
        check(colours and all(c.rgb() == want.rgb() for c in colours),
              "graph: the line is drawn in the driven colour (%r, want %s)" % ([c.name() for c in colours], want.name()))

        nodes = [scene.roto, S.network]
        boxes = {}
        for node in nodes:
            x, y = node.getPosition()[0:2]
            w, h = node.getSize()[0:2]
            boxes[node.getScriptName()] = QRectF(x, y, w, h)
        rect = None
        for r in boxes.values():
            rect = QRectF(r) if rect is None else rect.united(r)
        rect = rect.adjusted(-80, -80, 80, 80)
        vp = graph.viewport()
        zoom = min(MAX_GRAPH_ZOOM, vp.width() / rect.width(), vp.height() / rect.height())
        graph.resetTransform()
        graph.scale(zoom, zoom)
        graph.centerOn(rect.center())
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        view = graph.viewport().rect()
        framed = True
        for name, r in boxes.items():
            drawn = graph.mapFromScene(r).boundingRect()
            inside = view.contains(drawn)
            framed = framed and inside
            check(inside, "graph: the view frames %s (%r in %r)" % (name, drawn, view))
        yield from settle()
        shot("follow-layer-node-graph.png", "Node Graph: %s and its follow layer network %s, with %d drive line(s) in the driven colour to %s%s"
             % (scene.roto.getScriptName(), S.network.getScriptName(), len(lines), scene.roto.getScriptName(), "" if framed else " (not all framed)"))

    def section_drag(scene):
        gt.section("drag")
        bez = S.bez
        yield from go_to(MID)
        gl = rg.viewer_gl()
        require(gl is not None, "drag: the viewer is visible")
        keep(gl)
        tree = shape_tree(bez.getLabel())
        if tree is not None:
            # With the whole shape selected a drag would carry every point, not the one under the cursor.
            tree.clearSelection()
            QApplication.processEvents()
        rg.send_key(gl, Qt.Key_Escape)
        yield ("sleep", SETTLE_MS)

        frames = FRAMES + [PAST]
        before = snapshot(bez, [MID])
        layer_before = layer_values(bez, frames)
        own_before = keys_of(bez)
        start = to_widget(gl, before[MID][DRAG_INDEX])
        # The viewer takes move events at whole pixels but the press where it was sent, so a press
        # off the pixel grid would add its fraction to the drag.
        start = QPointF(round(start.x()), round(start.y()))
        end = start + QPointF(DRAG_PX[0], DRAG_PX[1])
        sx, sy = widget_scale(gl)
        dx, dy = DRAG_PX[0] / sx, DRAG_PX[1] / sy
        rg.drag(gl, start, end)
        yield ("sleep", SETTLE_MS)

        after = snapshot(bez, [MID])
        want = shifted(before[MID][DRAG_INDEX], dx, dy)
        off = deviation(after[MID][DRAG_INDEX], want)
        report("NOTE drag: point %d at frame %d from %r to %r (want %r)" % (DRAG_INDEX, MID, before[MID][DRAG_INDEX], after[MID][DRAG_INDEX], want))
        check(off <= DRAG_TOL, "drag: the composed point lands where it was dropped, (%.2f, %.2f) px away, within %.2f (off %.3f)" % (dx, dy, DRAG_TOL, off))
        others = max(deviation(after[MID][i], before[MID][i]) for i in range(POINTS) if i != DRAG_INDEX)
        check(others <= KEY_TOL, "drag: the other points stay where they were (moved %.2e)" % others)
        check(layer_values(bez, frames) == layer_before, "drag: the follow layer is unchanged")
        check(keys_of(bez) == sorted(set(own_before) | {float(MID)}), "drag: the drag keys the shape's own key at frame %d (keys %r)" % (MID, keys_of(bez)))
        S.drag_offset = layer_offset(bez, DRAG_INDEX, MID)
        S.own_mid = minus_offset(after[MID][DRAG_INDEX], S.drag_offset)
        report("NOTE drag: layer offset at frame %d %r, own position expected %r" % (MID, S.drag_offset, S.own_mid))

        check(rg.trigger("undo"), "drag: Edit > Undo is available after the drag")
        yield ("sleep", SEEK_MS)
        back = worst_of(snapshot(bez, [MID]), before)
        check(back <= KEY_TOL and keys_of(bez) == own_before and layer_values(bez, frames) == layer_before,
              "drag: undo puts the point and the own keys back and leaves the layer (moved %.2e, keys %r)" % (back, keys_of(bez)))
        check(rg.trigger("redo"), "drag: Edit > Redo is available after the undo")
        yield ("sleep", SEEK_MS)
        again = worst_of(snapshot(bez, [MID]), after)
        check(again <= KEY_TOL and float(MID) in keys_of(bez), "drag: redo brings the drag back (off %.2e, keys %r)" % (again, keys_of(bez)))

    def own_expected(t, i):
        if i == DRAG_INDEX and t >= MID:
            return S.own_mid
        return S.p0[i]

    def section_reduce(scene):
        gt.section("reduce")
        bez = S.bez
        frames = FRAMES + [PAST]
        before = snapshot(bez, frames)
        own_before = keys_of(bez)
        layer_before = layer_keys(bez, scene.roto)
        tolerance = param(scene.roto, "reduceTolerance").getValue()
        check(param(scene.roto, "reduceTarget").getValue() == 1, "reduce: Reduce Target defaults to Follow Layer")
        set_choice(scene.roto, "reduceRange", "allKeyframes")
        select_shapes([bez])
        press(scene.roto, "reduceKeyframes")
        yield from settle(SETTLE_MS)
        layer = layer_keys(bez, scene.roto)
        worst = max_deviation(bez, FRAMES, lambda t, i: before[t][i])
        report("NOTE reduce: layer keys %r -> %r, largest change %.3f px at tolerance %.2f" % (layer_before, layer, worst, tolerance))
        check(0 < len(layer) < len(layer_before), "reduce: the layer loses keys (keys %r, were %r)" % (layer, layer_before))
        check(keys_of(bez) == own_before, "reduce: the shape's own keys stay (keys %r, were %r)" % (keys_of(bez), own_before))
        check(worst <= tolerance + 1e-6, "reduce: the composed shape stays within %.2f px (largest change %.3f)" % (tolerance, worst))

        check(rg.trigger("undo"), "reduce: Edit > Undo is available after Reduce Keyframes")
        yield ("sleep", SEEK_MS)
        back = worst_of(snapshot(bez, frames), before)
        check(layer_keys(bez, scene.roto) == layer_before and keys_of(bez) == own_before and back <= UNCHANGED_TOL,
              "reduce: one undo puts back every layer key (keys %r, moved %.2e)" % (layer_keys(bez, scene.roto), back))

    def section_toggle(scene):
        gt.section("toggle")
        bez = S.bez
        frames = FRAMES + [PAST]
        composed = snapshot(bez, frames)
        layer_before = layer_keys(bez, scene.roto)
        # Between its own keys the dragged point interpolates; only the keyed and held frames are known exactly.
        own_frames = [t for t in frames if t == START or t >= MID]
        select_shapes([bez])

        def shows_own(label):
            worst = max_deviation(bez, own_frames, own_expected)
            check(not layer_enabled(bez), "%s: the layer is off" % label)
            check(worst <= KEY_TOL, "%s: the shape shows its own keys exactly (largest difference %.2e)" % (label, worst))
            check(layer_keys(bez, scene.roto) == layer_before, "%s: the layer keeps its keys (keys %r)" % (label, layer_keys(bez, scene.roto)))

        def shows_composed(label):
            worst = worst_of(snapshot(bez, frames), composed)
            check(layer_enabled(bez), "%s: the layer is on" % label)
            check(worst <= UNCHANGED_TOL, "%s: the shape shows its own keys plus the layer again (largest difference %.2e)" % (label, worst))

        yield from click_layer_button("enabled", "toggle off")
        shows_own("toggle off")
        check(not button_checked(), "toggle off: the Follow Layer Enabled button is off")
        check(rg.trigger("undo"), "toggle off: Edit > Undo is available")
        yield ("sleep", SEEK_MS)
        shows_composed("undo of toggle off")
        check(rg.trigger("redo"), "toggle off: Edit > Redo is available")
        yield ("sleep", SEEK_MS)
        shows_own("redo of toggle off")

        yield from click_layer_button("enabled", "toggle on")
        shows_composed("toggle on")
        check(button_checked(), "toggle on: the Follow Layer Enabled button is on")
        check(rg.trigger("undo"), "toggle on: Edit > Undo is available")
        yield ("sleep", SEEK_MS)
        shows_own("undo of toggle on")
        check(rg.trigger("redo"), "toggle on: Edit > Redo is available")
        yield ("sleep", SEEK_MS)
        shows_composed("redo of toggle on")

    def section_bake(scene):
        gt.section("bake")
        bez = S.bez
        frames = FRAMES + [PAST]
        composed = snapshot(bez, frames)
        own_before = keys_of(bez)
        layer_before = layer_keys(bez, scene.roto)
        keyed = sorted(set(own_before) | set(layer_before))
        select_shapes([bez])
        yield from click_layer_button("bake", "bake")
        baked = snapshot(bez, keyed)
        worst = max(deviation(baked[t][i], composed[t][i]) for t in keyed for i in range(POINTS))
        report("NOTE bake: own keys %r -> %r" % (own_before, keys_of(bez)))
        check(layer_keys(bez, scene.roto) == [] and not layer_enabled(bez), "bake: the layer is cleared (keys %r)" % (layer_keys(bez, scene.roto),))
        check(keys_of(bez) == keyed, "bake: the shape is keyed at every key of the layer and its own (keys %r, want %r)" % (keys_of(bez), keyed))
        check(worst <= KEY_TOL, "bake: at those keys the shape shows what it showed with the layer on (largest difference %.2e)" % worst)

        check(rg.trigger("undo"), "bake: Edit > Undo is available after Bake Follow Layer")
        yield ("sleep", SEEK_MS)
        back = worst_of(snapshot(bez, frames), composed)
        check(keys_of(bez) == own_before and layer_keys(bez, scene.roto) == layer_before and layer_enabled(bez) and back <= UNCHANGED_TOL,
              "bake: one undo gives back the own keys and the layer (own %r, layer %d keys, moved %.2e)" % (keys_of(bez), len(layer_keys(bez, scene.roto)), back))

    def section_translate(scene):
        gt.section("translate")
        yield from ensure_source(scene.roto, scene.gen)
        set_choice(scene.roto, "followModel", MODEL_IDS["Translate"])
        bez = new_shape(scene.ctx, SQ3_X, SQ3_Y)
        S.moved = bez
        frames = FRAMES + [PAST]
        points_before = snapshot(bez, [START, MAIN_LAST])
        translate = translate_of(bez)
        own_before = own_param_keys(translate)
        values_before = translate_values(bez, frames)
        first_layer = layer_values(S.bez, frames)
        select_shapes([bez])
        yield from go_to(START)
        yield from run_follow(scene, "followForwardToEnd", "translate, forward to the end")

        done = translate_values(bez, frames)
        want = known_shift(MAIN_LAST)
        got = done[MAIN_LAST]
        err = max(abs(got[0] - want[0]), abs(got[1] - want[1]))
        check(err <= POS_TOL, "translate: translate at frame %d is (%d, %d) within %.2f px (got %.3f, %.3f)" % (MAIN_LAST, want[0], want[1], POS_TOL, got[0], got[1]))
        check(own_param_keys(translate) == own_before, "translate: translate's own keys are untouched (%r -> %r)" % (own_before, own_param_keys(translate)))
        check(worst_of(snapshot(bez, [START, MAIN_LAST]), points_before) <= UNCHANGED_TOL, "translate: the points stay where they were")
        layer = layer_keys(bez, scene.roto)
        check(float(MAIN_LAST) in layer and follow_layer(bez, scene.roto) is not None, "translate: the shape has its own follow layer, keyed to frame %d (keys %r)" % (MAIN_LAST, layer))
        check(layer_values(S.bez, frames) == first_layer, "translate: the other shape's layer is left alone")
        held = worst_translate({PAST: done[PAST]}, {PAST: done[MAIN_LAST]})
        check(held <= UNCHANGED_TOL, "translate: past the range, at frame %d, translate holds the last offset (moved %.2e)" % (PAST, held))
        check_layer_layout("translate layout")

        check(rg.trigger("undo"), "translate: Edit > Undo is available after the follow")
        yield ("sleep", SEEK_MS)
        check(layer_keys(bez, scene.roto) == [] and worst_translate(translate_values(bez, frames), values_before) <= UNCHANGED_TOL,
              "translate: undo removes the layer and gives translate back (layer keys %r)" % (layer_keys(bez, scene.roto),))
        check(rg.trigger("redo"), "translate: Edit > Redo is available after the undo")
        yield ("sleep", SETTLE_MS)
        check(layer_keys(bez, scene.roto) == layer and worst_translate(translate_values(bez, frames), done) <= UNCHANGED_TOL,
              "translate: redo brings the follow back (layer keys %r)" % (layer_keys(bez, scene.roto),))

        keyed = sorted(set(own_before) | set(layer))
        select_shapes([bez])
        yield from click_layer_button("bake", "translate bake")
        baked = translate_values(bez, keyed)
        worst = worst_translate(baked, {t: done[t] for t in keyed})
        check(layer_keys(bez, scene.roto) == [], "translate bake: the layer is cleared (keys %r)" % (layer_keys(bez, scene.roto),))
        check(own_param_keys(translate) == keyed, "translate bake: translate is keyed at every layer key (keys %r)" % (own_param_keys(translate),))
        check(worst <= KEY_TOL, "translate bake: translate keeps the composed values at those keys (largest difference %.2e)" % worst)
        check(layer_values(S.bez, frames) == first_layer, "translate bake: the unselected shape's layer is left alone")

        check(rg.trigger("undo"), "translate bake: Edit > Undo is available")
        yield ("sleep", SEEK_MS)
        back = worst_translate(translate_values(bez, frames), done)
        check(own_param_keys(translate) == own_before and layer_keys(bez, scene.roto) == layer and back <= UNCHANGED_TOL,
              "translate bake: one undo gives back translate's keys and the layer (keys %r, moved %.2e)" % (own_param_keys(translate), back))

    def saved_state(bez, frames):
        return {
            "own": keys_of(bez),
            "layer": layer_keys(bez, S.roto),
            "enabled": layer_enabled(bez),
            "points": snapshot(bez, frames),
            "translate": translate_values(bez, frames),
        }

    def section_save_load(scene):
        gt.section("save-load")
        frames = FRAMES + [PAST]
        names = [S.bez.getScriptName(), S.moved.getScriptName()]
        roto_name = scene.roto.getScriptName()
        saved = {name: saved_state(bez, frames) for name, bez in zip(names, (S.bez, S.moved))}
        require(app.saveProjectAs(PROJECT_PATH), "save the project to " + PROJECT_PATH)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        reloaded = app.loadProject(PROJECT_PATH)
        require(reloaded is not None, "reopen " + PROJECT_PATH)
        keep(reloaded)
        m219_follow_common.bind(reloaded)
        ok = yield ("until", lambda: reloaded.getNode(roto_name) is not None, LOAD_TIMEOUT_S)
        require(ok, "the Roto is back after reopening")
        S.roto = keep(reloaded.getNode(roto_name))
        S.ctx = keep(S.roto.getRotoContext())
        shapes = {}
        for name in names:
            item = S.ctx.getItemByName(name)
            require(item is not None, "the reopened Roto has %s" % name)
            shapes[name] = keep(item)

        def matches():
            return all(worst_of(snapshot(shapes[n], frames), saved[n]["points"]) <= UNCHANGED_TOL
                       and worst_translate(translate_values(shapes[n], frames), saved[n]["translate"]) <= UNCHANGED_TOL for n in names)

        # The layer reaches the shapes once the reopened network has cooked.
        yield ("until", matches, LOAD_TIMEOUT_S)
        for name in names:
            got = saved_state(shapes[name], frames)
            want = saved[name]
            check(got["own"] == want["own"], "save-load: %s keeps its own keys (%r, saved %r)" % (name, got["own"], want["own"]))
            check(got["layer"] == want["layer"], "save-load: %s keeps its layer keys (%r, saved %r)" % (name, got["layer"], want["layer"]))
            check(got["enabled"] == want["enabled"], "save-load: %s keeps its layer %s" % (name, "on" if want["enabled"] else "off"))
            points = worst_of(got["points"], want["points"])
            moved = worst_translate(got["translate"], want["translate"])
            check(points <= UNCHANGED_TOL and moved <= UNCHANGED_TOL,
                  "save-load: %s shows the same composed points and translate (differences %.2e, %.2e)" % (name, points, moved))

    def steps():
        scene = yield from start_scene()
        yield from open_scene_roto(scene)
        S.roto = scene.roto
        S.ctx = scene.ctx
        yield from section_per_point(scene)
        yield from section_buttons(scene)
        yield from section_graph(scene)
        yield from section_drag(scene)
        yield from section_reduce(scene)
        yield from section_toggle(scene)
        yield from section_bake(scene)
        yield from section_translate(scene)
        yield from section_save_load(scene)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
