"""Forest-scale benchmark of the 3D viewer: one stage, a fixed 360 degree orbit, three draw modes.

  Tests/gui/run-gui-test.sh tools/bench/forest/bench_viewer.py [natron-binary]

Normally started by tools/bench/forest/run_forest_bench.sh, which sets the environment:
  FOREST_STAGE           the stage to open (required): make_forest.py's output, or Island's island.usda
  FOREST_RESULT          the JSONL to append to (default $NATRON_GUI_TEST_OUT/forest_bench.jsonl)
  FOREST_LABEL           the label every record carries (default the stage's file name)
  FOREST_MODES           draw modes in order, from bbox, budgeted, full (default all three, in that order);
                         full goes last, as a Full draw too big for the GPU spoils Storm's later passes
  FOREST_STEPS           mouse moves per 360 degree orbit (default 90, at most 225)
  FOREST_REPS            orbits per mode (default 1)
  FOREST_PITCH_DEG       elevation change applied once after framing, before any orbit (default 0)
  FOREST_BBOX_LEVELS     USDRead's Levels for the bbox mode (default 1: the top-level prims' children are boxes)
  FOREST_LOAD_PAYLOADS   1: budgeted and full draw with Geometry (Load Payloads) rather than Geometry, and the
                         stage opens in budgeted and loads every payload inside the open record, so no mode's
                         record times the load
  FOREST_OPEN_DRAW       the draw mode the stage opens in (default budgeted with FOREST_LOAD_PAYLOADS=1, else
                         the first of FOREST_MODES); full spoils every mode after it, as above
  FOREST_SETTLE_S        how long loads, draw changes and the budget hold still before a mode's orbit (default 3)
  FOREST_SETTLE_RSS_MB   the settle window restarts while RSS grows this much in it (default 0, off); Island
                         needs a few hundred, as its prims stream in long after the view first settles
  FOREST_SETTLE_TIMEOUT_S  the longest settle wait (default 900)
  FOREST_MIN_RSS_MB      a record whose rss_mb_settled is below this gets result "fail" (default 0, off); for
                         Island, a stage that never loaded its payloads
  FOREST_STEP_TIMEOUT_S  the longest wait for one orbit step's frame (default 60)
  FOREST_MODE_LIMIT_S    a mode's orbits stop after this many seconds and the record is truncated (default 480)
  FOREST_OPEN_LIMIT_S    the watchdog's limit on the open's first frame (default 1800)
  FOREST_SHOTS           1 (default): one screen grab per mode, of the settled view before its orbit
  FOREST_PID_FILE        the file this process writes its pid to, for a stack sampler
  FOREST_SAMPLE_GATE     the file a stack sampler reads before each sample: "idle" but while a mode of
                         FOREST_SAMPLE_MODES runs, from its switch to the end of its orbit
  FOREST_SAMPLE_MODES    the modes sampled (default all of FOREST_MODES)
  FOREST_SYMBOLS         what the sampler resolves Natron's frames from, recorded as symbols

The settle a mode waits for before its orbit: no load pending or composing, every posted draw change
presented, the budget solved, the fill complete (natronSceneFillComplete) and a paint after the quiet window
opened, all held for FOREST_SETTLE_S.

Records, one JSON object per line, each with label, stage, scenario, started_at, ended_at, peak_rss_mb,
gl_renderer, gl_swap_interval (natronGlSwapInterval, 0 with vsync off) and the profiling environment, so
heavy_scene_vram.py can add the GPU memory sampled between started_at and ended_at:
  scenario "open"        first_frame_ms: from setting the file name to the first painted frame of the scene;
                         load_ms and rss_mb_settled: to the settled view, with every payload in when loading
  scenario "mode:<m>"    switch_ms (the mode's change to the settled view), switch_stall_ms (the settle's wall
                         time beyond switch_ms and the quiet window: the main thread blocked on the switch),
                         settle_poll_gap_max_ms, first_step_ms apart from the per-step frame times of the rest
                         (mean, p50, p90, p99, max, fps), steps_done, step_timeouts, truncated, per-step samples
                         (frame ms, stand-in shown, fill progress and completeness, purposes shown, the Storm
                         frame's cost), the profile spans of the orbit per presented frame (the GPU times of
                         Hydra's draws, Storm's cull and the overlay pass with NATRON_BUDGET_PROFILE=1), the
                         draw timing records of the switch (NATRON_DRAW_STATE_TIMING=1), a screenshot, and for
                         budgeted the viewer's budget state
The watchdog (tools/bench/heavy_scene_watchdog.sh) writes timed_out, aborted or out_of_memory records for
a mode that never reported, so a full draw the GPU cannot hold is a result too, not a missing line.
A mode whose orbit read a GPU span over 1e6 ms for one frame, or counted 2^32 or more Hydra items drawn
per frame, gets result "fail" with failed_reason "storm frame invalid": on NVIDIA a Full draw too big for
the GPU presents an empty Storm image at a high frame rate, and these are its only signs in the records.
Records of modes that ran after full, including a stage opened in full, carry after_full true; their
Storm numbers are suspect whenever that Full record failed.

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
# No real frame's GPU span reaches 1e6 ms, nor does Storm draw 2^32 items in one frame. Past these, the
# timer query or counter never completed, as when an oversized Full draw is lost on NVIDIA, and the frame
# times measure an image Storm did not draw.
STORM_SPAN_LIMIT_MS = 1e6
STORM_ITEMS_LIMIT = 2 ** 32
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
    from PySide6.QtGui import QGuiApplication, QMouseEvent, QOffscreenSurface, QOpenGLContext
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
    min_rss_mb = env_float("FOREST_MIN_RSS_MB", 0.0)
    open_draw = os.environ.get("FOREST_OPEN_DRAW") or ("budgeted" if load_payloads else modes[0])
    require(open_draw in MODES, "FOREST_OPEN_DRAW %r is one of %s" % (open_draw, ", ".join(MODES)))
    shots = os.environ.get("FOREST_SHOTS", "1") == "1"
    sample_gate = os.environ.get("FOREST_SAMPLE_GATE", "")
    sample_modes = [m.strip() for m in (os.environ.get("FOREST_SAMPLE_MODES") or ",".join(modes)).split(",") if m.strip()]
    full_first_at = 0 if open_draw == "full" else (modes.index("full") + 1 if "full" in modes else len(modes))
    if open_draw == "full":
        report("NOTE the stage opens in full: if that draw is too big for the GPU, every mode's Storm numbers are invalid")
    elif "full" in modes and modes.index("full") != len(modes) - 1:
        report("NOTE full is not the last mode: if its draw is too big for the GPU, the modes after it are invalid")
    if os.environ.get("FOREST_PID_FILE"):
        with open(os.environ["FOREST_PID_FILE"], "w") as pid_file:
            pid_file.write("%d\n" % os.getpid())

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
        "open_draw": open_draw,
        "min_rss_mb": min_rss_mb or None,
        "natron_env": {name: os.environ.get(name) for name in ("NATRON_GL_SWAP_INTERVAL", "__GL_SYNC_TO_VBLANK", "NATRON_GPU_TIMER_EAGER",
                                                              "NATRON_DRAW_STATE_TIMING", "NATRON_BUDGET_PROFILE", "QT_SCALE_FACTOR")},
        "stack_sampled": bool(sample_gate),
        "sample_modes": sample_modes if sample_gate else [],
        "symbols": os.environ.get("FOREST_SYMBOLS") or None,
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

    def write_gate(text):
        if not sample_gate:
            return
        temporary = sample_gate + ".tmp"
        with open(temporary, "w") as f:
            f.write(text + "\n")
        os.replace(temporary, sample_gate)

    def quiet():
        """No load pending or composing, every posted draw change presented, the budget solved for the view, and
        the last paint found the fill complete: no prim, texture or budget box still to come in."""
        stats = prop("natronSceneDrawStats")
        stats = dict(stats) if stats else {}
        if prop("natronSceneLoadsPending") or prop("natronSceneComposing") or stats.get("revealing"):
            return False
        if int(prop("natronSceneDrawPresented", 0) or 0) < int(stats.get("posted", 0)):
            return False
        if not prop("natronSceneFillComplete", False):
            return False
        budget = budget_state()
        return not budget.get("on") or (int(budget.get("solved", 0)) == int(budget.get("serial", 0)) and not budget.get("idlePending"))

    def settle(name):
        """Generator: waits until quiet() holds for settle_s, with RSS growing less than settle_rss_mb in that
        window, and a paint lands after the window opened. Returns settled, quiet_ms (from the start of the
        wait to the start of that window), poll_gap_max_ms (the longest the main thread kept the poll from
        running) and repaints (the paints asked for to see the settled state)."""
        t0 = time.perf_counter()
        deadline = t0 + settle_timeout_s
        since, since_ms, rss_since = None, None, None
        last_poll, max_gap, repaints = t0, 0.0, 0

        def result(settled, at):
            return {"settled": settled, "quiet_ms": round((at - t0) * 1000.0, 1), "poll_gap_max_ms": round(max_gap * 1000.0, 1),
                    "repaints": repaints, "fill_complete": bool(prop("natronSceneFillComplete", False))}

        while True:
            now = time.perf_counter()
            max_gap = max(max_gap, now - last_poll)
            last_poll = now
            rss = status_mb("VmRSS:")
            v = view()
            if v is None or not shown() or not quiet():
                since = None
            elif since is None or (settle_rss_mb > 0 and rss is not None and rss_since is not None and rss - rss_since >= settle_rss_mb):
                since, since_ms, rss_since = now, time.time() * 1000.0, rss
            if since is not None and now - since >= settle_s:
                if float(prop("natronSceneLastPaintMs", 0) or 0) >= since_ms:
                    return result(True, since)
                # A view at rest paints nothing, and the state it settled in has to be seen by a paint.
                v.update()
                repaints += 1
            if now >= deadline:
                check(False, "%s: the view settled within %.0f s" % (name, settle_timeout_s))
                return result(False, now)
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

    def fail_low_rss(m, name):
        """A stage that should hold its payloads but settled small never loaded them; its numbers are not its own."""
        if min_rss_mb <= 0 or m.get("rss_mb_settled") is None or m["rss_mb_settled"] >= min_rss_mb:
            return
        m["result"] = "fail"
        m["failed_reason"] = "rss_mb_settled %d MB is below FOREST_MIN_RSS_MB %d MB" % (m["rss_mb_settled"], min_rss_mb)
        check(False, "%s: %s" % (name, m["failed_reason"]))

    def fail_invalid_storm(m, name, totals, per_frame):
        """A garbage GPU timer or Hydra counter means Storm never finished the frame, whatever the fps says."""
        bad = []
        for span, total in sorted(totals.items()):
            if span.startswith("gpu") and total["count"] > 0 and total["total_ms"] / total["count"] > STORM_SPAN_LIMIT_MS:
                bad.append("%s %.3g ms per read" % (span, total["total_ms"] / total["count"]))
        items = per_frame.get("count_hydraItemsDrawn", 0.0)
        if items >= STORM_ITEMS_LIMIT:
            bad.append("count_hydraItemsDrawn %.0f per frame" % items)
        if not bad:
            return
        m["result"] = "fail"
        m["failed_reason"] = "storm frame invalid"
        m["storm_invalid"] = bad
        check(False, "%s: storm frame invalid (%s)" % (name, "; ".join(bad)))

    def shot(name):
        QApplication.processEvents()
        path = os.path.join(OUT, "%s-%s.png" % (label, name))
        if QGuiApplication.primaryScreen().grabWindow(0).save(path):
            report("SHOT " + path)
            return path
        report("NOTE could not save screenshot " + path)
        return None

    def draw_timings():
        v = view()
        return [dict(r) for r in (v.property("natronSceneDrawTimings") or [])] if v is not None else []

    def budget_spans():
        return {str(name): dict(value) for name, value in dict(budget_state().get("spans") or {}).items()}

    # Profile spans of the GPU's time (NATRON_BUDGET_PROFILE=1), as heavy_scene_bench.py names them.
    GPU_SPANS = (("gpuHydraRender", "instanced_draws_ms"), ("gpuStormCull", "storm_cull_ms"), ("gpuOverlayPass", "overlay_pass_ms"),
                 ("gpuBudgetBoxes", "budget_box_draws_ms"), ("gpuBudgetBoxUpload", "budget_box_upload_ms"))

    def span_split(before, after, frames):
        """The profile spans between two budget_spans() as totals, and as the mean per presented frame; the
        count_* spans hold counts, not ms."""
        totals = {}
        for name, value in after.items():
            was = before.get(name, {})
            count = int(value.get("count", 0)) - int(was.get("count", 0))
            if count > 0:
                totals[name] = {"count": count, "total_ms": round(float(value.get("totalMs", 0.0)) - float(was.get("totalMs", 0.0)), 2)}
        per_frame = {name: round(total["total_ms"] / frames, 3) for name, total in totals.items()} if frames > 0 else {}
        return totals, per_frame

    def step_state(ms):
        """What the frame a step waited for showed; the Storm cost is of the latest Storm frame begun."""
        storm = list(prop("natronSceneStormFrames") or [])
        last = list(storm[-1]) if storm else None
        purposes = prop("natronScenePurposes")
        return {"ms": ms, "stand_in": bool(prop("natronSceneStandIn", False)), "fill": prop("natronSceneFillProgress"),
                "fill_complete": bool(prop("natronSceneFillComplete", False)),
                "purposes": [bool(p) for p in purposes] if purposes is not None else None,
                "storm_cost_ms": round(float(last[1]), 2) if last and last[1] is not None else None,
                "storm_passes": int(last[2]) if last and last[2] is not None else None}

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
        """reps orbits of steps_per_orbit moves, each waiting for its frame; stops at the deadline. The first
        step, which takes in whatever the mode switch left, is kept apart from the percentiles."""
        times, timeouts, done = [], 0, 0
        samples = []
        first_step_ms = None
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
                samples.append(step_state(ms))
                if done == 0:
                    first_step_ms = ms
                done += 1
                if ms is None:
                    timeouts += 1
                elif done > 1:
                    times.append(ms)
            if orbit.pos is not None:
                orbit.release()
            if truncated:
                break
        elapsed = time.perf_counter() - started
        purposes_seen = sorted({tuple(s["purposes"]) for s in samples if s["purposes"] is not None})
        m.update({
            "steps_done": done,
            "steps_planned": reps * steps_per_orbit,
            "step_timeouts": timeouts,
            "truncated": truncated,
            "orbit_s": round(elapsed, 2),
            "degrees_orbited": round(done * step_px * DEGREES_PER_PIXEL, 1),
            "first_step_ms": first_step_ms,
            "frame_ms_mean": round(sum(times) / len(times), 2) if times else None,
            "frame_ms_p50": percentile(times, 0.5),
            "frame_ms_p90": percentile(times, 0.9),
            "frame_ms_p99": percentile(times, 0.99),
            "frame_ms_max": round(max(times), 2) if times else None,
            "fps": round(len(times) / (sum(times) / 1000.0), 2) if times else None,
            "stand_in_steps": sum(1 for s in samples if s["stand_in"]),
            "fill_complete_steps": sum(1 for s in samples if s["fill_complete"]),
            "purposes_seen": [list(p) for p in purposes_seen],
            "steps": samples,
        })

    def open_stage(m):
        t0 = time.time()
        t0_ms = t0 * 1000.0
        apply_mode(open_draw)
        usd.getParam("filename").setValue(stage_path)
        require(viewer.connectInput(0, usd), "connect the Viewer to USDRead")

        def drawn():
            synced_at = prop("natronSceneSyncedAtMs", 0)
            return shown() and synced_at >= t0_ms and prop("natronSceneLastPaintMs", 0) >= synced_at

        ok = yield ("until", drawn, open_limit_s)
        check(ok, "open: the scene view shows the stage (%r)" % (prop("natronSceneError"),))
        painted = prop("natronSceneLastPaintMs")
        m["opened"] = bool(ok)
        m["first_frame_ms"] = round(painted - t0_ms, 1) if ok and painted is not None else None
        m["scene_error"] = prop("natronSceneError")
        if not ok:
            return False
        # With payloads loading, this settle is the load, so no mode's record times it.
        settle_started = time.time()
        s = yield from settle("open")
        m["load_settled"] = s["settled"]
        m["load_ms"] = round((settle_started - t0) * 1000.0 + s["quiet_ms"], 1)
        m["settle_poll_gap_max_ms"] = s["poll_gap_max_ms"]
        m["fill_complete"] = s["fill_complete"]
        m["rss_mb_settled"] = status_mb("VmRSS:")
        budget = budget_state()
        m["budget_settled"] = {key: budget.get(key) for key in ("on", "limit", "counted", "drawn", "demoted", "culled")}
        fail_low_rss(m, "open")
        return True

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
                      peak_rss_mb=status_mb("VmHWM:"), rss_mb=status_mb("VmRSS:"), gl_swap_interval=prop("natronGlSwapInterval"))
        if error:
            record["error"] = error.strip().splitlines()[-1]
        record.update(jsonable(m))
        write_record(record)
        return m

    def timing_summary(records):
        """The mode switch's draw timing records, the five slowest to present, with their critical-path parts."""
        keys = ("presentedMs", "queueMs", "applyMs", "renderStartMs", "renderMs", "gpuTailMs", "frameDoneMs", "applies", "revealStep")
        worst = sorted(records, key=lambda r: float(r.get("presentedMs") or 0.0), reverse=True)[:5]
        return {"count": len(records), "worst": [{key: r.get(key) for key in keys} for r in worst]}

    def mode_body(name):
        def body(m):
            v = view()
            require(v is not None, "%s: a scene view is visible" % name)
            sampled = name in sample_modes
            if sampled:
                write_gate("mode:" + name)
            try:
                timings_before = len(draw_timings())
                t0 = time.perf_counter()
                clear_draw_states(v)
                apply_mode(name)
                m["apply_ms"] = round((time.perf_counter() - t0) * 1000.0, 1)
                yield ("sleep", 500)
                settle_started = time.perf_counter()
                s = yield from settle("mode:" + name)
                m["settled"] = s["settled"]
                m["fill_complete"] = s["fill_complete"]
                m["switch_ms"] = round((settle_started - t0) * 1000.0 + s["quiet_ms"], 1)
                m["settle_wall_ms"] = round((time.perf_counter() - t0) * 1000.0, 1)
                m["switch_stall_ms"] = round(m["settle_wall_ms"] - m["switch_ms"] - settle_s * 1000.0, 1)
                m["settle_poll_gap_max_ms"] = s["poll_gap_max_ms"]
                m["settle_repaints"] = s["repaints"]
                m["switch_draw_timings"] = timing_summary(draw_timings()[timings_before:])
                m["rss_mb_settled"] = status_mb("VmRSS:")
                fail_low_rss(m, "mode:" + name)
                if name == "budgeted":
                    m["polygon_limit"] = polygon_limit.getValue()
                    m["budget_before"] = budget_state()
                if shots:
                    m["screenshot"] = shot(name)
                v.activateWindow()
                v.setFocus()
                QApplication.processEvents()
                spans_before = budget_spans()
                presented_before = frames_presented()
                yield from run_orbits(v, m, time.time() + mode_limit_s)
                presented = frames_presented() - presented_before
                totals, per_frame = span_split(spans_before, budget_spans(), presented)
                m["orbit_frames_presented"] = presented
                m["orbit_spans"] = totals
                m["orbit_spans_per_frame_ms"] = per_frame
                m["gpu_split_ms"] = {key: per_frame[span] for span, key in GPU_SPANS if span in per_frame}
                m["budget"] = budget_state() if name != "full" else {"on": bool(budget_state().get("on"))}
                m["scene_error"] = prop("natronSceneError")
                fail_invalid_storm(m, "mode:" + name, totals, per_frame)
            finally:
                if sampled:
                    write_gate("idle")
        return body

    def steps():
        settings = NatronEngine.natron.getSettings()
        navigation = settings.getParam("viewer3DNavigation")
        require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
        original_navigation = navigation.getValue()
        navigation.setValue(1)
        stand_in = settings.getParam("sceneStandInMode")
        common_fields["stand_in_mode"] = list(stand_in.getOptions())[stand_in.getValue()] if stand_in is not None else None
        write_gate("idle")
        watchdog = start_watchdog()
        try:
            names = ["mode:" + name for name in modes]
            opened = yield from scenario("open", names, open_limit_s + settle_timeout_s + 120, open_stage)
            require(opened.get("opened"), "the stage opened", repr(opened.get("scene_error")))
            v = view()
            require(QMetaObject.invokeMethod(v, "frameScene"), "the scene view has frameScene")
            yield from settle("frame")
            yield from pitch(v)
            for index, name in enumerate(modes):
                limit = settle_timeout_s + mode_limit_s + step_timeout_s + 120
                common_fields["after_full"] = index >= full_first_at
                yield from scenario("mode:" + name, names[index + 1:], limit, mode_body(name))
        finally:
            navigation.setValue(original_navigation)
            write_progress("idle\n")
            write_gate("idle")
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
