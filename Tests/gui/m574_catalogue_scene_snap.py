"""Scene viewport snapshot: the scene view writes the colour it presents as a one-layer EXR and a
display-graded PNG thumbnail.

Graph: USDSphere into Viewer1, drawn with Storm. Once the scene is drawn the script calls the
SceneViewport's snapPresentedColour() and waits for natronSceneSnapState to leave "pending". The
EXR's data window must match the view's size in device pixels, and the thumbnail's centre must be
lit while its corner, where nothing was drawn, is black: the snapshot holds the render, not the
viewer's background.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import struct
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
STORM_ID = "HdStormRendererPlugin"


def exr_data_window(path):
    """The (xmin, ymin, xmax, ymax) of a single-part EXR's dataWindow attribute, None if unreadable."""
    with open(path, "rb") as f:
        data = f.read(1 << 16)
    if len(data) < 8 or struct.unpack("<i", data[:4])[0] != 20000630:
        return None
    pos = 8
    while pos < len(data) and data[pos] != 0:
        end = data.index(b"\0", pos)
        name = data[pos:end]
        type_end = data.index(b"\0", end + 1)
        size = struct.unpack("<i", data[type_end + 1:type_end + 5])[0]
        value = data[type_end + 5:type_end + 5 + size]
        if name == b"dataWindow" and size == 16:
            return struct.unpack("<iiii", value)
        pos = type_end + 5 + size
    return None


try:
    from PySide6.QtGui import QImage

    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    sphere = app.createNode("USDSphere")
    require(sphere is not None, "create USDSphere", plugin_problem("USDSphere"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    sphere.setPosition(0, 0)
    viewer.setPosition(0, 150)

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

    def steps():
        require(viewer.connectInput(0, sphere), "connect the Viewer to the USDSphere")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the sphere (%r)" % (prop("natronSceneError"),))
        yield ("sleep", SETTLE_MS)
        check(prop("natronSceneRenderer") == STORM_ID, "the scene view renders with Storm (%r)" % (prop("natronSceneRenderer"),))
        shot("m574-scene-snap-viewer.png")

        image_path = os.path.join(OUT, "m574-scene-snap.exr")
        thumb_path = os.path.join(OUT, "m574-scene-snap-thumb.png")
        for path in (image_path, thumb_path):
            if os.path.exists(path):
                os.remove(path)
        v = view()
        ratio = v.devicePixelRatio()
        expected = (int(v.width() * ratio), int(v.height() * ratio))
        v.snapPresentedColour(image_path, thumb_path)
        check(prop("natronSceneSnapState") == "pending", "the snap is pending at once (%r)" % (prop("natronSceneSnapState"),))
        ok = yield ("until", lambda: prop("natronSceneSnapState") != "pending", POLL_TIMEOUT_S)
        state = prop("natronSceneSnapState")
        require(ok and state == "done", "the snap finishes (%r)" % (state,))

        window = exr_data_window(image_path)
        check(window is not None, "the EXR has a data window")
        if window is not None:
            size = (window[2] - window[0] + 1, window[3] - window[1] + 1)
            check(size == expected, "the EXR is the view's size (%r, view %r)" % (size, expected))

        thumb = QImage(thumb_path)
        check(not thumb.isNull(), "the thumbnail reads")
        if not thumb.isNull():
            check(max(thumb.width(), thumb.height()) <= 256, "the thumbnail fits 256 pixels (%dx%d)" % (thumb.width(), thumb.height()))
            centre = thumb.pixelColor(thumb.width() // 2, thumb.height() // 2)
            corner = thumb.pixelColor(0, 0)
            report("NOTE thumbnail centre %r corner %r" % (centre.getRgb(), corner.getRgb()))
            check(max(centre.red(), centre.green(), centre.blue()) > 8, "the thumbnail's centre shows the sphere")
            check(max(corner.red(), corner.green(), corner.blue()) <= 2, "the thumbnail's corner is empty")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
