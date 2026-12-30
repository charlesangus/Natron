"""Docs screenshot: the Viewer's 3D view with its tool bar, display bar and top bar, the whole
window.

A GeoPrimitive cube through a GeoTransform into the Viewer. The GeoTransform panel is opened once
the view draws, so its Group and Centre Pivot controls join the top bar's tool options after the
node's name.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

CUBE = 2
ROTATE = (0.0, 30.0, 0.0)
ROW = 130

try:
    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QApplication, QWidget

    import _docshot as ds
    import guitest as gt

    _held = []

    def scene_view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def framed():
        v = scene_view()
        return v is not None and v.property("natronSceneFramedBounds") is not None

    def top_bar_control(name):
        tabs = gt.widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        bar = tabs[0].findChild(QWidget, "sceneTopBar")
        if bar is None:
            return None
        _held.append(bar)
        found = [w for w in bar.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
            return found[0]
        return None

    def tool_options_shown():
        options = top_bar_control("sceneToolOptions")
        return options is not None and options.isVisible()

    def build(app):
        cube = ds.create(app, "GeoPrimitive", 0, 0)
        ds.param(cube, "type").setValue(CUBE)
        transform = ds.create(app, "GeoTransform", 0, ROW)
        ds.connect(transform, 0, cube)
        ds.param(transform, "rotate").set(*ROTATE)
        viewer = ds.viewer(app, transform)
        viewer.setPosition(0, 2 * ROW)
        ds.fit_graph(app)

        ok = yield ("until", scene_drawn, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view draws the cube (%r)" % (scene_view().property("natronSceneError") if scene_view() else None,))
        QMetaObject.invokeMethod(scene_view(), "frameScene")
        QApplication.processEvents()
        ok = yield ("until", framed, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view frames the cube")

        app.clearSelection()
        app.selectNode(transform, True)
        QMetaObject.invokeMethod(ds.root_graph(), "showSelectedNodeSettingsPanel")
        QApplication.processEvents()
        ok = yield ("until", tool_options_shown, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the GeoTransform panel puts its tool options in the top bar")
        ok = yield ("until", scene_drawn, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view is drawn with the panel open")
        ds.fit_graph(app)

    ds.run(app, build)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
