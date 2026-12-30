"""Viewer camera controls (M734 - Viewer Camera Controls): the one icon-only view control on the
3D view's top bar, which replaces the Look Through and View buttons.

Graph: USDRead1 (one camera, /CamA) and USDRead2 (one camera, /CamB) into USDMerge1, into Viewer1.
Then it:
  - reads the free camera, looks through each camera from the control's menu and checks the
    view's look-through camera, the control's tooltip and icon and the one checked entry;
  - picks Top View (view mode, tooltip, orthographic icon, checked entry) and Free Camera, and
    checks the free view comes back at the pose it had before any look-through;
  - presses the Top View shortcut in the view and checks the control follows;
  - deletes the camera the view looks through and checks the control shows Free again;
  - screenshots the top bar with the control's menu open.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m734-*.png) and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
VIEW = "sceneViewControl"
# The view control's tooltip names the view, then the default UV view toggle shortcut.
UV_TOGGLE_HINT = ". Alt+V switches between the 3D view and the UV view."
PERSPECTIVE_ICON = "natron/view-perspective.svg"
ORTHOGRAPHIC_ICON = "natron/view-orthographic.svg"
POSE_TOLERANCE = 1e-4

CAMERA_USDA = """#usda 1.0
(
    defaultPrim = "%(name)s"
    upAxis = "Y"
)

def Camera "%(name)s"
{
    float focalLength = 35
    double3 xformOp:translate = (%(x)s, 3, 10)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
"""

try:
    from PySide6.QtCore import QPoint, Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import check, finish, plugin_problem, report, require, run, shot, widgets_of

    work_dir = os.path.join(gt.OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    cameras = {}
    for name, x in (("CamA", -4), ("CamB", 4)):
        path = os.path.join(work_dir, "m734_%s.usda" % name.lower())
        with open(path, "w") as f:
            f.write(CAMERA_USDA % {"name": name, "x": x})
        cameras["/" + name] = path

    reads = []
    for i, (cam, path) in enumerate(sorted(cameras.items())):
        read = app.createNode("USDRead")
        require(read is not None, "create USDRead", plugin_problem("USDRead"))
        filename = read.getParam("filename")
        require(filename is not None, "USDRead has a filename parameter")
        filename.setValue(path)
        read.setPosition(i * 200, 0)
        reads.append(read)
    merge = app.createNode("USDMerge")
    require(merge is not None, "create USDMerge", plugin_problem("USDMerge"))
    merge.setPosition(100, 120)
    for i, read in enumerate(reads):
        require(merge.connectInput(i, read), "connect USDRead%d into the merge" % (i + 1))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(100, 240)
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def control():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        top = tabs[0].findChild(QWidget, "sceneTopBar")
        if top is None:
            return None
        found = [w for w in top.findChildren(QWidget) if w.objectName() == VIEW]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def tooltip():
        c = control()
        return c.toolTip() if c is not None else None

    def icon():
        c = control()
        value = c.property("natronIcon") if c is not None else None
        return str(value) if value else None

    def checked_entries():
        c = control()
        menu = c.menu() if c is not None else None
        if menu is None:
            return None
        _held.append(menu)
        menu.aboutToShow.emit()
        return [a.text().replace("&", "") for a in menu.actions() if a.isChecked()]

    def pick(text):
        c = control()
        menu = c.menu() if c is not None else None
        require(menu is not None, "the view control has a menu")
        _held.append(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                _held.append(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the view control's menu has %s" % text)

    def free_pose():
        value = prop("natronSceneFreeCamera")
        return [float(n) for n in value] if value else None

    def same_pose(a, b):
        return a is not None and b is not None and len(a) == len(b) and all(abs(x - y) <= POSE_TOLERANCE for x, y in zip(a, b))

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            return guis[0]
        return None

    def key(k):
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
        v = view()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def looks_through(path):
        return prop("natronSceneLookThrough") == path

    def steps():
        require(viewer.connectInput(0, merge), "connect the Viewer to the USDMerge")
        ok = yield ("until", lambda: viewer_ready(), STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        yield settle()
        require(control() is not None, "the top bar has the view control")
        check(not control().text(), "the view control is icon-only (%r)" % (control().text(),))

        pick("Free Camera")
        yield settle()
        before = free_pose()
        check(before is not None, "the view reports the free camera (%r)" % (before,))
        check(tooltip() == "View: Free" + UV_TOGGLE_HINT, "the control starts on the free view (%r)" % (tooltip(),))
        check(icon() == PERSPECTIVE_ICON, "the free view shows the perspective icon (%r)" % (icon(),))
        check(checked_entries() == ["Free Camera"], "Free Camera is the checked entry (%r)" % (checked_entries(),))

        camera_icon = None
        for path in sorted(cameras):
            pick(path)
            ok = yield ("until", lambda p=path: looks_through(p), POLL_TIMEOUT_S)
            check(ok, "picking %s looks through it (%r)" % (path, prop("natronSceneLookThrough")))
            yield settle()
            check(tooltip() == "View: " + path + UV_TOGGLE_HINT, "the tooltip names %s (%r)" % (path, tooltip()))
            check(checked_entries() == [path], "%s is the checked entry (%r)" % (path, checked_entries()))
            check(icon() not in (None, PERSPECTIVE_ICON, ORTHOGRAPHIC_ICON),
                  "looking through %s shows a camera icon (%r)" % (path, icon()))
            if camera_icon is None:
                camera_icon = icon()
            check(icon() == camera_icon, "both cameras show the same icon (%r, %r)" % (icon(), camera_icon))
            shot("m734-look-through-%s.png" % path.strip("/").lower())

        pick("Top View")
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "top" and not prop("natronSceneLookThrough"), POLL_TIMEOUT_S)
        check(ok, "Top View leaves the camera and shows the top view (%r, %r)"
              % (prop("natronSceneViewMode"), prop("natronSceneLookThrough")))
        yield settle()
        check(tooltip() == "View: Top" + UV_TOGGLE_HINT, "the tooltip names the top view (%r)" % (tooltip(),))
        check(icon() == ORTHOGRAPHIC_ICON, "the top view shows the orthographic icon (%r)" % (icon(),))
        check(checked_entries() == ["Top View"], "Top View is the checked entry (%r)" % (checked_entries(),))

        pick("Free Camera")
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "perspective" and not prop("natronSceneLookThrough"), POLL_TIMEOUT_S)
        check(ok, "Free Camera returns to the free perspective view (%r)" % (prop("natronSceneViewMode"),))
        yield settle()
        check(tooltip() == "View: Free" + UV_TOGGLE_HINT, "the tooltip names the free view again (%r)" % (tooltip(),))
        check(same_pose(before, free_pose()),
              "the free camera is where it was before the look-through (%r, %r)" % (before, free_pose()))

        key(Qt.Key_C)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        check(ok, "the Top View shortcut shows the top view (%r)" % (prop("natronSceneViewMode"),))
        yield settle()
        check(tooltip() == "View: Top" + UV_TOGGLE_HINT, "the tooltip follows the shortcut (%r)" % (tooltip(),))
        check(checked_entries() == ["Top View"], "the checked entry follows the shortcut (%r)" % (checked_entries(),))

        pick("/CamB")
        ok = yield ("until", lambda: looks_through("/CamB"), POLL_TIMEOUT_S)
        require(ok, "looking through /CamB before deleting it (%r)" % (prop("natronSceneLookThrough"),))
        yield settle()
        reads[1].destroy()
        ok = yield ("until", lambda: not prop("natronSceneLookThrough") and tooltip() == "View: Free" + UV_TOGGLE_HINT, POLL_TIMEOUT_S)
        check(ok, "deleting the camera looked through shows Free (%r, %r)" % (prop("natronSceneLookThrough"), tooltip()))
        yield settle()
        check(icon() == PERSPECTIVE_ICON, "the control shows the perspective icon after the camera is gone (%r)" % (icon(),))
        check(checked_entries() == ["Free Camera"], "Free Camera is checked after the camera is gone (%r)" % (checked_entries(),))
        check("/CamB" not in [a.text() for a in control().menu().actions()], "the menu no longer lists the deleted camera")

        c = control()
        menu = c.menu()
        _held.append(menu)
        menu.popup(c.mapToGlobal(QPoint(0, c.height())))
        yield settle()
        check(menu.isVisible(), "the view control's menu opens")
        shot("m734-view-menu.png")
        menu.close()
        QApplication.processEvents()

    def viewer_ready():
        return gt.viewer_up() or view() is not None

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
