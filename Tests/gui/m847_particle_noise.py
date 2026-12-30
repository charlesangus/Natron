"""ParticleNoise as a user reaches it: from the Nodes menu's Particles > Forces, in a ParticleSolver, in 3D and 2D.

3D: the default GeoPrimitive grid is selected and Particles > ParticleSolver is triggered. ParticleNoise is
chosen from Particles > Forces on defaults with the ParticleEmit selected, which inserts it before the ParticleSolverEnd;
the Viewer plays frames 1 to 48 on the ParticleSolverEnd, and a GeoToUSD behind it is flattened to read the
particle positions.
2D: a Constant is selected and ParticleSolver is triggered again; a ParticleNoise from the same menu goes
before its ParticleSolverEnd, followed by a ParticleRender.
The visibility switches are checked on a ParticleNoise of their own.

Checks:
  - menus: Particles lists a Forces submenu holding ParticleNoise;
  - 3D: no node of the loop shows a message over frames 1 to 48; at frame 48 the particles sit away from
    where the same loop without the noise (Enable off) puts them, by more than MIN_DISPLACEMENT on average;
  - fields: Field Vector and Field Gradient each cook with particles and no message, and each moves the
    particles differently from Curl;
  - 2D: the ParticleSolver2End is in 2D Space; at frame 24 the ParticleRender draws visible particles, and
    the lit pixels differ from the render without the noise;
  - visibility: Type Cellular shows Metric, Output and Jitter and hides them again for Perlin; a ranked
    Output shows Rank 0 and Rank 1; Smooth F1 shows Smoothness; Fractal None hides Octaves, Lacunarity,
    Gain and Weighted Strength; Warp Type None hides Warp Amount and Warp Frequency; Mode Velocity shows
    Blend.
Screenshots in $NATRON_GUI_TEST_OUT: m847-particles-menu.png, m847-forces-menu.png, m847-noise-3d-frame48.png,
m847-noise-2d-frame24.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m847_particle_noise.py
"""
import os
import sys
import time
import traceback
from array import array

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 48
FIELD_FRAME = 24
RENDER_FRAME = 24
SHAPE_GRID = 1
PAIR_KIND = "ParticleSolver"
NOISE_ID = "ParticleNoise"
SPACE_2D = 1
# The mean distance between a particle with and without the noise, in scene units.
MIN_DISPLACEMENT = 1e-3
# A rendered value above this is a lit pixel.
LIT_VALUE = 0.05
MIN_LIT_PIXELS = 50
# Pixels that are lit with the noise and not without it, or the other way round.
MIN_CHANGED_PIXELS = 20

# The choice indices of ParticleNoise's Mode, Field, Type, Fractal, Output and Warp Type.
MODE_VELOCITY = 1
FIELD_VECTOR = 1
FIELD_GRADIENT = 2
TYPE_PERLIN = 0
TYPE_CELLULAR = 3
FRACTAL_NONE = 0
FRACTAL_FBM = 1
FRACTAL_HYBRID = 4
OUTPUT_F1 = 0
OUTPUT_SMOOTH_F1 = 5
OUTPUT_RANKED = 6
WARP_NONE = 0
WARP_PERLIN = 1

FRACTAL_KNOBS = ("octaves", "lacunarity", "gain", "weightedStrength")
CELLULAR_KNOBS = ("metric", "output", "jitter")
RANK_KNOBS = ("rank0", "rank1")
WARP_KNOBS = ("warpAmount", "warpFrequency")

try:
    import NatronGui
    from PySide6.QtCore import QPoint
    from PySide6.QtGui import QImage
    from PySide6.QtWidgets import QApplication, QMenu
    from pxr import Usd, UsdGeom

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

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def synced_at_ms():
        v = view()
        return (v.property("natronSceneSyncedAtMs") or 0) if v is not None else 0

    def now_ms():
        return int(time.time() * 1000)

    def message_of(node):
        return node.getPersistentMessage() or ""

    def input_name(node, index):
        other = node.getInput(index)
        return other.getScriptName() if other is not None else None

    def lit_set_pfm(path):
        """The indices of the pixels of a .pfm whose mean value is above LIT_VALUE."""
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
        lit = set()
        for i in range(w * h):
            mean = sum(values[i * channels:(i + 1) * channels]) / channels
            if mean > LIT_VALUE:
                lit.add(i)
        return lit

    def lit_set_png(path):
        image = QImage(path)
        lit = set()
        for y in range(image.height()):
            for x in range(image.width()):
                c = image.pixelColor(x, y)
                if (c.red() + c.green() + c.blue()) / (3.0 * 255.0) > LIT_VALUE:
                    lit.add(y * image.width() + x)
        return lit

    def lit_set_of(node, frame, name):
        """Renders node at frame to a file and returns the set of its lit pixels; None when no image comes out."""
        for ext, reader in (("pfm", lit_set_pfm), ("png", lit_set_png)):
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
                return reader(path)
        return None

    def menu_named(parent, grouping):
        for a in parent.actions() if parent is not None else []:
            if a.property("natronPluginOwned") and a.property("natronGrouping") == grouping and gt.menu_of(a) is not None:
                return gt.menu_of(a)
        return None

    def particles_menu():
        return menu_named(NatronGui.natron.nodesMenu(), "Particles")

    def forces_menu():
        return menu_named(particles_menu(), "Forces")

    def pair_action(kind):
        menu = particles_menu()
        if menu is None:
            return None
        return next((a for a in menu.actions() if a.property("natronLoopPair") == kind), None)

    def noise_action():
        menu = forces_menu()
        if menu is None:
            return None
        return next((a for a in menu.actions() if a.property("natronPluginID") == NOISE_ID), None)

    def close_popups():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if not isinstance(popup, QMenu):
                return
            popup.close()
            QApplication.processEvents()

    def show_and_shoot(menu, name):
        # showMenu() would run the menu's modal loop and block this step; popup() returns at once.
        menu.popup(QPoint(200, 200))
        yield ("sleep", SETTLE_MS)
        check(menu.isVisible(), "%s opens" % name)
        shot(name)
        menu.close()
        close_popups()
        yield ("sleep", SETTLE_MS)

    def build_from_selection(source, first_name):
        """Selects source alone and triggers the pair action; returns once first_name exists."""
        app.clearSelection()
        app.selectNode(source, True)
        action = pair_action(PAIR_KIND)
        require(action is not None, "the Particles menu has a %s action" % PAIR_KIND)
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: app.getNode(first_name) is not None, POLL_TIMEOUT_S)
        require(ok, "choosing %s builds %s" % (PAIR_KIND, first_name))

    def insert_noise(emitter, end, name):
        """Chooses ParticleNoise from Particles > Forces with the emitter selected; the menu inserts it between the emitter and end."""
        app.clearSelection()
        app.selectNode(emitter, True)
        action = noise_action()
        require(action is not None, "Particles > Forces lists %s" % NOISE_ID)
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: app.getNode(name) is not None, POLL_TIMEOUT_S)
        require(ok, "choosing %s from the menu creates %s" % (NOISE_ID, name))
        noise = app.getNode(name)
        require(input_name(noise, 0) == emitter.getScriptName() and input_name(end, 0) == name,
                "the menu inserts %s between the ParticleEmit and the ParticleSolverEnd (%r, %r)" % (name, input_name(noise, 0), input_name(end, 0)))
        check(noise.getPluginID() == NOISE_ID, "%s is a %s (%s)" % (name, NOISE_ID, noise.getPluginID()))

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

    probe = make("USDWrite", 700, 850)
    counter = [0]

    def read_positions(to_usd, frame):
        """The point positions of the GeoToUSD flattened at frame, or None. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "noise%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        if not os.path.isfile(path):
            return None
        stage = Usd.Stage.Open(path)
        for prim in stage.Traverse():
            if prim.IsA(UsdGeom.Points):
                return [tuple(p) for p in (UsdGeom.Points(prim).GetPointsAttr().Get(Usd.TimeCode(frame)) or [])]
        return None

    def mean_displacement(a, b):
        """The mean distance between corresponding points; None when the two sets differ in size."""
        if len(a) != len(b):
            return None
        if not a:
            return 0.0
        return sum(sum((p[c] - q[c]) ** 2 for c in range(3)) ** 0.5 for p, q in zip(a, b)) / len(a)

    def show(frame, label):
        """Moves the timeline to frame and waits for the scene view to show it."""
        asked_ms = now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn(),
                    POLL_TIMEOUT_S)
        v = view()
        check(ok, "%s: the scene view shows frame %d (%r)" % (label, frame, v.property("natronSceneError") if v else None))

    def knob_visible(node, name):
        return bool(param(node, name).getIsVisible())

    def expect_visible(node, names, expected, what):
        for name in names:
            check(knob_visible(node, name) == expected, "%s: %s is %s" % (what, name, "shown" if expected else "hidden"))

    def steps():
        section("menus")
        ok = yield ("until", lambda: particles_menu() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the nodes menu has a top-level Particles submenu")
        require(forces_menu() is not None, "Particles has a Forces submenu")
        check(noise_action() is not None, "Particles > Forces lists %s" % NOISE_ID)
        yield from show_and_shoot(particles_menu(), "m847-particles-menu.png")
        yield from show_and_shoot(forces_menu(), "m847-forces-menu.png")

        section("visibility")
        lone = make(NOISE_ID, 1400, 0)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, CELLULAR_KNOBS + RANK_KNOBS + ("smoothness",), False, "Perlin")
        expect_visible(lone, FRACTAL_KNOBS, True, "fBm")
        expect_visible(lone, WARP_KNOBS + ("blend",), False, "defaults")
        param(lone, "type").setValue(TYPE_CELLULAR)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, CELLULAR_KNOBS, True, "Cellular")
        expect_visible(lone, RANK_KNOBS + ("smoothness",), False, "Cellular F1")
        param(lone, "output").setValue(OUTPUT_RANKED)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, RANK_KNOBS, True, "a ranked Output")
        expect_visible(lone, ("smoothness",), False, "a ranked Output")
        param(lone, "output").setValue(OUTPUT_SMOOTH_F1)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, ("smoothness",), True, "Smooth F1")
        expect_visible(lone, RANK_KNOBS, False, "Smooth F1")
        param(lone, "output").setValue(OUTPUT_RANKED)
        param(lone, "type").setValue(TYPE_PERLIN)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, CELLULAR_KNOBS + RANK_KNOBS + ("smoothness",), False, "Perlin after Cellular")
        param(lone, "fractal").setValue(FRACTAL_NONE)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, FRACTAL_KNOBS, False, "Fractal None")
        param(lone, "fractal").setValue(FRACTAL_FBM)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, FRACTAL_KNOBS, True, "Fractal fBm")
        param(lone, "fractal").setValue(FRACTAL_HYBRID)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, ("weightedStrength",), False, "Fractal Hybrid")
        expect_visible(lone, ("octaves", "lacunarity", "gain"), True, "Fractal Hybrid")
        param(lone, "fractal").setValue(FRACTAL_FBM)
        yield ("sleep", SETTLE_MS)
        param(lone, "warpType").setValue(WARP_PERLIN)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, WARP_KNOBS, True, "Warp Type Perlin")
        param(lone, "warpType").setValue(WARP_NONE)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, WARP_KNOBS, False, "Warp Type None")
        param(lone, "mode").setValue(MODE_VELOCITY)
        yield ("sleep", SETTLE_MS)
        expect_visible(lone, ("blend",), True, "Mode Velocity")

        section("3D build")
        yield from build_from_selection(grid, "ParticleSolver1End")
        begin = app.getNode("ParticleSolver1Begin")
        end = app.getNode("ParticleSolver1End")
        emitter = app.getNode(input_name(end, 0))
        require(begin is not None and end is not None and emitter is not None, "the 3D loop was built")
        yield from insert_noise(emitter, end, "ParticleNoise2")
        noise = app.getNode("ParticleNoise2")

        section("3D playback")
        to_usd = make("GeoToUSD", 300, 850)
        require(to_usd.connectInput(0, end), "connect the ParticleSolverEnd into the GeoToUSD")
        require(viewer.connectInput(0, end), "connect the Viewer to ParticleSolver1End")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame, "ParticleSolver1End")
        yield ("sleep", SETTLE_MS)
        shot("m847-noise-3d-frame48.png")
        for node in (begin, emitter, noise, end):
            check(not message_of(node), "after playback %s shows no message (%r)" % (node.getScriptName(), message_of(node)))

        section("3D displacement")
        with_noise = read_positions(to_usd, LAST_FRAME)
        require(with_noise is not None and len(with_noise) > 0, "frame %d: the stream has particles" % LAST_FRAME)
        param(noise, "enable").setValue(False)
        without = read_positions(to_usd, LAST_FRAME)
        param(noise, "enable").setValue(True)
        require(without is not None and len(without) > 0, "frame %d: the stream without the noise has particles" % LAST_FRAME)
        moved = mean_displacement(with_noise, without)
        report("NOTE frame %d: %d particles with the noise, %d without; mean displacement %.4f"
               % (LAST_FRAME, len(with_noise), len(without), moved))
        check(moved is not None, "the loop with and without the noise has the same particle count (%d, %d)" % (len(with_noise), len(without)))
        moved = moved or 0.0
        check(moved > MIN_DISPLACEMENT, "the noise moves the particles away from the loop without it (%.4f)" % moved)

        section("fields")
        curl = read_positions(to_usd, FIELD_FRAME)
        require(curl is not None and len(curl) > 0, "Curl: frame %d has particles" % FIELD_FRAME)
        for label, value in (("Vector", FIELD_VECTOR), ("Gradient", FIELD_GRADIENT)):
            param(noise, "field").setValue(value)
            yield ("sleep", SETTLE_MS)
            positions = read_positions(to_usd, FIELD_FRAME)
            check(positions is not None and len(positions) > 0, "Field %s cooks with particles at frame %d" % (label, FIELD_FRAME))
            check(not message_of(noise), "Field %s: the node shows no message (%r)" % (label, message_of(noise)))
            if positions:
                differs = mean_displacement(curl, positions)
                check(differs is not None, "Field %s keeps the particle count of Curl" % label)
                differs = differs or 0.0
                check(differs > MIN_DISPLACEMENT, "Field %s moves the particles differently from Curl (%.4f)" % (label, differs))
        param(noise, "field").setValue(0)

        section("2D build")
        viewer.disconnectInput(0)
        constant = make("Constant", 1000, 0)
        param(constant, "color").set(1.0, 1.0, 1.0, 1.0)
        yield from build_from_selection(constant, "ParticleSolver2End")
        end2 = app.getNode("ParticleSolver2End")
        emitter2 = app.getNode(input_name(end2, 0))
        require(emitter2 is not None, "the 2D loop's emitter exists")
        check(param(end2, "space").getValue() == SPACE_2D, "the End's Space is 2D (%r)" % param(end2, "space").getValue())
        yield from insert_noise(emitter2, end2, "ParticleNoise3")
        noise2 = app.getNode("ParticleNoise3")

        section("2D render")
        render = make("ParticleRender", 1000, 400)
        require(render.connectInput(0, end2), "connect ParticleSolver2End into the ParticleRender")
        require(viewer.connectInput(0, render), "connect the Viewer to the ParticleRender")
        py_viewer.seek(RENDER_FRAME)
        ok = yield ("until", lambda: app.timelineGetTime() == RENDER_FRAME, POLL_TIMEOUT_S)
        require(ok, "the timeline is at frame %d" % RENDER_FRAME)
        yield ("sleep", SETTLE_MS * 3)
        shot("m847-noise-2d-frame%d.png" % RENDER_FRAME)
        lit = lit_set_of(render, RENDER_FRAME, "m847-noise-2d")
        report("NOTE ParticleRender at frame %d: %r lit pixels" % (RENDER_FRAME, None if lit is None else len(lit)))
        check(lit is not None and len(lit) >= MIN_LIT_PIXELS,
              "frame %d: the ParticleRender draws visible particles (%r lit pixels)" % (RENDER_FRAME, None if lit is None else len(lit)))
        check(not message_of(noise2), "the 2D ParticleNoise shows no message (%r)" % message_of(noise2))
        param(noise2, "enable").setValue(False)
        plain = lit_set_of(render, RENDER_FRAME, "m847-noise-2d-off")
        param(noise2, "enable").setValue(True)
        require(lit is not None and plain is not None, "both 2D renders produced an image")
        changed = len(lit ^ plain)
        report("NOTE 2D: %d pixels differ with and without the noise" % changed)
        check(changed >= MIN_CHANGED_PIXELS, "the noise spreads the particles from their emission positions (%d pixels differ)" % changed)

        finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
