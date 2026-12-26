"""Pipe label placement options. A Merge fed from above (B, vertical), from above-left (A, diagonal) and
from the right (Mask, horizontal), a Blur whose Source and Mask dangle, a Grade under the Merge with a
dangling Mask, and a Constant feeding a Blur just below it, whose pipe is shorter than its label.

For each combination of the Pipe Label Placement, Pipe Label Plate and Pipe Label Along Pipe
preferences below it takes one shot of the node graph at zoom 1 and one at zoom 0.5, and checks:
the short pipe's label is hidden; the labels of the Merge's inputs never overlap; in Beside Pipe the
text (and its plate) of every shown label stays clear of its pipe's stroke; in Near Input the label's
centre sits the text's width plus 12 px along the pipe from its input end; with Plate on every shown
label has a plate, and with Along Pipe the labels turn with their pipe, never upside down. Switching
from Middle to Beside Pipe moves the labels without reloading the graph, and zoomed out to the
graph's low level of detail the labels are not drawn. The preferences are restored at the end.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    NATRON_GUI_TEST_OUT=build/m653/out Tests/gui/run-gui-test.sh Tests/gui/m653_pipe_labels.py build/fast/App/Natron
Shots (the node graph viewport, one file each): m653-<style>-zoom1.png and m653-<style>-zoom05.png
for the styles middle, middle-plate, beside, beside-plate, near-input and beside-along.

Labels are read through the NodeGraph's edgeLabelGeometry test hook.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 5.0
WATCHDOG_S = 280
SETTLE_MS = 400
PLACEMENT_MIDDLE = 0
PLACEMENT_BESIDE = 1
PLACEMENT_NEAR_INPUT = 2
PLACEMENT_IDS = ["middle", "besidePipe", "nearInput"]
LABELS = {"pipeLabelPlacement": "Pipe Label Placement", "pipeLabelPlate": "Pipe Label Plate",
          "pipeLabelAlongPipe": "Pipe Label Along Pipe"}
DEFAULTS = {"pipeLabelPlacement": PLACEMENT_MIDDLE, "pipeLabelPlate": False, "pipeLabelAlongPipe": False}
# (shot name, placement, plate, along pipe)
STYLES = [
    ("middle", PLACEMENT_MIDDLE, False, False),
    ("middle-plate", PLACEMENT_MIDDLE, True, False),
    ("beside", PLACEMENT_BESIDE, False, False),
    ("beside-plate", PLACEMENT_BESIDE, True, False),
    ("near-input", PLACEMENT_NEAR_INPUT, False, False),
    ("beside-along", PLACEMENT_BESIDE, False, True),
]
# Gui/EdgeLabelPlacement.h kPipeLabelNearInputMargin.
NEAR_INPUT_MARGIN = 12.0
NEAR_INPUT_TOLERANCE = 2.0
# Below NATRON_NODEGRAPH_LOW_DETAIL_TEXT_HEIGHT_PX (4) over the font height, the graph is at its low
# level of detail.
LOW_DETAIL_ZOOM = 0.15
# How far a pixel's channels may be from the text colour to count as text.
TEXT_COLOUR_TOLERANCE = 40
# Scene gap between the short pipe's two nodes, under the width of the word "Source".
SHORT_GAP = 14.0

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    settings = NatronEngine.natron.getSettings()
    _saved_prefs = {}

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    # Looked up afresh after every event pass: a child wrapper does not survive processEvents().
    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def create(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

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

    def input_index(node, label):
        for i in range(node.getMaxInputCount()):
            if str(node.getInputLabel(i)) == label:
                return i
        labels = [str(node.getInputLabel(i)) for i in range(node.getMaxInputCount())]
        require(False, "%s has an input labelled %s" % (node.getScriptName(), label), "inputs %r" % labels)
        return -1

    def label_of(node, input_nb):
        """The input label as laid out, as a dict, or None."""
        got = QMetaObject.invokeMethod(root_graph(), "edgeLabelGeometry", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()), Q_ARG(int, input_nb))
        if not got:
            return None
        corners = [(got[i], got[i + 1]) for i in range(9, 17, 2)]
        plate = [(got[i], got[i + 1]) for i in range(17, 25, 2)] if int(got[8]) and len(got) >= 25 else []
        return {"visible": bool(got[0]), "text": str(got[1]), "rotation": float(got[2]),
                "p1": (got[3], got[4]), "p2": (got[5], got[6]), "pen": float(got[7]),
                "corners": corners, "plate": plate}

    def shown_labels(nodes):
        """(name, label, connected) for every shown input label of the nodes."""
        out = []
        for node in nodes:
            for i in range(node.getMaxInputCount()):
                lab = label_of(node, i)
                if lab is not None and lab["visible"]:
                    out.append(("%s.%s" % (node.getScriptName(), lab["text"]), lab, node.getInput(i) is not None))
        return out

    def signed_distance(p1, p2, q):
        dx, dy = p2[0] - p1[0], p2[1] - p1[1]
        n = (dx * dx + dy * dy) ** 0.5
        if n <= 0.0:
            return 0.0
        return ((q[0] - p1[0]) * dy - (q[1] - p1[1]) * dx) / n

    def clearance(lab, polygon):
        """How far the convex polygon stays from the pipe's line, negative when it straddles it."""
        ds = [signed_distance(lab["p1"], lab["p2"], q) for q in polygon]
        if min(ds) >= 0.0:
            return min(ds)
        if max(ds) <= 0.0:
            return -max(ds)
        return -1.0

    def polygons_overlap(a, b):
        """Separating-axis test for two convex quads."""
        for poly in (a, b):
            for i in range(len(poly)):
                p, q = poly[i], poly[(i + 1) % len(poly)]
                axis = (q[1] - p[1], p[0] - q[0])
                pa = [axis[0] * v[0] + axis[1] * v[1] for v in a]
                pb = [axis[0] * v[0] + axis[1] * v[1] for v in b]
                if max(pa) <= min(pb) or max(pb) <= min(pa):
                    return False
        return True

    def centre_of(polygon):
        return (sum(v[0] for v in polygon) / len(polygon), sum(v[1] for v in polygon) / len(polygon))

    def length(a, b):
        return ((b[0] - a[0]) ** 2 + (b[1] - a[1]) ** 2) ** 0.5

    def show(nodes, zoom):
        xs, ys = [], []
        for n in nodes:
            x, y = n.getPosition()
            w, h = n.getSize()
            xs += [x, x + w]
            ys += [y, y + h]
        graph = root_graph()
        graph.resetTransform()
        graph.scale(zoom, zoom)
        graph.centerOn((min(xs) + max(xs)) / 2.0, (min(ys) + max(ys)) / 2.0)
        QApplication.processEvents()

    def shoot(name):
        graph = root_graph()
        vp = graph.viewport()
        origin = vp.mapToGlobal(vp.rect().topLeft())
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), vp.width(), vp.height())
        path = os.path.join(gt.OUT, name)
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def text_colour():
        p = settings.getParam("text")
        return tuple(int(round(max(0.0, min(1.0, p.getValue(i))) * 255)) for i in range(3))

    def text_pixels(polygon):
        """The pixels of the node graph viewport within the polygon's bounds drawn in the text colour."""
        graph = root_graph()
        image = graph.viewport().grab().toImage()
        ratio = image.devicePixelRatio()
        pts = [graph.mapFromScene(QPointF(v[0], v[1])) for v in polygon]
        x0 = int(min(p.x() for p in pts) * ratio)
        x1 = int(max(p.x() for p in pts) * ratio) + 1
        y0 = int(min(p.y() for p in pts) * ratio)
        y1 = int(max(p.y() for p in pts) * ratio) + 1
        colour = text_colour()
        count = 0
        for x in range(max(0, x0), min(image.width(), x1 + 1)):
            for y in range(max(0, y0), min(image.height(), y1 + 1)):
                c = image.pixelColor(x, y)
                if all(abs(a - b) <= TEXT_COLOUR_TOLERANCE for a, b in zip((c.red(), c.green(), c.blue()), colour)):
                    count += 1
        return count

    def steps():
        gt.section("m653-pipe-labels")
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        win = main_window()
        require(win is not None, "found the main window")

        for name, value in sorted(DEFAULTS.items()):
            p = settings.getParam(name)
            require(p is not None, "Preferences have a parameter named " + name)
            check(p.getDefaultValue() == value, "%s defaults to %r (got %r)" % (name, value, p.getDefaultValue()))
            check(p.getLabel() == LABELS[name], "%s is labelled %r (got %r)" % (name, LABELS[name], p.getLabel()))
        options = [str(o) for o in settings.getParam("pipeLabelPlacement").getOptions()]
        check(options == PLACEMENT_IDS, "the placements are %r (got %r)" % (PLACEMENT_IDS, options))
        for name, value in sorted(DEFAULTS.items()):
            set_pref(name, value)

        merge = create("Merge", 400, 300)
        b_src = create("Constant", 400, 60)
        a_src = create("Constant", 120, 120)
        m_src = create("Constant", 760, 300)
        merge.connectInput(input_index(merge, "B"), b_src)
        merge.connectInput(input_index(merge, "A"), a_src)
        merge.connectInput(input_index(merge, "Mask"), m_src)
        lone = create("Blur", 100, 470)
        grade = create("Grade", 400, 470)
        grade.connectInput(input_index(grade, "Source"), merge)
        short_src = create("Constant", 760, 440)
        _, sh = short_src.getSize()
        short_dst = create("Blur", 760, 440 + sh + SHORT_GAP)
        short_dst.connectInput(input_index(short_dst, "Source"), short_src)
        nodes = [merge, b_src, a_src, m_src, lone, grade, short_src, short_dst]
        labelled = [merge, lone, grade, short_dst]
        merge_inputs = [input_index(merge, "A"), input_index(merge, "B"), input_index(merge, "Mask")]
        app.clearSelection()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        require(root_graph() is not None, "a visible node graph")
        show(nodes, 1.0)
        yield ("sleep", SETTLE_MS)

        previous = None
        for style, placement, plate, along in STYLES:
            gt.section("m653-" + style)
            show(nodes, 1.0)
            set_pref("pipeLabelPlacement", placement)
            set_pref("pipeLabelPlate", plate)
            set_pref("pipeLabelAlongPipe", along)
            b_label = lambda: label_of(merge, input_index(merge, "B"))
            ok = yield ("until", lambda: b_label() is not None and bool(b_label()["plate"]) == plate, POLL_TIMEOUT_S)
            check(ok, "the B label's plate follows the preference without a graph reload")
            if previous is not None and previous[1] == PLACEMENT_MIDDLE and placement == PLACEMENT_BESIDE:
                moved = length(centre_of(previous[2]), centre_of(b_label()["corners"])) > 1.0
                check(moved, "switching from Middle to Beside Pipe moves the B label at once (%r -> %r)"
                      % (centre_of(previous[2]), centre_of(b_label()["corners"])))
            yield ("sleep", SETTLE_MS)

            short = label_of(short_dst, input_index(short_dst, "Source"))
            require(short is not None, "the short pipe has a label")
            report("NOTE short pipe %.1f long, label %r" % (length(short["p1"], short["p2"]), short["text"]))
            check(not short["visible"], "the label of a pipe shorter than it is hidden")

            labels = shown_labels(labelled)
            report("NOTE shown labels: %s" % ", ".join(n for n, _, _ in labels))
            merge_labels = [label_of(merge, i) for i in merge_inputs]
            merge_labels = [lab for lab in merge_labels if lab is not None and lab["visible"]]
            check(len(merge_labels) == 3, "the Merge's A, B and Mask labels are shown (%d)" % len(merge_labels))
            for i in range(len(merge_labels)):
                for j in range(i + 1, len(merge_labels)):
                    a, b = merge_labels[i], merge_labels[j]
                    check(not polygons_overlap(a["corners"], b["corners"]),
                          "the Merge's %s and %s labels do not overlap" % (a["text"], b["text"]))

            for name, lab, connected in labels:
                check(bool(lab["plate"]) == plate, "%s %s a plate" % (name, "has" if plate else "has no"))
                if along:
                    check(-90.0 < lab["rotation"] <= 90.0, "%s turns along its pipe upright (%.1f degrees)" % (name, lab["rotation"]))
                else:
                    check(lab["rotation"] == 0.0, "%s stays level (%.1f degrees)" % (name, lab["rotation"]))
                if placement == PLACEMENT_BESIDE:
                    for what, polygon in (("text", lab["corners"]), ("plate", lab["plate"])):
                        if not polygon:
                            continue
                        c = clearance(lab, polygon)
                        check(c >= lab["pen"] / 2.0, "%s's %s stays off its pipe (clearance %.1f, pen %.1f)"
                              % (name, what, c, lab["pen"]))
                # An unconnected input's arrow is too short for Near Input, which then places its
                # label as Beside Pipe.
                if placement == PLACEMENT_NEAR_INPUT and connected:
                    p1, p2 = lab["p1"], lab["p2"]
                    n = length(p1, p2)
                    centre = centre_of(lab["corners"])
                    along_d = ((centre[0] - p1[0]) * (p2[0] - p1[0]) + (centre[1] - p1[1]) * (p2[1] - p1[1])) / n
                    width = length(lab["corners"][0], lab["corners"][1])
                    expected = width + NEAR_INPUT_MARGIN
                    check(abs(along_d - expected) <= NEAR_INPUT_TOLERANCE,
                          "%s's centre is %.1f along its pipe from the input end (expected %.1f)" % (name, along_d, expected))
            if along:
                a_label = label_of(merge, input_index(merge, "A"))
                check(a_label is not None and abs(a_label["rotation"]) > 5.0,
                      "the diagonal A label turns with its pipe (%.1f degrees)" % (a_label["rotation"] if a_label else 0.0))

            shoot("m653-%s-zoom1.png" % style)
            show(nodes, 0.5)
            yield ("sleep", SETTLE_MS)
            shoot("m653-%s-zoom05.png" % style)
            previous = (style, placement, b_label()["corners"])

        gt.section("m653-low-detail")
        set_pref("pipeLabelPlacement", PLACEMENT_BESIDE)
        set_pref("pipeLabelPlate", False)
        set_pref("pipeLabelAlongPipe", False)
        show(nodes, 1.0)
        yield ("sleep", SETTLE_MS)
        b = label_of(merge, input_index(merge, "B"))
        require(b is not None and b["visible"], "the B label is shown")
        near = text_pixels(b["corners"])
        check(near > 0, "at zoom 1 the B label is drawn (%d text pixels)" % near)
        show(nodes, LOW_DETAIL_ZOOM)
        yield ("sleep", SETTLE_MS)
        far = text_pixels(label_of(merge, input_index(merge, "B"))["corners"])
        check(far == 0, "at the low level of detail the B label is not drawn (%d text pixels)" % far)
        show(nodes, 1.0)

        restore_prefs()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
