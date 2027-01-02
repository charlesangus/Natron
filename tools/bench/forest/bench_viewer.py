"""Forest-scale benchmark of the 3D viewer: one stage, a fixed 360 degree orbit, three draw modes.

  Tests/gui/run-gui-test.sh tools/bench/forest/bench_viewer.py [natron-binary]

Normally started by tools/bench/forest/run_forest_bench.sh, which sets the environment:
  FOREST_STAGE           the stage to open (required): make_forest.py's output, or Island's island.usda
  FOREST_RESULT          the JSONL to append to (default $NATRON_GUI_TEST_OUT/forest_bench.jsonl)
  FOREST_LABEL           the label every record carries (default the stage's file name)
  FOREST_MODES           draw modes in order, from bbox, budgeted, full (default all three, in that order)
  FOREST_STEPS           mouse moves per 360 degree orbit (default 90, at most 225)
  FOREST_REPS            orbits per mode (default 1)
  FOREST_PITCH_DEG       elevation change applied once after framing, before any orbit (default 0)
  FOREST_BBOX_LEVELS     USDRead's Levels for the bbox mode (default 1: the top-level prims' children are boxes)
  FOREST_LOAD_PAYLOADS   1: budgeted and full open with Geometry (Load Payloads) rather than Geometry
  FOREST_SETTLE_S        how long loads, draw changes and the budget hold still before a mode's orbit (default 3)
  FOREST_SETTLE_RSS_MB   the settle window restarts while RSS grows this much in it (default 0, off); Island
                         needs a few hundred, as its prims stream in long after the view first settles
  FOREST_SETTLE_TIMEOUT_S  the longest settle wait (default 900)
  FOREST_STEP_TIMEOUT_S  the longest wait for one orbit step's frame (default 60)
  FOREST_MODE_LIMIT_S    a mode's orbits stop after this many seconds and the record is truncated (default 480)
  FOREST_OPEN_LIMIT_S    the watchdog's limit on the open (default 1800)

Records, one JSON object per line, each with label, stage, scenario, started_at, ended_at, peak_rss_mb
and gl_renderer, so heavy_scene_vram.py can add the GPU memory sampled between started_at and ended_at:
  scenario "open"        first_frame_ms: from setting the file name to the first painted frame of the scene
  scenario "mode:<m>"    switch_ms (the mode's change to the settled view), per-step frame times (mean, p50,
                         p90, p99, max, fps), steps_done, step_timeouts, truncated, and for budgeted the
                         viewer's budget state
The watchdog (tools/bench/heavy_scene_watchdog.sh) writes timed_out, aborted or out_of_memory records for
a mode that never reported, so a full draw the GPU cannot hold is a result too, not a missing line.

The bench camera is the viewer's own camera, framed on the stage and then orbited by mouse moves of exact
size (the tumble turns 0.4 degrees a pixel), so every mode follows the same path and the orbit ends where
it started. A stage camera would have to be moved by knob edits, which re-sync the stage: that times the
sync, not the draw.
"""
import json
import math
import os
import subprocess
import sys
import time
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

MODES = ("bbox", "budgeted", "full")
DEGREES_PER_PIXEL = 0.4
DRAG_THRESHOLD_PX = 4
# A drag longer than this would carry the cursor far outside the viewport; the orbit is split into drags.
DRAG_SPAN_PX = 300
POLL_MS = 5
SETTLE_POLL_MS = 100
INITIAL_DRAW_LEVELS, INITIAL_DRAW_GEOMETRY, INITIAL_DRAW_GEOMETRY_LOAD = 1, 3, 4


def env_float(name, default):
    return float(os.environ.get(name) or default)


def env_int(name, default):
    return int(os.environ.get(name) or default)


def percentile(values, fraction):
    if not values:
        return None
    ordered = sorted(values)
    index = min(len(ordered) - 1, max(0, int(math.ceil(fraction * len(ordered))) - 1))
    return round(ordered[index], 2)


def jsonable(value):
    return json.loads(json.dumps(value, default=str))


try:
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent, QOffscreenSurface, QOpenGLContext
    from PySide6.QtWidgets import QApplication, QWidget
    import NatronEngine

    from guitest import OUT, check, finish, plugin_problem, report, require, run

    stage_path = os.environ.get("FOREST_STAGE", "")
    require(bool(stage_path) and os.path.isfile(stage_path), "FOREST_STAGE names a file: %r" % stage_path)
    stage_path = os.path.abspath(stage_path)
    result_path = os.environ.get("FOREST_RESULT") or os.path.join(OUT, "forest_bench.jsonl")
    label = os.environ.get("FOREST_LABEL") or os.path.basename(stage_path)
    modes = [m.strip() for m in os.environ.get("FOREST_MODES", ",".join(MODES)).split(",") if m.strip()]
    for mode_name in modes:
        require(mode_name in MODES, "FOREST_MODES %r is one of %s" % (mode_name, ", ".join(MODES)))
    steps_per_orbit = env_int("FOREST_STEPS", 90)
    step_px = int(round(360.0 / DEGREES_PER_PIXEL / max(1, steps_per_orbit)))
    require(step_px >= DRAG_THRESHOLD_PX and 360.0 / DEGREES_PER_PIXEL % steps_per_orbit == 0,
            "FOREST_STEPS %d divides the orbit's %d px into moves of %d px or more"
            % (steps_per_orbit, int(360.0 / DEGREES_PER_PIXEL), DRAG_THRESHOLD_PX))
    reps = max(1, env_int("FOREST_REPS", 1))
    pitch_deg = env_float("FOREST_PITCH_DEG", 0.0)
    bbox_levels = max(1, env_int("FOREST_BBOX_LEVELS", 1))
    load_payloads = os.environ.get("FOREST_LOAD_PAYLOADS") == "1"
    settle_s = env_float("FOREST_SETTLE_S", 3.0)
    settle_rss_mb = env_float("FOREST_SETTLE_RSS_MB", 0.0)
    settle_timeout_s = env_float("FOREST_SETTLE_TIMEOUT_S", 900.0)
    step_timeout_s = env_float("FOREST_STEP_TIMEOUT_S", 60.0)
    mode_limit_s = env_float("FOREST_MODE_LIMIT_S", 480.0)
    open_limit_s = env_float("FOREST_OPEN_LIMIT_S", 1800.0)

    def gl_renderer():
        """Asks a context of our own, on the same display and driver the viewer gets."""
        surface = QOffscreenSurface()
        surface.create()
        context = QOpenGLContext()
        if not context.create() or not context.makeCurrent(surface):
            return None
        name = context.functions().glGetString(0x1F01)
        context.doneCurrent()
        return name

    common_fields = {
        "label": label,
        "stage": stage_path,
        "stage_bytes": os.path.getsize(stage_path),
        "gl_renderer": gl_renderer(),
        "steps_per_orbit": steps_per_orbit,
        "reps": reps,
        "pitch_deg": pitch_deg,
        "bbox_levels": bbox_levels,
        "load_payloads": load_payloads,
        "stand_in_mode": None,
    }

    def write_record(record):
        line = json.dumps(record)
        print(line)
        with open(result_path, "a") as f:
            f.write(line + "\n")
        report("RESULT " + line)

    def status_mb(key):
        with open("/proc/self/status") as f:
            for status_line in f:
                if status_line.startswith(key):
                    return int(status_line.split()[1]) // 1024
        return None

    progress_path = os.path.join(OUT, "bench_progress")

    def write_progress(text):
        temporary = progress_path + ".tmp"
        with open(temporary, "w") as f:
            f.write(text)
        os.replace(temporary, progress_path)

    def mark_running(name, remaining, started, limit):
        write_progress("%d %d\n%s\n%s\n%s\n" % (started, limit, name, " ".join(remaining), json.dumps(common_fields)[1:-1]))

    def start_watchdog():
        write_progress("idle\n")
        script = os.path.join(ROOT, "tools", "bench", "heavy_scene_watchdog.sh")
        # Natron's library and Python paths are for the bundle, not for the system's shell tools.
        env = {k: v for k, v in os.environ.items() if k not in ("LD_LIBRARY_PATH", "LD_PRELOAD", "PYTHONHOME", "PYTHONPATH")}
        return subprocess.Popen(["bash", script, str(os.getpid()), progress_path, os.path.abspath(result_path)],
                                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                env=env, start_new_session=True)

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    usd = create("USDRead", 0, 0)
    viewer = app.getNode("Viewer1") or create("Viewer", 0, 150)
    polygon_budget = viewer.getParam("polygonBudget")
    polygon_limit = viewer.getParam("polygonLimit")
    require(polygon_budget is not None and polygon_limit is not None, "the Viewer has polygonBudget and polygonLimit")
    view_cache = {}

    def view():
        v = view_cache.get("view")
        try:
            if v is not None and v.isVisible():
                return v
        except RuntimeError:
            pass
        view_cache.pop("view", None)
        for window in QApplication.topLevelWidgets():
            for w in window.findChildren(QWidget, "SceneViewport"):
                if w.isVisible():
                    view_cache["view"] = w
                    return w
        return None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def shown():
        return bool(prop("natronSceneShown", False)) and not prop("natronSceneError")

    def frames_presented():
        presented = prop("natronScenePresentedFrames")
        return int(presented) if presented is not None else int(prop("natronScenePaintCount", 0) or 0)

    def budget_state():
        value = prop("natronSceneBudget")
        return dict(value) if value else {}

    def quiet():
        """No load pending or composing, every posted draw change presented and the budget solved for the view."""
        stats = prop("natronSceneDrawStats")
        stats = dict(stats) if stats else {}
        if prop("natronSceneLoadsPending") or prop("natronSceneComposing") or stats.get("revealing"):
            return False
        if int(prop("natronSceneDrawPresented", 0) or 0) < int(stats.get("posted", 0)):
            return False
        budget = budget_state()
        return not budget.get("on") or (int(budget.get("solved", 0)) == int(budget.get("serial", 0)) and not budget.get("idlePending"))

    def settle(name):
        """Waits until quiet() holds for settle_s with RSS growing less than settle_rss_mb in that window;
        returns (settled, ms from the start of the wait to the start of that window)."""
        t0 = time.perf_counter()
        deadline = t0 + settle_timeout_s
        since, rss_since = None, None
        while True:
            now = time.perf_counter()
            rss = status_mb("VmRSS:")
            if view() is None or not shown() or not quiet():
                since = None
            elif since is None:
                since, rss_since = now, rss
            elif settle_rss_mb > 0 and rss is not None and rss_since is not None and rss - rss_since >= settle_rss_mb:
                since, rss_since = now, rss
            if since is not None and now - since >= settle_s:
                return True, round((since - t0) * 1000.0, 1)
            if now >= deadline:
                check(False, "%s: the view settled within %.0f s" % (name, settle_timeout_s))
                return False, round((now - t0) * 1000.0, 1)
            yield ("sleep", SETTLE_POLL_MS)

    def apply_mode(name):
        """The knobs of a draw mode; budgeted takes the viewer's default polygon budget."""
        if name == "bbox":
            usd.getParam("levels").setValue(bbox_levels)
            usd.getParam("initialDraw").setValue(INITIAL_DRAW_LEVELS)
        else:
            usd.getParam("initialDraw").setValue(INITIAL_DRAW_GEOMETRY_LOAD if load_payloads else INITIAL_DRAW_GEOMETRY)
        polygon_budget.setValue(name == "budgeted")
        polygon_limit.setValue(polygon_limit.getDefaultValue())

    def clear_draw_states(v):
        require(QMetaObject.invokeMethod(v, "clearDrawStates"), "the scene view has clearDrawStates")

    class Orbit(object):
        """Alt+left-drag tumbles under the Maya navigation; the orbit is split into drags of DRAG_SPAN_PX."""

        def __init__(self, v):
            self.v = v
            self.pos = None

        def mouse(self, kind, pos, button, buttons):
            QApplication.sendEvent(self.v, QMouseEvent(kind, QPointF(pos), QPointF(self.v.mapToGlobal(pos)), button, buttons,
                                                       Qt.AltModifier))

        def press(self):
            self.pos = self.v.rect().center() - QPoint(DRAG_SPAN_PX // 2, 0)
            self.mouse(QEvent.MouseButtonPress, self.pos, Qt.LeftButton, Qt.LeftButton)

        def move(self, dx, dy):
            self.pos = self.pos + QPoint(dx, dy)
            self.mouse(QEvent.MouseMove, self.pos, Qt.NoButton, Qt.LeftButton)

        def release(self):
            self.mouse(QEvent.MouseButtonRelease, self.pos, Qt.LeftButton, Qt.NoButton)
            self.pos = None

    def wait_frame(before, sent_ms, timeout_s):
        """Generator: ms from sent_ms to the paint of the first frame presented after `before`, None on
        timeout. The paint's own timestamp is used, so the poll interval does not count."""
        deadline = time.time() + timeout_s
        while frames_presented() <= before:
            if time.time() >= deadline:
                return None
            yield ("sleep", POLL_MS)
        painted = prop("natronSceneLastPaintMs")
        now_ms = time.time() * 1000.0
        if painted is None or painted < sent_ms:
            painted = now_ms
        return round(painted - sent_ms, 2)

    def pitch(v):
        pixels = int(round(pitch_deg / DEGREES_PER_PIXEL))
        if abs(pixels) < DRAG_THRESHOLD_PX:
            return
        orbit = Orbit(v)
        orbit.press()
        moved = 0
        while moved != pixels:
            step = max(-DRAG_SPAN_PX, min(DRAG_SPAN_PX, pixels - moved))
            before = frames_presented()
            orbit.move(0, step)
            moved += step
            yield from wait_frame(before, time.time() * 1000.0, step_timeout_s)
        orbit.release()

    def run_orbits(v, m, deadline):
        """reps orbits of steps_per_orbit moves, each waiting for its frame; stops at the deadline."""
        times, timeouts, done = [], 0, 0
        orbit = Orbit(v)
        per_drag = max(1, DRAG_SPAN_PX // step_px)
        truncated = False
        started = time.perf_counter()
        for _ in range(reps):
            for step in range(steps_per_orbit):
                if time.time() >= deadline:
                    truncated = True
                    break
                if step % per_drag == 0:
                    if orbit.pos is not None:
                        orbit.release()
                    orbit.press()
                before = frames_presented()
                sent_ms = time.time() * 1000.0
                orbit.move(step_px, 0)
                ms = yield from wait_frame(before, sent_ms, step_timeout_s)
                done += 1
                if ms is None:
                    timeouts += 1
                else:
                    times.append(ms)
            if orbit.pos is not None:
                orbit.release()
            if truncated:
                break
        elapsed = time.perf_counter() - started
        m.update({
            "steps_done": done,
            "steps_planned": reps * steps_per_orbit,
            "step_timeouts": timeouts,
            "truncated": truncated,
            "orbit_s": round(elapsed, 2),
            "degrees_orbited": round(done * step_px * DEGREES_PER_PIXEL, 1),
            "frame_ms_mean": round(sum(times) / len(times), 2) if times else None,
            "frame_ms_p50": percentile(times, 0.5),
            "frame_ms_p90": percentile(times, 0.9),
            "frame_ms_p99": percentile(times, 0.99),
            "frame_ms_max": round(max(times), 2) if times else None,
            "fps": round(len(times) / (sum(times) / 1000.0), 2) if times else None,
        })

    def open_stage(m):
        t0 = time.time()
        t0_ms = t0 * 1000.0
        apply_mode(modes[0])
        usd.getParam("filename").setValue(stage_path)
        require(viewer.connectInput(0, usd), "connect the Viewer to USDRead")

        def drawn():
            synced_at = prop("natronSceneSyncedAtMs", 0)
            return shown() and synced_at >= t0_ms and prop("natronSceneLastPaintMs", 0) >= synced_at

        ok = yield ("until", drawn, open_limit_s)
        check(ok, "open: the scene view shows the stage (%r)" % (prop("natronSceneError"),))
        painted = prop("natronSceneLastPaintMs")
        m["opened"] = bool(ok)
        m["open_draw"] = modes[0]
        m["first_frame_ms"] = round(painted - t0_ms, 1) if ok and painted is not None else None
        m["scene_error"] = prop("natronSceneError")
        return bool(ok)

    def scenario(name, remaining, limit_s, body):
        """Generator: runs body(m) under the watchdog's limit and writes the record."""
        started = time.time()
        mark_running(name, remaining, started, int(limit_s))
        m = {}
        error = None
        try:
            yield from body(m)
        except Exception:
            error = traceback.format_exc()
            report("NOTE %s raised:\n%s" % (name, error))
        ended = time.time()
        write_progress("idle\n")
        record = dict(common_fields, scenario=name, result="error" if error else "ok", started_at=round(started, 3),
                      ended_at=round(ended, 3), wall_s=round(ended - started, 1), time=time.strftime("%Y-%m-%dT%H:%M:%S"),
                      peak_rss_mb=status_mb("VmHWM:"), rss_mb=status_mb("VmRSS:"))
        if error:
            record["error"] = error.strip().splitlines()[-1]
        record.update(jsonable(m))
        write_record(record)
        return m

    def mode_body(name):
        def body(m):
            v = view()
            require(v is not None, "%s: a scene view is visible" % name)
            t0 = time.perf_counter()
            clear_draw_states(v)
            apply_mode(name)
            yield ("sleep", 500)
            settled, settle_ms = yield from settle("mode:" + name)
            m["settled"] = settled
            m["switch_ms"] = round(settle_ms + 500.0, 1)
            m["settle_wall_ms"] = round((time.perf_counter() - t0) * 1000.0, 1)
            m["rss_mb_settled"] = status_mb("VmRSS:")
            if name == "budgeted":
                m["polygon_limit"] = polygon_limit.getValue()
                m["budget_before"] = budget_state()
            v.activateWindow()
            v.setFocus()
            QApplication.processEvents()
            yield from run_orbits(v, m, time.time() + mode_limit_s)
            m["budget"] = budget_state() if name != "full" else {"on": bool(budget_state().get("on"))}
            m["scene_error"] = prop("natronSceneError")
        return body

    def steps():
        settings = NatronEngine.natron.getSettings()
        navigation = settings.getParam("viewer3DNavigation")
        require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
        original_navigation = navigation.getValue()
        navigation.setValue(1)
        stand_in = settings.getParam("sceneStandInMode")
        common_fields["stand_in_mode"] = list(stand_in.getOptions())[stand_in.getValue()] if stand_in is not None else None
        watchdog = start_watchdog()
        try:
            names = ["mode:" + name for name in modes]
            opened = yield from scenario("open", names, open_limit_s, open_stage)
            require(opened.get("opened"), "the stage opened", repr(opened.get("scene_error")))
            v = view()
            require(QMetaObject.invokeMethod(v, "frameScene"), "the scene view has frameScene")
            yield from settle("frame")
            yield from pitch(v)
            for index, name in enumerate(modes):
                limit = settle_timeout_s + mode_limit_s + step_timeout_s + 120
                yield from scenario("mode:" + name, names[index + 1:], limit, mode_body(name))
        finally:
            navigation.setValue(original_navigation)
            write_progress("idle\n")
            watchdog.terminate()

    run(steps())
except Exception:
    traceback.print_exc()
    try:
        from guitest import check as failed_check, finish as failed_finish
        failed_check(False, "bench_viewer.py raised: " + traceback.format_exc().strip().splitlines()[-1])
        failed_finish()
    except Exception:
        os._exit(1)
