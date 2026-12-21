"""The USDCamera panel's tabs and groups.

Opens a USDCamera's settings panel at 1920x1080 and checks that:
 1. the panel has the Controls, Lens and Shutter And Exposure tabs, in that order;
 2. each tab fits its panel without scrolling, its groups in their starting state, and Controls
    still does with Read From File on;
 3. closing a group hides its knobs and opening it shows them again, and Clipping starts closed;
 4. with Read From File on, Edit Exposure enables the exposure knobs, which a file-driven camera
    leaves disabled.

Screenshots of the panel, one per tab: usd-camera-controls.png, usd-camera-lens.png and
usd-camera-shutter-exposure.png, in $NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/usd_camera_panel.py
Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
TABS = ("Controls", "Lens", "Shutter And Exposure")

try:
    from PySide6.QtCore import QMetaObject, QRect
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QScrollArea, QTabWidget

    import guitest as gt
    from guitest import check, report, require

    FIXTURE = os.path.join(gt.FIXTURES, "scene-camera-tracked.usda")
    require(os.path.isfile(FIXTURE), "fixture exists: " + FIXTURE)

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def tab_widget(panel):
        tabs = [t for t in panel.findChildren(QTabWidget) if t.count() > 0]
        return tabs[0] if tabs else None

    def tab_names(panel):
        tabs = tab_widget(panel)
        if tabs is None:
            return []
        return [tabs.tabText(i).replace("&", "") for i in range(tabs.count())]

    def show_tab(panel, name):
        tabs = tab_widget(panel)
        if tabs is None:
            return False
        for i in range(tabs.count()):
            if tabs.tabText(i).replace("&", "") == name:
                tabs.setCurrentIndex(i)
                QApplication.processEvents()
                return True
        return False

    def enclosing_scroll_area(panel):
        # Node panels build plain tab pages: the scrolling belongs to the area holding the panel.
        w = panel.parentWidget()
        while w is not None:
            if isinstance(w, QScrollArea):
                return w
            w = w.parentWidget()
        return None

    def scroll_range(panel):
        area = enclosing_scroll_area(panel)
        if area is None or not area.isVisible():
            return None
        return area.verticalScrollBar().maximum()

    def label_shown(panel, text):
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible() and w.width() > 0 and w.text().strip().rstrip(":") == text:
                    return True
            except RuntimeError:
                continue
        return False

    def screen_crop(name, panel):
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(panel.mapToGlobal(panel.rect().topLeft()), panel.size())
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        path = os.path.join(gt.OUT, name)
        if screen.copy(rect).save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    camera = app.createNode("USDCamera")
    require(camera is not None, "create USDCamera", gt.plugin_problem("USDCamera"))
    camera.setPosition(0, 0)
    # Kept for the whole run: the child wrappers die with their parent wrapper.
    params = {}
    for name in ("readFromFile", "file", "editExposure", "exposure", "exposureTime", "exposureIso", "exposureFStop",
                 "exposureResponsivity", "fileGroup", "apertureGroup", "clippingGroup", "depthOfFieldGroup"):
        params[name] = camera.getParam(name)
        require(params[name] is not None, "USDCamera has the %s knob" % name)

    def steps():
        gt.section("USDCamera panel")
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        view = node_graph_view()
        gt.close_all_panels()
        app.selectNode(camera, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(camera) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDCamera1's settings panel")
        panel = panel_of(camera)
        ok = yield ("until", lambda: tab_widget(panel) is not None and "Controls" in tab_names(panel), POLL_TIMEOUT_S)
        require(ok, "the panel shows its tabs")

        names = tab_names(panel)
        indexes = [names.index(n) if n in names else -1 for n in TABS]
        check(all(i >= 0 for i in indexes) and indexes == sorted(indexes),
              "the tabs %r are present in order (panel tabs %r)" % (TABS, names))

        check(not params["clippingGroup"].getIsOpened(), "Clipping starts closed")
        for group in ("fileGroup", "apertureGroup", "depthOfFieldGroup"):
            check(params[group].getIsOpened(), "%s starts open" % group)

        shots = {"Controls": "usd-camera-controls.png",
                 "Lens": "usd-camera-lens.png",
                 "Shutter And Exposure": "usd-camera-shutter-exposure.png"}
        for tab in TABS:
            require(show_tab(panel, tab), "switch to the %s tab" % tab)
            ok = yield ("until", lambda: scroll_range(panel) == 0, POLL_TIMEOUT_S)
            check(ok, "the %s tab fits without scrolling (scroll range %r)" % (tab, scroll_range(panel)))
            yield ("sleep", 300)
            screen_crop(shots[tab], panel)

        # Control: the fit measure must report overflow once the content no longer fits.
        require(show_tab(panel, "Lens"), "switch to the Lens tab")
        area = enclosing_scroll_area(panel)
        require(area is not None, "the panel sits in a scroll area")
        full_height = area.maximumHeight()
        params["clippingGroup"].setOpened(True)
        area.setMaximumHeight(150)
        ok = yield ("until", lambda: (scroll_range(panel) or 0) > 0, POLL_TIMEOUT_S)
        check(ok, "a short panel with every Lens group open reports a scroll range (got %r)" % scroll_range(panel))
        area.setMaximumHeight(full_height)
        params["clippingGroup"].setOpened(False)
        ok = yield ("until", lambda: scroll_range(panel) == 0, POLL_TIMEOUT_S)
        check(ok, "the Lens tab fits again once restored (scroll range %r)" % scroll_range(panel))

        # Clipping starts closed, so Near is hidden until it is opened.
        require(show_tab(panel, "Lens"), "switch to the Lens tab")
        ok = yield ("until", lambda: label_shown(panel, "Horizontal Aperture"), POLL_TIMEOUT_S)
        check(ok, "the open Aperture group shows Horizontal Aperture")
        check(not label_shown(panel, "Near"), "the closed Clipping group hides Near")
        params["clippingGroup"].setOpened(True)
        ok = yield ("until", lambda: label_shown(panel, "Near"), POLL_TIMEOUT_S)
        check(ok, "opening Clipping shows Near")
        params["clippingGroup"].setOpened(False)
        ok = yield ("until", lambda: not label_shown(panel, "Near"), POLL_TIMEOUT_S)
        check(ok, "closing Clipping hides Near again")
        params["apertureGroup"].setOpened(False)
        ok = yield ("until", lambda: not label_shown(panel, "Horizontal Aperture"), POLL_TIMEOUT_S)
        check(ok, "closing Aperture hides Horizontal Aperture")
        params["apertureGroup"].setOpened(True)
        ok = yield ("until", lambda: label_shown(panel, "Horizontal Aperture"), POLL_TIMEOUT_S)
        check(ok, "opening Aperture shows Horizontal Aperture")

        # With Read From File on, the file group shows the file knobs and the Controls tab
        # still fits.
        params["file"].setValue(FIXTURE)
        params["readFromFile"].setValue(True)
        require(show_tab(panel, "Controls"), "switch to the Controls tab")
        ok = yield ("until", lambda: label_shown(panel, "Camera Prim"), POLL_TIMEOUT_S)
        check(ok, "Read From File shows Camera Prim in the File group")
        ok = yield ("until", lambda: scroll_range(panel) == 0, POLL_TIMEOUT_S)
        check(ok, "the Controls tab fits with Read From File on (scroll range %r)" % scroll_range(panel))
        params["fileGroup"].setOpened(False)
        ok = yield ("until", lambda: not label_shown(panel, "Camera Prim"), POLL_TIMEOUT_S)
        check(ok, "closing File hides Camera Prim")
        params["fileGroup"].setOpened(True)
        ok = yield ("until", lambda: label_shown(panel, "Camera Prim"), POLL_TIMEOUT_S)
        check(ok, "opening File shows Camera Prim")

        exposure_names = ("exposure", "exposureTime", "exposureIso", "exposureFStop", "exposureResponsivity")
        require(show_tab(panel, "Shutter And Exposure"), "switch to the Shutter And Exposure tab")
        ok = yield ("until", lambda: not params["exposure"].getIsEnabled(0), POLL_TIMEOUT_S)
        check(ok, "a file-driven camera leaves Exposure disabled")
        check(all(not params[n].getIsEnabled(0) for n in exposure_names), "every exposure knob is disabled")
        params["editExposure"].setValue(True)
        ok = yield ("until", lambda: all(params[n].getIsEnabled(0) for n in exposure_names), POLL_TIMEOUT_S)
        check(ok, "Edit Exposure enables the exposure knobs")
        params["editExposure"].setValue(False)
        ok = yield ("until", lambda: all(not params[n].getIsEnabled(0) for n in exposure_names), POLL_TIMEOUT_S)
        check(ok, "turning Edit Exposure off disables them again")
        report("NOTE done")

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
