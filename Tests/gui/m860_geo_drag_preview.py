"""A drag of a GeoTransform's handle moves the geometry served to Storm without cooking it, writes
the node once at the release, and drops the preview with the synced scene without a jump.

Graph: GeoPrimitive Cube (cube) into GeoScatter Scatter (enough points to make a cook slow) into
GeoTransform Xform, Viewer1 on Xform, Storm drawing. The view publishes natronGeoDragPreview, the
world-space delta the served geometry is moved by (16 doubles, row-vector layout, so the
translation is elements 12-14; empty when none), and natronGeoDragPreviewReason, why the last
geometry drag previewed or not ("yes", "not-viewed", "node-refuses", ...; empty before any). natronGeoIndexDirtied counts the
prims dirtied at exactly the points, at points and extent, at the xform only, at a topology and at
anything else. With NATRON_SCENE_RECORD_PRESENTS set every presented frame is recorded as
[serial, branch, backgroundFraction, epochMs] (see m626_geo_drag_coverage.py).

An eligible drag (translate arrow, rotate ring, uniform scale box) fails when, while the mouse is
held, the preview is empty, its translation is not the handle's move, the knob changes (a live
write) or a points dirty is sent; or when, after the release, the knob is not the final value, the
preview outlives the synced scene, the settled bounds are not the start bounds moved by the last
preview delta (for the rotation: not inside them), a cleared frame is presented, or the coverage of
the last frame with the preview and the first one without differ by more than SAME_FRAME_TOL.
A GeoTransform with a group, and a GeoTransform whose output is not viewed, must not preview.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))
os.environ["NATRON_SCENE_RECORD_PRESENTS"] = "1"

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
STEP_MS = 60
STEPS = 12
MAYA_PRESET = 1
OWNER = 0
CUBE = 2
SCATTER_COUNT = 200000
TRANSLATE_X = 0
ROTATE_X = 3
UNIFORM_SCALE = 12
POINTS_DIRTIES = (0, 1, 3)
XFORM_DIRTIES = 2
BOUNDS_TOL = 1e-4
FRAME_TOL = 1e-3
SAME_FRAME_TOL = 0.005

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    import guitest as gt
    from guitest import check, class_name, finish, menu_of, plugin_problem, report, require, run, section, shot, widgets_of

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    transform_target = settings.getParam("viewer3DTransformTarget")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(transform_target is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_navigation = navigation.getValue()
    original_target = transform_target.getValue()
    navigation.setValue(MAYA_PRESET)
    transform_target.setValue(OWNER)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(CUBE)
    scatter = make("GeoScatter", "Scatter", 0, 120)
    require(scatter.connectInput(0, cube), "connect Cube into Scatter")
    scatter.getParam("generateBy").setValue(0)
    scatter.getParam("count").setValue(SCATTER_COUNT)
    xform = make("GeoTransform", "Xform", 0, 240)
    require(xform.connectInput(0, scatter), "connect Scatter into Xform")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)
    translate = xform.getParam("translate")
    rotate = xform.getParam("rotate")
    uniform = xform.getParam("uniformScale")
    group = xform.getParam("group")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def tab():
        tabs = widgets_of("ViewerTab")
        if tabs:
            _held.append(tabs[0])
            return tabs[0]
        return None

    def control(bar_name, name):
        t = tab()
        b = t.findChild(QWidget, bar_name) if t is not None else None
        if b is None:
            return None
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def caught_up():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and not v.property("natronSceneOutOfDate")
                and not v.property("natronSceneComposing"))

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def origin():
        value = prop("natronSceneTransformFrame")
        f = [float(x) for x in value] if value else []
        return f[0:3] if len(f) == 12 else []

    def preview():
        return [float(x) for x in (prop("natronGeoDragPreview") or [])]

    def reason():
        return str(prop("natronGeoDragPreviewReason", ""))

    def dirtied():
        return [int(x) for x in (prop("natronGeoIndexDirtied") or [])]

    def bounds():
        b = prop("natronGeoBounds")
        return [float(x) for x in b] if b and len(b) == 6 else []

    def records():
        return [list(r) for r in (prop("natronScenePresents") or [])]

    def values(param):
        return [param.getValue(i) for i in range(param.getNumDimensions())]

    def changed(a, b):
        return any(abs(x - y) > 1e-6 for x, y in zip(a, b))

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def settle():
        ok = yield ("until", caught_up, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        v = view()
        if v is not None:
            v.update()
        yield ("sleep", SETTLE_MS)
        return ok

    def pick_tool(name, label):
        button = control("sceneToolBar", name)
        require(button is not None, "the left bar has a %s button" % label)
        button.click()
        QApplication.processEvents()

    def view_input(node):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getScriptName())

    def open_panel(node):
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(node, True)
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(graphs, "the node graph is on screen")
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def edit_undo():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or class_name(win) != "Gui" or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().replace("&", "").lower().startswith("undo") and a.isEnabled():
                            report("NOTE undoing %r" % (a.text(),))
                            a.trigger()
                            QApplication.processEvents()
                            return True
        return False

    def apply_row(delta, p):
        return [p[0] * delta[c] + p[1] * delta[4 + c] + p[2] * delta[8 + c] + delta[12 + c] for c in range(3)]

    def moved_box(b, delta):
        corners = [apply_row(delta, (x, y, z)) for x in (b[0], b[3]) for y in (b[1], b[4]) for z in (b[2], b[5])]
        return [min(c[i] for c in corners) for i in range(3)] + [max(c[i] for c in corners) for i in range(3)]

    def held_drag(handle, offset, during):
        """Presses on handle, moves by offset in STEPS with the mouse held, calling during(step)
        after each move, and returns the last preview seen before the release."""
        v = view()
        pixels = handles()
        if handle not in pixels:
            return None
        start = pixels[handle]
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        last = []
        for i in range(1, STEPS + 1):
            mouse(v, QEvent.MouseMove, start + offset * (float(i) / STEPS), Qt.NoButton, Qt.LeftButton)
            yield ("sleep", STEP_MS)
            v.update()
            yield ("sleep", STEP_MS)
            during(i)
            if preview():
                last = preview()
        mouse(v, QEvent.MouseButtonRelease, start + offset, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return last

    def eligible_drag(label, handle, offset, knob, bounds_exact, check_translation):
        section(label)
        ok = yield from settle()
        require(ok, label + ": the view is caught up before the drag (%r)" % (prop("natronSceneError"),))
        ok = yield ("until", lambda: handle in handles(), POLL_TIMEOUT_S)
        require(ok, label + ": handle %d is drawn (%r)" % (handle, sorted(handles())))
        start_value = values(knob)
        start_bounds = bounds()
        start_origin = origin()
        start_dirtied = dirtied()
        first = records()[-1][0] if records() else -1
        problems = []

        def during(step):
            p = preview()
            if len(p) != 16:
                problems.append("step %d: no preview (reason %r)" % (step, reason()))
                return
            if changed(values(knob), start_value):
                problems.append("step %d: the knob was written during the drag (%r)" % (step, values(knob)))
            if check_translation:
                o = origin()
                moved = [o[i] - start_origin[i] for i in range(3)] if len(o) == 3 and len(start_origin) == 3 else []
                if len(moved) != 3 or any(abs(p[12 + i] - moved[i]) > FRAME_TOL for i in range(3)):
                    problems.append("step %d: preview translation %r is not the handle's move %r" % (step, p[12:15], moved))

        last = yield from held_drag(handle, offset, during)
        require(last is not None, label + ": handle %d is drawn at the press" % handle)
        end_dirtied = dirtied()
        check(reason() == "yes", label + ": the drag previews (reason %r)" % (reason(),))
        check(not problems, label + ": the held drag shows a preview and writes nothing%s"
              % ((" (" + "; ".join(problems[:5]) + ")") if problems else ""))
        check(len(last) == 16, label + ": a preview was seen while the mouse was held")
        if len(start_dirtied) == len(end_dirtied) == 5:
            check(end_dirtied[XFORM_DIRTIES] > start_dirtied[XFORM_DIRTIES],
                  label + ": the held drag dirties xforms (%r -> %r)" % (start_dirtied, end_dirtied))
            check(all(end_dirtied[i] == start_dirtied[i] for i in POINTS_DIRTIES),
                  label + ": and no points or topology (%r -> %r)" % (start_dirtied, end_dirtied))
        else:
            check(False, label + ": natronGeoIndexDirtied is published (%r, %r)" % (start_dirtied, end_dirtied))

        seen = {"with": None, "without": None}

        def preview_gone():
            found = records()
            if preview():
                if found:
                    seen["with"] = found[-1]
                return False
            if found and seen["without"] is None:
                seen["without"] = found[-1]
            return caught_up()

        ok = yield ("until", preview_gone, POLL_TIMEOUT_S)
        check(ok, label + ": the preview is dropped once the written scene is synced (%r)" % (preview(),))
        yield from settle()
        check(not preview(), label + ": no preview once settled")
        end_value = values(knob)
        check(changed(end_value, start_value), label + ": the release writes the drag (%r -> %r)" % (start_value, end_value))
        end_bounds = bounds()
        if len(last) == 16 and len(start_bounds) == 6 and len(end_bounds) == 6:
            wanted = moved_box(start_bounds, last)
            if bounds_exact:
                ok = all(abs(end_bounds[i] - wanted[i]) <= BOUNDS_TOL * max(1.0, abs(wanted[i])) for i in range(6))
                check(ok, label + ": the settled bounds %r are the start bounds moved by the preview %r" % (end_bounds, wanted))
            else:
                ok = all(end_bounds[i] >= wanted[i] - BOUNDS_TOL for i in range(3)) and all(
                    end_bounds[i] <= wanted[i] + BOUNDS_TOL for i in range(3, 6))
                check(ok, label + ": the settled bounds %r lie inside the start bounds moved by the preview %r" % (end_bounds, wanted))
        else:
            check(False, label + ": bounds and a preview are published (%r, %r, %r)" % (start_bounds, end_bounds, last))
        window = [r for r in records() if r[0] > first]
        cleared = [r for r in window if r[1] in ("clear", "blank")]
        check(not cleared, label + ": no frame is cleared to the background (%d of %d)" % (len(cleared), len(window)))
        if seen["with"] is not None and seen["without"] is not None:
            jump = abs(seen["with"][2] - seen["without"][2])
            check(jump <= SAME_FRAME_TOL, label + ": the preview's last frame and the cooked one cover the same (%r, %r)"
                  % (seen["with"], seen["without"]))
        else:
            check(False, label + ": frames were recorded with and without the preview (%r)" % (seen,))
        for r in window:
            report("NOTE %s: frame %d branch %s background %.4f at %.1f" % (label, r[0], r[1], r[2], r[3]))
        shot("m860-" + label + ".png")
        return start_value

    def refused_drag(label, handle, offset, knob, wanted_reason, live_write):
        section(label)
        ok = yield from settle()
        require(ok, label + ": the view is caught up before the drag (%r)" % (prop("natronSceneError"),))
        ok = yield ("until", lambda: handle in handles(), POLL_TIMEOUT_S)
        check(ok, label + ": handle %d is drawn (%r)" % (handle, sorted(handles())))
        if not ok:
            return
        start_value = values(knob)
        state = {"preview": False, "written": False}

        def during(step):
            if preview():
                state["preview"] = True
            if changed(values(knob), start_value):
                state["written"] = True

        for _ in range(3):
            yield from held_drag(handle, offset, during)
            if state["written"] or not live_write:
                break
        check(not state["preview"], label + ": no preview is shown")
        check(reason() == wanted_reason, label + ": the reason is %r (got %r)" % (wanted_reason, reason()))
        if live_write:
            check(state["written"], label + ": the drag is written as it goes (%r -> %r)" % (start_value, values(knob)))
        yield from settle()
        check(changed(values(knob), start_value), label + ": the release writes the drag (%r)" % (values(knob),))

    def steps():
        view_input(xform)
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        view().setProperty("natronGeoPublishBounds", True)
        ok = yield from settle()
        require(ok, "the scene view shows the geometry (%r)" % (prop("natronSceneError"),))
        report("NOTE renderer %r, view %dx%d" % (prop("natronSceneActiveRenderer"), view().width(), view().height()))
        gt.close_all_panels()

        pick_tool("sceneToolTranslate", "Translate")
        start = yield from eligible_drag("translate", TRANSLATE_X, QPointF(80.0, 0.0), translate, True, True)
        check(edit_undo(), "Edit > Undo is enabled after the translate drag")
        yield from settle()
        check(not changed(values(translate), start), "one Undo restores the translate (%r)" % (values(translate),))

        pick_tool("sceneToolRotate", "Rotate")
        yield from eligible_drag("rotate", ROTATE_X, QPointF(0.0, 80.0), rotate, False, False)

        pick_tool("sceneToolTransform", "Transform")
        yield from eligible_drag("uniform-scale", UNIFORM_SCALE, QPointF(60.0, -60.0), uniform, True, False)

        open_panel(xform)
        yield from settle()
        node_handle = control("sceneToolBar", "sceneToolNodeHandle")
        ok = yield ("until", lambda: node_handle is not None and node_handle.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Xform's open panel enables the node handle tool")
        if node_handle is not None:
            node_handle.click()
        QApplication.processEvents()

        group.setValue("0")
        yield from refused_drag("grouped", TRANSLATE_X, QPointF(80.0, 0.0), translate, "node-refuses", True)
        group.setValue("")

        view_input(scatter)
        yield from settle()
        open_panel(xform)
        yield from settle()
        if node_handle is not None and str(prop("natronSceneTransformTool")) != "nodeHandle":
            node_handle.click()
        yield from refused_drag("not-viewed", TRANSLATE_X, QPointF(80.0, 0.0), translate, "not-viewed", False)

        gt.close_all_panels()
        view_input(xform)
        yield from settle()
        navigation.setValue(original_navigation)
        transform_target.setValue(original_target)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
