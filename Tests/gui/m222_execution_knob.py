"""The Execution knob, the amber C badge of a forced-GPU fallback and the GPU overlay's C and G device badges, on
CheckerBoard -> Blur -> Grade -> Group (holding a Blur) -> Viewer.

Whether a GPU is usable is read from natron.log ("GPU compute ready on" or "GPU compute is unavailable:"), and
that picks the half that runs; the knob's layout is checked either way.

No GPU (the remote --gui jobs: auto mode refuses lavapipe):
  knob     Blur has an Execution choice of Auto, CPU and GPU on its Node page
  badge    with the overlay off, Blur forced to GPU is listed in the graph's forcedFallbackBadges as
           "forced GPU, ran CPU: no GPU device"; the Group forced to GPU gets one that names its child Blur
  clear    setting Auto on both hides both badges
  overlay  with Shift+G on, the overlay's deviceBadges property lists CPU for every rendered node, with ",forced"
           on the forced ones and ",fallback" on the fallen-back Blur, which the overlay leaves to the node's own
           amber badge; no badge the overlay draws reaches the P of the passed-through Grade beside it. Then the
           CheckerBoard on CPU is purple, the Blur amber, the Grade grey beside its P and the Group on Auto grey
  pixels   the viewer shows the same pixels before and after every Execution change, both right after it and after
           the re-render that follows. The cache survives such a change, so Cache > Clear All Caches forces the
           re-render a badge needs: an edit to a parameter would change the pixels, or leave the Blur above it cached
With a GPU:
  gpu      with CheckerBoard -> non-identity Grade -> Blur -> non-identity Grade, both Grades forced to GPU and the
           Blur forced to CPU, each Grade is badged GPU,forced under the weight threshold and the Blur CPU,forced;
           the overlay labels the pipe from the upstream Grade's region into the Blur "forced CPU"

Screenshots in $NATRON_GUI_TEST_OUT, the full window: m222_badge_nogpu.png and m222_overlay_nogpu.png, or
m222_overlay_gpu.png. The node graph alone at 100% zoom: m222_badges_100_nogpu.png or m222_badges_100_gpu.png. One node
at BADGE_ZOOM: m222_badge_*.png.

Usage (no GPU, as the remote --gui jobs run it):
    Tests/gui/run-gui-test.sh Tests/gui/m222_execution_knob.py
With a GPU (lavapipe counts under NATRON_GPU=force):
    docker exec -e NATRON_GPU=force -w /home/bosley/git/Natron natron-dev-gpu \\
        Tests/gui/run-gui-test.sh Tests/gui/m222_execution_knob.py build/fast/App/Natron
"""
import hashlib
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 1500
NODE_SPACING = 92
BLUR_SIZE = 6.0
GPU_READY_LINE = "GPU compute ready on"
GPU_UNAVAILABLE_LINE = "GPU compute is unavailable:"
PREF_NAME = "showGPURegions"
OUTLINE_NAME = "GpuRegionOutlineItem"
# QGraphicsItem::UserType, the type() of a QGraphicsObject subclass that keeps the default.
USER_ITEM_TYPE = 65536
NO_DEVICE_TEXT = "forced GPU, ran CPU: no GPU device"
MODES = {"auto": 0, "cpu": 1, "gpu": 2}
OPTION_IDS = ["auto", "cpu", "gpu"]
OPTION_LABELS = ["Auto", "CPU", "GPU"]
SETTLE_GRAB_MS = 500
SETTLE_AGREEING_GRABS = 3
FORCED_LOG_TEXT = "forced GPU, ran CPU"
GPU_GRADE_MULTIPLY = 1.5
GPU_UP_GRADE_MULTIPLY = 1.25
BADGE_ZOOM = 4.0
PASS_THROUGH_DIAMETER = 11.0

try:
    import NatronEngine
    import shiboken6
    from PySide6.QtCore import QMetaObject, QPointF, Qt
    from PySide6.QtGui import QAction, QGuiApplication, QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QGraphicsObject, QWidget

    import guitest as gt
    from guitest import check, report, require

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    pref = hold(NatronEngine.natron.getSettings().getParam(PREF_NAME))

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def graph_items():
        view = node_graph_view()
        if view is None:
            return []
        try:
            return list(view.items())
        except RuntimeError:
            return []

    def graph_objects(item_type, cls):
        """The live items of the given type() whose wrapper is already a cls, from a fresh items() list. Callers read
        what they need before returning: a scene item can be deleted between event-loop turns without PySide knowing,
        so a wrapper kept past one turn can point at freed memory. Items are matched on their wrapper's class, never cast
        to QGraphicsObject through Qt: on a QObject + QGraphicsItem item PySide 6.8 can pass that cast an unadjusted
        pointer, and Qt then reads garbage."""
        found = []
        for item in graph_items():
            try:
                if shiboken6.isValid(item) and isinstance(item, cls) and item.type() == item_type:
                    found.append(item)
            except RuntimeError:
                continue
        return found

    def overlay_read(read, default=None):
        """read(overlay item), or default when the graph has no overlay item."""
        for obj in graph_objects(USER_ITEM_TYPE, QGraphicsObject):
            try:
                if obj.objectName() == OUTLINE_NAME:
                    return read(obj)
            except RuntimeError:
                continue
        return default

    def overlay_shown():
        return bool(overlay_read(lambda o: o.isVisible(), False))

    def device_badges():
        """{script name: (label, forced, fell back)} from the overlay's deviceBadges property."""
        value = overlay_read(lambda o: o.property("deviceBadges"))
        entries = {}
        for text in (value or []):
            name, _, rest = str(text).partition("=")
            label, *flags = rest.split(",")
            entries[name] = (label, "forced" in flags, "fallback" in flags)
        return entries

    def device_badge_rects():
        """{script name: [(x, y, w, h), ...]}, in scene coordinates, of the discs the overlay draws."""
        value = overlay_read(lambda o: o.property("deviceBadgeRects"))
        rects = {}
        for text in (value or []):
            name, _, rest = str(text).partition("=")
            rects.setdefault(name, []).append(tuple(float(v) for v in rest.split(",")))
        return rects

    def exit_labels():
        value = overlay_read(lambda o: o.property("exitLabels"))
        return [str(v) for v in value] if value else []

    def node_box(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def zoom_graph(zoom, x, y):
        view = node_graph_view()
        view.resetTransform()
        view.scale(zoom, zoom)
        view.centerOn(x, y)
        view.viewport().update()

    def save_graph(name, box=None):
        """Saves the node graph's viewport, or only the scene rectangle box (x, y, w, h) of it."""
        view = node_graph_view()
        vp = view.viewport()
        origin = vp.mapToGlobal(vp.rect().topLeft())
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), vp.width(), vp.height())
        if box is not None:
            x, y, w, h = box
            tl = view.mapFromScene(QPointF(x, y))
            br = view.mapFromScene(QPointF(x + w, y + h))
            crop = pix.copy(tl.x(), tl.y(), br.x() - tl.x(), br.y() - tl.y())
            pix = pix if crop.isNull() else crop
        path = os.path.join(gt.OUT, name)
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def shoot_badges(chain, suffix, closeups):
        """The chain at 100% zoom, then each (node, name) of closeups at BADGE_ZOOM; leaves the graph at 100%."""
        x, y, w, h = node_box(chain[0])
        last = node_box(chain[-1])
        middle = (x + w / 2.0, (y + last[1] + last[3]) / 2.0)
        zoom_graph(1.0, *middle)
        yield ("sleep", SETTLE_MS)
        save_graph("m222_badges_100_%s.png" % suffix)
        for node, name in closeups:
            x, y, w, h = node_box(node)
            zoom_graph(BADGE_ZOOM, x + w / 2.0, y + h / 2.0)
            yield ("sleep", SETTLE_MS)
            save_graph("m222_badge_%s.png" % name, (x - 10, y - 10, w + 20, h + 25))
        zoom_graph(1.0, *middle)

    def badge_entries():
        """{script name: full badge text} from the graph view's forcedFallbackBadges property."""
        view = node_graph_view()
        entries = {}
        if view is None:
            return entries
        try:
            value = view.property("forcedFallbackBadges")
        except RuntimeError:
            return entries
        for text in (value or []):
            name, _, rest = str(text).partition("=")
            entries[name] = rest
        return entries

    def badge_of(node):
        """(True, full text) of the fallback badge shown for node, or None when it has none."""
        text = badge_entries().get(node.getScriptName())
        return None if text is None else (True, text)

    def badge_text(node):
        found = badge_of(node)
        return found[1] if found is not None else ""

    def all_badges():
        view = node_graph_view()
        return [str(t) for t in (view.property("forcedFallbackBadges") or [])] if view is not None else []

    def forced_log_lines():
        path = os.path.join(gt.OUT, "natron.log")
        if not os.path.isfile(path):
            return []
        with open(path, errors="replace") as f:
            return [line.strip() for line in f if FORCED_LOG_TEXT in line]

    def explain_badge(node):
        """NOTE lines that say whether placement recorded a fallback (the log line) and what the graph's badges hold."""
        x, y, w, h = node_box(node)
        report("NOTE %s box %d,%d %dx%d; badges: %r" % (node.getScriptName(), x, y, w, h, all_badges()))
        lines = forced_log_lines()
        report("NOTE natron.log lines with %r: %r" % (FORCED_LOG_TEXT, lines) if lines else
               "NOTE natron.log has no %r line, so placement never recorded a fallback" % FORCED_LOG_TEXT)

    def main_gui():
        guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def clear_all_caches():
        """Cache > Clear All Caches: every node renders again, through the same render path as an edit, with the
        same pixels."""
        win = main_gui()
        require(win is not None, "found the main window")
        actions = [a for a in win.findChildren(QAction) if "Clear All Caches" in a.text().replace("&", "")]
        require(bool(actions), "found the Clear All Caches action")
        actions[0].trigger()

    def settings_panel_combos():
        """natronItems of every ComboBox in the open settings panels, hidden pages included."""
        found = []
        for panel in gt.widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QWidget):
                    if gt.class_name(w) == "ComboBox":
                        found.append([str(i) for i in (w.property("natronItems") or [])])
            except RuntimeError:
                continue
        return found

    def open_panel(node):
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(node, True)
        QApplication.processEvents()
        view = node_graph_view()
        if view is not None:
            QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: any(OPTION_LABELS == c for c in settings_panel_combos()), POLL_TIMEOUT_S)
        return ok

    def gpu_log_line():
        path = os.path.join(gt.OUT, "natron.log")
        if not os.path.isfile(path):
            return None
        with open(path, errors="replace") as f:
            for line in f:
                if GPU_READY_LINE in line or GPU_UNAVAILABLE_LINE in line:
                    return line.strip()
        return None

    def gpu_expected():
        """(whether GPU compute can use a device, why), from NATRON_GPU, the compute preference and natron.log."""
        if os.environ.get("NATRON_GPU", "").strip().lower() == "off":
            return False, "NATRON_GPU=off"
        mode = NatronEngine.natron.getSettings().getParam("GPUComputeMode")
        label = mode.getOption(mode.get()).lower() if mode is not None else ""
        if "off" in label:
            return False, "the GPU compute preference is %r" % label
        line = gpu_log_line()
        if line is None:
            return False, "natron.log says neither %r nor %r" % (GPU_READY_LINE, GPU_UNAVAILABLE_LINE)
        return GPU_READY_LINE in line, line

    def create(plugin_id, group=None):
        node = app.createNode(plugin_id, -1, group)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        return node

    def set_any(param, value):
        """Sets every dimension of param to value, whatever its dimension count."""
        for n in (4, 3, 2, 1):
            try:
                param.set(*([value] * n))
                return True
            except TypeError:
                continue
        return False

    def set_execution(node, mode):
        param = node.getParam("execution")
        require(param is not None, "%s has an execution knob" % node.getScriptName())
        param.setValue(MODES[mode])

    def viewer_grab():
        """(digest, image) of the viewer widget's pixels from a screen grab (a widget grab of the GL viewer can come
        out blank under llvmpipe), or (None, None) when no viewer is visible."""
        visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        if not visible:
            return None, None
        w = visible[0]
        origin = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), w.width(), w.height()).toImage()
        image = image.convertToFormat(QImage.Format_RGB32)
        return hashlib.sha1(bytes(image.constBits())).hexdigest(), image

    def settled_grab():
        """Yields until SETTLE_AGREEING_GRABS grabs SETTLE_GRAB_MS apart agree, then returns (digest, image). Several
        grabs, since the viewer may show a proxy render before the full one and a render can outlast one interval."""
        last, image = viewer_grab()
        agreeing = 1
        for _ in range(40):
            yield ("sleep", SETTLE_GRAB_MS)
            now, image = viewer_grab()
            agreeing = agreeing + 1 if now == last else 1
            last = now
            if agreeing >= SETTLE_AGREEING_GRABS:
                break
        else:
            report("NOTE the viewer never settled within %d grabs" % 40)
        return last, image

    def steps():
        gt.section("setup")
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        gt.close_all_panels()
        require(pref is not None, "the preferences have %s" % PREF_NAME)
        pref.setValue(False)

        checker = create("CheckerBoard")
        blur = create("Blur")
        grade = create("Grade")
        group = create("Group")
        viewer = app.getNode("Viewer1") or create("Viewer")
        inner = create("Blur", group)
        group_in = next((n for n in group.getChildren() if n.getPluginID() == "Input"), None)
        group_out = next((n for n in group.getChildren() if n.getPluginID() == "Output"), None)
        require(group_in is not None and group_out is not None, "the Group has its built-in Input and Output")
        group_out.disconnectInput(0)
        require(inner.connectInput(0, group_in), "the inner Blur reads the Group's Input")
        require(group_out.connectInput(0, inner), "the Group's Output reads the inner Blur")
        blur.getParam("size").set(BLUR_SIZE, BLUR_SIZE)
        inner.getParam("size").set(BLUR_SIZE, BLUR_SIZE)
        chain = (checker, blur, grade, group)
        for i, node in enumerate(chain):
            node.setPosition(0, i * NODE_SPACING)
            if i > 0:
                require(node.connectInput(0, chain[i - 1]), "connect %s" % node.getScriptName())
        viewer.setPosition(0, len(chain) * NODE_SPACING)
        require(viewer.connectInput(0, group), "connect the Viewer to the Group")
        app.clearSelection()
        gt.close_all_panels()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is visible")
        node_graph_view().centerOn(0, len(chain) * NODE_SPACING // 2)
        yield ("until", lambda: gpu_log_line() is not None, STARTUP_TIMEOUT_S)
        gpu_on, why = gpu_expected()
        report("NOTE GPU compute %s: %s" % ("usable" if gpu_on else "unusable", why))

        gt.section("knob")
        param = blur.getParam("execution")
        if check(param is not None, "the Blur has an Execution knob"):
            options = [str(param.getOption(i)) for i in range(param.getNumOptions())]
            check(options == OPTION_IDS, "Execution's option IDs are auto, cpu and gpu (%r)" % options)
            ok = yield from open_panel(blur)
            check(ok, "Blur's settings panel shows an Execution menu of Auto, CPU and GPU (menus %r)"
                  % settings_panel_combos())
            gt.close_all_panels()
            app.clearSelection()
            check(param.get() == 0, "Execution defaults to Auto")
            top = hold(param)
            while top.getParent() is not None:
                top = hold(top.getParent())
            check(top.getLabel() == "Node", "Execution is on the Node page (page %r)" % top.getLabel())
        check(group.getParam("execution") is not None, "the Group has an Execution knob")
        check(viewer.getParam("execution") is None, "the Viewer has no Execution knob")

        shots = {"n": 0}

        def pixel_diff(before, after):
            """(max per-channel difference, differing pixels) of two same-size RGB32 grabs. A re-render after the
            caches are cleared may move the dithered 8-bit display values by one without the data changing."""
            raw_a, raw_b = bytes(before.constBits()), bytes(after.constBits())
            if raw_a == raw_b:
                return 0, 0
            maxdiff, pixels = 0, set()
            for i, (u, v) in enumerate(zip(raw_a, raw_b)):
                if u != v:
                    maxdiff = max(maxdiff, abs(u - v))
                    pixels.add(i // 4)
            return maxdiff, len(pixels)

        def expect_same(ref, what):
            """Checks the settled viewer against ref, allowing one 8-bit step per channel; on a mismatch saves both
            grabs, so the run shows the change."""
            digest, image = yield from settled_grab()
            before = ref[1]
            if digest is None or before is None or image is None:
                ok = check(False, "the viewer's pixels are unchanged %s" % what)
            elif before.size() != image.size():
                ok = check(False, "the viewer's pixels are unchanged %s" % what)
                report("NOTE grab size %dx%d, then %dx%d" % (before.width(), before.height(), image.width(),
                                                            image.height()))
            else:
                maxdiff, count = pixel_diff(before, image)
                ok = check(maxdiff <= 1, "the viewer's pixels are unchanged %s" % what)
                if not ok:
                    report("NOTE maxdiff %d over %d differing pixels" % (maxdiff, count))
            if not ok:
                shots["n"] += 1
                for name, img in (("before", ref[1]), ("after", image)):
                    path = os.path.join(gt.OUT, "m222_pixels_%d_%s.png" % (shots["n"], name))
                    if img is not None and img.save(path):
                        report("NOTE %s grab for %r: %s" % (name, what, path))

        def change(modes, what):
            """Changes Execution as modes says against a settled reference, checks the cached image is untouched, then
            clears the caches so the next render places the graph again. Returns the reference."""
            ref = yield from settled_grab()
            for node, mode in modes:
                set_execution(node, mode)
            yield ("sleep", 400)
            yield from expect_same(ref, "right after %s" % what)
            clear_all_caches()
            return ref

        if not gpu_on:
            gt.section("reference")
            clear_all_caches()
            ref = yield from settled_grab()
            check(ref[0] is not None, "the viewer shows the chain")

            gt.section("badge")
            ref = yield from change([(blur, "gpu")], "Blur is set to GPU")
            ok = yield ("until", lambda: badge_text(blur) == NO_DEVICE_TEXT, POLL_TIMEOUT_S)
            if not check(ok, "a forced-GPU Blur shows %r (%r)" % (NO_DEVICE_TEXT, badge_of(blur))):
                explain_badge(blur)
            check(badge_text(group) == "", "the Group has no badge while only the Blur is forced")
            yield from expect_same(ref, "after the re-render that badged the Blur")

            ref = yield from change([(group, "gpu")], "the Group is set to GPU")
            ok = yield ("until", lambda: badge_text(group) != "", POLL_TIMEOUT_S)
            text = badge_text(group)
            if not check(ok and text.startswith(inner.getLabel() + ": ") and text.endswith(NO_DEVICE_TEXT),
                         "a forced-GPU Group's badge names its child %s and the reason (%r)"
                         % (inner.getLabel(), text)):
                explain_badge(group)
            if not check(badge_text(blur) == NO_DEVICE_TEXT, "the Blur keeps its badge"):
                explain_badge(blur)
            yield from expect_same(ref, "after the re-render that badged the Group")
            gt.shot("m222_badge_nogpu.png")
            yield from shoot_badges(chain, "overlay_off_nogpu", [(blur, "fallback_overlay_off")])

            gt.section("clear")
            ref = yield from change([(blur, "auto"), (group, "auto")], "both are set to Auto")
            ok = yield ("until", lambda: badge_text(blur) == "" and badge_text(group) == "", POLL_TIMEOUT_S)
            if not check(ok, "setting Auto hides both badges (blur %r, group %r)" % (badge_of(blur), badge_of(group))):
                explain_badge(blur)
                explain_badge(group)
            yield from expect_same(ref, "after the re-render with both on Auto")
            check(badge_text(blur) == "" and badge_text(group) == "", "the badges stay hidden after the re-render")

            gt.section("overlay")
            ref = yield from change([(blur, "gpu"), (group, "gpu")], "both are set to GPU again")
            ok = yield ("until", lambda: badge_text(blur) == NO_DEVICE_TEXT, POLL_TIMEOUT_S)
            if not check(ok, "the Blur is badged again (%r)" % (badge_of(blur),)):
                explain_badge(blur)
            yield from expect_same(ref, "after the re-render with both on GPU")
            view = node_graph_view()
            view.setFocus()
            QTest.keyClick(view, Qt.Key_G, Qt.ShiftModifier)
            ok = yield ("until", lambda: pref.getValue() and overlay_shown(), POLL_TIMEOUT_S)
            check(ok, "Shift+G shows the overlay")
            names = [n.getScriptName() for n in (checker, blur, grade)]
            ok = yield ("until", lambda: all(n in device_badges() for n in names), 4.0)
            if not ok:
                # The overlay's own plan leaves out what the cache holds; a render with nothing cached runs every node.
                report("NOTE before a render the overlay badges %r" % device_badges())
                clear_all_caches()
                ok = yield ("until", lambda: all(n in device_badges() for n in names), POLL_TIMEOUT_S)
            badges = device_badges()
            if not check(ok, "the overlay badges the rendered nodes (%r)" % badges):
                report("NOTE overlay regionCount %r, exitLabels %r" %
                       (overlay_read(lambda o: o.property("regionCount")), exit_labels()))
            for name in names + [group.getScriptName()]:
                if name in badges:
                    check(badges[name][0] == "CPU", "%s is badged CPU (%r)" % (name, badges[name]))
            check(badges.get(blur.getScriptName(), (None, False))[1], "the forced Blur is marked forced (%r)" % badges)
            check(badges.get(blur.getScriptName(), (None, False, False))[2],
                  "the fallen-back Blur is marked fallback (%r)" % badges)
            check(not any(badges.get(n.getScriptName(), (None, True, True))[2] for n in (checker, grade)),
                  "no other node of the chain is marked fallback (%r)" % badges)
            check(not badges.get(grade.getScriptName(), (None, True))[1],
                  "the Auto Grade is not marked forced (%r)" % badges)
            check(not badges.get(checker.getScriptName(), (None, True))[1],
                  "the Auto CheckerBoard is not marked forced (%r)" % badges)
            if group.getScriptName() in badges:
                check(badges[group.getScriptName()][1], "the forced Group is marked forced")
            else:
                report("NOTE the Group has no device badge of its own")
            yield from expect_same(ref, "with the overlay on")
            gt.shot("m222_overlay_nogpu.png")

            rects = device_badge_rects()
            check(blur.getScriptName() not in rects, "the overlay draws no badge over the Blur's own (%r)" % rects)
            grade_rects = rects.get(grade.getScriptName(), [])
            gx, gy, gw, gh = node_box(grade)
            limit = gx + gw - PASS_THROUGH_DIAMETER / 2.0
            check(len(grade_rects) == 1 and grade_rects[0][0] + grade_rects[0][2] <= limit,
                  "the passed-through Grade's badge stops short of its P (badge %r, P starts at x=%.1f)"
                  % (grade_rects, limit))

            ref = yield from change([(checker, "cpu"), (group, "auto")],
                                    "the CheckerBoard is set to CPU and the Group to Auto")
            want = {checker.getScriptName(): ("CPU", True, False), blur.getScriptName(): ("CPU", True, True),
                    grade.getScriptName(): ("CPU", False, False), group.getScriptName(): ("CPU", False, False)}

            def marked():
                found = device_badges()
                return all(found.get(n) == w for n, w in want.items())

            ok = yield ("until", marked, POLL_TIMEOUT_S)
            if not ok:
                clear_all_caches()
                ok = yield ("until", marked, POLL_TIMEOUT_S)
            check(ok, "the overlay marks one forced, one fallen-back and two automatic nodes (%r)" % device_badges())
            yield from expect_same(ref, "with one node of each kind")
            yield from shoot_badges(chain, "nogpu", [(checker, "forced_cpu"), (blur, "fallback"),
                                                     (grade, "auto_cpu_passed_through"), (group, "auto_cpu")])
            view.setFocus()
            QTest.keyClick(view, Qt.Key_G, Qt.ShiftModifier)
            ok = yield ("until", lambda: not pref.getValue(), POLL_TIMEOUT_S)
            check(ok, "Shift+G turns the overlay off")
            ref = yield from change([(checker, "auto"), (blur, "auto")], "every node is set to Auto at the end")
            yield from expect_same(ref, "after the last re-render")
            report("SKIP GPU half: %s" % why)
        else:
            report("SKIP no-GPU half: a usable GPU would not fall back. Run without NATRON_GPU=force to cover it.")
            gt.section("gpu")
            viewer.disconnectInput(0)
            require(viewer.connectInput(0, grade), "the Viewer shows the Grade")
            # A default Grade is an identity, which follows its dependency and so stays on the CPU behind the Blur.
            multiply = grade.getParam("multiply")
            require(multiply is not None and set_any(multiply, GPU_GRADE_MULTIPLY), "the Grade multiplies")
            # The only pipe a forced-CPU node can label is one leaving a GPU region. The CheckerBoard may not be a
            # computed task when its output is reused, so a second non-identity Grade ahead of the Blur is the region.
            up_grade = hold(create("Grade"))
            cx, cy = checker.getPosition()[0:2]
            bx, by = blur.getPosition()[0:2]
            up_grade.setPosition(cx - 220, (cy + by) / 2.0)
            up_multiply = up_grade.getParam("multiply")
            require(up_multiply is not None and set_any(up_multiply, GPU_UP_GRADE_MULTIPLY),
                    "the upstream Grade multiplies")
            require(up_grade.connectInput(0, checker), "the upstream Grade reads the CheckerBoard")
            blur.disconnectInput(0)
            require(blur.connectInput(0, up_grade), "the Blur reads the upstream Grade")
            set_execution(up_grade, "gpu")
            set_execution(blur, "cpu")
            set_execution(grade, "gpu")
            pref.setValue(True)
            ok = yield ("until", overlay_shown, POLL_TIMEOUT_S)
            check(ok, "the overlay is on")
            names = (blur.getScriptName(), grade.getScriptName(), up_grade.getScriptName())
            want = {names[0]: ("CPU", True, False), names[1]: ("GPU", True, False), names[2]: ("GPU", True, False)}

            def badged():
                found = device_badges()
                return all(found.get(n) == want[n] for n in names)

            ok = yield ("until", badged, 4.0)
            for _ in range(4):
                if ok:
                    break
                clear_all_caches()
                ok = yield ("until", badged, 6.0)
            check(ok, "the forced-CPU Blur is badged CPU and the forced-GPU Grades GPU (%r)" % device_badges())
            check(any(label.startswith("forced CPU") for label in exit_labels()),
                  "an exit is labelled forced CPU (%r)" % exit_labels())
            check(badge_text(grade) == "", "the Grade ran on the GPU, so it has no fallback badge")
            gt.shot("m222_overlay_gpu.png")
            yield from shoot_badges((checker, blur, grade), "gpu", [(blur, "forced_cpu"), (grade, "forced_gpu"),
                                                                    (checker, "auto")])
            pref.setValue(False)
            set_execution(blur, "auto")
            set_execution(grade, "auto")
            set_any(multiply, 1.0)
            blur.disconnectInput(0)
            require(blur.connectInput(0, checker), "the Blur reads the CheckerBoard again")
            up_grade.destroy()

        for node in (group, grade, blur, checker):
            node.destroy()

    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
