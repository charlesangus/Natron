"""Roto benchmark: pen-to-pixel latency of paint strokes and the cost of roto shape editing.

Runs inside the Natron GUI, normally through tools/bench/gui/run.sh --driver roto, which wraps
Tests/gui/run-gui-test.sh (Xvfb) or runs an AppImage on the host display:

    Tests/gui/run-gui-test.sh tools/bench/gui/roto_bench.py [natron-binary]

Ops, each with GUI_BENCH_REPS repetitions:
    stroke_<B>px   (topology roto-<format>, n = upstream nodes) a paced brush stroke on a RotoPaint
                   node, for every brush size B, project format and upstream graph size
    pen_up         (topology roto-<format>, n = upstream nodes) a short 50 px stroke; times the
                   release, which hands the neat render off asynchronously
    drag_point, drag_tangent, drag_feather, transform_box, hover
                   (topology roto-shapes, n = shapes) on one Roto node holding n shapes of
                   ROTO_BENCH_POINTS points keyed on ROTO_BENCH_KEYS frames; every drag is undone
                   through the Edit menu and checked
    add_shape      (topology roto-shapes, n = shapes) a new single-key shape among the n, timed
                   from its creation until the viewer shows it filled (read from the screen);
                   each rep removes it again
    overlay_draw   (topology roto-overlay, n = shapes, for each ROTO_BENCH_OVERLAY_SHAPES count,
                   and topology tracker-tracks, n = ROTO_BENCH_OVERLAY_TRACKS tracks on a Tracker
                   over a CheckerBoard) a hover pass across the viewer, then a drag of the
                   selected shape's top point or the middle track's centre; every shape has its
                   feather and one stays selected; the headline is the overlay pass alone, read
                   from NATRON_OVERLAY_DRAW_LOG, and the record also splits it into hover and drag
    overlay_draw_all  (topology roto-overlay-all, n = shapes, for each ROTO_BENCH_OVERLAY_ALL_SHAPES
                   count) overlay_draw with every shape and every point selected, so the hover
                   lights feather bars on any shape and the drag moves all of them
    overlay_warp   (topology roto-overlay-warp-<chain>, n = shapes, for each
                   ROTO_BENCH_OVERLAY_WARP_SHAPES count and ROTO_BENCH_OVERLAY_WARP chain; runs only
                   when named in GUI_BENCH_OPS) every shape and point selected on a Roto node that
                   reaches the viewer through the chain (a LensDistortion, a SplineWarp, an STMap fed
                   by a lens map, or all three; none is the matrix-only baseline). Records the
                   GUI-thread time of the overlay mapping per frame (the probe's map_ms) over a hover
                   pass and over unchanged redraws once the mapping has landed, the unchanged
                   redraw's frame time, the time for the first mapping to land, and the same
                   per-frame figures while a warp knob change is remapped

Configured by the environment:
    GUI_BENCH_REPS, GUI_BENCH_OPS, GUI_BENCH_OP_TIMEOUT_S, GUI_BENCH_SEED, GUI_BENCH_OUT
    (default $NATRON_GUI_TEST_OUT/roto_bench.jsonl), GUI_BENCH_MODE, GUI_BENCH_BUILD_TYPE,
    GUI_BENCH_GIT_SHA, GUI_BENCH_APPIMAGE, GUI_BENCH_WATCHDOG_S: as for gui_bench.py
    ROTO_BENCH_BRUSHES      brush sizes in image pixels (default 5,50,300)
    ROTO_BENCH_FORMATS      2k (2K_DCP) and/or 4k (UHD_4K) (default 2k,4k)
    ROTO_BENCH_UPSTREAM     upstream gen_graph comp sizes, 0 for none (default 0,300)
    ROTO_BENCH_SHAPES       shape counts (default 1,30,100)
    ROTO_BENCH_POINTS       control points per shape (default 24)
    ROTO_BENCH_KEYS         keyframes per shape (default 200)
    ROTO_BENCH_STROKE_EVENTS  pen moves per stroke (default 60)
    ROTO_BENCH_PEN_INTERVAL_MS  pause between pen moves, as a tablet's report rate (default 8)
    ROTO_BENCH_DRAG_EVENTS  mouse moves per drag or hover pass (default 20)
    ROTO_BENCH_SETTLE_MAX_MS  the longest wait for the first render of a viewed comp and for a
                            stroke's renders to land (default 30000)
    GUI_BENCH_TIMEOUT       the whole run's cap in seconds; the driver stops starting work 10% (at
                            most 20 s) before it and writes a "capped" record for each op not run
    ROTO_BENCH_MODAL_GRACE_S  how long a modal dialog may stay open before the driver rejects it and
                            writes a "dialog" record naming it (default 10)
    ROTO_BENCH_ADD_SHAPE_TIMEOUT_S  how long add_shape waits for the new shape (default 10)
    ROTO_BENCH_OVERLAY_SHAPES  shape counts for overlay_draw (default 1,30,100)
    ROTO_BENCH_OVERLAY_ALL_SHAPES  shape counts for overlay_draw_all (default 30)
    ROTO_BENCH_OVERLAY_KEYS    keyframes per overlay_draw shape (default 1)
    ROTO_BENCH_OVERLAY_TRACKS  tracks for overlay_draw's Tracker (default 50)
    ROTO_BENCH_OVERLAY_WARP    warp chains for overlay_warp, from none, lens, spline, stmap, all
                            (default all five)
    ROTO_BENCH_OVERLAY_WARP_SHAPES  shape counts for overlay_warp (default 30,100,500)
    ROTO_BENCH_OVERLAY_REDRAWS  unchanged redraws timed per rep of overlay_warp (default 20)
    ROTO_BENCH_OVERLAY_LAND_TIMEOUT_S  how long overlay_warp waits for a mapping to land (default 60)
    NATRON_OVERLAY_DRAW_LOG the overlay draw probe's log; overlay_draw needs it
    NATRON_ROTO_LATENCY_LOG the latency probe's log; without it no latency is reported
    NATRON_STALL_LOG        the stall monitor's log; stalls are attributed as in gui_bench.py
    GUI_BENCH_CANARY_LOG    jitter_canary.py's log (run.sh sets it for --host runs), which lets a
                            stall be put down to the machine

Output: one host record, one setup record per stroke configuration and per shape count, "stage"
records giving the time of each stage of a stroke configuration (comp build, RotoPaint creation, first
render of the viewed comp, calibration; a start record is written before the stage so a hang shows where),
a "dialog" record for every modal dialog the driver answered or rejected (its title, text and
the stage it opened in), then one record per op, written as soon as the op finishes in gui_bench.py's form. median_ms and p95_ms are the op's headline cost, which is
what compare.py diffs: for stroke_* the pen-to-pixel latency over every stroke point, for pen_up
the release, and for the shape ops the per-rep wall time (events forced through a synchronous
viewer repaint, so overlay cost lands in the event that caused it); the record's headline field
names it, and stroke ops fall back to the per-rep wall time without the probe. Every op record also carries
latency_p50_ms/latency_p95_ms, latency_points and latency_stages_ms (median per probe stage) when
the probe saw stroke points, overlay_p50_ms/overlay_p95_ms (timed synchronous viewer repaints)
and rep_median_ms (per-rep wall time). The record's stalls_product, stalls_vm, stalls_bench and
stalls_unattributed split its stall count by cause (stall_classify.py), stall_summary and the op's
check line print them as "stalls: N (product a, vm b, bench c, unattributed d)", and stall_classes
gives each stall's class and, for a product or unattributed stall, what it overlapped. Only stalls in
the op's timed windows count. Beside the stall log, stall-context.jsonl keeps the windows, busy
intervals and collections behind them, for stall_classify.py --run.
"""
import contextlib
import gc
import json
import math
import os
import platform
import re
import socket
import statistics
import sys
import threading
import time
import traceback
import types

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))
sys.path.insert(0, os.path.join(ROOT, "tools", "bench", "gui"))

STARTUP_TIMEOUT_S = 120.0
SETTLE_MS = 300
RENDER_MS = 1500
STALL_FLUSH_MS = 120
# The stall monitor's heartbeat period.
STALL_HEARTBEAT_MS = 10
LATENCY_QUIET_MS = 400
FORMATS = {"2k": "2K_DCP", "4k": "UHD_4K"}
PEN_UP_BRUSH = 50
PEN_UP_EVENTS = 10
SHAPE_FORMAT = "2k"
STAGES = ("event_ms", "append_ms", "request_ms", "render_start_ms", "render_end_ms", "upload_ms", "paint_ms")


def env_list(name, default):
    return [v.strip() for v in os.environ.get(name, default).split(",") if v.strip()]


# run.sh passes "auto" when no --reps is given; an exception here, before the try below, would leave
# Natron open and idle until the run's cap with nothing recorded, so "auto" means the default.
_reps_env = os.environ.get("GUI_BENCH_REPS", "")
REPS = int(_reps_env) if _reps_env.isdigit() else 5
ONLY_OPS = set(env_list("GUI_BENCH_OPS", ""))
OP_TIMEOUT_S = float(os.environ.get("GUI_BENCH_OP_TIMEOUT_S", "120"))
SEED = int(os.environ.get("GUI_BENCH_SEED", "1"))
LATENCY_SETTLE_MAX_MS = float(os.environ.get("ROTO_BENCH_SETTLE_MAX_MS", "30000"))
RUN_TIMEOUT_S = float(os.environ.get("GUI_BENCH_TIMEOUT", "0") or 0)
# The run's own cap falls before run.sh's kill and the watchdog, which fire at GUI_BENCH_TIMEOUT, so
# the "capped" record is written by the driver and not lost to them.
RUN_CAP_MARGIN_S = min(20.0, 0.1 * RUN_TIMEOUT_S)
VIEW_CONNECT_S = 10.0
MODAL_GRACE_S = float(os.environ.get("ROTO_BENCH_MODAL_GRACE_S", "10"))
WATCHDOG_S = int(os.environ.get("GUI_BENCH_WATCHDOG_S", str(6 * 3600)))
STALL_LOG = os.environ.get("NATRON_STALL_LOG", "")
LATENCY_LOG = os.environ.get("NATRON_ROTO_LATENCY_LOG", "")
OVERLAY_DRAW_LOG = os.environ.get("NATRON_OVERLAY_DRAW_LOG", "")
CANARY_LOG = os.environ.get("GUI_BENCH_CANARY_LOG", "")
# Shorter busy intervals or collections cannot cover half of a 50 ms stall between them without
# leaving the rest to the product, so they are not kept.
BUSY_MIN_MS = 1.0
BRUSHES = [int(v) for v in env_list("ROTO_BENCH_BRUSHES", "5,50,300")]
FORMAT_KEYS = env_list("ROTO_BENCH_FORMATS", "2k,4k")
UPSTREAM = [int(v) for v in env_list("ROTO_BENCH_UPSTREAM", "0,300")]
SHAPE_COUNTS = sorted(int(v) for v in env_list("ROTO_BENCH_SHAPES", "1,30,100"))
POINTS = int(os.environ.get("ROTO_BENCH_POINTS", "24"))
KEYS = int(os.environ.get("ROTO_BENCH_KEYS", "200"))
STROKE_EVENTS = int(os.environ.get("ROTO_BENCH_STROKE_EVENTS", "60"))
PEN_INTERVAL_MS = int(os.environ.get("ROTO_BENCH_PEN_INTERVAL_MS", "8"))
DRAG_EVENTS = int(os.environ.get("ROTO_BENCH_DRAG_EVENTS", "20"))
ADD_SHAPE_TIMEOUT_S = float(os.environ.get("ROTO_BENCH_ADD_SHAPE_TIMEOUT_S", "10"))
OVERLAY_SHAPE_COUNTS = sorted(int(v) for v in env_list("ROTO_BENCH_OVERLAY_SHAPES", "1,30,100"))
OVERLAY_ALL_SHAPE_COUNTS = sorted(int(v) for v in env_list("ROTO_BENCH_OVERLAY_ALL_SHAPES", "30"))
OVERLAY_KEYS = int(os.environ.get("ROTO_BENCH_OVERLAY_KEYS", "1"))
OVERLAY_TRACKS = int(os.environ.get("ROTO_BENCH_OVERLAY_TRACKS", "50"))
WARP_MODES = env_list("ROTO_BENCH_OVERLAY_WARP", "none,lens,spline,stmap,all")
WARP_SHAPE_COUNTS = sorted(int(v) for v in env_list("ROTO_BENCH_OVERLAY_WARP_SHAPES", "30,100,500"))
WARP_REDRAWS = int(os.environ.get("ROTO_BENCH_OVERLAY_REDRAWS", "20"))
WARP_LAND_TIMEOUT_S = float(os.environ.get("ROTO_BENCH_OVERLAY_LAND_TIMEOUT_S", "60"))
WARP_K1 = 0.3
WARP_K1_NUDGE = 0.02
WARP_AMOUNT_NUDGE = -0.02

def _fatal(text):
    """Records an error that ended the driver. Natron's embedded Python does not send a script's
    stderr to the log, so the text also goes to driver-error.txt and the result file."""
    out_dir = os.environ.get("NATRON_GUI_TEST_OUT", os.getcwd())
    try:
        if not os.path.isdir(out_dir):
            os.makedirs(out_dir)
        with open(os.path.join(out_dir, "driver-error.txt"), "a") as f:
            f.write(text + "\n")
    except OSError:
        pass
    try:
        with open(os.environ.get("GUI_BENCH_OUT", os.path.join(out_dir, "roto_bench.jsonl")), "a") as f:
            f.write(json.dumps({"type": "driver_error", "error": text}, sort_keys=True) + "\n")
    except OSError:
        pass
    sys.stderr.write(text + "\n")
    sys.stderr.flush()


try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import (QAbstractButton, QApplication, QDialogButtonBox, QLabel, QMainWindow,
                                   QTextEdit, QTreeWidget)

    import gen_graph
    import guitest as gt
    import stall_classify
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    OUT_PATH = os.environ.get("GUI_BENCH_OUT", os.path.join(gt.OUT, "roto_bench.jsonl"))
    _out_dir = os.path.dirname(os.path.abspath(OUT_PATH))
    if not os.path.isdir(_out_dir):
        os.makedirs(_out_dir)
    _out = open(OUT_PATH, "a")

    _emit_lock = threading.Lock()

    def emit(record):
        with _emit_lock:
            if _out.closed:
                return
            _out.write(json.dumps(record, sort_keys=True) + "\n")
            _out.flush()

    def mono_ms():
        # The C++ probes stamp std::chrono::steady_clock, which is this clock on Linux.
        return time.monotonic() * 1000.0

    # ---- the driver's own time on the main thread ------------------------------------------------

    _busy = []
    _gc_runs = []
    _gc_start = [None]

    @contextlib.contextmanager
    def bench_busy():
        """Marks driver work that runs on the main thread, so a stall it causes is told apart from
        Natron's."""
        t0 = mono_ms()
        try:
            yield
        finally:
            t1 = mono_ms()
            if t1 - t0 >= BUSY_MIN_MS:
                _busy.append((t0, t1))

    def _on_gc(phase, _info):
        now = mono_ms()
        if phase == "start":
            _gc_start[0] = now
        elif _gc_start[0] is not None:
            if now - _gc_start[0] >= BUSY_MIN_MS:
                _gc_runs.append((_gc_start[0], now))
            _gc_start[0] = None

    gc.callbacks.append(_on_gc)

    # Calls into Qt or Natron are the product's time even when the driver makes them; everything else
    # inside an op's event generator is the driver's own Python.
    NATIVE_MODULES = ("PySide6", "shiboken6", "Natron")
    # A call this short into Qt or Natron, such as a size getter, does not end the driver's interval:
    # splitting there would leave only pieces under BUSY_MIN_MS, which are not kept.
    NATIVE_SPLIT_MS = 0.1

    def _is_native(func):
        owner = getattr(func, "__self__", None)
        if isinstance(owner, types.ModuleType):
            module = owner.__name__
        else:
            cls = getattr(func, "__objclass__", None)
            if cls is None:
                cls = owner if isinstance(owner, type) else type(owner)
            module = getattr(cls, "__module__", "") or ""
        return module.startswith(NATIVE_MODULES)

    class _DriverTime(object):
        """A profile hook that splits a stretch of main-thread Python into the driver's own intervals
        and its calls into Qt or Natron, and keeps the driver's in _busy."""

        def __init__(self):
            self.depth = 0
            self.start = mono_ms()
            self.native_start = None

        def __call__(self, _frame, event, arg):
            if event == "c_call":
                if _is_native(arg):
                    if self.depth == 0:
                        self.native_start = mono_ms()
                    self.depth += 1
            elif event in ("c_return", "c_exception"):
                if self.depth and _is_native(arg):
                    self.depth -= 1
                    if self.depth == 0:
                        now = mono_ms()
                        if now - self.native_start >= NATIVE_SPLIT_MS:
                            self.close(self.native_start)
                            self.start = now
                        self.native_start = None

        def close(self, end):
            if self.start is not None and end - self.start >= BUSY_MIN_MS:
                _busy.append((self.start, end))
            self.start = None

    def driver_next(gen):
        """next(gen), with the driver's own Python inside it marked busy."""
        if sys.getprofile() is not None:
            return next(gen)
        hook = _DriverTime()
        sys.setprofile(hook)
        try:
            return next(gen)
        finally:
            sys.setprofile(None)
            hook.close(hook.native_start if hook.depth else mono_ms())

    # ---- run cap and stage timing --------------------------------------------------------------

    _run = {"start_ms": mono_ms(), "stage": "start", "capped": False}
    RUN_DEADLINE_MS = (_run["start_ms"] + (RUN_TIMEOUT_S - RUN_CAP_MARGIN_S) * 1000.0) if RUN_TIMEOUT_S > 0 else None

    def capped():
        return RUN_DEADLINE_MS is not None and mono_ms() >= RUN_DEADLINE_MS

    _capped_lock = threading.Lock()

    def emit_capped(where):
        """One run-level record saying the cap was reached and what was running."""
        # The cap timer's thread and the main thread both get here.
        with _capped_lock:
            if _run["capped"]:
                return
            _run["capped"] = True
        emit({"type": "capped", "where": where, "stage": _run["stage"], "cap_s": RUN_TIMEOUT_S,
              "elapsed_ms": round(mono_ms() - _run["start_ms"], 3)})
        report("NOTE run capped at %s (%s)" % (where, _run["stage"]))

    def _cap_timer():
        # The main thread may sit in a call that never returns to the driver (a comp build, a render).
        emit_capped("timer")

    if RUN_DEADLINE_MS is not None:
        _timer = threading.Timer(max(0.0, (RUN_DEADLINE_MS - mono_ms()) / 1000.0), _cap_timer)
        _timer.daemon = True
        _timer.start()

    def stage_begin(name, **extra):
        _run["stage"] = name
        rec = {"type": "stage", "stage": name, "event": "start",
               "at_ms": round(mono_ms() - _run["start_ms"], 3)}
        rec.update(extra)
        emit(rec)
        return mono_ms()

    def stage_end(name, t0, **extra):
        rec = {"type": "stage", "stage": name, "event": "end", "ms": round(mono_ms() - t0, 3),
               "at_ms": round(mono_ms() - _run["start_ms"], 3)}
        rec.update(extra)
        emit(rec)
        _run["stage"] = "after " + name

    # ---- modal dialogs ---------------------------------------------------------------------------

    _modal = {"widget": None, "since_ms": 0.0}

    def dialog_text(dialog):
        parts = [w.text() for w in dialog.findChildren(QLabel) if w.text()]
        parts += [w.toPlainText() for w in dialog.findChildren(QTextEdit) if w.toPlainText()]
        return " | ".join(" ".join(p.split()) for p in parts)[:500]

    def dialog_button(dialog, standard, label):
        box = dialog.findChild(QDialogButtonBox)
        button = box.button(standard) if box is not None else None
        if button is not None:
            return button
        for b in dialog.findChildren(QAbstractButton):
            if b.text().replace("&", "") == label and b.isVisible():
                return b
        return None

    def note_dialog(dialog, answer, why):
        rec = {"type": "dialog", "stage": _run["stage"], "class": dialog.metaObject().className(),
               "title": dialog.windowTitle(), "text": dialog_text(dialog), "answer": answer, "why": why,
               "at_ms": round(mono_ms() - _run["start_ms"], 3)}
        emit(rec)
        report("NOTE dialog during %s %s (%s): %s: %s" % (rec["stage"], answer, why, rec["title"], rec["text"]))

    def _modal_tick():
        # A Qt timer still fires inside a modal dialog's nested event loop, where the driver's own
        # steps are stuck behind the exec() that opened it; nothing else can end that wait.
        try:
            if capped():
                emit_capped("modal guard")
            w = QApplication.activeModalWidget()
            if w is None or not w.isVisible():
                _modal["widget"] = None
                return
            if _modal["widget"] is not w:
                _modal["widget"], _modal["since_ms"] = w, mono_ms()
                return
            waited_s = (mono_ms() - _modal["since_ms"]) / 1000.0
            if waited_s < MODAL_GRACE_S and not capped():
                return
            note_dialog(w, "rejected", "run capped" if capped() else "open %.1f s" % waited_s)
            _modal["widget"] = None
            # The wrapper of an app-side dialog class can be a bare QWidget, so reject goes by slot name.
            if w.metaObject().indexOfSlot("reject()") >= 0:
                QMetaObject.invokeMethod(w, "reject")
            else:
                w.close()
        except Exception:
            report("NOTE modal guard failed: " + traceback.format_exc())

    _modal_timer = QTimer()
    _modal_timer.setInterval(500)
    _modal_timer.timeout.connect(_modal_tick)
    _modal_timer.start()

    def reset_project_discarding():
        """app.resetProject() without its "Save changes?" prompt: a project with unsaved changes opens
        that prompt in a nested modal loop, which nobody answers in a bench run."""
        state = {"returned": False}

        def answer():
            if state["returned"]:
                return
            w = QApplication.activeModalWidget()
            button = dialog_button(w, QDialogButtonBox.Discard, "Discard") if w is not None and w.isVisible() else None
            if button is None:
                QTimer.singleShot(50, answer)
                return
            note_dialog(w, "Discard", "project reset")
            button.click()

        t0 = stage_begin("reset")
        QTimer.singleShot(0, answer)
        try:
            ok = app.resetProject()
        finally:
            state["returned"] = True
        stage_end("reset", t0, ok=bool(ok))
        return ok

    # ---- host record ---------------------------------------------------------------------------

    def cpu_model():
        try:
            with open("/proc/cpuinfo") as f:
                for line in f:
                    if line.startswith("model name"):
                        return line.split(":", 1)[1].strip()
        except OSError:
            pass
        return platform.processor() or "unknown"

    def host_record():
        return {
            "type": "host",
            "driver": "roto",
            "hostname": socket.gethostname(),
            "cpu_model": cpu_model(),
            "cores": os.cpu_count(),
            "qt_platform": QGuiApplication.platformName(),
            "mode": os.environ.get("GUI_BENCH_MODE", "unknown"),
            "build_type": os.environ.get("GUI_BENCH_BUILD_TYPE", "unknown"),
            "git_sha": os.environ.get("GUI_BENCH_GIT_SHA", "unknown"),
            "appimage": bool(os.environ.get("GUI_BENCH_APPIMAGE")),
            "natron_version": NatronEngine.natron.getNatronVersionString(),
            "stall_log": bool(STALL_LOG),
            "latency_log": bool(LATENCY_LOG),
            "overlay_draw_log": bool(OVERLAY_DRAW_LOG),
            "reps": REPS,
            "seed": SEED,
            "op_timeout_s": OP_TIMEOUT_S,
            "pen_interval_ms": PEN_INTERVAL_MS,
            "stroke_events": STROKE_EVENTS,
            "drag_events": DRAG_EVENTS,
            "points": POINTS,
            "keys": KEYS,
            "utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        }

    # ---- logs ----------------------------------------------------------------------------------

    def read_jsonl(path):
        with bench_busy():
            return stall_classify.read_jsonl(path)

    def attribute_stalls(windows):
        """Stalls whose midpoint falls in one of windows."""
        mine = []
        for s in read_jsonl(STALL_LOG):
            try:
                start, duration = float(s["start_ms"]), float(s["duration_ms"])
            except (KeyError, TypeError, ValueError):
                continue
            if any(t0 <= start + duration / 2.0 <= t1 for t0, t1 in windows):
                mine.append(duration)
        return {"count": len(mine), "max_ms": round(max(mine), 3) if mine else 0.0,
                "total_ms": round(sum(mine), 3)}

    def pen_records(windows):
        """The draw probe's pen motion records that start in one of windows."""
        if not OVERLAY_DRAW_LOG:
            return []
        return [r for r in read_jsonl(OVERLAY_DRAW_LOG)
                if "pen_ms" in r and any(t0 <= float(r["start_ms"]) <= t1 for t0, t1 in windows)]

    def classify_stalls(windows, pens):
        """The class of each stall whose midpoint falls in one of windows (see stall_classify.py)."""
        stalls = read_jsonl(STALL_LOG)
        if not stalls:
            return []
        return stall_classify.classify(stalls, windows, _busy, _gc_runs, read_jsonl(CANARY_LOG), pens,
                                       read_jsonl(OVERLAY_DRAW_LOG))

    STALL_CONTEXT = os.path.join(os.path.dirname(os.path.abspath(STALL_LOG)), stall_classify.CONTEXT_NAME) if STALL_LOG else ""

    def write_stall_context(record, windows=None, first=False):
        """Appends to the file stall_classify.py --run reads, or starts it afresh when first: with
        windows, the op's timed windows and the busy intervals and collections that overlap them."""
        if not STALL_CONTEXT:
            return
        with bench_busy():
            if windows is not None:
                def near(intervals):
                    return [[round(a, 3), round(b, 3)] for a, b in intervals
                            if any(b > t0 and a < t1 for t0, t1 in windows)]
                record = dict(record, windows=[[round(a, 3), round(b, 3)] for a, b in windows],
                              busy=near(_busy), gc=near(_gc_runs))
            try:
                with open(STALL_CONTEXT, "w" if first else "a") as f:
                    f.write(json.dumps(record, sort_keys=True) + "\n")
            except OSError:
                report("NOTE writing %s failed: %s" % (STALL_CONTEXT, short_error()))

    def stalls_with_pen(windows, pens):
        """Each stall whose midpoint falls in one of windows, with the pen motion records it
        overlaps: the pen motion's own time and the part spent in Roto's hover handling."""
        out = []
        for s in read_jsonl(STALL_LOG):
            try:
                start, duration = float(s["start_ms"]), float(s["duration_ms"])
            except (KeyError, TypeError, ValueError):
                continue
            if not any(t0 <= start + duration / 2.0 <= t1 for t0, t1 in windows):
                continue
            hits = [r for r in pens if float(r["start_ms"]) < start + duration and float(r["end_ms"]) > start]
            out.append({"stall_ms": round(duration, 3),
                        "pen_ms": [round(float(r["pen_ms"]), 3) for r in hits],
                        "roto_hover_ms": [round(float(r["roto_hover_ms"]), 3) for r in hits],
                        "ctx_wait_ms": [round(float(r.get("ctx_wait_ms", 0.0)), 3) for r in hits]})
        return out

    def p95(values):
        ordered = sorted(values)
        return ordered[max(0, int(math.ceil(0.95 * len(ordered))) - 1)]

    def latency_stats(windows):
        """Pen-to-pixel figures for the stroke points whose input event falls in one of windows.
        A point is logged once its pixels are painted, so a point never painted is not counted."""
        points = []
        for r in read_jsonl(LATENCY_LOG):
            ev = r.get("event_ms")
            if ev is not None and any(t0 <= ev <= t1 for t0, t1 in windows):
                points.append(r)
        out = {"latency_points": len(points), "latency_p50_ms": None, "latency_p95_ms": None}
        totals = [r["paint_ms"] - r["event_ms"] for r in points if r.get("paint_ms") is not None]
        if totals:
            out["latency_p50_ms"] = round(statistics.median(totals), 3)
            out["latency_p95_ms"] = round(p95(totals), 3)
        stages = {}
        for a, b in zip(STAGES, STAGES[1:]):
            d = [r[b] - r[a] for r in points if r.get(a) is not None and r.get(b) is not None]
            stages[a[:-3] + "_to_" + b[:-3]] = round(statistics.median(d), 3) if d else None
        out["latency_stages_ms"] = stages
        out["_totals"] = totals
        return out

    def latency_settle():
        """Waits until the latency log has stopped growing: the stroke's renders have landed. The
        wait is bounded by LATENCY_SETTLE_MAX_MS and by the run's cap."""
        if not LATENCY_LOG:
            yield ("sleep", RENDER_MS)
            return
        start = mono_ms()
        last_size, last_change = -1, start
        while mono_ms() - start < LATENCY_SETTLE_MAX_MS and not capped():
            size = os.path.getsize(LATENCY_LOG) if os.path.isfile(LATENCY_LOG) else 0
            if size != last_size:
                last_size, last_change = size, mono_ms()
            elif mono_ms() - last_change >= LATENCY_QUIET_MS:
                return
            yield ("sleep", 50)

    # ---- GUI plumbing --------------------------------------------------------------------------

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def activate():
        win = main_window()
        if win is None:
            return
        win.activateWindow()
        win.raise_()
        deadline = time.time() + 10.0
        while not win.isActiveWindow() and time.time() < deadline:
            QApplication.processEvents()
            time.sleep(0.02)

    def edit_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().replace("&", "").lower().startswith(prefix):
                        return a
        return None

    def trigger(prefix):
        a = edit_action(prefix)
        if a is None or not a.isEnabled():
            raise RuntimeError("no enabled %s action in the Edit menu" % prefix)
        a.trigger()

    def viewer_gl():
        visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return visible[0] if visible else None

    def info_bar():
        bars = [w for w in gt.widgets_of("InfoViewerWidget") if w.isVisible()]
        return bars[0] if bars else None

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if gt.class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def strip_tags(text):
        return re.sub(r"<[^>]*>", "", text).replace("&nbsp;", " ").strip()

    def info_mouse():
        bar = info_bar()
        if bar is None:
            return None
        for w in QApplication.allWidgets():
            try:
                if gt.class_name(w) == "Label" and ancestor_of_class(w, "InfoViewerWidget") is bar:
                    m = re.match(r"x=(-?\d+) y=(-?\d+)", strip_tags(w.text()))
                    if m:
                        return (int(m.group(1)), int(m.group(2)))
            except RuntimeError:
                continue
        return None

    def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), button, buttons, modifiers))
        QApplication.processEvents()

    def press(widget, pos, button=Qt.LeftButton, modifiers=Qt.NoModifier):
        send_mouse(widget, QEvent.MouseButtonPress, pos, button, button, modifiers)

    def release(widget, pos, button=Qt.LeftButton, modifiers=Qt.NoModifier):
        send_mouse(widget, QEvent.MouseButtonRelease, pos, button, Qt.NoButton, modifiers)

    def move(widget, pos, buttons=Qt.NoButton, modifiers=Qt.NoModifier):
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, buttons, modifiers)

    def click(widget, pos, button=Qt.LeftButton, modifiers=Qt.NoModifier):
        press(widget, pos, button, modifiers)
        release(widget, pos, button, modifiers)

    def held_drag(gl, start, delta, into):
        """A press, DRAG_EVENTS moves and a release, each repainted, one event per step."""
        press(gl, start)
        pos = start
        try:
            timed_repaint(gl, into)
            yield None
            for i in range(1, DRAG_EVENTS + 1):
                pos = start + delta * (i / float(DRAG_EVENTS))
                move(gl, pos, Qt.LeftButton)
                timed_repaint(gl, into)
                yield None
        finally:
            # run_op closes a rep cut by the op timeout mid-drag; the release still has to come,
            # since the overlay edit's undo step stays open, and the Edit menu's Undo disabled,
            # until it does.
            release(gl, pos)
        timed_repaint(gl, into)
        yield None

    def send_key(widget, key, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, key, modifiers))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, key, modifiers))
        QApplication.processEvents()

    def select_all_points(gl):
        # With one shape selected, Ctrl+A selects all of its points; the interact tracks Control
        # from its own key events.
        QApplication.sendEvent(gl, QKeyEvent(QEvent.KeyPress, Qt.Key_Control, Qt.ControlModifier))
        send_key(gl, Qt.Key_A, Qt.ControlModifier)
        QApplication.sendEvent(gl, QKeyEvent(QEvent.KeyRelease, Qt.Key_Control, Qt.NoModifier))
        QApplication.processEvents()

    def timed_repaint(gl, into):
        t0 = mono_ms()
        gl.repaint()
        into.append(mono_ms() - t0)

    class ViewerMap(object):
        """Widget pixels to canonical coordinates, calibrated from the info bar's mouse readout:
        it shows whole pixels only, so each axis is found from two positions where the readout
        steps to the next pixel, by bisection between hover moves."""

        def __init__(self, gl):
            self.gl = gl
            w, h = float(gl.width()), float(gl.height())
            self.ok = True
            (x1, cx1), (x2, cx2) = self._edge(0, w * 0.1, w * 0.5, h / 2.0), self._edge(0, w * 0.6, w * 0.9, h / 2.0)
            (y1, cy1), (y2, cy2) = self._edge(1, h * 0.1, h * 0.5, w / 2.0), self._edge(1, h * 0.6, h * 0.9, w / 2.0)
            if None in (x1, x2, y1, y2) or x1 == x2 or y1 == y2:
                self.ok = False
                return
            self.sx = (cx2 - cx1) / (x2 - x1)
            self.sy = (cy2 - cy1) / (y2 - y1)
            self.p0 = QPointF(x1, y1)
            self.c0 = (cx1, cy1)

        def _coord(self, axis, pos, other):
            p = QPointF(pos, other) if axis == 0 else QPointF(other, pos)
            move(self.gl, p)
            c = info_mouse()
            return None if c is None else c[axis]

        def _edge(self, axis, lo, hi, other):
            c_lo = self._coord(axis, lo, other)
            c_hi = self._coord(axis, hi, other)
            if c_lo is None or c_hi is None or c_lo == c_hi:
                return (None, None)
            for _ in range(30):
                if hi - lo < 0.05:
                    break
                mid = (lo + hi) / 2.0
                if self._coord(axis, mid, other) == c_lo:
                    lo = mid
                else:
                    hi = mid
            stepped = self._coord(axis, hi, other)
            # Going down the readout steps to c_lo - 1 (y is up): the boundary is the larger value.
            return (hi, max(c_lo, stepped))

        def to_canonical(self, p):
            return (self.c0[0] + (p.x() - self.p0.x()) * self.sx, self.c0[1] + (p.y() - self.p0.y()) * self.sy)

        def to_widget(self, x, y):
            return QPointF(self.p0.x() + (x - self.c0[0]) / self.sx, self.p0.y() + (y - self.c0[1]) / self.sy)

        def pixel_scale(self):
            return abs(self.sx)

    # ---- project ---------------------------------------------------------------------------------

    _state = {}

    def viewer_node():
        return _state["viewer"]

    def create(plugin_id, x, y, panel=True):
        # An open settings panel makes the node's viewer interact the active one.
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel)}
        node = app.createNode(plugin_id, -1, None, props)
        gt.require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def roto_panel_open():
        for w in gt.widgets_of("RotoPanel"):
            try:
                if w.isVisible():
                    return True
            except RuntimeError:
                continue
        return False

    def open_roto_panel(node):
        """Opens node's settings panel, which makes its overlay interact the viewer's active one."""
        graphs = gt.widgets_of("NodeGraph")
        gt.require(len(graphs) > 0, "the node graph exists")
        app.selectNode(node, True)
        # The slot does not need the graph on screen, so any NodeGraph will do.
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        # The result of a nested "until" does not reach this generator, so the check is redone.
        yield ("until", roto_panel_open, OP_TIMEOUT_S)
        gt.require(roto_panel_open(), "the Roto's settings panel is open")

    def tool_of(button):
        act = button.defaultAction()
        data = act.data() if act is not None else None
        return data[1] if data and len(data) == 2 else None

    def select_all_tools():
        """The visible viewer tool buttons that hold the Roto's select-all tool, with its action."""
        found = []
        for button in gt.widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                for act in button.actions():
                    data = act.data()
                    if data and len(data) == 2 and data[1] == "SelectAllTool":
                        found.append((button, act))
            except RuntimeError:
                continue
        return found

    def select_tool():
        """Makes the Roto's select-all tool the current one. Call it with the Roto's panel open and
        the Roto viewed and rendered, so that the viewer shows the Roto's toolbar."""
        yield ("sleep", SETTLE_MS)
        tools = select_all_tools()
        gt.require(len(tools) > 0, "the viewer shows the Roto's select-all tool")
        # Not the Q shortcut: once the selection group is current, Q steps to the group's next tool,
        # so a second count would measure the points tool and a third the shapes tool.
        for _, act in tools:
            act.trigger()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        tools = select_all_tools()
        gt.require(len(tools) > 0 and all(tool_of(b) == "SelectAllTool" for b, _ in tools),
                   "the Roto's select-all tool is current")

    def selected_shape_count():
        """Shapes selected in the open Roto panel's item tree, which follows the roto selection on
        every build, unlike the draw probe's lists field."""
        counts = []
        with bench_busy():
            for panel in gt.widgets_of("RotoPanel"):
                try:
                    if panel.isVisible():
                        counts.extend(len(tree.selectedItems()) for tree in panel.findChildren(QTreeWidget))
                except RuntimeError:
                    continue
        return max(counts) if counts else None

    def require_selected_shapes(want, total, what):
        got = selected_shape_count()
        if got != want:
            raise RuntimeError("%s left %s of %d shapes selected, not %d" % (what, got, total, want))

    def clear_tree_selection():
        for panel in gt.widgets_of("RotoPanel"):
            try:
                if panel.isVisible():
                    for tree in panel.findChildren(QTreeWidget):
                        tree.clearSelection()
            except RuntimeError:
                continue
        QApplication.processEvents()

    def select_every_shape(sc, vmap):
        """Selects every shape and then every point of them with Ctrl+A twice, from an empty
        selection, with vmap calibrated for the viewer as it is now."""
        total = len(sc.shapes)
        click(sc.gl, sc.clear_spot(vmap))
        # Creating a shape selects it alone, and with the grid full a press can still meet a shape;
        # Ctrl+A only selects every shape when none is selected, so the tree empties the selection.
        clear_tree_selection()
        # The result of a nested "until" does not reach this generator, so each check is redone.
        yield ("until", lambda: selected_shape_count() == 0, OP_TIMEOUT_S)
        require_selected_shapes(0, total, "clearing the selection")
        select_all_points(sc.gl)
        yield ("until", lambda: selected_shape_count() == total, OP_TIMEOUT_S)
        require_selected_shapes(total, total, "the first Ctrl+A")
        select_all_points(sc.gl)
        yield ("sleep", SETTLE_MS)
        require_selected_shapes(total, total, "the select-all")

    def view(node):
        v = viewer_node()
        # getInput() reads the committed input, while connectInput() refuses an input still queued
        # behind a render, so the input is cleared unconditionally and the connection retried
        # until the queue is committed.
        v.disconnectInput(0)
        end = time.monotonic() + VIEW_CONNECT_S
        while node is not None and not v.connectInput(0, node):
            if time.monotonic() > end:
                raise RuntimeError("the Viewer shows %s" % node.getLabel())
            QApplication.processEvents()
            time.sleep(0.05)
            v.disconnectInput(0)
        QApplication.processEvents()

    def set_format(key):
        name = FORMATS[key]
        fmt = app.getProjectParam("outputFormat")
        options = [str(o) for o in fmt.getOptions()]
        index = next((i for i, o in enumerate(options) if name in o), None)
        gt.require(index is not None, "the project offers the %s format" % name)
        fmt.setValue(index)
        QApplication.processEvents()

    def fit_viewer(gl):
        move(gl, QPointF(gl.width() / 2.0, gl.height() / 2.0))
        send_key(gl, Qt.Key_F)

    def comp_tail(summary):
        """The generated node with the most upstream nodes that feeds no other node."""
        names = summary["root_nodes"]
        nodes = dict((nm, app.getNode(nm)) for nm in names)
        inputs, consumed = {}, set()
        for nm, node in nodes.items():
            ins = []
            for i in range(node.getMaxInputCount()):
                inp = node.getInput(i)
                if inp is not None:
                    ins.append(inp.getScriptName())
            inputs[nm] = ins
            consumed.update(ins)
        best, best_count = None, -1
        for nm in names:
            if nm in consumed:
                continue
            seen, stack = set(), list(inputs[nm])
            while stack:
                cur = stack.pop()
                if cur not in seen:
                    seen.add(cur)
                    stack.extend(inputs.get(cur, ()))
            if len(seen) > best_count:
                best, best_count = nm, len(seen)
        return nodes.get(best)

    def clear_strokes(roto_ctx):
        layer = roto_ctx.getBaseLayer()
        for item in list(layer.getChildren()):
            layer.removeItem(item)

    # ---- driver --------------------------------------------------------------------------------

    def selected(name):
        return not ONLY_OPS or name in ONLY_OPS or name.split("_")[0] in ONLY_OPS

    def short_error():
        return traceback.format_exc().strip().splitlines()[-1]

    def steps_of(result):
        """Commands of a hook that is a generator; nothing for a plain function."""
        if result is not None and hasattr(result, "send"):
            for cmd in result:
                yield cmd

    def run_op(name, op, topology, n, extra):
        """Like gui_bench.run_op; op["after"] may also be a generator, run outside the timed
        window, and op["headline"] picks the values behind median_ms (default the rep times)."""
        reps = op.get("reps", REPS)
        st = {"overlay": [], "headline": []}
        times, windows = [], []
        event_max = 0.0
        events_per_rep = 0
        status, error = "ok", None
        state_start = viewer_render_state()
        if capped():
            emit_capped("before " + name)
            record = {"type": "op", "op": name, "kind": "roto", "topology": topology, "n": n,
                      "status": "capped", "error": "the run's %g s cap was reached before the op started" % RUN_TIMEOUT_S}
            record.update(extra)
            emit(record)
            report("RESULT " + json.dumps(record, sort_keys=True))
            check(False, "%s %s n=%d: capped" % (name, topology, n))
            return
        op_start = stage_begin("op", op=name, topology=topology, n=n)
        try:
            if "setup" in op:
                for cmd in steps_of(op["setup"](st)):
                    yield cmd
            yield ("sleep", 0)
            for rep in range(reps):
                if "before" in op:
                    for cmd in steps_of(op["before"](st, rep)):
                        yield cmd
                yield ("sleep", 0)
                gen = op["events"](st, rep)
                count = 0
                # Per rep, as in gui_bench.py: the hooks around the events have their own bounds.
                deadline = time.monotonic() + OP_TIMEOUT_S
                t0 = mono_ms()
                while True:
                    e0 = mono_ms()
                    try:
                        cmd = driver_next(gen)
                        done = False
                    except StopIteration:
                        done = True
                    with bench_busy():
                        event_max = max(event_max, mono_ms() - e0)
                        if not done:
                            count += 1
                            if capped():
                                status = "capped"
                            elif time.monotonic() > deadline:
                                status = "timeout"
                    if done:
                        break
                    if status != "ok":
                        gen.close()
                        break
                    yield cmd if cmd else ("sleep", 0)
                t1 = mono_ms()
                times.append(t1 - t0)
                windows.append((t0, t1))
                events_per_rep = count
                if "after" in op:
                    # A rep the timeout cut still restores what it moved, though its checks may fail.
                    try:
                        for cmd in steps_of(op["after"](st, rep)):
                            yield cmd
                    except Exception:
                        if status == "ok":
                            raise
                        error = "after the cut rep: " + short_error()
                if status != "ok":
                    break
        except Exception:
            status, error = "error", short_error()
        try:
            if "teardown" in op:
                for cmd in steps_of(op["teardown"](st)):
                    yield cmd
        except Exception:
            if status == "ok":
                status, error = "error", "teardown: " + short_error()
        yield ("sleep", STALL_FLUSH_MS)
        record = {
            "type": "op", "op": name, "kind": "roto", "topology": topology, "n": n,
            "status": status, "reps": len(times), "events_per_rep": events_per_rep,
            "op_wall_ms": round(mono_ms() - op_start, 3), "settle_ms": round(st.get("settle_ms", 0.0), 3),
            "per_event_max_ms": round(event_max, 3),
            "stalls": attribute_stalls(windows),
        }
        pens = pen_records(windows)
        if pens:
            spread(record, "pen", [float(r["pen_ms"]) for r in pens])
            spread(record, "pen_roto_hover", [float(r["roto_hover_ms"]) for r in pens])
            lookups = [int(r["box_lookups"]) for r in pens if "box_lookups" in r]
            if lookups:
                record["pen_box_lookups_p50"] = statistics.median(lookups)
                record["pen_box_lookups_p95"] = p95(lookups)
                record["pen_box_lookups_max"] = max(lookups)
            waited = [r for r in pens if "ctx_wait_ms" in r]
            if waited:
                spread(record, "pen_ctx_wait", [float(r["ctx_wait_ms"]) for r in waited])
                record["pen_ctx_wait_count"] = sum(int(r["ctx_wait_count"]) for r in waited)
                record["pen_ctx_wait_max"] = round(max(float(r["ctx_wait_max_ms"]) for r in waited), 3)
            record["stall_pen"] = stalls_with_pen(windows, pens)
        classified = classify_stalls(windows, pens)
        record.update(stall_classify.counts(classified))
        record["stall_summary"] = stall_classify.summary(classified)
        if classified:
            record["stall_classes"] = classified
        write_stall_context({"type": "op", "op": name, "topology": topology, "n": n}, windows)
        lat = latency_stats(windows)
        totals = lat.pop("_totals")
        record.update(lat)
        if times:
            record["rep_median_ms"] = round(statistics.median(times), 3)
        metric = op.get("headline", "rep")
        if metric == "latency" and not LATENCY_LOG:
            metric = "rep"
        record["headline"] = metric
        headline = {"rep": times, "latency": totals, "values": st["headline"]}[metric]
        if headline:
            record.update({"median_ms": round(statistics.median(headline), 3), "p95_ms": round(p95(headline), 3),
                           "min_ms": round(min(headline), 3), "max_ms": round(max(headline), 3)})
        elif status == "ok":
            status, error = "error", "no %s values were measured" % metric
            record["status"] = status
        if st["overlay"]:
            record["overlay_p50_ms"] = round(statistics.median(st["overlay"]), 3)
            record["overlay_p95_ms"] = round(p95(st["overlay"]), 3)
        if error:
            record["error"] = error
        state_end = viewer_render_state()
        for key, value in state_start.items():
            record["viewer_%s_start" % key] = value
        for key, value in state_end.items():
            record["viewer_%s_end" % key] = value
        record.update(extra)
        record.update(st.get("record", {}))
        emit(record)
        stage_end("op", op_start, op=name, topology=topology, n=n, status=status)
        if status == "capped":
            emit_capped("during " + name)
        report("RESULT " + json.dumps(record, sort_keys=True))
        check(status == "ok", "%s %s n=%d: %s%s, %s" % (name, topology, n, status, (" (" + error + ")") if error else "",
                                                        record["stall_summary"]))

    # ---- strokes ---------------------------------------------------------------------------------

    class StrokeCtx(object):
        def __init__(self, node, gl, vmap):
            self.node = node
            self.roto = node.getRotoContext()
            self.gl = gl
            self.vmap = vmap

        def path(self, events):
            gl = self.gl
            cx, cy = gl.width() / 2.0, gl.height() / 2.0
            r = 0.3 * min(gl.width(), gl.height())
            return [QPointF(cx + r * math.cos(2 * math.pi * i / events), cy + 0.8 * r * math.sin(4 * math.pi * i / events))
                    for i in range(events + 1)]

    def stroke_op(sc, brush, events, pen_up):
        def setup(st):
            sc.node.getParam("strokeSize").setValue(float(brush))
            yield ("sleep", SETTLE_MS)

        def events_gen(st, rep):
            pts = sc.path(events)
            press(sc.gl, pts[0])
            yield ("sleep", PEN_INTERVAL_MS)
            for p in pts[1:]:
                move(sc.gl, p, Qt.LeftButton)
                yield ("sleep", PEN_INTERVAL_MS)
            # The release hands the neat render off; it does not wait for it.
            t0 = mono_ms()
            QApplication.sendEvent(sc.gl, QMouseEvent(QEvent.MouseButtonRelease, QPointF(pts[-1]), Qt.LeftButton,
                                                      Qt.NoButton, Qt.NoModifier))
            st["release"] = mono_ms() - t0
            QApplication.processEvents()
            yield ("sleep", 0)

        def after(st, rep):
            if pen_up:
                st["headline"].append(st["release"])
            t0 = mono_ms()
            for cmd in latency_settle():
                yield cmd
            st["settle_ms"] = st.get("settle_ms", 0.0) + mono_ms() - t0
            # The stroke stays drawn under an idle cursor: the frame cost of the overlay over it.
            move(sc.gl, QPointF(sc.gl.width() / 2.0, sc.gl.height() / 2.0))
            for _ in range(3):
                timed_repaint(sc.gl, st["overlay"])
            clear_strokes(sc.roto)
            t0 = mono_ms()
            for cmd in latency_settle():
                yield cmd
            st["settle_ms"] += mono_ms() - t0

        return {"setup": setup, "events": events_gen, "after": after,
                "headline": "values" if pen_up else "latency"}

    def first_render_settle(gl):
        """Waits, bounded by LATENCY_SETTLE_MAX_MS and the run's cap, until the viewer shows a
        finished frame of the viewed comp; returns whether it did."""
        start = mono_ms()
        while mono_ms() - start < LATENCY_SETTLE_MAX_MS and not capped():
            if not gl.property("natronViewerStale"):
                return True
            yield ("sleep", 50)
        return False

    def stroke_op_names():
        names = ["stroke_%dpx" % b for b in BRUSHES] + ["pen_up"]
        return [n for n in names if selected(n)]

    def skip_capped_ops(topology, upstream, extra):
        for name in stroke_op_names():
            record = {"type": "op", "op": name, "kind": "roto", "topology": topology, "n": upstream,
                      "status": "capped", "error": "the run's %g s cap was reached before the op started" % RUN_TIMEOUT_S}
            record.update(extra)
            emit(record)
            check(False, "%s %s n=%d: capped" % (name, topology, upstream))

    def need(ok, label):
        """Like gt.require, but raises, so the caller records the failure and the run goes on."""
        check(ok, label)
        if not ok:
            raise RuntimeError(label)

    def stroke_config(rp, fkey, upstream, topology, extra, done):
        t0 = stage_begin("first_render", format=fkey, n=upstream)
        set_format(fkey)
        view(rp)
        yield ("sleep", RENDER_MS)
        gl = viewer_gl()
        need(gl is not None, "the viewer is visible")
        fit_viewer(gl)
        yield ("sleep", RENDER_MS)
        settled = yield from first_render_settle(gl)
        stage_end("first_render", t0, format=fkey, n=upstream, settled=settled)
        t0 = stage_begin("calibrate", format=fkey, n=upstream)
        vmap = ViewerMap(gl)
        need(vmap.ok, "calibrated the viewer at %s" % fkey)
        stage_end("calibrate", t0, format=fkey, n=upstream)
        sc = StrokeCtx(rp, gl, vmap)
        extra["pixel_scale"] = round(vmap.pixel_scale(), 4)
        for brush in BRUSHES:
            name = "stroke_%dpx" % brush
            if selected(name):
                e = dict(extra, brush_px=brush)
                for cmd in run_op(name, stroke_op(sc, brush, STROKE_EVENTS, False), topology, upstream, e):
                    yield cmd
                done.add(name)
        if selected("pen_up"):
            e = dict(extra, brush_px=PEN_UP_BRUSH)
            for cmd in run_op("pen_up", stroke_op(sc, PEN_UP_BRUSH, PEN_UP_EVENTS, True), topology, upstream, e):
                yield cmd
            done.add("pen_up")

    def stroke_phase():
        # The comp does not depend on the format or the brush, so each size is built once and every
        # RotoPaint after it reads the same tail.
        comp_tails = {}
        for upstream in UPSTREAM:
            if capped():
                emit_capped("before the %d-node upstream" % upstream)
                for fkey in FORMAT_KEYS:
                    skip_capped_ops("roto-" + fkey, upstream,
                                    {"format": FORMATS[fkey], "upstream": upstream})
                continue
            if upstream > 0 and upstream not in comp_tails:
                # Built before the RotoPaint, so closing the generated nodes' panels leaves the
                # RotoPaint's panel, and with it its viewer interact, as the only one open.
                view(None)
                t0 = stage_begin("comp_build", n=upstream)
                summary = gen_graph.build(app, "comp", upstream, SEED)
                comp_tails[upstream] = comp_tail(summary)
                gt.require(comp_tails[upstream] is not None, "found the end of the %d-node comp" % upstream)
                stage_end("comp_build", t0, n=upstream, nodes=summary["nodes"])
                emit({"type": "setup", "what": "upstream", "topology": "comp", "n": upstream,
                      "nodes": summary["nodes"], "gen_ms": round(mono_ms() - t0, 3)})
            t0 = stage_begin("roto_create", n=upstream)
            gt.close_all_panels()
            rp = create("RotoPaint", 0, 0)
            gt.require(rp.getRotoContext() is not None, "the RotoPaint node has a roto context")
            if upstream > 0:
                gt.require(rp.connectInput(0, comp_tails[upstream]), "the RotoPaint's Bg is the end of the comp")
            stage_end("roto_create", t0, n=upstream)
            for fkey in FORMAT_KEYS:
                topology = "roto-" + fkey
                extra = {"format": FORMATS[fkey], "upstream": upstream}
                if capped():
                    emit_capped("before %s with %d upstream" % (topology, upstream))
                    skip_capped_ops(topology, upstream, extra)
                    continue
                gt.section("stroke-%s-%d" % (fkey, upstream))
                done = set()
                try:
                    for cmd in stroke_config(rp, fkey, upstream, topology, extra, done):
                        yield cmd
                except Exception:
                    # Each op of the configuration gets its error record, and the next one still runs.
                    for name in [n for n in stroke_op_names() if n not in done]:
                        brush = PEN_UP_BRUSH if name == "pen_up" else int(name[len("stroke_"):-len("px")])
                        record_op_error(name, topology, upstream, dict(extra, brush_px=brush, phase="setup"))
            view(None)
            rp.destroy(False)
            yield ("sleep", SETTLE_MS)

    # ---- shapes ----------------------------------------------------------------------------------

    def shape_points(cx, cy, r, tangent):
        """Clockwise from the top: (x, y, lx, ly, rx, ry) per point."""
        pts = []
        for i in range(POINTS):
            a = math.pi / 2 - 2 * math.pi * i / POINTS
            x, y = cx + r * math.cos(a), cy + r * math.sin(a)
            tx, ty = math.sin(a), -math.cos(a)
            pts.append((x, y, x - tx * tangent, y - ty * tangent, x + tx * tangent, y + ty * tangent))
        return pts

    def add_shape(roto, pts, t_first, wobble, keys=None):
        bez = roto.createBezier(pts[0][0], pts[0][1], t_first)
        if bez is None:
            raise RuntimeError("createBezier failed")
        for p in pts[1:]:
            bez.addControlPoint(p[0], p[1])
        bez.setCurveFinished(True)
        # Time-major, so the first point set at a frame keys the whole shape there once.
        for k in range(KEYS if keys is None else keys):
            t = t_first + k
            d = wobble * math.sin(0.1 * k)
            for i, p in enumerate(pts):
                q = (p[0] + d, p[1], p[2] + d, p[3], p[4] + d, p[5])
                bez.setPointAtIndex(i, t, *q)
                bez.setFeatherPointAtIndex(i, t, *q)
        return bez

    class ShapeCtx(object):
        def __init__(self, node, gl, vmap, t, grid=(16, 12), keys=None):
            self.node = node
            self.grid = grid
            self.keys = keys
            self.roto = node.getRotoContext()
            self.gl = gl
            self.vmap = vmap
            self.t = t
            w, h = float(gl.width()), float(gl.height())
            self.centre = QPointF(w / 2.0, h / 2.0)
            # Point spacing must stay well above the 8 px hit tolerances, and tangent ends clear
            # of both their own point and the neighbours' tangents.
            self.radius_px = 0.22 * min(w, h)
            self.tangent_px = 0.33 * (2 * math.pi * self.radius_px / POINTS)
            ps = vmap.pixel_scale()
            cx, cy = vmap.to_canonical(self.centre)
            self.centre_canonical = (cx, cy)
            self.pixel_scale = ps
            self.target_pts = shape_points(cx, cy, self.radius_px * ps, self.tangent_px * ps)
            self.target = None
            self.shapes = []
            self.cells = self._cells(w, h)

        def _cells(self, w, h):
            """Grid cell centres and radius for the other shapes, clear of the target."""
            cols, rows = self.grid
            cw, ch = w / cols, h / rows
            r_px = 0.35 * min(cw, ch)
            keep_out = self.radius_px + self.tangent_px + 30.0
            cells = []
            for j in range(rows):
                for i in range(cols):
                    c = QPointF((i + 0.5) * cw, (j + 0.5) * ch)
                    if abs(c.x() - self.centre.x()) < keep_out + r_px and abs(c.y() - self.centre.y()) < keep_out + r_px:
                        continue
                    cells.append(c)
            return cells, r_px

        def grow(self, count):
            ps = self.vmap.pixel_scale()
            if self.target is None:
                with bench_busy():
                    self.target = add_shape(self.roto, self.target_pts, self.t, 2.0 * ps, self.keys)
                self.shapes.append(self.target)
                yield ("sleep", 0)
            cells, r_px = self.cells
            while len(self.shapes) < count:
                k = len(self.shapes) - 1
                if k >= len(cells):
                    raise RuntimeError("the viewer has room for %d shapes only" % (len(cells) + 1))
                with bench_busy():
                    cx, cy = self.vmap.to_canonical(cells[k])
                    pts = shape_points(cx, cy, r_px * ps, 0.25 * r_px * ps)
                    self.shapes.append(add_shape(self.roto, pts, self.t, 2.0 * ps, self.keys))
                yield ("sleep", 0)

        def snapshot(self):
            out = []
            with bench_busy():
                for i in range(POINTS):
                    out.append(tuple(self.target.getControlPointPosition(i, self.t)))
                    out.append(tuple(self.target.getFeatherPointPosition(i, self.t)))
            return out

        def widget_of(self, x, y):
            return self.vmap.to_widget(x, y)

        def empty_spot(self):
            return QPointF(self.centre.x() + self.radius_px + 25.0, self.centre.y())

        def clear_spot(self, vmap):
            """Where vmap shows a spot no shape is near: past the target's rim, midway between two of
            its points and so between their handles, on a diagonal, which leaves the other shapes'
            cells farther off than on an axis of the target's keep-out square."""
            a = math.pi / 2 - 2 * math.pi * (POINTS * 3 // 8 + 0.5) / POINTS
            d = (self.radius_px + 25.0) * self.pixel_scale
            cx, cy = self.centre_canonical
            return vmap.to_widget(cx + d * math.cos(a), cy + d * math.sin(a))

    def same_snapshot(a, b):
        with bench_busy():
            return all(abs(u - v) < 1e-6 for pa, pb in zip(a, b) for u, v in zip(pa, pb))

    def drag_op(sc, kind):
        """A drag of the target shape's top point, its right tangent, its feather bar or the
        transform box of all its points; each rep is undone and checked."""
        dist = 40.0

        def before(st, rep):
            gl = sc.gl
            st["original"] = sc.snapshot()
            click(gl, sc.empty_spot())
            top = sc.target_pts[0]
            if kind in ("drag_tangent", "drag_feather", "transform_box"):
                click(gl, sc.widget_of(top[0], top[1]))
            if kind == "transform_box":
                select_all_points(gl)
            yield ("sleep", SETTLE_MS)
            ps = sc.vmap.pixel_scale()
            if kind == "drag_point":
                start, delta = sc.widget_of(top[0], top[1]), QPointF(dist, 0)
            elif kind == "drag_tangent":
                start, delta = sc.widget_of(top[4], top[5]), QPointF(0, dist)
            elif kind == "drag_feather":
                # The feather bar sticks out of the point along its outward normal, up for the top point.
                start, delta = sc.widget_of(top[0], top[1] + 14 * ps), QPointF(0, -dist)
            else:
                xs = [v for p in sc.target_pts for v in (p[0], p[2], p[4])]
                ys = [v for p in sc.target_pts for v in (p[1], p[3], p[5])]
                # Top-left corner, on its scale arrow, dragged outward.
                start = sc.widget_of(min(xs) - 7.5 * ps, max(ys) + 7.5 * ps)
                delta = QPointF(-dist, -dist)
            st["start"], st["delta"] = start, delta

        def events(st, rep):
            yield from held_drag(sc.gl, st["start"], st["delta"], st["overlay"])

        def after(st, rep):
            yield ("sleep", SETTLE_MS)
            if same_snapshot(sc.snapshot(), st["original"]):
                raise RuntimeError("the %s drag did not move the shape" % kind)
            for _ in range(DRAG_EVENTS + 3):
                if same_snapshot(sc.snapshot(), st["original"]):
                    break
                trigger("undo")
                QApplication.processEvents()
            if not same_snapshot(sc.snapshot(), st["original"]):
                raise RuntimeError("undo did not restore the shape after %s" % kind)
            yield ("sleep", SETTLE_MS)

        return {"before": before, "events": events, "after": after}

    def hover_op(sc):
        """The cursor crosses the viewer over every shape with no button down."""
        def before(st, rep):
            click(sc.gl, sc.empty_spot())
            yield ("sleep", SETTLE_MS)

        def events(st, rep):
            gl = sc.gl
            w, h = float(gl.width()), float(gl.height())
            n = max(1, DRAG_EVENTS)
            for i in range(n + 1):
                f = i / float(n)
                move(gl, QPointF(0.05 * w + 0.9 * w * f, 0.5 * h + 0.4 * h * math.sin(2 * math.pi * f)))
                timed_repaint(gl, st["overlay"])
                yield None

        return {"before": before, "events": events}

    def screen_lum(gl, p):
        """Brightest channel at widget point p, read from the screen: a widget grab of the GL
        viewer can come out blank."""
        origin = gl.mapToGlobal(QPoint(0, 0))
        img = QGuiApplication.primaryScreen().grabWindow(0, origin.x() + int(p.x()) - 1, origin.y() + int(p.y()) - 1, 3, 3).toImage()
        if img.isNull() or img.width() == 0:
            return None
        c = img.pixelColor(img.width() // 2, img.height() // 2)
        return max(c.red(), c.green(), c.blue())

    def add_shape_op(sc):
        """A new single-key shape among the others, timed from its creation until the viewer
        shows it filled; each rep removes it again."""
        def spare_cell():
            cells, r_px = sc.cells
            k = len(sc.shapes) - 1
            if k >= len(cells):
                raise RuntimeError("the viewer has no room for another shape")
            return cells[k], r_px

        def before(st, rep):
            centre, r_px = spare_cell()
            click(sc.gl, sc.empty_spot())
            yield ("sleep", SETTLE_MS)
            lum = screen_lum(sc.gl, centre)
            if lum is None:
                raise RuntimeError("the screen cannot be read back")
            if lum > 60:
                raise RuntimeError("the spare cell is not dark before the shape is added (%d)" % lum)
            st["centre"], st["r_px"] = centre, r_px

        def events(st, rep):
            ps = sc.vmap.pixel_scale()
            cx, cy = sc.vmap.to_canonical(st["centre"])
            pts = shape_points(cx, cy, st["r_px"] * ps, 0.25 * st["r_px"] * ps)
            bez = sc.roto.createBezier(pts[0][0], pts[0][1], sc.t)
            if bez is None:
                raise RuntimeError("createBezier failed")
            for q in pts[1:]:
                bez.addControlPoint(q[0], q[1])
            bez.setCurveFinished(True)
            st["added"] = bez
            yield None
            deadline = time.monotonic() + ADD_SHAPE_TIMEOUT_S
            while True:
                lum = screen_lum(sc.gl, st["centre"])
                if lum is not None and lum >= 200:
                    return
                if time.monotonic() > deadline:
                    raise RuntimeError("the new shape did not show within %gs" % ADD_SHAPE_TIMEOUT_S)
                yield ("sleep", 5)

        def after(st, rep):
            bez = st.pop("added", None)
            if bez is not None:
                sc.roto.getBaseLayer().removeItem(bez)
            yield ("sleep", RENDER_MS)

        return {"before": before, "events": events, "after": after}

    def overlay_draws(t0, t1):
        """Durations of the overlay passes the draw probe logged between t0 and t1."""
        out = []
        for r in read_jsonl(OVERLAY_DRAW_LOG):
            start, duration = r.get("start_ms"), r.get("duration_ms")
            if start is not None and duration is not None and t0 <= start <= t1:
                out.append(float(duration))
        return out

    def overlay_draw_op(gl, select, drag, restore):
        """A hover pass across the viewer, then a drag from drag()'s (start, delta), with every
        event forced through a synchronous repaint; the headline is the overlay pass itself, as
        the draw probe times it, over both. select() runs before each rep and restore() after."""
        def setup(st):
            if not OVERLAY_DRAW_LOG:
                raise RuntimeError("NATRON_OVERLAY_DRAW_LOG is not set")
            st["hover_draws"], st["drag_draws"] = [], []
            yield ("sleep", 0)

        def before(st, rep):
            for cmd in steps_of(select(st)):
                yield cmd
            yield ("sleep", SETTLE_MS)
            st["start"], st["delta"] = drag(st)

        def events(st, rep):
            w, h = float(gl.width()), float(gl.height())
            n = max(1, DRAG_EVENTS)
            h0 = mono_ms()
            for i in range(n + 1):
                f = i / float(n)
                move(gl, QPointF(0.05 * w + 0.9 * w * f, 0.5 * h + 0.4 * h * math.sin(2 * math.pi * f)))
                timed_repaint(gl, st["overlay"])
                yield None
            st["hover_window"] = (h0, mono_ms())
            start, delta = st["start"], st["delta"]
            move(gl, start)
            d0 = mono_ms()
            st["drag_window"] = (d0, d0)
            yield from held_drag(gl, start, delta, st["overlay"])
            st["drag_window"] = (d0, mono_ms())

        def after(st, rep):
            hover = overlay_draws(*st["hover_window"])
            dragged = overlay_draws(*st["drag_window"])
            if not hover or not dragged:
                raise RuntimeError("the draw probe logged %d hover and %d drag passes" % (len(hover), len(dragged)))
            st["hover_draws"].extend(hover)
            st["drag_draws"].extend(dragged)
            st["headline"].extend(hover + dragged)
            yield ("sleep", SETTLE_MS)
            for cmd in steps_of(restore(st)):
                yield cmd

        def teardown(st):
            rec = {}
            for key in ("hover", "drag"):
                values = st.get(key + "_draws") or []
                rec["overlay_draw_%s_passes" % key] = len(values)
                if values:
                    rec["overlay_draw_%s_p50_ms" % key] = round(statistics.median(values), 4)
                    rec["overlay_draw_%s_p95_ms" % key] = round(p95(values), 4)
            st["record"] = rec
            yield ("sleep", 0)

        return {"setup": setup, "before": before, "events": events, "after": after,
                "teardown": teardown, "headline": "values"}

    def roto_overlay_draw_op(sc, every=False):
        """overlay_draw on the Roto shapes: the target shape stays selected and its top point is
        dragged; each rep is undone and checked. With every, all shapes and all their points are
        selected instead, and the drag moves them all."""
        def select(st):
            st["original"] = sc.snapshot()
            click(sc.gl, sc.empty_spot())
            if every:
                # The first Ctrl+A selects every shape, the second every point of them.
                select_all_points(sc.gl)
                select_all_points(sc.gl)
                require_selected_shapes(len(sc.shapes), len(sc.shapes), "the select-all")
            else:
                top = sc.target_pts[0]
                click(sc.gl, sc.widget_of(top[0], top[1]))
                require_selected_shapes(1, len(sc.shapes), "the click on the target's top point")
            yield ("sleep", 0)

        def drag(st):
            top = sc.target_pts[0]
            return sc.widget_of(top[0], top[1]), QPointF(40.0, 0)

        def restore(st):
            def undo_enabled():
                a = edit_action("undo")
                return a is not None and a.isEnabled()
            # The result of a nested "until" does not reach this generator, so the check is redone.
            yield ("until", undo_enabled, 5.0)
            if not undo_enabled():
                raise RuntimeError("the overlay_draw drag left no undo step in the Edit menu")
            if same_snapshot(sc.snapshot(), st["original"]):
                raise RuntimeError("the overlay_draw drag did not move the shape")
            for _ in range(DRAG_EVENTS + 3):
                if same_snapshot(sc.snapshot(), st["original"]):
                    break
                trigger("undo")
                QApplication.processEvents()
            if not same_snapshot(sc.snapshot(), st["original"]):
                raise RuntimeError("undo did not restore the shape after the overlay_draw drag")
            yield ("sleep", SETTLE_MS)

        return overlay_draw_op(sc.gl, select, drag, restore)

    def overlay_shape_phase():
        set_format(SHAPE_FORMAT)
        gt.close_all_panels()
        # While the panel is open the dope sheet rebuilds the rows of every shape on each shape
        # created, so the shapes are built with it closed.
        node = create("Roto", 0, 400, panel=False)
        gt.require(node.getRotoContext() is not None, "the Roto node has a roto context")
        view(node)
        yield ("sleep", RENDER_MS)
        gl = viewer_gl()
        gt.require(gl is not None, "the viewer is visible")
        fit_viewer(gl)
        yield ("sleep", RENDER_MS)
        vmap = ViewerMap(gl)
        gt.require(vmap.ok, "calibrated the viewer for the overlay shapes")
        # A finer grid than shape_phase's, so the largest count fits beside the target.
        sc = ShapeCtx(node, gl, vmap, app.timelineGetTime(), grid=(32, 24), keys=OVERLAY_KEYS)
        counts = OVERLAY_SHAPE_COUNTS if selected("overlay_draw") else []
        all_counts = OVERLAY_ALL_SHAPE_COUNTS if selected("overlay_draw_all") else []
        for count in sorted(set(counts) | set(all_counts)):
            gt.section("overlay-shapes-%d" % count)
            view(None)
            gt.close_all_panels()
            t0 = mono_ms()
            for cmd in sc.grow(count):
                yield cmd
            emit({"type": "setup", "what": "overlay-shapes", "n": count, "points": POINTS,
                  "keys": OVERLAY_KEYS, "build_ms": round(mono_ms() - t0, 3)})
            yield from open_roto_panel(node)
            view(node)
            yield ("sleep", RENDER_MS)
            yield from select_tool()
            extra = {"format": FORMATS[SHAPE_FORMAT], "shapes": count, "points": POINTS, "keys": OVERLAY_KEYS}
            if count in counts:
                for cmd in run_op("overlay_draw", roto_overlay_draw_op(sc), "roto-overlay", count, extra):
                    yield cmd
            if count in all_counts:
                for cmd in run_op("overlay_draw_all", roto_overlay_draw_op(sc, every=True), "roto-overlay-all",
                                  count, extra):
                    yield cmd
        view(None)
        node.destroy(False)
        yield ("sleep", SETTLE_MS)

    def record_op_error(op, topology, n, extra):
        """Records the exception being handled as the op's result, so the run goes on to the next op."""
        text = traceback.format_exc()
        record = {"type": "op", "op": op, "kind": "roto", "topology": topology, "n": n, "status": "error",
                  "error": text}
        record.update(extra)
        emit(record)
        report("RESULT " + json.dumps(record, sort_keys=True))
        check(False, "%s %s n=%d: error (%s)" % (op, topology, n, text.strip().splitlines()[-1]))

    def overlay_passes_in(records, windows):
        """Of records, read from the probe log, the overlay passes that started in one of windows."""
        return [r for r in records
                if r.get("start_ms") is not None and "pen_ms" not in r
                and any(t0 <= r["start_ms"] <= t1 for t0, t1 in windows)]

    def overlay_mark():
        """The probe log's record count and the clock now, for overlay_passes_since."""
        return len(read_jsonl(OVERLAY_DRAW_LOG)), mono_ms()

    def overlay_passes_since(mark):
        """Every probe record written after mark, whatever started it."""
        count, t0 = mark
        return [r for r in read_jsonl(OVERLAY_DRAW_LOG)[count:]
                if r.get("start_ms") is not None and "pen_ms" not in r and r["start_ms"] >= t0]

    def viewer_render_state():
        """The viewer's stale flag and its stale transition count, where a viewer is visible."""
        gl = viewer_gl()
        if gl is None:
            return {}
        return {"stale": bool(gl.property("natronViewerStale")),
                "stale_transitions": int(gl.property("natronViewerStaleTransitions"))}

    def map_values(passes):
        """The GUI-thread mapping time of each pass; a pass with no mapper in it (the matrix path) mapped for 0."""
        return [float(r.get("map_ms", 0.0)) for r in passes]

    def spread(rec, prefix, values):
        rec[prefix + "_passes"] = len(values)
        if values:
            rec[prefix + "_p50_ms"] = round(statistics.median(values), 4)
            rec[prefix + "_p95_ms"] = round(p95(values), 4)
            rec[prefix + "_max_ms"] = round(max(values), 4)

    def draw_split(rec, prefix, passes):
        """Where the passes' time went: draw lists drawn, renderer time (uploads included) with its
        setup part, the curve walk and its parts, the selected-points box, the tools and host overlays, the closing glFinish, the rest of the pass, the main thread's waits on the roto context mutex, and vertex uploads.
        Logs from before the probe had these fields are skipped."""
        split = [r for r in passes if "walk_ms" in r]
        spread(rec, prefix + "_renderer", [float(r["renderer_ms"]) for r in split])
        spread(rec, prefix + "_setup", [float(r["setup_ms"]) for r in split])
        spread(rec, prefix + "_walk", [float(r["walk_ms"]) for r in split])
        spread(rec, prefix + "_bbox", [float(r.get("bbox_ms", 0.0)) for r in split])
        spread(rec, prefix + "_tools", [float(r.get("tools_ms", 0.0)) for r in split])
        spread(rec, prefix + "_host", [float(r.get("host_ms", 0.0)) for r in split])
        spread(rec, prefix + "_finish", [float(r.get("finish_ms", 0.0)) for r in split])
        spread(rec, prefix + "_other", [float(r["duration_ms"]) - float(r["renderer_ms"]) - float(r["walk_ms"]) - float(r.get("bbox_ms", 0.0)) - float(r.get("tools_ms", 0.0)) - float(r.get("host_ms", 0.0)) - float(r.get("finish_ms", 0.0)) for r in split])
        for field in ("select", "sig", "dispatch", "key", "extras", "order", "state", "restart", "batch_end"):
            spread(rec, prefix + "_walk_" + field, [float(r.get("walk_%s_ms" % field, 0.0)) for r in split])
        waited = [r for r in split if "ctx_wait_ms" in r]
        if waited:
            spread(rec, prefix + "_ctx_wait", [float(r["ctx_wait_ms"]) for r in waited])
            rec[prefix + "_ctx_wait_count"] = sum(int(r["ctx_wait_count"]) for r in waited)
        gpu = [r for r in split if "gpu_lists_ms" in r]
        spread(rec, prefix + "_gpu_lists", [float(r["gpu_lists_ms"]) for r in gpu])
        spread(rec, prefix + "_gpu_other", [float(r["gpu_other_ms"]) for r in gpu])
        if gpu:
            rec[prefix + "_samples_p50"] = statistics.median([int(r["samples"]) for r in gpu])
            rec[prefix + "_samples_max"] = max(int(r["samples"]) for r in gpu)
        sized = [r for r in split if "vertices" in r]
        if sized:
            rec[prefix + "_vertices_p50"] = statistics.median([int(r["vertices"]) for r in sized])
            rec[prefix + "_vertices_max"] = max(int(r["vertices"]) for r in sized)
            rec[prefix + "_draw_calls_p50"] = statistics.median([int(r["draw_calls"]) for r in sized])
            rec[prefix + "_draw_calls_max"] = max(int(r["draw_calls"]) for r in sized)
        lists = [int(r["lists"]) for r in split]
        uploads = [int(r["uploads"]) for r in split]
        if split:
            rec[prefix + "_lists_p50"] = statistics.median(lists)
            rec[prefix + "_lists_max"] = max(lists)
            rec[prefix + "_uploads"] = sum(uploads)
            rec[prefix + "_uploads_max"] = max(uploads)

    def warp_curve_square(ctx, pts, t):
        bez = ctx.createBezier(pts[0][0], pts[0][1], t)
        if bez is None:
            raise RuntimeError("createBezier made no curve")
        for p in pts[1:]:
            bez.addControlPoint(p[0], p[1])
        bez.setCurveFinished(True)
        return bez

    def build_warp_chain(mode, roto, x, y, made):
        """Creates the chain's nodes below roto with their panels closed, so only the Roto draws an
        overlay, appending each to made as it goes so a failure part way leaves them destroyable.
        Returns (the node to view, the knob that nudges the chain)."""
        def need(ok, label, detail=""):
            if not ok:
                raise RuntimeError(label + (" (" + detail + ")" if detail else ""))

        def make(plugin_id):
            node = app.createNode(plugin_id, -1, None,
                                  {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)})
            need(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
            node.setPosition(x, y + 120 * (len(made) + 1))
            made.append(node)
            return node

        def connect(node, index, source):
            need(node.connectInput(index, source), "%s input %d reads %s" % (node.getScriptName(), index, source.getScriptName()))

        def knob(node, name):
            p = node.getParam(name)
            need(p is not None, "%s has a parameter %s" % (node.getScriptName(), name))
            return p

        tail = roto
        nudge = None
        if mode in ("lens", "all"):
            lens = make("LensDistortion")
            knob(lens, "k1").set(WARP_K1)
            connect(lens, 0, tail)
            tail = lens
            nudge = (knob(lens, "k1"), WARP_K1, WARP_K1 + WARP_K1_NUDGE)
        if mode in ("spline", "all"):
            warp = make("SplineWarp")
            connect(warp, 0, tail)
            ctx, sw = warp.getRotoContext(), warp.getSplineWarp()
            need(ctx is not None and sw is not None, "the SplineWarp has curves and links")
            w, h = (float(v) for v in xy_format_size())
            half = 0.3 * h
            t = app.timelineGetTime()
            src_pts = [(w / 2 - half, h / 2 - half), (w / 2 + half, h / 2 - half),
                       (w / 2 + half, h / 2 + half), (w / 2 - half, h / 2 + half)]
            dst_pts = list(src_pts)
            dst_pts[2] = (dst_pts[2][0] - 0.15 * half, dst_pts[2][1] - 0.15 * half)
            src = warp_curve_square(ctx, src_pts, t)
            dst = warp_curve_square(ctx, dst_pts, t)
            need(sw.link(src, dst) is not None, "the SplineWarp links its source and destination curves")
            tail = warp
            if mode == "spline":
                nudge = (knob(warp, "amount"), 1.0, 1.0 + WARP_AMOUNT_NUDGE)
        if mode in ("stmap", "all"):
            bg = make("Constant")
            uv = make("LensDistortion")
            knob(uv, "k1").set(WARP_K1)
            connect(uv, 0, bg)
            knob(uv, "outputMode").set("STMap")
            stmap = make("STMap")
            connect(stmap, 0, uv)
            connect(stmap, 1, tail)
            tail = stmap
            if mode == "stmap":
                nudge = (knob(uv, "k1"), WARP_K1, WARP_K1 + WARP_K1_NUDGE)
        return tail, nudge

    def xy_format_size():
        fmt = FORMATS[SHAPE_FORMAT]
        return {"2K_DCP": (2048, 1080), "UHD_4K": (3840, 2160)}[fmt]

    def job_summary(prefix, passes):
        """The Mapper jobs the probe logged in passes, as flat record fields: how many finished and how,
        the wall time of their prepare and mapping, and per leg node how often it was prepared fresh (the
        cache missed), its prepare time, and whether a leg ran per point."""
        jobs = [j for r in passes for j in r.get("jobs", [])]
        out = {prefix + "_jobs": len(jobs)}
        for outcome in ("landed", "abandoned", "dropped"):
            out[prefix + "_jobs_" + outcome] = sum(1 for j in jobs if j.get("outcome") == outcome)
        out[prefix + "_jobs_unsettled"] = sum(1 for j in jobs if not j.get("settled", True))
        out[prefix + "_jobs_prepare_ms"] = round(sum(j.get("prepare_ms", 0.0) for j in jobs), 3)
        out[prefix + "_jobs_map_ms"] = round(sum(j.get("map_ms", 0.0) for j in jobs), 3)
        out[prefix + "_jobs_map_max_ms"] = round(max([j.get("map_ms", 0.0) for j in jobs] or [0.0]), 3)
        out[prefix + "_jobs_points"] = sum(j.get("points", 0) for j in jobs)
        per_node = {}
        for j in jobs:
            for leg in j.get("legs", []):
                acc = per_node.setdefault(leg.get("node", ""), {"fresh": 0, "ms": 0.0, "per_point": 0})
                acc["fresh"] += 1 if leg.get("fresh") else 0
                acc["ms"] += leg.get("ms", 0.0)
                acc["per_point"] += 1 if leg.get("kind") == "per_point" else 0
        out[prefix + "_legs"] = {n: {"fresh": a["fresh"], "ms": round(a["ms"], 3), "per_point": a["per_point"]}
                                 for n, a in per_node.items()}
        return out

    def queue_wait_summary(prefix, passes):
        """How long thread pool jobs waited to start, from the probe's per-pass queue_wait records, per
        class (overlay, render_task, parallel_for, handoff): <prefix><class>_queue_wait_{count,max_ms,mean_ms}."""
        out = {}
        for cls in ("overlay", "render_task", "parallel_for", "handoff"):
            waits = [r["queue_wait"][cls] for r in passes if cls in r.get("queue_wait", {})]
            count = sum(w["count"] for w in waits)
            out[prefix + cls + "_queue_wait_count"] = count
            out[prefix + cls + "_queue_wait_max_ms"] = round(max([w["max_ms"] for w in waits] or [0.0]), 3)
            out[prefix + cls + "_queue_wait_mean_ms"] = round(sum(w["sum_ms"] for w in waits) / count, 3) if count else 0.0
        return out

    def overlay_warp_op(sc, nudge):
        """Every shape and point selected; times the overlay passes' mapping on the GUI thread over a
        hover sweep and over unchanged redraws, and the unchanged redraw's frame time. The first mapping
        is waited for before the first rep, and nudge's knob is changed and restored after the last."""
        gl = sc.gl
        last_mark = {}

        def repaint_until_landed(deadline_s, passes_out=None, remap=False):
            """Repaints, letting the pool and the event loop run, until a pass after the call began
            reports every mapping landed. Every probe record since the call began counts, those of
            paints the event loop made while this slept as well as of its own repaints. With remap,
            only a complete pass after one that started mapping jobs or was incomplete counts, so a
            change that has not reached the mapping yet is not taken for one that landed. passes_out
            receives the records up to and including the landing pass, which is then its last. Returns
            (landed, ms from the call to the first complete pass, whether an incomplete pass was seen)."""
            mark = overlay_mark()
            last_mark["ms"] = mark[1]
            end = time.monotonic() + deadline_s
            seen_incomplete = False
            while time.monotonic() < end:
                gl.repaint()
                passes = overlay_passes_since(mark)
                seen_incomplete = any(r.get("map_incomplete") for r in passes)
                started = not remap
                for k, r in enumerate(passes):
                    started = started or bool(r.get("map_incomplete")) or bool(r.get("jobs"))
                    if started and not r.get("map_incomplete"):
                        if passes_out is not None:
                            passes_out.extend(passes[:k + 1])
                        return True, r["start_ms"] - mark[1], seen_incomplete
                yield ("sleep", 10)
            if passes_out is not None:
                passes_out.extend(overlay_passes_since(mark))
            return False, mono_ms() - mark[1], seen_incomplete

        def setup(st):
            if not OVERLAY_DRAW_LOG:
                raise RuntimeError("NATRON_OVERLAY_DRAW_LOG is not set")
            st["hover"], st["cached"], st["frames"], st["cached_overlay"] = [], [], [], []
            st["hover_windows"], st["cached_windows"] = [], []
            # The warp chain's view can sit differently from the Roto's when the shapes were laid out.
            vmap = ViewerMap(gl)
            if not vmap.ok:
                raise RuntimeError("the viewer could not be calibrated for the select-all")
            yield from select_every_shape(sc, vmap)
            land_passes = []
            ok, land_ms, _ = yield from repaint_until_landed(WARP_LAND_TIMEOUT_S, land_passes)
            st["land"] = (ok, land_ms)
            st["land_passes"] = land_passes
            if not ok:
                raise RuntimeError("the first overlay mapping did not land within %g s" % WARP_LAND_TIMEOUT_S)
            # Every selected shape draws its own list, so far fewer lists than shapes means the
            # select-all did not take and the op would time a different overlay.
            lists = [int(r["lists"]) for r in land_passes if "lists" in r]
            if lists and lists[-1] < len(sc.shapes) // 2:
                raise RuntimeError("the overlay drew %d lists for %d shapes: the select-all did not select them"
                                   % (lists[-1], len(sc.shapes)))

        def events(st, rep):
            w, h = float(gl.width()), float(gl.height())
            n = max(1, DRAG_EVENTS)
            h0 = mono_ms()
            for i in range(n + 1):
                f = i / float(n)
                move(gl, QPointF(0.05 * w + 0.9 * w * f, 0.5 * h + 0.4 * h * math.sin(2 * math.pi * f)))
                timed_repaint(gl, st["overlay"])
                yield None
            # Only the bounds: reading the probe log here would stall the GUI thread inside the
            # timed window. teardown reads it once the reps are over.
            st["hover_windows"].append((h0, mono_ms()))
            move(gl, QPointF(w / 2.0, h / 2.0))
            gl.repaint()
            c0 = mono_ms()
            for _ in range(max(1, WARP_REDRAWS)):
                f0 = mono_ms()
                gl.repaint()
                st["frames"].append(mono_ms() - f0)
                yield None
            st["cached_windows"].append((c0, mono_ms()))

        def teardown(st):
            # A stall is stamped from the last heartbeat before it; letting two pass keeps a stall
            # the log read below causes clear of the last rep's window.
            yield ("sleep", 2 * STALL_HEARTBEAT_MS)
            records = read_jsonl(OVERLAY_DRAW_LOG)
            st["hover"].extend(overlay_passes_in(records, st.get("hover_windows", [])))
            st["cached"].extend(overlay_passes_in(records, st.get("cached_windows", [])))
            rec = {"overlay_warp_land_ms": round(st["land"][1], 3) if "land" in st else None}
            rec.update(job_summary("overlay_warp_land", st.get("land_passes", [])))
            cached_passes = st.get("cached", [])
            hover, cached = map_values(st.get("hover", [])), map_values(cached_passes)
            spread(rec, "overlay_warp_map_hover", hover)
            spread(rec, "overlay_warp_map_cached", cached)
            spread(rec, "overlay_warp_cached_frame", st.get("frames", []))
            spread(rec, "overlay_warp_cached_overlay", [float(r["duration_ms"]) for r in cached_passes])
            draw_split(rec, "overlay_warp_cached", cached_passes)
            rec["overlay_warp_cached_incomplete"] = sum(1 for r in cached_passes if r.get("map_incomplete"))
            st["headline"].extend(hover + cached)
            if nudge is not None and "land" in st:
                knob, base, moved = nudge
                knob.set(moved)
                remap = []
                ok, land, saw = yield from repaint_until_landed(WARP_LAND_TIMEOUT_S, remap, remap=True)
                rec["overlay_warp_remap_landed"] = bool(ok)
                rec["overlay_warp_remap_saw_incomplete"] = bool(saw)
                rec["overlay_warp_remap_land_ms"] = round(land, 3)
                # The land time also holds the wait for the knob change to reach the chain's hash (a
                # change made while the viewer renders is applied when the render ends) and the jobs'
                # compute; these split it so that only what follows the last job is the mapper's own.
                # A pass logs the jobs that ended while it drew, so the landing pass's jobs may end
                # after it started: what follows them is measured to the end of that pass, when the
                # remap was on screen.
                drawn = None
                if ok and remap and "end_ms" in remap[-1]:
                    drawn = remap[-1]["end_ms"] - last_mark["ms"]
                    rec["overlay_warp_remap_drawn_ms"] = round(drawn, 3)
                remap_jobs = [j for r in remap for j in r.get("jobs", [])]
                if remap_jobs:
                    first_start = min(j["start_ms"] for j in remap_jobs) - last_mark["ms"]
                    last_end = max(j["end_ms"] for j in remap_jobs) - last_mark["ms"]
                    rec["overlay_warp_remap_first_job_ms"] = round(first_start, 3)
                    rec["overlay_warp_remap_jobs_end_ms"] = round(last_end, 3)
                    if drawn is not None:
                        rec["overlay_warp_remap_after_jobs_ms"] = round(drawn - last_end, 3)
                rec["overlay_warp_remap_probe_passes"] = len(remap)
                rec["overlay_warp_remap_unmapped_passes"] = sum(1 for r in remap if "map_ms" not in r)
                spread(rec, "overlay_warp_remap_map", map_values(remap))
                rec.update(job_summary("overlay_warp_remap", remap))
                rec.update(queue_wait_summary("overlay_warp_remap_", remap))
                knob.set(base)
                yield from repaint_until_landed(WARP_LAND_TIMEOUT_S)
            st["record"] = rec
            yield ("sleep", 0)

        return {"setup": setup, "events": events, "teardown": teardown, "headline": "values"}

    def overlay_warp_phase():
        set_format(SHAPE_FORMAT)
        gt.close_all_panels()
        # While the panel is open the dope sheet rebuilds the rows of every shape on each shape
        # created, so the shapes are built with it closed.
        node = create("Roto", 0, 400, panel=False)
        gt.require(node.getRotoContext() is not None, "the Roto node has a roto context")
        view(node)
        yield ("sleep", RENDER_MS)
        gl = viewer_gl()
        gt.require(gl is not None, "the viewer is visible")
        fit_viewer(gl)
        yield ("sleep", RENDER_MS)
        vmap = ViewerMap(gl)
        gt.require(vmap.ok, "calibrated the viewer for the overlay warp shapes")
        sc = ShapeCtx(node, gl, vmap, app.timelineGetTime(), grid=(32, 24), keys=OVERLAY_KEYS)
        for count in WARP_SHAPE_COUNTS:
            gt.section("overlay-warp-shapes-%d" % count)
            view(None)
            gt.close_all_panels()
            t0 = mono_ms()
            try:
                for cmd in sc.grow(count):
                    yield cmd
            except Exception:
                for mode in WARP_MODES:
                    record_op_error("overlay_warp", "roto-overlay-warp-" + mode, count,
                                    {"warp": mode, "shapes": count, "phase": "grow"})
                break
            emit({"type": "setup", "what": "overlay-warp-shapes", "n": count, "points": POINTS,
                  "keys": OVERLAY_KEYS, "build_ms": round(mono_ms() - t0, 3)})
            yield from open_roto_panel(node)
            view(node)
            yield ("sleep", RENDER_MS)
            yield from select_tool()
            for mode in WARP_MODES:
                made = []
                t0 = mono_ms()
                try:
                    if mode not in ("none", "lens", "spline", "stmap", "all"):
                        raise RuntimeError("overlay warp chain %s is unknown" % mode)
                    tail, nudge = build_warp_chain(mode, node, 0, 400, made)
                    view(tail)
                    yield ("sleep", RENDER_MS)
                    extra = {"format": FORMATS[SHAPE_FORMAT], "shapes": count, "points": POINTS,
                             "keys": OVERLAY_KEYS, "warp": mode, "chain_build_ms": round(mono_ms() - t0, 3)}
                    for cmd in run_op("overlay_warp", overlay_warp_op(sc, nudge), "roto-overlay-warp-" + mode,
                                      count, extra):
                        yield cmd
                except Exception:
                    record_op_error("overlay_warp", "roto-overlay-warp-" + mode, count, {"warp": mode, "shapes": count})
                try:
                    view(None)
                    for made_node in made:
                        made_node.destroy(False)
                except Exception:
                    record_op_error("overlay_warp", "roto-overlay-warp-" + mode, count,
                                    {"warp": mode, "shapes": count, "phase": "cleanup"})
                yield ("sleep", SETTLE_MS)
        view(None)
        node.destroy(False)
        yield ("sleep", SETTLE_MS)

    def xy(value):
        if hasattr(value, "x") and hasattr(value, "y"):
            return float(value.x), float(value.y)
        return float(value[0]), float(value[1])

    def overlay_track_phase():
        set_format(SHAPE_FORMAT)
        gt.close_all_panels()
        source = app.createNode("CheckerBoard")
        gt.require(source is not None, "create CheckerBoard", gt.plugin_problem("CheckerBoard"))
        source.setPosition(0, 200)
        node = create("Tracker", 0, 400)
        gt.require(node.connectInput(0, source), "the CheckerBoard feeds the Tracker")
        tracker = node.getTrackerContext()
        gt.require(tracker is not None, "the Tracker has a tracker context")
        view(node)
        yield ("sleep", RENDER_MS)
        gl = viewer_gl()
        gt.require(gl is not None, "the viewer is visible")
        fit_viewer(gl)
        yield ("sleep", RENDER_MS)
        vmap = ViewerMap(gl)
        gt.require(vmap.ok, "calibrated the viewer for the tracks")
        w, h = float(gl.width()), float(gl.height())
        cols = max(1, int(math.ceil(math.sqrt(OVERLAY_TRACKS * w / h))))
        rows = int(math.ceil(OVERLAY_TRACKS / float(cols)))
        t = app.timelineGetTime()
        tracks, centres, spots = [], [], []
        view(None)
        t0 = mono_ms()
        for k in range(OVERLAY_TRACKS):
            spot = QPointF((0.1 + 0.8 * ((k % cols) + 0.5) / cols) * w, (0.1 + 0.8 * ((k // cols) + 0.5) / rows) * h)
            track = tracker.createTrack()
            gt.require(track is not None, "created track %d" % k)
            centre = track.getParam("centerPoint")
            gt.require(centre is not None, "track %d has a centre parameter" % k)
            centre.set(*vmap.to_canonical(spot))
            tracks.append(track)
            centres.append(centre)
            spots.append(spot)
            yield ("sleep", 0)
        emit({"type": "setup", "what": "overlay-tracks", "n": OVERLAY_TRACKS, "build_ms": round(mono_ms() - t0, 3)})
        view(node)
        yield ("sleep", RENDER_MS)
        target = OVERLAY_TRACKS // 2
        empty = QPointF(0.05 * w, 0.05 * h)

        def select(st):
            st["original"] = xy(centres[target].get(float(t)))
            click(gl, empty)
            click(gl, spots[target])
            yield ("sleep", 0)

        def drag(st):
            return spots[target], QPointF(25.0, 0)

        def restore(st):
            moved = xy(centres[target].get(float(t)))
            ox, oy = st["original"]
            if abs(moved[0] - ox) < 1e-6 and abs(moved[1] - oy) < 1e-6:
                raise RuntimeError("the overlay_draw drag did not move the track")
            centres[target].set(ox, oy)
            QApplication.processEvents()
            back = xy(centres[target].get(float(t)))
            if abs(back[0] - ox) > 1e-6 or abs(back[1] - oy) > 1e-6:
                raise RuntimeError("the track centre was not restored after the overlay_draw drag")
            yield ("sleep", SETTLE_MS)

        extra = {"format": FORMATS[SHAPE_FORMAT], "tracks": OVERLAY_TRACKS}
        for cmd in run_op("overlay_draw", overlay_draw_op(gl, select, drag, restore), "tracker-tracks",
                          OVERLAY_TRACKS, extra):
            yield cmd
        del tracks[:], centres[:]
        view(None)
        node.destroy(False)
        source.destroy(False)
        yield ("sleep", SETTLE_MS)

    def shape_phase():
        set_format(SHAPE_FORMAT)
        gt.close_all_panels()
        node = create("Roto", 0, 400)
        gt.require(node.getRotoContext() is not None, "the Roto node has a roto context")
        view(node)
        yield ("sleep", RENDER_MS)
        gl = viewer_gl()
        gt.require(gl is not None, "the viewer is visible")
        fit_viewer(gl)
        yield ("sleep", RENDER_MS)
        vmap = ViewerMap(gl)
        gt.require(vmap.ok, "calibrated the viewer for the shapes")
        # The Roto viewer starts on the Bezier drawing tool; Q switches to selection.
        send_key(gl, Qt.Key_Q)
        sc = ShapeCtx(node, gl, vmap, app.timelineGetTime())
        for count in SHAPE_COUNTS:
            gt.section("shapes-%d" % count)
            view(None)
            t0 = mono_ms()
            for cmd in sc.grow(count):
                yield cmd
            emit({"type": "setup", "what": "shapes", "n": count, "points": POINTS, "keys": KEYS,
                  "build_ms": round(mono_ms() - t0, 3)})
            view(node)
            yield ("sleep", RENDER_MS)
            extra = {"format": FORMATS[SHAPE_FORMAT], "shapes": count, "points": POINTS, "keys": KEYS}
            for kind in ("drag_point", "drag_tangent", "drag_feather", "transform_box"):
                if selected(kind):
                    for cmd in run_op(kind, drag_op(sc, kind), "roto-shapes", count, extra):
                        yield cmd
            if selected("hover"):
                for cmd in run_op("hover", hover_op(sc), "roto-shapes", count, extra):
                    yield cmd
            if selected("add_shape"):
                for cmd in run_op("add_shape", add_shape_op(sc), "roto-shapes", count, extra):
                    yield cmd
        view(None)
        node.destroy(False)
        yield ("sleep", SETTLE_MS)

    def guarded(op, phase):
        """Runs a phase's commands; an exception is recorded as op's error and the run goes on."""
        try:
            for cmd in phase:
                yield cmd
        except Exception:
            record_op_error(op, "phase", 0, {"phase": "setup"})

    def steps():
        # Written before any wait, so a run that never gets going still leaves a record of having started.
        emit(host_record())
        report("NOTE roto bench started; results in %s" % OUT_PATH)
        write_stall_context({"type": "logs", "stalls": STALL_LOG, "canary": CANARY_LOG, "overlay_draw": OVERLAY_DRAW_LOG},
                            first=True)
        t0 = stage_begin("main_window")
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        stage_end("main_window", t0)
        gt.close_all_panels()
        activate()
        if not STALL_LOG:
            report("NOTE NATRON_STALL_LOG is not set; no stalls will be attributed")
        if not LATENCY_LOG:
            report("NOTE NATRON_ROTO_LATENCY_LOG is not set; no pen-to-pixel latency will be reported")
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        gt.require(viewer is not None, "a Viewer node exists")
        _state["viewer"] = viewer
        # A fresh project has no viewer: its widget exists only once the node does.
        ok = yield ("until", lambda: viewer_gl() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the viewer widget is up")
        if any(selected("stroke_%dpx" % b) for b in BRUSHES) or selected("pen_up"):
            for cmd in guarded("stroke", stroke_phase()):
                yield cmd
            # Builds without the viewer tab's onInputChanged guard crash on a reset with the viewer
            # still connected (the tab drops its node before the reset disconnects the node's
            # input), so the bench still disconnects it to run against them.
            try:
                view(None)
            except Exception:
                report("NOTE clearing the viewer's input before the reset failed: " + short_error())
            if not reset_project_discarding():
                raise RuntimeError("resetProject failed")
            yield ("sleep", SETTLE_MS)
            viewer = app.getNode("Viewer1") or app.createNode("Viewer")
            gt.require(viewer is not None, "a Viewer node exists after the reset")
            _state["viewer"] = viewer
        if capped():
            emit_capped("before the shape phase")
        elif any(selected(k) for k in ("drag_point", "drag_tangent", "drag_feather", "transform_box", "hover")):
            for cmd in guarded("shapes", shape_phase()):
                yield cmd
        if capped():
            emit_capped("before the overlay phases")
        elif selected("overlay_draw") or selected("overlay_draw_all"):
            if not OVERLAY_DRAW_LOG:
                report("NOTE NATRON_OVERLAY_DRAW_LOG is not set; overlay_draw has nothing to measure")
            for cmd in guarded("overlay_draw", overlay_shape_phase()):
                yield cmd
        if capped():
            pass
        elif "overlay_warp" in ONLY_OPS:
            if not OVERLAY_DRAW_LOG:
                report("NOTE NATRON_OVERLAY_DRAW_LOG is not set; overlay_warp has nothing to measure")
            for cmd in guarded("overlay_warp", overlay_warp_phase()):
                yield cmd
        if not capped() and selected("overlay_draw"):
            for cmd in guarded("overlay_draw", overlay_track_phase()):
                yield cmd
        _out.close()

    gt.run(steps())
except Exception:
    _fatal("roto_bench setup error: " + traceback.format_exc())
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        os._exit(1)
