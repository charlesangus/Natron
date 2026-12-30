# A focus rack through ZDefocus: point highlights over a depth ramp, its focalPlane keyed across the
# frames. With --lens traced the lens is the Double-Gauss 50mm with lensColour on, so every frame
# traces a new lens table; with --lens thin it is the thin-lens disc, which every build with
# ZDefocus's Lens mode has and which bakes no table. Reports each frame's render time and the table
# bake time LensTableCache logs, whether the bake ran on the GPU, and the frames per second. No
# thresholds.
#
# Run it with python3; it launches NatronRenderer (or an AppImage) on itself:
#
#   python3 tools/bench/zdefocus_focus_rack.py --natron <NatronRenderer or .AppImage> [--cpu]
#       [--preset rack|4k-zero-alpha] [--lens thin|traced] [--frames N] [--quality high|draft] [--threads N]
#       [--budget-s S] [--label NAME] [--out-dir build/bench/zdefocus-focus-rack]
#
#   --cpu       launches with NATRON_GPU=off: the CPU fallback for the bake and the render
#   --threads   passed as --setting noRenderThreads=N (default: Natron's own)
#   --preset    rack (default): 2K, Max Size 96, 48 frames. 4k-zero-alpha: UHD 4K, Max Size 256, the
#               left 40% of the plate at depth 0 (alpha 0) behind the depth ramp, 6 frames, a 360 s
#               budget. A zero-alpha background renders at full-size kernels on black pixels, which
#               is the slow case this preset exists to time.
#   --lens      thin: the thin-lens disc, no traced lens; runs on any build. traced: the Double-Gauss
#               50mm with lensColour on; needs a build with the traced lens, and a build without it
#               stops with an error naming the missing parameter. Default: the preset's (rack traced,
#               4k-zero-alpha thin, so main and a branch time the same algorithm)
#   --budget-s  stop starting new frames once this many seconds have passed (0 = no budget)
#   --label     recorded in the results (default: the --natron file name)
#
# Comparing two builds is two runs per build, one per mode, with one --out-dir each, in one sitting
# on one host (the 4k-zero-alpha preset is about 6 minutes per run, 25 minutes for all four). That
# preset defaults to --lens thin, which main's AppImage runs too:
#
#   for b in main branch; do for m in "" --cpu; do
#     python3 tools/bench/zdefocus_focus_rack.py --natron <AppImage of $b> $m --preset 4k-zero-alpha \
#         --label $b --out-dir build/bench/zd4k-$b${m:+-cpu}
#   done; done
#
# To time the traced path, run the branch alone with --lens traced:
#
#   python3 tools/bench/zdefocus_focus_rack.py --natron <AppImage of branch> --preset 4k-zero-alpha \
#       --lens traced --label branch-traced --out-dir build/bench/zd4k-branch-traced
#
# Results land in <out-dir>/results.jsonl (one line per frame and one summary line), the bake log
# in <out-dir>/lens-table.log, ZDefocus's per-render counts and times in <out-dir>/zdefocus-stats.log
# and the renderer's output in <out-dir>/renderer.log. The AppImage
# runs with --appimage-extract-and-run (the host has no FUSE) and LD_LIBRARY_PATH removed, since a
# host Qt on that path shadows the one inside.
#
# Inside NatronRenderer it reads:
#   BENCH_PRESET      rack or 4k-zero-alpha (default rack)
#   BENCH_LENS        thin or traced (default: the preset's)
#   BENCH_FRAMES      frames in the rack (default: the preset's)
#   BENCH_BUDGET_S    no new frame starts after this many seconds (default: the preset's)
#   BENCH_LABEL       recorded in the results only
#   BENCH_QUALITY     lensQuality, high or draft (default high)
#   BENCH_GPU         recorded in the results only ("on", "off")
#   BENCH_RENDER_DIR  absolute existing directory for the EXRs, each removed after its frame
#   BENCH_OUT         JSON-lines file the results are appended to (default none)
#   NATRON_LENS_TABLE_LOG  the file LensTableCache appends one line per table bake to
#   NATRON_ZDEFOCUS_STATS  the file ZDefocus appends one line per render to: "zdefocus device=cpu"
#                          or "device=gpu" then key=value fields (slices, kernels, runs, build and
#                          gather times, and on the GPU the reason for any fallback to the CPU)

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time

try:
    import NatronEngine  # noqa: F401

    IN_NATRON = True
except ImportError:
    IN_NATRON = False

# Per preset: the output format and its size, Max Size, whether the plate's left part has alpha 0
# (the depth), the default frames, the default time budget in seconds and the default lens.
PRESETS = {
    "rack": {"format": "2K_DCP", "width": 2048, "height": 1080, "max_size": 96.0, "zero_alpha": False,
             "frames": 48, "budget_s": 0, "lens": "traced"},
    "4k-zero-alpha": {"format": "UHD_4K", "width": 3840, "height": 2160, "max_size": 256.0,
                      "zero_alpha": True, "frames": 6, "budget_s": 360, "lens": "thin"},
}
ZERO_ALPHA_FRACTION = 0.4
LENS = "Classic Designs/dgauss50"
FOCAL_LENGTH = 50.0
F_STOP = 2.0
FILM_BACK = 24.89
# Metres. The rack pulls the focus from the nearest highlights to beyond the farthest.
DEPTH_NEAR = 1.0
DEPTH_FAR = 12.0
FOCUS_START = 0.8
FOCUS_END = 15.0
LIGHTS_X = 24
LIGHTS_Y = 13
LIGHT_WIDTH = 3.0
LIGHT_VALUE = 20.0

BAKE_LINE = re.compile(r"build_ms=([0-9.eE+-]+) device=(\d) ok=(\d) cancelled=(\d)")


def log(msg):
    print("[zdefocus-focus-rack] " + msg)
    sys.stdout.flush()


# ---- launcher ----------------------------------------------------------------------------


def launch():
    parser = argparse.ArgumentParser(
        description="Times a focus rack through ZDefocus, with a thin or a traced lens. To compare two builds, run it "
                    "once per build and mode with the same --preset and a separate --out-dir each "
                    "(and --cpu for the CPU runs); see the header of this file for the loop.")
    parser.add_argument("--natron", required=True, help="NatronRenderer, or a Natron AppImage")
    parser.add_argument("--cpu", action="store_true", help="launch with NATRON_GPU=off")
    parser.add_argument("--preset", choices=sorted(PRESETS), default="rack")
    parser.add_argument("--lens", choices=("thin", "traced"), default="", help="unset takes the preset's")
    parser.add_argument("--frames", type=int, default=0, help="0 takes the preset's")
    parser.add_argument("--budget-s", type=int, default=-1, help="0 for none; unset takes the preset's")
    parser.add_argument("--label", default="")
    parser.add_argument("--quality", choices=("high", "draft"), default="high")
    parser.add_argument("--threads", type=int, default=0, help="noRenderThreads; 0 leaves Natron's own")
    parser.add_argument("--out-dir", default="")
    args = parser.parse_args()

    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    out = os.path.abspath(args.out_dir or os.path.join(repo, "build", "bench", "zdefocus-focus-rack"))
    render_dir = os.path.join(out, "render")
    os.makedirs(render_dir, exist_ok=True)
    bake_log = os.path.join(out, "lens-table.log")
    stats_log = os.path.join(out, "zdefocus-stats.log")
    results = os.path.join(out, "results.jsonl")
    for path in (bake_log, stats_log, results):
        open(path, "w").close()

    natron = os.path.abspath(args.natron)
    preset = PRESETS[args.preset]
    frames = args.frames if args.frames > 0 else preset["frames"]
    budget = args.budget_s if args.budget_s >= 0 else preset["budget_s"]
    env = dict(os.environ)
    env.update({
        "BENCH_PRESET": args.preset,
        "BENCH_LENS": args.lens or preset["lens"],
        "BENCH_BUDGET_S": str(budget),
        "BENCH_LABEL": args.label or os.path.basename(natron),
        "BENCH_FRAMES": str(frames),
        "BENCH_QUALITY": args.quality,
        "BENCH_GPU": "off" if args.cpu else "on",
        "BENCH_RENDER_DIR": render_dir,
        "BENCH_OUT": results,
        "NATRON_LENS_TABLE_LOG": bake_log,
        "NATRON_ZDEFOCUS_STATS": stats_log,
        # The disk tier outlives the process, so a CPU run after a GPU run of the same scene would
        # otherwise restore the GPU run's frames instead of rendering them. The RAM cache dies with
        # the process and every frame of a run has its own focal plane, so it never serves one.
        "NATRON_CACHE_DISK_TIER": "off",
    })
    if args.cpu:
        env["NATRON_GPU"] = "off"
    cmd = [natron]
    if natron.endswith(".AppImage"):
        env.pop("LD_LIBRARY_PATH", None)
        cmd.append("--appimage-extract-and-run")
    if args.threads > 0:
        cmd += ["--setting", "noRenderThreads=%d" % args.threads]
    cmd += ["-b", os.path.abspath(__file__)]
    if not env.get("DISPLAY") and natron.endswith(".AppImage") and shutil.which("xvfb-run"):
        cmd = ["xvfb-run", "--auto-servernum"] + cmd
    log("running %s" % " ".join(cmd))
    with open(os.path.join(out, "renderer.log"), "w") as renderer_log:
        code = subprocess.call(cmd, cwd=repo, env=env, stdout=renderer_log, stderr=subprocess.STDOUT)
    with open(results) as f:
        lines = [json.loads(line) for line in f if line.strip()]
    for row in lines:
        if row.get("frame") is not None:
            log("frame %3d  focus %7.3f m  render %8.1f ms  bake %8.1f ms (%d bakes, gpu %s)" %
                (row["frame"], row["focus_m"], row["render_ms"], row["bake_ms"], row["bakes"], row["bake_gpu"]))
        else:
            log("summary: %s" % json.dumps(row))
    if code != 0:
        with open(os.path.join(out, "renderer.log")) as f:
            for line in f:
                if line.startswith("[zdefocus-focus-rack] error"):
                    print(line.rstrip())
        log("the renderer exited with %d; see %s" % (code, os.path.join(out, "renderer.log")))
    return code


# ---- inside NatronRenderer -----------------------------------------------------------------


class MissingParam(RuntimeError):
    pass


def param(node, name):
    p = node.getParam(name)
    if p is None:
        raise MissingParam("%s has no parameter %s; this build predates what the script sets (--lens traced "
                           "needs the traced lens, and only the thin lens runs on main)" % (node.getPluginID(), name))
    return p


def create(plugin_id):
    node = app.createNode(plugin_id)
    if node is None:
        raise RuntimeError("cannot create " + plugin_id)
    return node


def line_checker(box_w, box_h):
    checker = create("CheckerBoard")
    param(checker, "boxSize").set(box_w, box_h)
    for k in range(4):
        param(checker, "color%d" % k).set(0.0, 0.0, 0.0, 1.0)
    param(checker, "lineColor").set(LIGHT_VALUE, LIGHT_VALUE, LIGHT_VALUE, 1.0)
    param(checker, "lineWidth").set(LIGHT_WIDTH)
    param(checker, "centerlineWidth").set(0.0)
    return checker


def make_plate(width, height, zero_alpha):
    """Point highlights where a row line crosses a column line, with the depth ramp in the alpha.
    With zero_alpha, the left ZERO_ALPHA_FRACTION of the ramp is multiplied by a step to 0, so that
    those pixels have depth 0 and alpha 0."""
    box_w, box_h = float(width) / LIGHTS_X, float(height) / LIGHTS_Y
    rows = line_checker(4.0 * width, box_h)
    columns = line_checker(box_w, 4.0 * height)
    lights = create("Merge")
    param(lights, "operation").set("multiply")
    lights.connectInput(0, columns)
    lights.connectInput(1, rows)
    ramp = create("Ramp")
    param(ramp, "point0").set(0.0, 0.0)
    param(ramp, "point1").set(float(width), float(height))
    param(ramp, "color0").set(DEPTH_NEAR, DEPTH_NEAR, DEPTH_NEAR, 1.0)
    param(ramp, "color1").set(DEPTH_FAR, DEPTH_FAR, DEPTH_FAR, 1.0)
    if zero_alpha:
        edge = ZERO_ALPHA_FRACTION * width
        step = create("Ramp")
        param(step, "point0").set(edge, 0.0)
        param(step, "point1").set(edge + 1.0, 0.0)
        param(step, "color0").set(0.0, 0.0, 0.0, 0.0)
        param(step, "color1").set(1.0, 1.0, 1.0, 1.0)
        gated = create("Merge")
        param(gated, "operation").set("multiply")
        gated.connectInput(0, ramp)
        gated.connectInput(1, step)
        ramp = gated
    plate = create("ShuffleCopy")
    # in2 reads input 0, the main input; in1 reads input 1.
    plate.connectInput(0, lights)
    plate.connectInput(1, ramp)
    mapping = param(plate, "mapping")
    for c in range(3):
        mapping.connect("in2.#%d" % c, "out1.#%d" % c)
    mapping.connect("in1.#0", "out1.#3")
    param(plate, "bbox").set("2")
    return plate


def bake_lines(path, offset):
    """The bake log's lines past offset, and the new offset."""
    if not path or not os.path.isfile(path):
        return [], offset
    with open(path) as f:
        f.seek(offset)
        text = f.read()
        return [line for line in text.splitlines() if line.strip()], f.tell()


def zdefocus_stats(lines):
    """The ZDefocus stats lines of one frame summed: counts and times add, maxima take the largest,
    the GPU's fallbacks are listed by reason, and its per-phase device times (gpu_<phase>_ms) add."""
    total = {"renders": 0, "devices": [], "fallbacks": []}
    counted = ("kernels", "runs", "sampled", "fft_slices", "fft_cells", "fft_blocks", "fft_builds", "fft_pieces")
    added = ("build_cpu_ms", "gather_cpu_ms", "wall_ms", "build_ms", "record_ms", "fft_ms")
    largest = ("slices", "used", "max_kernel_runs", "max_slice_runs", "estimate_bytes", "limit_bytes", "threads",
               "fft_bytes", "fft_block_bytes", "work_estimate_bytes", "scratch_bytes", "scratch_estimate_bytes")

    def number(text, kind):
        try:
            return kind(text)
        except ValueError:
            return None

    for line in lines:
        words = line.split()
        # A recording's device timestamps arrive once its frame has run, on a line of their own.
        if len(words) >= 2 and words[0] == "zdefocus" and words[1] == "gpu-time":
            for f in words[2:]:
                key, _, text = f.partition("=")
                value = number(text, float) if key.startswith("gpu_") and key.endswith("_ms") else None
                if value is not None:
                    total[key] = round(total.get(key, 0) + value, 3)
            continue
        # Only a render's summary line starts with its device; the GPU recorder's per-batch and
        # per-phase lines (gpu-batch, gpu-phase) carry fields such as kernels=box*1,... too.
        if len(words) < 2 or words[0] != "zdefocus" or not words[1].startswith("device="):
            continue
        fields = dict(f.split("=", 1) for f in words[1:] if "=" in f)
        total["renders"] += 1
        device = fields.get("device", "?")
        if device not in total["devices"]:
            total["devices"].append(device)
        if fields.get("fallback", "none") != "none":
            total["fallbacks"].append(fields["fallback"])
        if fields.get("cancelled") == "1":
            total["fallbacks"].append("cpu-cancelled")
        if "lens" in fields:
            total["lens"] = fields["lens"]
        for key in counted:
            value = number(fields.get(key, ""), int)
            if value is not None:
                total[key] = total.get(key, 0) + value
        for key in added:
            value = number(fields.get(key, ""), float)
            if value is not None:
                total[key] = round(total.get(key, 0) + value, 3)
        for key in largest:
            value = number(fields.get(key, ""), int)
            if value is not None:
                total[key] = max(total.get(key, 0), value)
    return total


def bench():
    preset_name = os.environ.get("BENCH_PRESET", "rack")
    preset = PRESETS[preset_name]
    width, height = preset["width"], preset["height"]
    frames = int(os.environ.get("BENCH_FRAMES", str(preset["frames"])))
    budget_s = float(os.environ.get("BENCH_BUDGET_S", str(preset["budget_s"])))
    label = os.environ.get("BENCH_LABEL", "")
    quality = os.environ.get("BENCH_QUALITY", "high")
    lens_kind = os.environ.get("BENCH_LENS", preset["lens"])
    if lens_kind not in ("thin", "traced"):
        raise RuntimeError("BENCH_LENS must be thin or traced, got %r" % lens_kind)
    gpu = os.environ.get("BENCH_GPU", "")
    render_dir = os.environ.get("BENCH_RENDER_DIR", "")
    out = os.environ.get("BENCH_OUT", "")
    bake_log = os.environ.get("NATRON_LENS_TABLE_LOG", "")
    stats_log = os.environ.get("NATRON_ZDEFOCUS_STATS", "")
    if not os.path.isabs(render_dir) or not os.path.isdir(render_dir):
        raise RuntimeError("BENCH_RENDER_DIR must be an absolute existing directory, got %r" % render_dir)
    if not bake_log:
        log("NATRON_LENS_TABLE_LOG is not set: no bake times")
    if not stats_log or stats_log == "1":
        log("NATRON_ZDEFOCUS_STATS is not a file: no ZDefocus stats in the results")
        stats_log = ""

    def result(**fields):
        fields.update({"preset": preset_name, "label": label, "frames": frames, "quality": quality,
                       "gpu": gpu, "lens": LENS if lens_kind == "traced" else "thin", "width": width, "height": height,
                       "max_size": preset["max_size"], "budget_s": budget_s})
        if out:
            with open(out, "a") as f:
                f.write(json.dumps(fields) + "\n")

    fmt = app.getProjectParam("outputFormat")
    fmt.set(preset["format"])
    if fmt.getOption(fmt.get()) != preset["format"]:
        raise RuntimeError("output format is %s after setting %s" % (fmt.getOption(fmt.get()), preset["format"]))
    app.getProjectParam("frameRange").set(1, frames)

    zd = create("ZDefocus")
    zd.connectInput(0, make_plate(width, height, preset["zero_alpha"]))
    param(zd, "depth").set("rgba.A")
    param(zd, "depthUnits").set("distance")
    param(zd, "mode").set("lens")
    param(zd, "sceneUnit").set("metres")
    param(zd, "focalLength").set(FOCAL_LENGTH)
    param(zd, "fStop").set(F_STOP)
    param(zd, "filmBackWidth").set(FILM_BACK)
    param(zd, "maxSize").set(preset["max_size"])
    if lens_kind == "traced":
        param(zd, "lensModel").set("database")
        param(zd, "lens").set(LENS)
        param(zd, "lensColour").set(True)
        param(zd, "lensQuality").set(quality)
    focal = param(zd, "focalPlane")
    focal.setValueAtTime(FOCUS_START, 1)
    focal.setValueAtTime(FOCUS_END, frames)

    writer = app.createWriter(os.path.join(render_dir, "zdefocus_focus_rack_####.exr"))
    writer.connectInput(0, zd)
    param(writer, "colorspace").set(param(writer, "ocioWorkingSpace").get())
    compression = writer.getParam("compression")
    if compression is not None:
        compression.set("none")

    offset = 0
    stats_offset = 0
    renders, bakes_total = [], []
    any_gpu = False
    started = time.time()
    done = 0
    for frame in range(1, frames + 1):
        if budget_s > 0 and time.time() - started > budget_s:
            log("budget of %.0f s spent after %d frames" % (budget_s, done))
            break
        t0 = time.time()
        app.render(writer, frame, frame)
        render_ms = 1000.0 * (time.time() - t0)
        path = os.path.join(render_dir, "zdefocus_focus_rack_%04d.exr" % frame)
        if os.path.isfile(path):
            os.remove(path)
        lines, offset = bake_lines(bake_log, offset)
        bake_ms, on_gpu, failed = 0.0, False, 0
        for line in lines:
            m = BAKE_LINE.search(line)
            if not m:
                continue
            bake_ms += float(m.group(1))
            on_gpu = on_gpu or m.group(2) == "1"
            failed += 0 if m.group(3) == "1" else 1
        stat_lines, stats_offset = bake_lines(stats_log, stats_offset)
        stats = zdefocus_stats(stat_lines)
        any_gpu = any_gpu or on_gpu
        done += 1
        renders.append(render_ms)
        bakes_total.append(bake_ms)
        log("frame %d focus %.3f m render %.1f ms bake %.1f ms (%d bakes, gpu %s)" %
            (frame, focal.getValueAtTime(frame), render_ms, bake_ms, len(lines), on_gpu))
        if stats["renders"]:
            log("frame %d zdefocus: %s" % (frame, " ".join("%s=%s" % (k, ",".join(v) if isinstance(v, list) else v)
                                                           for k, v in sorted(stats.items()))))
        result(frame=frame, focus_m=round(focal.getValueAtTime(frame), 6), render_ms=round(render_ms, 3),
               bake_ms=round(bake_ms, 3), bakes=len(lines), bake_gpu=on_gpu, bake_failures=failed, zdefocus=stats)
    elapsed = time.time() - started
    fps = done / elapsed if elapsed > 0 else 0.0
    ordered = sorted(bakes_total)
    median_bake = ordered[len(ordered) // 2] if ordered else 0.0
    log("%d of %d frames in %.2f s: %.3f fps; median bake %.1f ms; bakes on the GPU: %s" %
        (done, frames, elapsed, fps, median_bake, any_gpu))
    result(summary=True, frames_done=done, elapsed_s=round(elapsed, 4), fps=round(fps, 4), median_bake_ms=round(median_bake, 3),
           median_render_ms=round(sorted(renders)[len(renders) // 2], 3), bake_gpu=any_gpu)


if IN_NATRON:
    try:
        bench()
    except MissingParam as e:
        log("error: %s" % e)
        sys.exit(1)
elif __name__ == "__main__":
    sys.exit(launch())
