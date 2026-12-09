"""The particle solver as a user builds it from the Nodes menu, on every default.

3D: the default GeoPrimitive grid is selected and the Nodes menu's ParticleSolver action is
triggered; the Viewer is connected to ParticleSolver1End and plays frames 1 to 48.
2D: a Constant is selected and ParticleSolver is triggered again; a ParticleRender with Motion Blur
Samples 4 is added to its ParticleSolverEnd and viewed at frame 24.

Checks:
  - 3D build: ParticleSolver1Begin, a ParticleEmit and ParticleSolver1End exist, wired Begin -> Emit
    (Particles) -> End, with the grid on the Emit's Source, nothing on the Begin's Initial Particles,
    and ParticleSolver1 as the End's Loop Name; none of them shows a message;
  - 3D playback: frames 1 to 48 are each shown in the scene view with no error; at frame 48 the
    scene view draws clearly more pixels than at frame 1;
  - 3D markers: with point markers on, natronGeoMarkerPixels is the same (within MARKER_TOLERANCE)
    at frames 10 and 48, as the cloud spreads;
  - 2D build: the Constant gives a ParticleEmitImage between a ParticleSolver2Begin and a ParticleSolver2End
    whose Space is 2D, wired like the 3D loop;
  - 2D render: at frame 24 the ParticleRender's image has lit pixels, and neither the node nor the
    viewer shows the sub-pixel motion blur message.
Screenshots in $NATRON_GUI_TEST_OUT: m820-loop-defaults-3d-frame1.png, m820-loop-defaults-3d-frame48.png,
m820-loop-defaults-2d-frame24.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m820_particle_solver_defaults.py
"""
import os
import sys
import time
import traceback
from collections import Counter

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 48
MARKER_FRAME = 10
RENDER_FRAME = 24
SHAPE_GRID = 1
PAIR_KIND = "ParticleSolver"
SPACE_2D = 1
MOTION_BLUR_SAMPLES = 4
MARKER_TOLERANCE = 0.5
# A pixel this far from the background colour, in any channel, is drawn.
COLOUR_TOLERANCE = 24
# Fewer pixels than this over frame 1's is not clearly more.
CLEARLY_MORE_PIXELS = 100
# A rendered value above this is a lit pixel.
LIT_VALUE = 0.05
MIN_LIT_PIXELS = 50
BLUR_MESSAGE = "Motion blur is on"

try:
    import NatronGui
    from array import array

    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return hold(p)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def synced_at_ms():
        return prop("natronSceneSyncedAtMs", 0) or 0

    def now_ms():
        return int(time.time() * 1000)

    def marker_pixels():
        value = prop("natronGeoMarkerPixels")
        return None if value is None else float(value)

    def drawn_pixels():
        """The pixels of the scene view's area on screen further than COLOUR_TOLERANCE from its most
        common colour."""
        QApplication.processEvents()
        v = view()
        if v is None:
            return 0
        corner = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0, corner.x(), corner.y(), v.width(), v.height()).toImage()
        image = image.convertToFormat(QImage.Format_RGB32)
        width, height = image.width(), image.height()
        if width == 0 or height == 0:
            return 0
        raw = bytes(image.constBits())
        stride = image.bytesPerLine()
        colours = Counter()
        for row in range(height):
            line = memoryview(raw)[row * stride:row * stride + 4 * width].cast("I")
            colours.update(line)
        background = colours.most_common(1)[0][0]

        def far(colour):
            return any(abs(((colour >> s) & 0xFF) - ((background >> s) & 0xFF)) > COLOUR_TOLERANCE for s in (0, 8, 16))

        return sum(count for colour, count in colours.items() if far(colour))

    def lit_pixels_pfm(path):
        """The pixels of a .pfm whose mean value is above LIT_VALUE."""
        with open(path, "rb") as f:
            data = f.read()
        fields = []
        pos = 0
        while len(fields) < 4:
            while data[pos:pos + 1].isspace():
                pos += 1
            end = pos
            while not data[end:end + 1].isspace():
                end += 1
            fields.append(data[pos:end])
            pos = end + 1
        magic, w, h, scale = fields[0], int(fields[1]), int(fields[2]), float(fields[3])
        channels = 3 if magic == b"PF" else 1
        values = array("f")
        values.frombytes(data[pos:pos + 4 * w * h * channels])
        if (scale < 0) != (sys.byteorder == "little"):
            values.byteswap()
        if channels == 1:
            return sum(1 for v in values if v > LIT_VALUE)
        return sum(1 for i in range(0, len(values), 3) if (values[i] + values[i + 1] + values[i + 2]) / 3.0 > LIT_VALUE)

    def lit_pixels_png(path):
        image = QImage(path)
        lit = 0
        for y in range(image.height()):
            for x in range(image.width()):
                c = image.pixelColor(x, y)
                if (c.red() + c.green() + c.blue()) / (3.0 * 255.0) > LIT_VALUE:
                    lit += 1
        return lit

    def lit_pixels_of(node, frame, name):
        """Renders node at frame to a file and counts its lit pixels; None when no image comes out."""
        for ext, count in (("pfm", lit_pixels_pfm), ("png", lit_pixels_png)):
            path = os.path.join(work_dir, "%s.%s" % (name, ext))
            if os.path.exists(path):
                os.remove(path)
            writer = app.createWriter(path)
            if writer is None:
                continue
            writer.setPosition(900, 1300)
            if not writer.connectInput(0, node):
                continue
            writer.getParam("filename").setValue(path)
            app.renderBlocking(writer, frame, frame)
            if os.path.isfile(path):
                return count(path)
        return None

    def menu_action(kind):
        """The ParticleSolver pair action of the Nodes menu's top-level Particles submenu, or None."""
        menu = NatronGui.natron.nodesMenu()
        for grouping in ("Particles",):
            found = None
            for a in menu.actions() if menu is not None else []:
                if a.property("natronPluginOwned") and a.property("natronGrouping") == grouping and gt.menu_of(a) is not None:
                    found = gt.menu_of(a)
                    break
            menu = found
        if menu is None:
            return None
        return next((a for a in menu.actions() if a.property("natronLoopPair") == kind), None)

    def build_from_selection(source, first_name):
        """Selects source alone and triggers the pair action; returns once first_name exists."""
        app.clearSelection()
        app.selectNode(source, True)
        action = menu_action(PAIR_KIND)
        require(action is not None, "the Nodes menu has a %s action in Particles" % PAIR_KIND)
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: app.getNode(first_name) is not None, POLL_TIMEOUT_S)
        require(ok, "choosing %s builds %s" % (PAIR_KIND, first_name))

    def input_name(node, index):
        other = node.getInput(index)
        return other.getScriptName() if other is not None else None

    def check_wiring(prefix, source, emitter_suffix, label):
        begin = app.getNode(prefix + "Begin")
        end = app.getNode(prefix + "End")
        check(begin is not None and end is not None, "%s: %sBegin and %sEnd exist" % (label, prefix, prefix))
        require(begin is not None and end is not None, "%s: the loop's ends were built" % label)
        check(begin.getPluginID().endswith("ParticleSolverBegin"), "%s: %sBegin is a ParticleSolverBegin (%s)"
              % (label, prefix, begin.getPluginID()))
        check(end.getPluginID().endswith("ParticleSolverEnd"), "%s: %sEnd is a ParticleSolverEnd (%s)"
              % (label, prefix, end.getPluginID()))
        emitter_name = input_name(end, 0)
        emitter = app.getNode(emitter_name) if emitter_name else None
        require(emitter is not None, "%s: a node feeds the ParticleSolverEnd" % label)
        check(emitter.getPluginID().endswith(emitter_suffix), "%s: the loop's emitter is a %s (%s)"
              % (label, emitter_suffix, emitter.getPluginID()))
        check(input_name(emitter, 0) == begin.getScriptName(), "%s: the emitter's Particles input is the Begin (%r)"
              % (label, input_name(emitter, 0)))
        check(input_name(emitter, 1) == source.getScriptName(), "%s: the emitter's source input is %s (%r)"
              % (label, source.getScriptName(), input_name(emitter, 1)))
        check(begin.getInput(0) is None, "%s: the Begin's Initial Particles input is empty" % label)
        check(param(end, "loopName").getValue() == prefix, "%s: the End's Loop Name is %s (%r)"
              % (label, prefix, param(end, "loopName").getValue()))
        for node in (begin, emitter, end):
            message = node.getPersistentMessage() or ""
            check(not message, "%s: %s shows no message (%r)" % (label, node.getScriptName(), message))
        return begin, emitter, end

    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 700)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    grid = make("GeoPrimitive", 300, 0)
    param(grid, "type").setValue(SHAPE_GRID)

    def show(frame, label):
        """Moves the timeline to frame and waits for the scene view to show it."""
        asked_ms = now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn(),
                    POLL_TIMEOUT_S)
        check(ok, "%s: the scene view shows frame %d (%r)" % (label, frame, prop("natronSceneError")))

    def settle():
        v = view()
        if v is not None:
            v.update()
        yield ("sleep", SETTLE_MS)
        yield ("until", scene_drawn, POLL_TIMEOUT_S)

    def steps():
        section("3D build")
        yield from build_from_selection(grid, "ParticleSolver1End")
        begin, emitter, end = check_wiring("ParticleSolver1", grid, "ParticleEmit", "3D")

        section("3D playback")
        require(viewer.connectInput(0, end), "connect the Viewer to ParticleSolver1End")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        viewer.getParam("pointMarkers").setValue(True)
        drawn = {}
        markers = {}
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame, "ParticleSolver1End")
            if frame in (1, MARKER_FRAME, LAST_FRAME):
                yield from settle()
                drawn[frame] = drawn_pixels()
                markers[frame] = marker_pixels()
                if frame in (1, LAST_FRAME):
                    shot("m820-loop-defaults-3d-frame%d.png" % frame)
        report("NOTE ParticleSolver1End drawn pixels by frame: %r; marker pixels: %r" % (drawn, markers))
        more = drawn[LAST_FRAME] - drawn[1]
        check(more > CLEARLY_MORE_PIXELS,
              "frame %d: the scene view draws clearly more than at frame 1 (%d pixels more)" % (LAST_FRAME, more))
        for node in (begin, emitter, end):
            message = node.getPersistentMessage() or ""
            check(not message, "after playback %s shows no message (%r)" % (node.getScriptName(), message))

        section("3D markers")
        early, late = markers.get(MARKER_FRAME), markers.get(LAST_FRAME)
        check(early is not None and late is not None and abs(early - late) <= MARKER_TOLERANCE,
              "the point markers keep their pixels between frames %d and %d (%r, %r)"
              % (MARKER_FRAME, LAST_FRAME, early, late))

        section("2D build")
        viewer.disconnectInput(0)
        constant = make("Constant", 1000, 0)
        param(constant, "color").set(1.0, 1.0, 1.0, 1.0)
        yield from build_from_selection(constant, "ParticleSolver2End")
        begin2, emitter2, end2 = check_wiring("ParticleSolver2", constant, "ParticleEmitImage", "2D")
        check(param(end2, "space").getValue() == SPACE_2D, "2D: the End's Space is 2D (%r)" % param(end2, "space").getValue())

        section("2D render")
        render = make("ParticleRender", 1000, 400)
        require(render.connectInput(0, end2), "connect ParticleSolver2End into the ParticleRender")
        param(render, "motionBlurSamples").setValue(MOTION_BLUR_SAMPLES)
        require(viewer.connectInput(0, render), "connect the Viewer to the ParticleRender")
        py_viewer.seek(RENDER_FRAME)
        ok = yield ("until", lambda: app.timelineGetTime() == RENDER_FRAME, POLL_TIMEOUT_S)
        require(ok, "the timeline is at frame %d" % RENDER_FRAME)
        yield ("sleep", SETTLE_MS * 3)
        shot("m820-loop-defaults-2d-frame%d.png" % RENDER_FRAME)
        lit = lit_pixels_of(render, RENDER_FRAME, "m820-loop-defaults-2d")
        report("NOTE ParticleRender at frame %d: %r lit pixels" % (RENDER_FRAME, lit))
        check(lit is not None and lit >= MIN_LIT_PIXELS,
              "frame %d: the ParticleRender draws visible particles (%r lit pixels)" % (RENDER_FRAME, lit))
        message = render.getPersistentMessage() or ""
        check(BLUR_MESSAGE not in message, "the ParticleRender does not say its motion blur is sub-pixel (%r)" % message)
        viewer_says = [m for m in gt.viewer_messages() if BLUR_MESSAGE in m]
        check(not viewer_says, "the viewer does not show the sub-pixel motion blur message (%r)" % viewer_says)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
