"""The hover box of a native-geometry prim in the 3D view.

Graph: GeoPrimitive Ball (a sphere) -> Viewer1. The view is a geometry view, so the prim the pointer
rests on is served by the scene index and is not on the USD stage. In Objects pick mode the hover
publishes the prim path (natronSceneHover) and the corners of the box it draws
(natronSceneHoverBox, with natronGeoPublishBounds on).

Checks:
  - the hovered native sphere draws a box whose corners equal the geometry's bounds
    (natronGeoBounds, the points on screen) within 1e-4;
  - raising the radius while the sphere is hovered makes the drawn box follow the new bounds;
  - a GeoToUSD downstream makes the sphere a staged USD prim, and hovering it still draws a box,
    around the same sphere, not the larger one the scene index held before the switch.

A path both staged and served cannot be built here: the scene index is served under the root prefix
and a view shows either native geometry or a staged payload, so the union of the two ranges is
covered by the framing path only.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's
widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check
passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
PICK_TIMEOUT_S = 3.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
DEFAULT_NAVIGATION_PRESET = 0
SPHERE = 3
RADIUS = 1.0
NEW_RADIUS = 1.5
TOL = 1e-4
SPHERE_SLACK = 0.05
STAGED_TOL = 1e-3

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(DEFAULT_NAVIGATION_PRESET)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    ball = make("GeoPrimitive", "Ball", 0, 0)
    ball.getParam("type").setValue(SPHERE)
    ball.getParam("sphereRadius").setValue(RADIUS)
    to_usd = make("GeoToUSD", "Staged", 200, 120)
    require(to_usd.connectInput(0, ball), "connect the GeoToUSD to the Ball")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 300)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def six(name):
        value = prop(name)
        return [float(x) for x in value] if value and len(value) == 6 else None

    def hovered():
        return str(prop("natronSceneHover") or "")

    def hover_waits():
        return int(prop("natronSceneHoverPickWaits") or 0)

    def hover_posts():
        return int(prop("natronSceneHoverPicksPosted") or 0)

    def check_no_hover_waits(before, what, posted_before=None):
        """With a render thread, hover picks are posted to it and the GUI never waits on one."""
        if bool(prop("natronSceneRenderThread")):
            check(hover_waits() == before, "%s never waits on the render thread (%d waits)" % (what, hover_waits() - before))
            if posted_before is not None:
                check(hover_posts() > posted_before, "%s posts its picks to the render thread (%d posted)" % (what, hover_posts() - posted_before))

    def control(bar_name, name):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        b = tabs[0].findChild(QWidget, bar_name)
        if b is None:
            return None
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def pick_tool(name, label):
        button = control("sceneToolBar", name)
        require(button is not None, "the left bar has a %s button" % label)
        button.click()
        QApplication.processEvents()

    def mouse(v, kind, pos):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), Qt.NoButton, Qt.NoButton, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def key(k):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, Qt.NoModifier)
        QApplication.processEvents()

    def hover_centre():
        v = view()
        mouse(v, QEvent.MouseMove, QPointF(3, 3))
        QApplication.processEvents()
        mouse(v, QEvent.MouseMove, QPointF(v.width() * 0.5, v.height() * 0.5))
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def near(a, b, tol):
        return a is not None and b is not None and all(abs(a[i] - b[i]) < tol for i in range(6))

    def half_extents(b):
        return None if b is None else [max(abs(b[i]), abs(b[i + 3])) for i in range(3)]

    def has_radius(b, radius):
        """Whether b bounds a tessellated sphere of this radius.

        The polygons need not touch the sphere on every axis, so only the largest half-extent
        is exact; the others fall a few percent short.
        """
        h = half_extents(b)
        return h is not None and abs(max(h) - radius) < TOL and all(abs(e - radius) < SPHERE_SLACK * radius for e in h)

    def hover_box_follows(want, tol):
        """Whether the drawn hover box equals want, repainting for it."""
        v = view()
        if v is not None:
            v.update()
        return near(six("natronSceneHoverBox"), want, tol)

    def steps():
        try:
            require(viewer.connectInput(0, ball), "connect the Viewer to the Ball")
            ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
            require(ok, "the scene view is up")
            view().setProperty("natronGeoPublishBounds", True)
            ok = yield ("until", lambda: scene_drawn() and six("natronGeoBounds") is not None, POLL_TIMEOUT_S)
            require(ok, "the view shows the sphere (%r, %r)" % (prop("natronGeoBounds"), prop("natronSceneError")))
            yield settle()
            key(Qt.Key_A)
            yield settle()
            pick_tool("sceneToolSelect", "Select")
            pick_tool("geoPickObjects", "Objects")
            yield settle()

            section("hovering a native sphere draws its bounds")
            waits = hover_waits()
            posted = hover_posts()
            sphere_bounds = six("natronGeoBounds")
            check(has_radius(sphere_bounds, RADIUS), "the sphere's bounds have its radius (%r)" % (sphere_bounds,))
            hover_centre()
            ok = yield ("until", lambda: hovered().startswith("/"), PICK_TIMEOUT_S)
            require(ok, "resting on the sphere shows a prim path (%r)" % (hovered(),))
            ok = yield ("until", lambda: hover_box_follows(sphere_bounds, TOL), PICK_TIMEOUT_S)
            check(ok, "the hover box equals the geometry's bounds: %r, want %r" % (prop("natronSceneHoverBox"), sphere_bounds))
            check_no_hover_waits(waits, "hovering the native sphere", posted)
            yield settle()
            shot("m803-native-hover.png")

            section("hovering empty space draws no box")
            waits = hover_waits()
            posted = hover_posts()
            mouse(view(), QEvent.MouseMove, QPointF(3, 3))
            QApplication.processEvents()
            ok = yield ("until", lambda: hovered() == "" and six("natronSceneHoverBox") is None, PICK_TIMEOUT_S)
            check(ok, "off the sphere there is no hover and no box (%r, %r)" % (hovered(), prop("natronSceneHoverBox")))
            hover_centre()
            ok = yield ("until", lambda: hovered().startswith("/"), PICK_TIMEOUT_S)
            require(ok, "resting on the sphere again shows a prim path (%r)" % (hovered(),))
            check_no_hover_waits(waits, "hovering off the sphere and back", posted)

            section("the box follows an edit made while hovered")
            waits = hover_waits()
            ball.getParam("sphereRadius").setValue(NEW_RADIUS)
            ok = yield ("until", lambda: scene_drawn() and has_radius(six("natronGeoBounds"), NEW_RADIUS), POLL_TIMEOUT_S)
            check(ok, "the view shows the larger sphere (%r)" % (prop("natronGeoBounds"),))
            grown = six("natronGeoBounds")
            ok = yield ("until", lambda: hover_box_follows(grown, TOL), PICK_TIMEOUT_S)
            check(ok, "after the radius edit the hover box equals the new bounds: %r, want %r" % (prop("natronSceneHoverBox"), grown))
            check(hovered().startswith("/"), "the sphere is still hovered (%r)" % (hovered(),))
            check_no_hover_waits(waits, "hovering through the radius edit")
            yield settle()
            shot("m803-native-hover-edited.png")

            section("a staged USD prim still draws its hover box")
            # The scene index still holds the larger sphere when the view switches to the staged
            # one. Shrinking the radius afterwards makes the staged box differ from anything the
            # index could serve, so only a measure of the staged prim matches.
            viewer.disconnectInput(0)
            require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
            ok = yield ("until", lambda: scene_drawn() and prop("natronGeoComponents") is not True, POLL_TIMEOUT_S)
            require(ok, "the view shows the staged sphere (%r)" % (prop("natronSceneError"),))
            yield settle()
            ball.getParam("sphereRadius").setValue(RADIUS)
            yield settle()
            key(Qt.Key_A)
            yield settle()
            waits = hover_waits()
            posted = hover_posts()
            mouse(view(), QEvent.MouseMove, QPointF(3, 3))
            QApplication.processEvents()
            ok = yield ("until", lambda: hovered() == "", PICK_TIMEOUT_S)
            require(ok, "moving off the sphere clears the hover (%r)" % (hovered(),))
            hover_centre()
            ok = yield ("until", lambda: hovered().startswith("/"), PICK_TIMEOUT_S)
            require(ok, "resting on the staged sphere shows a prim path (%r)" % (hovered(),))
            ok = yield ("until", lambda: hover_box_follows(sphere_bounds, STAGED_TOL), PICK_TIMEOUT_S)
            check(ok, "the staged prim's hover box surrounds the same sphere: %r, want %r" % (prop("natronSceneHoverBox"), sphere_bounds))
            check_no_hover_waits(waits, "hovering the staged sphere", posted)
            report("NOTE staged hover %r box %r" % (hovered(), prop("natronSceneHoverBox")))
            shot("m803-staged-hover.png")

        finally:
            navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
