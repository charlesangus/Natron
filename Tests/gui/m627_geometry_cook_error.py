"""A failed cook of viewed geometry keeps the last good geometry up, with the error drawn over it.

Graph: GeoPrimitive (sphere) -> GeoWrangle -> Viewer1.

Checks:
  - the 3D view shows the geometry while the wrangle's snippet compiles;
  - once the snippet stops compiling, the view reports the error (natronSceneError) and keeps
    showing the scene (natronSceneShown) for the whole time the error is up;
  - with the snippet fixed, the error goes, the geometry refreshes in place (natronGeoRefreshes
    rises) and no composing status is painted on the way back (natronSceneComposingPaints).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
WATCH_STEPS = 10
WATCH_STEP_MS = 100
STARTUP_TIMEOUT_S = 60.0
GOOD_SNIPPET = "@P.y += 0.25;"
BROKEN_SNIPPET = "@P.y += ;"
FIXED_SNIPPET = "@P.y += 0.5;"

try:
    from guitest import check, finish, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    primitive = app.createNode("GeoPrimitive")
    require(primitive is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    primitive.getParam("type").setValue(3)
    wrangle = app.createNode("GeoWrangle")
    require(wrangle is not None, "create GeoWrangle", plugin_problem("GeoWrangle"))
    snippet = wrangle.getParam("snippet")
    require(snippet is not None, "GeoWrangle has a snippet parameter")
    snippet.setValue(GOOD_SNIPPET)
    require(wrangle.connectInput(0, primitive), "connect the GeoWrangle to the GeoPrimitive")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    primitive.setPosition(0, 0)
    wrangle.setPosition(0, 100)
    viewer.setPosition(0, 220)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def error_shown():
        return bool(prop("natronSceneError", ""))

    def steps():
        require(viewer.connectInput(0, wrangle), "connect the Viewer to the GeoWrangle")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the geometry (%r)" % (prop("natronSceneError"),))
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: not prop("natronSceneComposing", False), POLL_TIMEOUT_S)
        check(ok, "the first frame has been composed")
        shot("m627-cook-error-before.png")

        snippet.setValue(BROKEN_SNIPPET)
        ok = yield ("until", error_shown, POLL_TIMEOUT_S)
        require(ok, "a snippet that does not compile reports an error in the 3D view")
        report("NOTE error shown: %r" % (prop("natronSceneError"),))
        lost_scene = 0
        for _ in range(WATCH_STEPS):
            yield ("sleep", WATCH_STEP_MS)
            if not bool(prop("natronSceneShown", False)):
                lost_scene += 1
        check(lost_scene == 0, "the last good geometry stays shown under the error (%d of %d samples without it)"
              % (lost_scene, WATCH_STEPS))
        check(error_shown(), "the error stays up while the snippet is broken")
        shot("m627-cook-error-during.png")

        composing = int(prop("natronSceneComposingPaints", 0) or 0)
        refreshes = int(prop("natronGeoRefreshes", 0) or 0)
        snippet.setValue(FIXED_SNIPPET)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the error clears once the snippet compiles again (%r)" % (prop("natronSceneError"),))
        ok = yield ("until", lambda: int(prop("natronGeoRefreshes", 0) or 0) > refreshes, POLL_TIMEOUT_S)
        check(ok, "the fixed snippet refreshes the geometry in place (%r, was %d)" % (prop("natronGeoRefreshes"), refreshes))
        yield ("sleep", SETTLE_MS)
        check(int(prop("natronSceneComposingPaints", 0) or 0) == composing,
              "no composing status is painted on the way back (%r, was %d)" % (prop("natronSceneComposingPaints"), composing))
        shot("m627-cook-error-after.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
