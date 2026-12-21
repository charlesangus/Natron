#!/usr/bin/env python3
"""Recook latency, main-thread stall and cancel time of channel nodes.

    python3 tools/bench/channel_cook_bench.py <Natron.AppImage> [--out DIR] [--display :0] [--timeout S]

Builds Wave -> Noise in a Channel Network with Noise's plots shown in the Curve Editor, then edits Wave.
Wave makes 10 channels and an edit renames the last. Noise fills 10, nine of them Wave's, and passes the
renamed one through, so 11 are published and drawn. Every series runs with one thread in the global thread pool and with one per core:

  knob_to_publish    10 x 1000 samples, from just before the knob set to the new channel name reaching the
                     editor's rows, which happens inside the scheduler's publish callback.
  knob_to_repaint    the same edits, to the frameSwapped() of the plot's first paint after the publish.
  main_thread_cpu    the same edits, the main thread's CPU time from the publish to that frameSwapped(), from
                     /proc/self/task/<tid>/schedstat. The kernel brings a running thread's count up to date
                     at its scheduler ticks, so a sample can be off by about one tick.
  main_thread_stall  10 x 1000000 samples, the longest of the knob set and any one processEvents() pass from
                     the edit to that repaint. A pass can hold several events, so this errs high.
  stall_before_publish  the same, over the passes that ended before the publish.
  edit_to_cancel     10 x 1000000 samples, from just before an edit made mid-cook (a period that fails at
                     once) to the first /proc poll that finds no cook thread runnable, for 20 ms on end.
                     Each raw sample has the gap since the poll before, which is its uncertainty.

A cook shares its channels between the global pool's threads, at most one fewer than the cores.
The main thread sleeps 0.2 ms between passes, which adds at most that much to the first two. Repaints
include the GL driver: without --display that is software GL under Xvfb, so its cost is in there too.

Without --display it starts Xvfb, through Tests/gui/run-gui-test.sh in the development container and by
itself elsewhere. Takes about three minutes on four cores and stops at --timeout (default 290 s).

Every sample is appended to <out>/samples.jsonl as it is taken and the summary covers whatever is there,
also after a crash or a timeout. Exits non-zero only when a series has too few samples.
"""
import json
import os
import sys
import threading
import time

DRIVER_ENV = "CHANNEL_COOK_BENCH_DRIVER"
SAMPLES = "samples.jsonl"
SUMMARY = "summary.jsonl"
WATCH_PID = "watch.pid"
WATCH_LOG = "watch.jsonl"

CHANNELS = 10
SMALL, LARGE = 1000, 1000000
MIN_SAMPLES = 5
SMALL_WARMUP, SMALL_REPS, SMALL_BUDGET_S = 3, 60, 25.0
LARGE_REPS, LARGE_BUDGET_S = 8, 35.0
CANCEL_REPS, CANCEL_BUDGET_S = 12, 35.0
# How far into a full cook the cancelling edits come.
CANCEL_AT = (0.15, 0.35, 0.55, 0.75)
EDIT_TIMEOUT_S = 30.0
IDLE_S = 0.02
POOLS = ("one", "all")
# (measure, frames, whether a run without it failed)
SERIES = (
    ("knob_to_publish", SMALL, True),
    ("knob_to_repaint", SMALL, True),
    ("main_thread_cpu", SMALL, True),
    ("knob_to_publish", LARGE, False),
    ("main_thread_stall", LARGE, True),
    ("stall_before_publish", LARGE, False),
    ("edit_to_cancel", LARGE, True),
)


def read_lines(path):
    """The whole JSON lines of path. A killed writer can leave the last one cut short."""
    records = []
    try:
        with open(path) as f:
            for line in f:
                try:
                    records.append(json.loads(line))
                except ValueError:
                    continue
    except OSError:
        pass
    return records


# ---- The launcher, run by python3 ----

def percentile(values, fraction):
    values = sorted(values)
    return values[max(0, -(-int(fraction * 100) * len(values) // 100) - 1)]


def summarise(out, appimage):
    """Prints and stores the summary; returns the names of the series that could not be measured."""
    import statistics
    records = read_lines(os.path.join(out, SAMPLES))
    pool_sizes = {r["pool"]: r["pool_threads"] for r in records if r.get("type") == "pool"}
    rows, missing = [], []
    for pool in POOLS:
        for measure, frames, required in SERIES:
            values = [r["ms"] for r in records if r.get("type") == "sample" and r["measure"] == measure
                      and r["frames"] == frames and r["pool"] == pool]
            if required and len(values) < MIN_SAMPLES:
                missing.append("%s, %d frames, %s pool thread(s): %d of at least %d samples" %
                               (measure, frames, pool, len(values), MIN_SAMPLES))
            row = {"type": "summary", "measure": measure, "channels": CHANNELS, "frames": frames, "pool": pool,
                   "pool_threads": pool_sizes.get(pool), "cores": os.cpu_count(), "samples": len(values),
                   "median_ms": None, "p95_ms": None, "max_ms": None, "build": os.path.basename(appimage)}
            if values:
                row.update(median_ms=round(statistics.median(values), 3), p95_ms=round(percentile(values, 0.95), 3),
                           max_ms=round(max(values), 3))
            rows.append(row)
    with open(os.path.join(out, SUMMARY), "w") as f:
        for row in rows:
            line = json.dumps(row)
            f.write(line + "\n")
            print(line)
    print()
    print("%-21s %8s %5s %8s %10s %10s %10s   (%s cores)" %
          ("measure", "frames", "pool", "samples", "median ms", "p95 ms", "max ms", os.cpu_count()))
    for row in rows:
        shown = ["-" if row[k] is None else "%.2f" % row[k] for k in ("median_ms", "p95_ms", "max_ms")]
        print("%-21s %8d %5s %8d %10s %10s %10s" % (row["measure"], row["frames"], row["pool"], row["samples"], *shown))
    return missing


def watch_cook_threads(out, stop):
    """Logs whether any cook thread is runnable, while <out>/watch.pid names a process.

    It runs here and not in Natron because a poll there would wait for the interpreter lock. The
    threads a cook starts inherit the name of the pool thread that starts them."""
    pid_path = os.path.join(out, WATCH_PID)
    with open(os.path.join(out, WATCH_LOG), "a") as log:
        while not stop.is_set():
            try:
                with open(pid_path) as f:
                    tasks = "/proc/%d/task" % int(f.read())
            except (OSError, ValueError):
                time.sleep(0.02)
                continue
            names = {}
            previous, was_busy, written = time.monotonic(), None, 0.0
            while os.path.exists(pid_path) and not stop.is_set():
                busy = False
                try:
                    tids = os.listdir(tasks)
                except OSError:
                    break
                names = {tid: names[tid] for tid in tids if tid in names}
                for tid in tids:
                    try:
                        if tid not in names:
                            with open("%s/%s/comm" % (tasks, tid)) as f:
                                names[tid] = f.read().strip()
                        if names[tid] != "Thread (pooled)":
                            continue
                        with open("%s/%s/stat" % (tasks, tid)) as f:
                            busy = f.read().rsplit(")", 1)[1].split()[0] in "RD"
                    except (OSError, IndexError):
                        continue
                    if busy:
                        break
                now = time.monotonic()
                if busy != was_busy or now - written > 0.01:
                    log.write(json.dumps({"from": previous, "at": now, "busy": busy}) + "\n")
                    log.flush()
                    was_busy, written = busy, now
                previous = now
                time.sleep(0.0002)


def run_capped(command, env, log_path, timeout):
    import signal
    import subprocess
    with open(log_path, "w") as log:
        process = subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                                   start_new_session=True)
        try:
            return "exit code %d" % process.wait(timeout=max(1.0, timeout))
        except subprocess.TimeoutExpired:
            return "stopped at the time limit"
        finally:
            # Also reached on Ctrl-C, which a process in its own session does not get.
            for signal_number, grace in ((signal.SIGTERM, 10), (signal.SIGKILL, 10)):
                if process.poll() is None:
                    os.killpg(process.pid, signal_number)
                    try:
                        process.wait(timeout=grace)
                    except subprocess.TimeoutExpired:
                        pass


def start_xvfb(log):
    import subprocess
    read_end, write_end = os.pipe()
    process = subprocess.Popen(["Xvfb", "-displayfd", str(write_end), "-screen", "0", "1920x1080x24", "+extension", "GLX"],
                               pass_fds=(write_end,), stdout=log, stderr=log)
    os.close(write_end)
    with os.fdopen(read_end) as f:
        number = f.readline().strip()
    if not number:
        process.wait()
        raise RuntimeError("Xvfb did not start")
    return process, ":" + number


def launch(repo, appimage, out, display, deadline):
    """Runs the driver in Natron until deadline; returns how it ended."""
    import shutil
    import subprocess
    import tempfile
    script = os.path.abspath(__file__)
    env = dict(os.environ, NATRON_GUI_TEST_ROOT=repo, NATRON_GUI_TEST_OUT=out, GUI_TEST_SCREEN_SIZE="1920x1080")
    env[DRIVER_ENV] = "1"
    if not display and os.path.exists("/usr/lib64/libGLX_mesa.so.0") and shutil.which("xset"):
        # It allows itself 30 s more to stop a Natron that ignores the first signal.
        env["GUI_TEST_TIMEOUT"] = str(int(max(30.0, deadline - time.monotonic() - 35)))
        env.pop("GUI_TEST_HOST_DISPLAY", None)
        return run_capped([os.path.join(repo, "Tests", "gui", "run-gui-test.sh"), script, appimage], env,
                          os.path.join(out, "run.log"), deadline - time.monotonic())

    with tempfile.TemporaryDirectory(prefix="channel-cook-bench-") as scratch, \
            open(os.path.join(out, "setup.log"), "w") as log:
        command = appimage
        if appimage.endswith(".AppImage"):
            subprocess.run([appimage, "--appimage-extract"], cwd=scratch, stdout=subprocess.DEVNULL, stderr=log,
                           timeout=max(1.0, deadline - time.monotonic()), check=True)
            command = os.path.join(scratch, "squashfs-root", "AppRun")
        home = os.path.join(scratch, "home")
        os.makedirs(os.path.join(home, ".config", "INRIA"))
        os.makedirs(os.path.join(home, ".cache"))
        with open(os.path.join(home, ".config", "INRIA", "Natron.conf"), "w") as f:
            f.write("[General]\ncheckForUpdates=false\n")
        env.update(HOME=home, XDG_CONFIG_HOME=os.path.join(home, ".config"),
                   XDG_CACHE_HOME=os.path.join(home, ".cache"), QT_QPA_PLATFORM="xcb")
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("LD_LIBRARY_PATH", None)
        xvfb = None
        try:
            if display:
                env.update(DISPLAY=display, GUI_TEST_HOST_DISPLAY=display)
            else:
                xvfb, number = start_xvfb(log)
                env.pop("GUI_TEST_HOST_DISPLAY", None)
                env.update(DISPLAY=number, LIBGL_ALWAYS_SOFTWARE="1", __GLX_VENDOR_LIBRARY_NAME="mesa")
            return run_capped([command, script], env, os.path.join(out, "natron.log"), deadline - time.monotonic() - 15)
        finally:
            if xvfb is not None:
                xvfb.terminate()
                xvfb.wait()


def launcher_main():
    import argparse
    import subprocess
    import threading
    started = time.monotonic()
    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("appimage", help="the AppImage, or an executable, to measure")
    parser.add_argument("--out", help="a new or empty directory (default build/bench/channel-cook/<time>)")
    parser.add_argument("--display", help="run on this X display instead of Xvfb")
    parser.add_argument("--timeout", type=float, default=290.0, help="seconds for the whole run")
    args = parser.parse_args()
    appimage = os.path.abspath(args.appimage)
    if not os.access(appimage, os.X_OK):
        parser.error("not an executable file: " + appimage)
    out = os.path.abspath(args.out or os.path.join(repo, "build", "bench", "channel-cook", time.strftime("%Y%m%d-%H%M%S")))
    os.makedirs(out, exist_ok=True)
    if os.listdir(out):
        parser.error("not empty: " + out)
    print("results in " + out, flush=True)

    stop = threading.Event()
    watcher = threading.Thread(target=watch_cook_threads, args=(out, stop), daemon=True)
    watcher.start()
    try:
        ended = launch(repo, appimage, out, args.display, started + args.timeout)
    except KeyboardInterrupt:
        ended = "interrupted"
    except (OSError, RuntimeError, subprocess.SubprocessError) as e:
        ended = "could not run: %s" % e
    stop.set()
    watcher.join()
    missing = summarise(out, appimage)
    print("\nNatron: %s; %.0f s in all" % (ended, time.monotonic() - started))
    if missing:
        print("NOT MEASURED (see results.txt and the logs in %s):" % out)
        for name in missing:
            print("  " + name)
    return 1 if missing else 0


# ---- The driver, run inside Natron ----

def driver_main():
    sys.path.insert(0, os.path.join(os.environ["NATRON_GUI_TEST_ROOT"], "Tests", "gui"))
    import traceback

    import guitest as gt

    try:
        gt.run(driver_steps(gt))
    except Exception:
        gt.check(False, "script error: " + traceback.format_exc())
        gt.finish()


def make_plot(gt, noise):
    """The Curve Editor's rows and plot for noise, with the probes that time them."""
    from curve_editor_rows import channel_rows
    from PySide6.QtCore import QEvent, QItemSelectionModel, QObject, Qt, SIGNAL
    from PySide6.QtGui import QKeyEvent
    from PySide6.QtWidgets import QApplication, QTreeWidget, QWidget

    class Plot(QObject):
        def __init__(self):
            QObject.__init__(self)
            # A child's wrapper dies with its parent's, so all of them are kept.
            self.editor = gt.widgets_of("CurveEditor")[0]
            self.tree = self.editor.findChildren(QTreeWidget)[0]
            self.model = self.tree.model()
            self.widget = [w for w in self.editor.findChildren(QWidget) if gt.class_name(w) == "CurveWidget"][0]
            self.schedstat = "/proc/self/task/%d/schedstat" % threading.get_native_id()
            self.expect(None)
            self.model.dataChanged.connect(self.on_data_changed)
            self.widget.installEventFilter(self)
            QObject.connect(self.widget, SIGNAL("frameSwapped()"), self.on_swapped)

        def expect(self, name):
            self.name = name
            self.published = self.repainted = None
            self.cpu_at_publish = self.cpu_at_repaint = None
            self.painting = False

        def cpu_ns(self):
            with open(self.schedstat) as f:
                return int(f.read().split()[0])

        def on_data_changed(self, first, last, roles):
            if self.name and self.published is None and first.data() == self.name:
                self.published = time.monotonic()
                self.cpu_at_publish = self.cpu_ns()

        def eventFilter(self, watched, event):
            if self.published is not None and event.type() == QEvent.Paint:
                self.painting = True
            return False

        def on_swapped(self):
            if self.painting and self.repainted is None:
                self.repainted = time.monotonic()
                self.cpu_at_repaint = self.cpu_ns()

        def channel_indexes(self):
            """The model indexes of the channel rows; indexes are values, unlike the items they name."""
            label = noise.getLabel()
            model = self.model
            for top in (model.index(i, 0) for i in range(model.rowCount())):
                if str(top.data() or "") != label:
                    continue
                for child in (model.index(j, 0, top) for j in range(model.rowCount(top))):
                    if str(child.data() or "").startswith("Channels"):
                        return [model.index(k, 0, child) for k in range(model.rowCount(child))]
            return []

        def rows(self):
            return channel_rows(noise) or []

        def show_all(self):
            """Selects every channel, which is what draws it, and frames them as the F key does."""
            indexes = self.channel_indexes()
            selection = self.tree.selectionModel()
            selection.clearSelection()
            flags = QItemSelectionModel.SelectionFlag.Select | QItemSelectionModel.SelectionFlag.Rows
            for index in indexes:
                selection.select(index, flags)
            QApplication.processEvents()
            self.widget.setFocus()
            for kind in (QEvent.KeyPress, QEvent.KeyRelease):
                QApplication.sendEvent(self.widget, QKeyEvent(kind, Qt.Key_F, Qt.NoModifier))
            QApplication.processEvents()
            return bool(indexes) and all(selection.isSelected(index) for index in self.channel_indexes())

    return Plot()


class WatchLog:
    """The launcher's record of whether cook threads are runnable, read as it grows."""

    def __init__(self, out):
        self.pid_path = os.path.join(out, WATCH_PID)
        self.log = open(os.path.join(out, WATCH_LOG))
        self.partial = ""
        with open(self.pid_path + ".new", "w") as f:
            f.write(str(os.getpid()))
        os.rename(self.pid_path + ".new", self.pid_path)
        self.reset(0.0)

    def close(self):
        os.remove(self.pid_path)
        self.log.close()

    def reset(self, start):
        """Forgets what was seen, and from now on looks at polls after start only."""
        self.start = start
        self.last = self.idle = None

    def read(self):
        self.partial += self.log.read()
        lines = self.partial.split("\n")
        self.partial = lines.pop()
        for line in lines:
            poll = json.loads(line)
            if poll["at"] < self.start:
                continue
            self.last = poll
            if poll["busy"]:
                self.idle = None
            elif self.idle is None:
                self.idle = poll

    def stopped(self):
        """The first poll of an idle stretch of IDLE_S that is still going on, or None."""
        self.read()
        if self.idle is not None and self.last["at"] - self.idle["at"] >= IDLE_S:
            return self.idle
        return None


def driver_steps(gt):
    from PySide6.QtCore import QMetaObject, QThread, QThreadPool, Q_ARG
    from PySide6.QtWidgets import QApplication, QWidget

    import shader_graph_util as sgu

    samples = open(os.path.join(gt.OUT, SAMPLES), "a")

    def record(**fields):
        samples.write(json.dumps(fields) + "\n")
        samples.flush()

    def settle(seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            QApplication.processEvents()
            time.sleep(0.001)

    def show_curve_editor():
        pane = gt.widgets_of("CurveEditor")[0]
        while pane is not None and gt.class_name(pane) != "TabWidget":
            pane = pane.parentWidget()
        for bar in pane.findChildren(QWidget) if pane is not None else []:
            if gt.class_name(bar) != "TabBar":
                continue
            for i in range(bar.count()):
                if "curve" in bar.tabText(i).lower():
                    return QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
        return False

    ok = yield ("until", lambda: sgu.root_graph() is not None, 60.0)
    gt.require(ok, "the node graph is up")
    window = sgu.main_window()
    gt.require(window is not None, "found the main window")
    window.activateWindow()
    window.raise_()
    ok = yield ("until", window.isActiveWindow, 10.0)
    gt.check(ok, "the main window is active")
    gt.close_all_panels()
    sgu.park_viewer(app)  # noqa: F821, a global of Natron's scripts
    network = sgu.create(app, "ChannelNetwork", 0, 0)  # noqa: F821
    gt.require(sgu.open_graph(app, network), "opened the network's graph")  # noqa: F821
    wave = sgu.create(app, "channel_Wave", 0, -200, network)  # noqa: F821
    noise = sgu.create(app, "channel_Noise", 0, -100, network)  # noqa: F821
    gt.require(noise.connectInput(0, wave), "connected Wave to Noise")
    noise.getParam("channelName").setValue("c[1-%d]" % CHANNELS)
    for node in (wave, noise):
        node.getParam("channelRange").set("custom")
        node.getParam("start").setValue(1.0)
        node.getParam("end").setValue(float(SMALL))
    app.selectNode(noise, True)  # noqa: F821
    QApplication.processEvents()
    QMetaObject.invokeMethod(sgu.graph_of(network), "showSelectedNodeSettingsPanel")
    QApplication.processEvents()
    gt.require(show_curve_editor(), "brought the Curve Editor to the front")
    yield ("sleep", 1000)

    # No yield from here on: a wrapper held across one can be marked deleted.
    plot = make_plot(gt, noise)
    edits = [0]

    def rename_wave():
        """Edits Wave to a result that no cache holds and that shows by its name."""
        edits[0] += 1
        name = "r%d" % edits[0]
        plot.expect(name)
        return "c[1-%d] %s" % (CHANNELS - 1, name)

    def timed_edit():
        """One edit until its repaint, as (publish, repaint, stall, stall before the publish, main thread CPU
        from the publish to the repaint) in ms, or None."""
        pattern = rename_wave()
        param = wave.getParam("channelName")
        start = time.monotonic()
        param.setValue(pattern)
        stall = stall_before = time.monotonic() - start
        while plot.repainted is None:
            before = time.monotonic()
            if before - start > EDIT_TIMEOUT_S:
                gt.report("NOTE no repaint after an edit: published %s, rows %r" % (plot.published is not None, plot.rows()))
                return None
            QApplication.processEvents()
            stall = max(stall, time.monotonic() - before)
            if plot.published is None:
                stall_before = stall
            time.sleep(0.0002)
        cpu = (plot.cpu_at_repaint - plot.cpu_at_publish) / 1e9
        return tuple(1000.0 * s for s in (plot.published - start, plot.repainted - start, stall, stall_before, cpu))

    def show_frames(frames):
        for node in (wave, noise):
            node.getParam("end").setValue(float(frames))
        wave.getParam("period").setValue(1.0)
        wave.getParam("channelName").setValue(rename_wave())
        # Rows that are new rather than renamed do not reach the plot's probe.
        end = time.monotonic() + EDIT_TIMEOUT_S
        while plot.name not in plot.rows() and time.monotonic() < end:
            settle(0.02)
        settle(0.2)
        # Only selected rows are drawn, so an unselected one would make the paint look cheap.
        ok = len(plot.rows()) == CHANNELS + 1 and plot.show_all()
        settle(0.5)
        return gt.check(ok, "%d channels of %d frames are shown" % (CHANNELS + 1, frames))

    def measure_small(pool):
        end = time.monotonic() + SMALL_BUDGET_S
        for i in range(SMALL_WARMUP + SMALL_REPS):
            times = timed_edit() if time.monotonic() < end else None
            if times is None:
                break
            if i >= SMALL_WARMUP:
                for measure, ms in zip(("knob_to_publish", "knob_to_repaint"), times):
                    record(type="sample", measure=measure, frames=SMALL, pool=pool, ms=ms)
                record(type="sample", measure="main_thread_cpu", frames=SMALL, pool=pool, ms=times[4])
            settle(0.02)

    def measure_large(pool):
        """Returns the time a whole recook took, in seconds, or None."""
        end = time.monotonic() + LARGE_BUDGET_S
        published = []
        for _ in range(LARGE_REPS):
            times = timed_edit() if time.monotonic() < end else None
            if times is None:
                break
            published.append(times[0])
            record(type="sample", measure="knob_to_publish", frames=LARGE, pool=pool, ms=times[0])
            record(type="sample", measure="main_thread_stall", frames=LARGE, pool=pool, ms=times[2])
            record(type="sample", measure="stall_before_publish", frames=LARGE, pool=pool, ms=times[3])
            settle(0.05)
        return sorted(published)[len(published) // 2] / 1000.0 if published else None

    def measure_cancel(pool, cook_s):
        end = time.monotonic() + CANCEL_BUDGET_S
        watch = WatchLog(gt.OUT)
        period = wave.getParam("period")
        taken = attempt = 0
        while taken < CANCEL_REPS and time.monotonic() < end:
            attempt += 1
            delay = cook_s * CANCEL_AT[attempt % len(CANCEL_AT)]
            pattern = rename_wave()
            period.setValue(1.0)
            wave.getParam("channelName").setValue(pattern)
            settle(delay)
            watch.reset(time.monotonic() - 0.015)
            watch.read()
            if plot.published is not None or watch.last is None or not watch.last["busy"]:
                gt.report("NOTE no cook was running %.0f ms after an edit; that try does not count" % (1000.0 * delay))
                settle(0.1)
                continue
            start = time.monotonic()
            # A new value each time: the scheduler lets a cook run on when the same hash keeps coming back.
            period.setValue(-float(attempt))
            watch.reset(start)
            while watch.stopped() is None and time.monotonic() - start < EDIT_TIMEOUT_S:
                QApplication.processEvents()
                time.sleep(0.001)
            idle = watch.stopped()
            if idle is None:
                gt.report("NOTE cook threads still ran %.0f s after the cancelling edit" % EDIT_TIMEOUT_S)
                break
            if plot.published is not None:
                gt.report("NOTE a cook ended before its cancelling edit reached it; that try does not count")
                continue
            taken += 1
            record(type="sample", measure="edit_to_cancel", frames=LARGE, pool=pool, ms=1000.0 * (idle["at"] - start),
                   resolution_ms=1000.0 * (idle["at"] - idle["from"]), edited_after_ms=1000.0 * delay)
            settle(0.05)
        watch.close()

    global_pool = QThreadPool.globalInstance()
    for pool, threads in zip(POOLS, (1, QThread.idealThreadCount())):
        global_pool.setMaxThreadCount(threads)
        record(type="pool", pool=pool, pool_threads=global_pool.maxThreadCount())
        if show_frames(SMALL):
            measure_small(pool)
        if show_frames(LARGE):
            cook_s = measure_large(pool)
            if cook_s:
                measure_cancel(pool, cook_s)
        gt.report("NOTE done with %s pool thread(s)" % pool)
    samples.close()


if os.environ.get(DRIVER_ENV):
    driver_main()
elif __name__ == "__main__":
    sys.exit(launcher_main())
