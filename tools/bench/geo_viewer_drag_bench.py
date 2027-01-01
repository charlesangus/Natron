#!/usr/bin/env python3
"""Before/after knob-drag bench of the geometry viewer: a main AppImage against the Feature's.

  python3 tools/bench/geo_viewer_drag_bench.py <main.AppImage> <feature.AppImage> \
      [--sizes box,1m,5m,scatter] [--reps 2] [--steps 10] [--rounds 1] [--budget-min 30] [--out DIR]

Every size is one Natron launch per AppImage, main then feature (the order alternates from size to
size so a drifting machine does not favour one build), all in one sitting under a private Xvfb with
LD_LIBRARY_PATH unset. The run needs no Docker. A size is:
  box      GeoPrimitive cube -> GeoTransform, translate dragged
  <N>m     GeoPrimitive grid of about N million points -> GeoTransform, translate dragged (1m, 5m, 2.5m)
  scatter  GeoPrimitive cube -> GeoScatter, count dragged
A drag is --steps knob changes, each waited out before the next, repeated --reps times per launch; a
step's latency runs from the knob change to the first frame presented after the viewer took the change
in and caught up with it. That frame is found by polling the 3D view's natronSceneSyncRequests,
natronSceneSynced/OutOfDate/Composing and natronScenePresentedFrames properties every millisecond, so
it needs no env-gated readback and works on both builds. A frame that already showed the change before
the poll saw the request is not told apart from the one after it.

Per drag the bench also reads the USD stage's resynced-path count (natronSceneDrawStats.resyncedPaths,
the staging path main draws through), the Hydra input dirties the draw filter forwards (inputDirtied,
one per dirtied prim, not per locator) and, on builds that publish them, the native scene index's
added and removed prim notices (natronGeoIndexAdded and natronGeoIndexRemoved) and the dirties it sent
by locator class (natronGeoIndexDirtied: prims dirtied at exactly primvars/points, at points and extent,
at xform only, at a topology, at anything else). The Feature column carries a points-only verdict: PASS
when every dirty of the translate drag names points (alone or with the extent a move past the old bounds
adds), none names xform, topology or anything else, and no prim was added or removed; main shows n/a.

The report (<out>/report.md, also printed) has size x {main, feature} with p95 step-to-screen, resyncs
per step and dirties per step. The run keeps to --budget-min minutes: a launch that no longer fits is
skipped and marked. The estimate printed first is rough, from per-size guesses for software GL on a
4-core N100.
"""
import argparse
import json
import math
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

# Natron runs a script without defining __file__, so inside it the root comes from the environment.
if "__file__" in globals():
    REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
else:
    REPO = os.environ.get("NATRON_GUI_TEST_ROOT", "")
RESULT_NAME = "drag_result.json"

# Seconds: process startup, then the first scene and one step per size, guessed for software GL.
STARTUP_S = 45
SIZE_COST = {"box": (5, 0.3), "scatter": (10, 2.0)}
SLOWER_RATIO = 1.10
WARMUP_STEPS = 2
FASTER_RATIO = 0.90


def grid_side(size):
    """The GeoPrimitive grid rows and columns of a size like 5m, or None for box and scatter."""
    if not size.endswith("m"):
        return None
    try:
        millions = float(size[:-1])
    except ValueError:
        return None
    return max(2, int(round(math.sqrt(millions * 1e6))) - 1)


def valid_size(size):
    return size in ("box", "scatter") or grid_side(size) is not None


def size_cost(size):
    if size in SIZE_COST:
        return SIZE_COST[size]
    millions = float(size[:-1])
    return (40 + 22 * millions, 2.0 + 1.6 * millions)


def launch_estimate_s(size, reps, steps):
    first, step = size_cost(size)
    return STARTUP_S + first + step * (reps * steps + WARMUP_STEPS + reps + 1)


def percentile(values, fraction):
    if not values:
        return None
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, max(0, int(math.ceil(fraction * len(ordered))) - 1))]


def start_xvfb(env):
    read_end, write_end = os.pipe()
    proc = subprocess.Popen(["Xvfb", "-displayfd", str(write_end), "-screen", "0", "1920x1080x24", "+extension", "GLX",
                             "-nolisten", "tcp"], env=env, pass_fds=(write_end,), stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    os.close(write_end)
    with os.fdopen(read_end) as pipe:
        number = pipe.readline().strip()
    if not number:
        proc.kill()
        raise RuntimeError("Xvfb did not start")
    return proc, ":" + number


def extract(appimage, directory):
    appimage = os.path.abspath(appimage)
    os.chmod(appimage, os.stat(appimage).st_mode | 0o111)
    subprocess.run([appimage, "--appimage-extract"], cwd=directory, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, check=True, env=clean_env())
    app_run = os.path.join(directory, "squashfs-root", "AppRun")
    if not os.access(app_run, os.X_OK):
        raise RuntimeError("no AppRun in the extracted " + appimage)
    return app_run


def clean_env():
    env = dict(os.environ)
    env.pop("LD_LIBRARY_PATH", None)
    return env


def launch(app_run, size, args, out_dir, home, timeout_s):
    """One Natron process running this file as its script; returns its result dict or an error."""
    os.makedirs(out_dir, exist_ok=True)
    config_dir = os.path.join(home, ".config", "INRIA")
    os.makedirs(config_dir, exist_ok=True)
    os.makedirs(os.path.join(home, ".cache"), exist_ok=True)
    # Without this the first launch blocks on the "check for updates?" question.
    with open(os.path.join(config_dir, "Natron.conf"), "w") as f:
        f.write("[General]\ncheckForUpdates=false\n")
    env = clean_env()
    xvfb, display = start_xvfb(env)
    try:
        env.update({
            "HOME": home, "XDG_CONFIG_HOME": os.path.join(home, ".config"), "XDG_CACHE_HOME": os.path.join(home, ".cache"),
            "DISPLAY": display, "LIBGL_ALWAYS_SOFTWARE": "1", "NATRON_GUI_TEST_ROOT": REPO,
            "NATRON_GUI_TEST_OUT": out_dir, "GUI_TEST_SCREEN_SIZE": "1920x1080", "NATRON_GUI_TEST_NODES": "1",
            "BENCH_GEO_SIZE": size, "BENCH_GEO_REPS": str(args.reps), "BENCH_GEO_STEPS": str(args.steps),
            "BENCH_GEO_FIRST_TIMEOUT_S": str(int(max(30, min(600, timeout_s - STARTUP_S - 30)))), "BENCH_GEO_STEP_TIMEOUT_S": str(args.step_timeout),
        })
        env.pop("WAYLAND_DISPLAY", None)
        result_path = os.path.join(out_dir, RESULT_NAME)
        if os.path.exists(result_path):
            os.remove(result_path)
        with open(os.path.join(out_dir, "natron.log"), "w") as log:
            try:
                subprocess.run(["timeout", "-k", "20", str(int(timeout_s)), app_run, os.path.abspath(__file__)], env=env,
                               stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, cwd=REPO)
            except OSError as e:
                return {"error": str(e)}
        if not os.path.exists(result_path):
            why = ""
            results_path = os.path.join(out_dir, "results.txt")
            if os.path.exists(results_path):
                with open(results_path) as f:
                    fails = [line.strip() for line in f if "FAIL" in line]
                why = ": " + "; ".join(fails[:3])[:300] if fails else ""
            return {"error": "no result%s (see %s)" % (why, os.path.join(out_dir, "natron.log"))}
        with open(result_path) as f:
            return json.load(f)
    finally:
        xvfb.kill()
        xvfb.wait()


def summarise(result):
    """The table figures of one launch's result."""
    if result is None:
        return {"state": "skipped"}
    if "error" in result:
        return {"state": "error: " + result["error"]}
    latencies = [s for drag in result["drags"] for s in drag["latency_ms"] if s is not None]
    timeouts = sum(1 for drag in result["drags"] for s in drag["latency_ms"] if s is None)
    steps = sum(len(drag["latency_ms"]) for drag in result["drags"])

    def per_step(key):
        values = [drag["counters"].get(key) for drag in result["drags"]]
        if steps == 0 or any(v is None for v in values):
            return None
        return sum(values) / steps

    index = None
    added, removed = per_step("indexAdded"), per_step("indexRemoved")
    if added is not None and removed is not None:
        index = added + removed
    classes = [per_step(k) for k in ("dirtyXform", "dirtyTopology", "dirtyOther")]
    other_dirties = None if any(v is None for v in classes) else sum(classes)
    resync_total = None if added is None or removed is None else added + removed
    return {"state": "ok", "samples": len(latencies), "timeouts": timeouts,
            "median": statistics.median(latencies) if latencies else None, "p95": percentile(latencies, 0.95),
            "max": max(latencies) if latencies else None, "resynced": per_step("resyncedPaths"),
            "notices": per_step("stageNotices"), "index": index, "dirtied": per_step("inputDirtied"),
            "first_frame_ms": result.get("first_frame_ms"),
            "points_only": per_step("dirtyPoints"), "points_extent": per_step("dirtyPointsExtent"),
            "dirty_other": other_dirties, "resync_total": resync_total, "renderer": result.get("renderer", "")}


def fmt(value, spec=".1f"):
    return "n/a" if value is None else format(value, spec)


def verdict(main, feature):
    if main.get("p95") is None or feature.get("p95") is None or main["p95"] <= 0:
        return "n/a", None
    ratio = feature["p95"] / main["p95"]
    word = "SLOWER" if ratio > SLOWER_RATIO else ("faster" if ratio < FASTER_RATIO else "same")
    return word, ratio


def points_only_verdict(cell, size):
    """PASS when a translate drag sent only points dirties and no prim notices; n/a where it does not apply."""
    if size == "scatter" or cell.get("state") != "ok" or cell.get("points_only") is None or cell.get("dirty_other") is None:
        return "n/a"
    points = cell["points_only"] + (cell.get("points_extent") or 0)
    clean = cell["dirty_other"] == 0 and cell.get("resync_total") == 0
    return "PASS" if clean and points > 0 else "FAIL"


def report(sizes, cells, args, elapsed_s):
    lines = ["# Geometry viewer drag bench", "",
             "%d steps x %d drags per launch, %d round(s); p95 step-to-screen in ms (knob change to the frame showing it "
             "presented), lower is better. The last column is the p95 ratio feature/main: SLOWER above %.2f, faster below %.2f." % (
                 args.steps, args.reps, args.rounds, SLOWER_RATIO, FASTER_RATIO),
             "Resyncs are USD stage resynced paths per step; index is native scene index prim add+remove notices per step "
             "(n/a on a build that does not publish them); dirtied is Hydra input dirties per step (prims, not locators). Points-only/step and points+extent/step are native "
             "dirties per step at exactly primvars/points and at points plus extent; other/step is every xform, topology or other "
             "dirty. The verdict is PASS when a translate drag sent only points dirties and no prim notices (feature builds only).", "",
             "| size | build | samples | timeouts | median ms | p95 ms | max ms | resyncs/step | index notices/step | dirtied/step | points-only/step | points+extent/step | other/step | points-only verdict | p95 feature/main |",
             "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|"]
    for size in sizes:
        main = pooled(cells.get((size, "main"), []))
        feature = pooled(cells.get((size, "feature"), []))
        word, ratio = verdict(main, feature)
        for build, cell in (("main", main), ("feature", feature)):
            if cell.get("state") != "ok":
                lines.append("| %s | %s | %s |  |  |  |  |  |  |  |  |  |  |  |  |" % (size, build, cell.get("state", "skipped")))
                continue
            lines.append("| %s | %s | %d | %d | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |" % (
                size, build, cell["samples"], cell["timeouts"], fmt(cell["median"]), fmt(cell["p95"]), fmt(cell["max"]),
                fmt(cell["resynced"], ".2f"), fmt(cell["index"], ".2f"), fmt(cell["dirtied"], ".2f"),
                fmt(cell["points_only"], ".2f"), fmt(cell["points_extent"], ".2f"), fmt(cell["dirty_other"], ".2f"),
                points_only_verdict(cell, size) if build == "feature" else "n/a",
                ("%.2fx %s" % (ratio, word)) if build == "feature" and ratio is not None else ""))
    lines += ["", "Wall time %.1f min." % (elapsed_s / 60.0)]
    renderers = sorted({c.get("renderer") for key in cells for c in [pooled(cells[key])] if c.get("renderer")})
    if renderers:
        lines.append("GL renderer: " + ", ".join(renderers))
    return "\n".join(lines)


def pooled(results):
    """One cell from the launches of every round: their samples pooled, their counters averaged."""
    done = [r for r in results if r is not None and "error" not in r]
    if not done:
        errors = [r for r in results if r is not None]
        return summarise(errors[0]) if errors else {"state": "skipped"}
    merged = {"drags": [d for r in done for d in r["drags"]], "renderer": done[0].get("renderer", ""),
              "first_frame_ms": done[0].get("first_frame_ms")}
    return summarise(merged)


def orchestrate(args):
    sizes = [s.strip() for s in args.sizes.split(",") if s.strip()]
    bad = [s for s in sizes if not valid_size(s)]
    if bad:
        print("unknown size(s): %s (box, scatter, or <N>m such as 1m, 5m, 2.5m)" % ", ".join(bad), file=sys.stderr)
        return 2
    for path in (args.main, args.feature):
        if not os.path.isfile(path):
            print("no such AppImage: " + path, file=sys.stderr)
            return 2
    if shutil.which("Xvfb") is None:
        print("Xvfb not found", file=sys.stderr)
        return 2

    per_launch = {s: launch_estimate_s(s, args.reps, args.steps) for s in sizes}
    estimate = sum(per_launch.values()) * 2 * args.rounds + 2 * 20
    print("estimated runtime %.0f min for %d launches (budget %d min); per launch: %s" % (
        estimate / 60.0, len(sizes) * 2 * args.rounds, args.budget_min,
        ", ".join("%s %.0fs" % (s, per_launch[s]) for s in sizes)), flush=True)
    if estimate > args.budget_min * 60:
        print("the estimate exceeds the budget; trailing launches will be skipped. Trim --sizes, --reps or --steps.", flush=True)

    out = os.path.abspath(args.out or os.path.join(REPO, "build", "bench", "geo-viewer-drag-" + time.strftime("%Y%m%d-%H%M%S")))
    os.makedirs(out, exist_ok=True)
    started = time.time()
    deadline = started + args.budget_min * 60
    work = tempfile.mkdtemp(prefix="geo-drag-")
    cells = {}
    try:
        runs = {}
        for build, path in (("main", args.main), ("feature", args.feature)):
            directory = os.path.join(work, build)
            os.makedirs(directory)
            print("extracting %s: %s" % (build, path), flush=True)
            runs[build] = extract(path, directory)
        for round_index in range(args.rounds):
            for index, size in enumerate(sizes):
                order = ("main", "feature") if (index + round_index) % 2 == 0 else ("feature", "main")
                for build in order:
                    remaining = deadline - time.time()
                    if remaining < per_launch[size] * 0.5:
                        print("[%s %s] skipped: %.0f s of budget left" % (size, build, remaining), flush=True)
                        cells.setdefault((size, build), []).append(None)
                        continue
                    timeout_s = max(60, min(remaining, per_launch[size] * 3))
                    tag = "%s-%s-round-%d" % (size, build, round_index)
                    print("[%s %s] launching (timeout %.0f s)" % (size, build, timeout_s), flush=True)
                    result = launch(runs[build], size, args, os.path.join(out, tag), os.path.join(work, "home-" + tag), timeout_s)
                    cells.setdefault((size, build), []).append(result)
                    cell = summarise(result)
                    print("[%s %s] %s p95 %s ms" % (size, build, cell["state"], fmt(cell.get("p95"))), flush=True)
                    shutil.rmtree(os.path.join(work, "home-" + tag), ignore_errors=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)

    text = report(sizes, cells, args, time.time() - started)
    with open(os.path.join(out, "report.md"), "w") as f:
        f.write(text + "\n")
    with open(os.path.join(out, "cells.json"), "w") as f:
        json.dump({"%s/%s" % key: value for key, value in cells.items()}, f)
    print()
    print(text)
    print("\nreport: " + os.path.join(out, "report.md"))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("main", help="the main branch's AppImage")
    parser.add_argument("feature", help="the Feature's AppImage")
    parser.add_argument("--sizes", default="box,1m,5m,scatter", help="comma list of box, <N>m, scatter")
    parser.add_argument("--reps", type=int, default=2, help="drags per launch")
    parser.add_argument("--steps", type=int, default=10, help="knob changes per drag")
    parser.add_argument("--rounds", type=int, default=1, help="repeats of the whole launch sequence")
    parser.add_argument("--budget-min", type=int, default=30, help="minutes after which launches are skipped")
    parser.add_argument("--step-timeout", type=int, default=120, help="seconds a step may take before it counts as a timeout")
    parser.add_argument("--out", help="output directory (default build/bench/geo-viewer-drag-<time>)")
    return orchestrate(parser.parse_args())


def natron_side():
    """Runs inside Natron: builds the graph of BENCH_GEO_SIZE and drags its knob."""
    sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))
    size = os.environ["BENCH_GEO_SIZE"]
    reps = int(os.environ["BENCH_GEO_REPS"])
    steps_per_drag = int(os.environ["BENCH_GEO_STEPS"])
    first_timeout = float(os.environ["BENCH_GEO_FIRST_TIMEOUT_S"])
    step_timeout = float(os.environ["BENCH_GEO_STEP_TIMEOUT_S"])
    warmup = WARMUP_STEPS
    cube = 2
    grid = 1
    scatter_base = 100000
    scatter_stride = 20000
    translate_stride = 0.05

    import traceback

    try:
        from PySide6.QtCore import QCoreApplication
        from PySide6.QtGui import QOffscreenSurface, QOpenGLContext
        from PySide6.QtWidgets import QApplication, QWidget
        from guitest import OUT, check, finish, plugin_problem, report as note, require, run

        def make(plugin_id, x, y):
            node = app.createNode(plugin_id)
            require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
            node.setPosition(x, y)
            return node

        side = grid_side(size)
        source = make("GeoPrimitive", 0, 0)
        if side is not None:
            source.getParam("type").setValue(grid)
            source.getParam("gridRows").setValue(side)
            source.getParam("gridColumns").setValue(side)
            source.getParam("gridSize").set(10., 10.)
        else:
            source.getParam("type").setValue(cube)
        if size == "scatter":
            edited = make("GeoScatter", 0, 120)
            # Builds before and after the GeoScatter knob rename are benched against each other.
            mode = edited.getParam("generate") or edited.getParam("generateBy")
            mode.setValue(0)
            relax = edited.getParam("relaxPoints")
            if relax is not None:
                relax.setValue(False)
            knob = edited.getParam("totalCount") or edited.getParam("count")
            knob.setValue(scatter_base)

            def apply(k):
                knob.setValue(scatter_base + k * scatter_stride)

            def reset():
                knob.setValue(scatter_base)
        else:
            edited = make("GeoTransform", 0, 120)
            knob = edited.getParam("translate")
            knob.set(0., 0., 0.)

            def apply(k):
                knob.set(k * translate_stride, k * translate_stride * 0.5, 0.)

            def reset():
                knob.set(0., 0., 0.)
        require(edited.connectInput(0, source), "connect the source into the edited node")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 300)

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

        def requests():
            return int(prop("natronSceneSyncRequests", 0) or 0)

        def caught_up():
            v = view()
            return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                    and not v.property("natronSceneError") and not v.property("natronSceneOutOfDate")
                    and not v.property("natronSceneComposing"))

        def counters():
            stats = prop("natronSceneDrawStats", {}) or {}
            index_added = prop("natronGeoIndexAdded")
            index_removed = prop("natronGeoIndexRemoved")
            dirtied = prop("natronGeoIndexDirtied")
            classes = ("dirtyPoints", "dirtyPointsExtent", "dirtyXform", "dirtyTopology", "dirtyOther")
            dirty = {k: (int(dirtied[i]) if dirtied is not None and len(dirtied) == len(classes) else None)
                     for i, k in enumerate(classes)}
            return dict(dirty, **{"resyncedPaths": stats.get("resyncedPaths"), "stageNotices": stats.get("stageNotices"),
                    "inputDirtied": stats.get("inputDirtied"),
                    "indexAdded": None if index_added is None else int(index_added),
                    "indexRemoved": None if index_removed is None else int(index_removed)})

        def delta(after, before):
            return {k: (None if after[k] is None or before[k] is None else int(after[k]) - int(before[k])) for k in after}

        def pump():
            QCoreApplication.processEvents()
            time.sleep(0.001)

        def timed_step(k):
            """Milliseconds from the knob change to the frame showing it, or None on timeout."""
            base_requests = requests()
            base_presented = presented()
            started = time.perf_counter()
            apply(k)
            deadline = started + step_timeout
            seen_presented = None
            while time.perf_counter() < deadline:
                pump()
                if seen_presented is None:
                    if requests() > base_requests:
                        seen_presented = base_presented
                    else:
                        continue
                if caught_up() and presented() > seen_presented:
                    return (time.perf_counter() - started) * 1000.0
            return None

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
            started = time.time()
            baseline = presented()
            require(viewer.connectInput(0, edited), "connect the Viewer to the edited node")
            ok = yield ("until", lambda: caught_up() and presented() > baseline, first_timeout)
            first_frame_ms = round((time.time() - started) * 1000.0, 1)
            require(ok, "the geometry viewer shows %s (%r)" % (size, prop("natronSceneError")))
            yield ("sleep", 1500)
            drags = []
            for rep in range(reps + 1):
                reset()
                ok = yield ("until", caught_up, step_timeout)
                yield ("sleep", 700)
                before = counters()
                latencies = []
                for k in range(1, (warmup if rep == 0 else steps_per_drag) + 1):
                    latency = timed_step(k)
                    if rep == 0:
                        continue
                    latencies.append(None if latency is None else round(latency, 2))
                    if latency is not None:
                        yield ("sleep", 20)
                    else:
                        yield ("until", caught_up, step_timeout)
                if rep == 0:
                    continue
                drags.append({"latency_ms": latencies, "counters": delta(counters(), before)})
            record = {"size": size, "first_frame_ms": first_frame_ms, "renderer": gl_renderer(), "drags": drags}
            with open(os.path.join(OUT, RESULT_NAME), "w") as f:
                json.dump(record, f)
            note("RESULT " + json.dumps(record))
            check(any(s is not None for d in drags for s in d["latency_ms"]), "at least one step reached the screen")

        run(steps())
    except Exception:
        try:
            from guitest import check, finish

            check(False, "setup error: " + traceback.format_exc())
            finish()
        except ImportError:
            traceback.print_exc()
            os._exit(1)


if os.environ.get("BENCH_GEO_SIZE"):
    natron_side()
elif __name__ == "__main__":
    sys.exit(main())
