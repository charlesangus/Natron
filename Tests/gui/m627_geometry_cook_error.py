"""A failed cook of viewed geometry blanks the 3D view and shows only the error; a good cook clears it.

Graph: GeoPrimitive (sphere) -> GeoWrangle -> Viewer1.

Checks:
  - the 3D view shows the geometry while the wrangle's snippet compiles;
  - each of two broken snippets in a row blanks the view (natronSceneShown false once synced) with
    the error up (natronSceneError), and the view stays blank while the error is up;
  - restoring the snippet the view showed before the failures, whose geometry the cook may serve
    unchanged, draws the geometry again with no error left;
  - breaking it again blanks the view again, and a new snippet draws the geometry with no error left.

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
OTHER_BROKEN_SNIPPET = "@P.y = nosuchfunction(1);"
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

    def blank_with_error():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and not v.property("natronSceneShown")
                and bool(v.property("natronSceneError")))

    def break_with(text, label, previous_error=None):
        snippet.setValue(text)
        ok = yield ("until", lambda: blank_with_error() and prop("natronSceneError") != previous_error, POLL_TIMEOUT_S)
        check(ok, "%s: the 3D view is blank with the error up (shown %r, error %r)"
              % (label, prop("natronSceneShown"), prop("natronSceneError")))
        report("NOTE %s error: %r" % (label, prop("natronSceneError")))
        not_blank = 0
        for _ in range(WATCH_STEPS):
            yield ("sleep", WATCH_STEP_MS)
            if not blank_with_error():
                not_blank += 1
        check(not_blank == 0, "%s: the view stays blank with the error up (%d of %d samples otherwise)"
              % (label, not_blank, WATCH_STEPS))

    def fix_with(text, label):
        snippet.setValue(text)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "%s: the geometry is drawn with no error left (shown %r, error %r)"
              % (label, prop("natronSceneShown"), prop("natronSceneError")))
        stale = 0
        for _ in range(WATCH_STEPS):
            yield ("sleep", WATCH_STEP_MS)
            if not scene_drawn():
                stale += 1
        check(stale == 0, "%s: the geometry stays drawn with no error text (%d of %d samples otherwise)"
              % (label, stale, WATCH_STEPS))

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

        yield from break_with(BROKEN_SNIPPET, "first error")
        shot("m627-cook-error-first.png")
        first_error = prop("natronSceneError")
        yield from break_with(OTHER_BROKEN_SNIPPET, "second error in a row", first_error)
        shot("m627-cook-error-second.png")

        refreshes = int(prop("natronGeoRefreshes", 0) or 0)
        yield from fix_with(GOOD_SNIPPET, "back to the snippet shown before the errors")
        report("NOTE restore refreshes before %d after %r" % (refreshes, prop("natronGeoRefreshes")))
        shot("m627-cook-error-restored.png")

        yield from break_with(BROKEN_SNIPPET, "error after recovering")
        shot("m627-cook-error-again.png")

        yield from fix_with(FIXED_SNIPPET, "a new snippet")
        shot("m627-cook-error-after.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
