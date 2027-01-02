"""A camera added, replaced, disabled or chosen in place of a lost one upstream re-renders USDRender with no other edit,
and the Camera picker lists only the input's cameras.
Run through Tests/gui/run-gui-test.sh at 1920x1080."""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STEADY_S = 0.75
FORMAT_W = 320
FORMAT_H = 240
STORM_ID = "HdStormRendererPlugin"

try:
    from PySide6.QtCore import QItemSelectionModel, QMetaObject, QModelIndex, Qt
    from PySide6.QtWidgets import QApplication, QDialog, QDialogButtonBox, QLabel, QPushButton, QTreeView

    from guitest import (check, close_all_panels, finish, node_error, plugin_problem, report, require, run, section,
                         shot, viewer_centre_colour, viewer_messages, widgets_of)

    PATH_ROLE = Qt.UserRole + 1

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    app.addFormat("m975Camera %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = [str(o) for o in project_format.getOptions()]
    project_format.setValue(next((i for i, o in enumerate(format_options) if "m975Camera" in o), len(format_options) - 1))

    sphere = make("USDSphere", 0, 0)
    light = make("USDLight", 400, 0)
    merge = make("USDMerge", 0, 100)
    settings = make("USDRenderSettings", 0, 200)
    render = make("USDRender", 0, 300)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)

    param(light, "primPath").set("/Key")
    require(merge.connectInput(0, sphere), "connect USDSphere1 to USDMerge1")
    require(merge.connectInput(2, light), "connect USDLight1 to USDMerge1")
    require(settings.connectInput(0, merge), "connect USDMerge1 to USDRenderSettings1")
    require(render.connectInput(0, settings), "connect USDRenderSettings1 to USDRender1")
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, render), "connect Viewer1 to USDRender1")

    camera = param(settings, "camera")
    renderer = param(render, "renderer")
    ids = [str(renderer.getOption(i)) for i in range(len(renderer.getOptions()))]
    require(STORM_ID in ids, "USDRender1's Renderer offers Storm (%r)" % (ids,))
    renderer.set(ids.index(STORM_ID))

    def viewer_gl():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return views[0] if views else None

    def no_camera_error_shown():
        return "camera" in node_error(render).lower() and any("camera" in m.lower() for m in viewer_messages())

    def steady_render(unlike=None):
        """True once USDRender has no error, the viewer shows no message and its image is current, with its
        centre colour unchanged for STEADY_S and other than unlike."""
        since = [0.0, None]

        def settled():
            v = viewer_gl()
            if v is None or bool(v.property("natronViewerStale")) or node_error(render) or viewer_messages():
                since[1] = None
                return False
            colour = viewer_centre_colour()
            if colour is None or (unlike is not None and colour == unlike):
                since[1] = None
                return False
            if colour != since[1]:
                since[0] = time.time()
                since[1] = colour
            return time.time() - since[0] >= STEADY_S

        return settled

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def camera_picker_button():
        for w in QApplication.allWidgets():
            try:
                if (isinstance(w, QPushButton) and w.objectName() == "knobPrimPicker" and w.isVisible()
                        and str(w.property("natronPrimTypeFilter") or "") == "UsdGeomCamera"):
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        """Steps that open node's settings panel on its own."""
        close_all_panels()
        yield ("sleep", 300)
        app.clearSelection()
        app.selectNode(node, True)
        QApplication.processEvents()
        graphs = [g for g in widgets_of("NodeGraph") if g.isVisible()]
        require(bool(graphs), "a node graph is shown")
        QMetaObject.invokeMethod(hold(graphs[0]), "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: camera_picker_button() is not None, POLL_TIMEOUT_S)
        require(ok, "the %s panel opens and shows the Camera picker button" % node.getLabel())

    def popup():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QDialog) and w.objectName() == "scenePrimPicker" and w.isVisible():
                return hold(w)
        return None

    def popup_tree():
        p = popup()
        try:
            return hold(p.findChild(QTreeView, "scenePrimPickerTree")) if p is not None else None
        except RuntimeError:
            return None

    def popup_status():
        p = popup()
        try:
            label = hold(p.findChild(QLabel, "scenePrimPickerStatus")) if p is not None else None
            return str(label.text()) if label is not None else None
        except RuntimeError:
            return None

    def rows(tree, parent=QModelIndex()):
        try:
            m = hold(tree.model()) if tree is not None else None
        except RuntimeError:
            m = None
        if m is None:
            return []
        try:
            while m.canFetchMore(parent):
                m.fetchMore(parent)
            return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]
        except RuntimeError:
            return []

    def path_of(index):
        return str(index.data(PATH_ROLE))

    def root_row(tree):
        return next((i for i in rows(tree) if path_of(i) == "/"), QModelIndex())

    def listed():
        """The paths the picker lists under the pseudo-root."""
        tree = popup_tree()
        root = root_row(tree) if tree is not None else QModelIndex()
        return sorted(path_of(i) for i in rows(tree, root)) if root.isValid() else []

    def add_camera(name, x, offset):
        cam = make("USDCamera", x, 100)
        param(cam, "primPath").set("/" + name)
        param(cam, "translate").set(offset, 0.0, 10.0)
        require(merge.connectInput(1, cam), "connect %s to USDMerge1" % cam.getLabel())
        return cam

    def steps():
        section("camera topology re-render")
        ok = yield ("until", lambda: viewer_gl() is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", no_camera_error_shown, POLL_TIMEOUT_S)
        require(ok, "with no camera, USDRender1 and the viewer show the no-camera error (node %r, viewer %r)"
                % (node_error(render), viewer_messages()))

        first = add_camera("CamA", 200, 0.0)
        ok = yield ("until", steady_render(), POLL_TIMEOUT_S)
        check(ok, "after a camera is connected, the viewer renders with no error (node %r, viewer %r)"
              % (node_error(render), viewer_messages()))
        shot("m975_camera_added.png")
        through_a = viewer_centre_colour()

        # CamB looks past the sphere, so only a render through it changes the centre colour.
        first.destroy()
        second = add_camera("CamB", 200, 3.0)
        report("NOTE replaced %s" % second.getLabel())
        ok = yield ("until", steady_render(unlike=through_a), POLL_TIMEOUT_S)
        check(ok, "after the camera is replaced, the viewer renders through /CamB with no error (centre %r, was %r; "
              "node %r, viewer %r)" % (viewer_centre_colour(), through_a, node_error(render), viewer_messages()))
        check(camera.get() == "", "the automatic pick leaves USDRenderSettings1's Camera empty (%r)" % (camera.get(),))
        shot("m975_camera_replaced.png")
        through_b = viewer_centre_colour()

        # CamC looks at the sphere as CamA did, so a render through it differs from one through CamB.
        third = make("USDCamera", 400, 100)
        param(third, "primPath").set("/CamC")
        param(third, "translate").set(0.0, 0.0, 10.0)
        require(merge.connectInput(3, third), "connect %s to USDMerge1" % third.getLabel())
        through = {"/CamB": through_b, "/CamC": through_a}
        nodes = {"/CamB": second, "/CamC": third}

        section("camera picker")
        yield from open_panel(settings)
        button = camera_picker_button()
        require(button is not None, "USDRenderSettings1's Camera has a picker button")
        button.click()
        ok = yield ("until", lambda: popup() is not None and bool(popup().property("natronPickerMatchesRead")), POLL_TIMEOUT_S)
        require(ok, "the Camera picker opens and reads the input scene")
        ok = yield ("until", lambda: listed() == ["/CamB", "/CamC"], POLL_TIMEOUT_S)
        check(ok, "the Camera picker lists only the cameras (got %r, status %r)" % (listed(), popup_status()))
        shot("m975_camera_picker.png")
        tree = popup_tree()
        index = next((i for i in rows(tree, root_row(tree)) if path_of(i) == "/CamC"), None)
        require(index is not None, "the Camera picker has a row for /CamC")
        tree.selectionModel().select(index, QItemSelectionModel.ClearAndSelect | QItemSelectionModel.Rows)
        tree.selectionModel().setCurrentIndex(index, QItemSelectionModel.NoUpdate)
        QApplication.processEvents()
        box = hold(popup().findChild(QDialogButtonBox, "scenePrimPickerButtons"))
        require(box is not None, "the Camera picker has its buttons")
        hold(box.button(QDialogButtonBox.Ok)).click()
        ok = yield ("until", lambda: popup() is None, POLL_TIMEOUT_S)
        check(ok, "OK closes the Camera picker")
        check(camera.get() == "/CamC", "picking /CamC sets USDRenderSettings1's Camera (%r)" % (camera.get(),))
        ok = yield ("until", steady_render(unlike=through_b), POLL_TIMEOUT_S)
        check(ok, "after picking /CamC, the viewer renders through it (centre %r; node %r)"
              % (viewer_centre_colour(), node_error(render)))
        close_all_panels()

        section("automatic pick fallback")
        camera.set("")
        ok = yield ("until", steady_render(unlike=through_a), POLL_TIMEOUT_S)
        check(ok, "with Camera emptied, the viewer renders through the first camera, /CamB (centre %r; node %r)"
              % (viewer_centre_colour(), node_error(render)))
        param(second, "disableNode").setValue(True)
        ok = yield ("until", steady_render(unlike=through_b), POLL_TIMEOUT_S)
        check(ok, "with the automatically picked /CamB disabled, the viewer renders through /CamC with no error "
              "(centre %r; node %r, viewer %r)" % (viewer_centre_colour(), node_error(render), viewer_messages()))
        param(second, "disableNode").setValue(False)

        section("chosen camera lost")
        chosen, other = "/CamB", "/CamC"
        camera.set(chosen)
        ok = yield ("until", steady_render(unlike=through[other]), POLL_TIMEOUT_S)
        check(ok, "after choosing %s, the viewer renders through it (centre %r; node %r)"
              % (chosen, viewer_centre_colour(), node_error(render)))
        param(nodes[chosen], "disableNode").setValue(True)
        ok = yield ("until", lambda: ("no camera at " + chosen.lower()) in node_error(render).lower(), POLL_TIMEOUT_S)
        check(ok, "with the chosen %s disabled, USDRender1 names it as missing (node %r)" % (chosen, node_error(render)))
        check(camera.get() == chosen, "the chosen %s stays set (%r)" % (chosen, camera.get()))
        param(nodes[chosen], "disableNode").setValue(False)
        ok = yield ("until", steady_render(unlike=through[other]), POLL_TIMEOUT_S)
        check(ok, "with %s enabled again, the viewer renders through it with no error (centre %r; node %r)"
              % (chosen, viewer_centre_colour(), node_error(render)))
        param(nodes[chosen], "disableNode").setValue(True)
        ok = yield ("until", lambda: ("no camera at " + chosen.lower()) in node_error(render).lower(), POLL_TIMEOUT_S)
        check(ok, "with %s disabled again, USDRender1 names it as missing (node %r)" % (chosen, node_error(render)))
        camera.set(other)
        ok = yield ("until", steady_render(unlike=through[chosen]), POLL_TIMEOUT_S)
        check(ok, "after choosing %s in place of the disabled %s, the viewer renders through it with no error "
              "(centre %r; node %r, viewer %r)" % (other, chosen, viewer_centre_colour(), node_error(render),
                                                   viewer_messages()))
        param(nodes[chosen], "disableNode").setValue(False)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
