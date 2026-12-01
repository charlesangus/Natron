"""Orbit bench for packed copies in the geometry viewer.

  GUI_TEST_HOST_DISPLAY=$DISPLAY BENCH_GPU=1 GUI_TEST_TIMEOUT=1800 \
      Tests/gui/run-gui-test.sh tools/bench/geo_instancing_bench.py <Natron.AppImage>

Runs inside Natron (GUI) and is configured by the environment:
  BENCH_PRESET        million_copy_orbit (default): a 1,000-polygon grid packed-copied by GeoCopyToPoints onto
                      1,000,000 points GeoScatter scatters over a ground grid; copy_orbit_10k: the same
                      with 10,000 copies, a cheap check that the bench itself works
  BENCH_COPIES        overrides the preset's copy count
  BENCH_ORBIT_REPS    orbit segments (default 3)
  BENCH_ORBIT_S       seconds of each segment (default 4)
  BENCH_GPU           1 when the display is a real GPU; otherwise the fps budget is reported as not_valid
  BENCH_TIMEOUT_S     per-wait timeout (default 900)
  BENCH_LABEL         free text stored with the result

Graph: GeoPrimitive (grid, the source mesh) -> GeoCopyToPoints input 0 (Source); GeoPrimitive (ground
grid) -> GeoScatter -> GeoCopyToPoints input 1 (Target); GeoCopyToPoints -> Viewer1, packAndInstance on.

Reported, as one RESULT line in results.txt and the same JSON in million_copy_orbit.json under
$NATRON_GUI_TEST_OUT: cook_to_first_frame_ms (from connecting the viewer to the copies to the first frame
presented with the scene in the viewer), orbit_fps per segment, their median, and the GPU's name. The
fps budget is 30 on a real GPU.
"""
import json
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

PRESETS = {
    "million_copy_orbit": {"copies": 1000000, "rows": 25, "columns": 40},
    "copy_orbit_10k": {"copies": 10000, "rows": 25, "columns": 40},
}
PRESET = os.environ.get("BENCH_PRESET", "million_copy_orbit")
REPS = max(1, int(os.environ.get("BENCH_ORBIT_REPS", "3")))
SEGMENT_S = float(os.environ.get("BENCH_ORBIT_S", "4"))
TIMEOUT_S = float(os.environ.get("BENCH_TIMEOUT_S", "900"))
POLL_MS = 20
FPS_BUDGET = 30.0
SOFTWARE_RENDERERS = ("llvmpipe", "softpipe", "swrast")

try:
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent, QOffscreenSurface, QOpenGLContext
    from PySide6.QtWidgets import QApplication, QWidget

    import NatronEngine
    from guitest import HOST_DISPLAY, OUT, check, finish, plugin_problem, report, require, run

    if PRESET not in PRESETS:
        report("FAIL unknown BENCH_PRESET %r; presets: %s" % (PRESET, ", ".join(sorted(PRESETS))))
        finish()
    spec = dict(PRESETS[PRESET])
    spec["copies"] = int(os.environ.get("BENCH_COPIES", spec["copies"]))

    source = app.createNode("GeoPrimitive")
    require(source is not None, "create the source GeoPrimitive", plugin_problem("GeoPrimitive"))
    ground = app.createNode("GeoPrimitive")
    require(ground is not None, "create the ground GeoPrimitive", plugin_problem("GeoPrimitive"))
    scatter = app.createNode("GeoScatter")
    require(scatter is not None, "create GeoScatter", plugin_problem("GeoScatter"))
    copy = app.createNode("GeoCopyToPoints")
    require(copy is not None, "create GeoCopyToPoints", plugin_problem("GeoCopyToPoints"))

    # A grid of rows x columns quads is rows * columns polygons.
    source.getParam("type").setValue(1)
    source.getParam("gridRows").setValue(spec["rows"])
    source.getParam("gridColumns").setValue(spec["columns"])
    source.getParam("gridSize").set(0.05, 0.05)
    ground.getParam("type").setValue(1)
    ground.getParam("gridSize").set(10., 10.)
    scatter.getParam("generateBy").setValue(0)
    scatter.getParam("count").setValue(spec["copies"])
    copy.getParam("packAndInstance").setValue(True)

    require(scatter.connectInput(0, ground), "connect the GeoScatter to the ground")
    require(copy.connectInput(0, source), "connect the source mesh to GeoCopyToPoints input 0")
    require(copy.connectInput(1, scatter), "connect the scattered points to GeoCopyToPoints input 1")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((source, ground, scatter, copy, viewer)):
        node.setPosition(0, 100 * i)

    def view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def presented():
        return int(prop("natronScenePresentedFrames", 0) or 0)

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def gl_renderer():
        context = QOpenGLContext()
        surface = QOffscreenSurface()
        surface.create()
        if not context.create() or not context.makeCurrent(surface):
            return ""
        try:
            name = context.functions().glGetString(0x1F01)
            return name.decode() if isinstance(name, bytes) else (name or "")
        finally:
            context.doneCurrent()

    def steps():
        renderer = gl_renderer()
        software = any(s in renderer.lower() for s in SOFTWARE_RENDERERS)
        gpu = (os.environ.get("BENCH_GPU") == "1" or (HOST_DISPLAY and os.environ.get("BENCH_GPU") != "0")) and not software

        started = time.time()
        baseline = presented()
        require(viewer.connectInput(0, copy), "connect the Viewer to GeoCopyToPoints")
        ok = yield ("until", lambda: scene_drawn() and presented() > baseline, TIMEOUT_S)
        first_frame_ms = round((time.time() - started) * 1000.0, 1)
        require(ok, "the geometry viewer shows the copies (%r)" % (prop("natronSceneError"),))
        report("NOTE cook to first frame: %.1f ms" % first_frame_ms)
        yield ("sleep", 1000)

        navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
        require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
        original = navigation.getValue()
        navigation.setValue(1)
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        centre = v.rect().center()

        def mouse(kind, pos, button, buttons):
            event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, Qt.AltModifier)
            QApplication.sendEvent(v, event)

        segments = []
        step = 0
        try:
            for rep in range(REPS):
                before = presented()
                begun = time.time()
                mouse(QEvent.MouseButtonPress, centre, Qt.LeftButton, Qt.LeftButton)
                while time.time() < begun + SEGMENT_S:
                    step += 1
                    offset = QPoint(int((step % 40) * 4 - 80), int((step % 20) * 2 - 20))
                    mouse(QEvent.MouseMove, centre + offset, Qt.NoButton, Qt.LeftButton)
                    yield ("sleep", POLL_MS)
                mouse(QEvent.MouseButtonRelease, centre, Qt.LeftButton, Qt.NoButton)
                elapsed = time.time() - begun
                frames = presented() - before
                fps = round(frames / elapsed, 1) if elapsed > 0 else None
                segments.append({"rep": rep, "frames": frames, "seconds": round(elapsed, 2), "fps": fps})
                report("NOTE orbit %d: %d frames in %.2f s, %s fps" % (rep, frames, elapsed, fps))
                yield ("sleep", 500)
        finally:
            navigation.setValue(original)

        rates = [s["fps"] for s in segments if s["fps"] is not None]
        median_fps = round(statistics.median(rates), 1) if rates else None
        if not gpu:
            verdict = "not_valid"
        else:
            verdict = "pass" if median_fps is not None and median_fps >= FPS_BUDGET else "fail"
        record = {"bench": "geo_instancing", "preset": PRESET, "label": os.environ.get("BENCH_LABEL", ""),
                  "copies": spec["copies"], "source_polygons": spec["rows"] * spec["columns"],
                  "gpu": gpu, "renderer": renderer, "cook_to_first_frame_ms": first_frame_ms,
                  "orbit": segments, "orbit_fps": median_fps, "orbit_fps_budget": FPS_BUDGET,
                  "orbit_fps_verdict": verdict, "time": round(time.time(), 3)}
        line = json.dumps(record)
        report("RESULT " + line)
        print(line, flush=True)
        with open(os.path.join(OUT, "million_copy_orbit.json"), "w") as f:
            f.write(line + "\n")
        check(len(rates) == REPS, "every orbit segment presented frames")
        check(verdict != "fail", "orbit fps %s against %.0f" % (median_fps, FPS_BUDGET))

    run(steps())
except Exception:
    import traceback

    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
