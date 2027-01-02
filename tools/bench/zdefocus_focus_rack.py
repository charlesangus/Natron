# A focus rack through ZDefocus: point highlights over a depth ramp, its focalPlane keyed across the
# frames. With a traced lens (the Double-Gauss 50mm with lensColour on unless --lens names another)
# every frame traces a new lens table; with --lens thin it is the thin-lens disc, which every build
# with ZDefocus's Lens mode has and which bakes no table. Reports each frame's render time and the
# table bake time LensTableCache logs, whether each bake ran on the device or the CPU, and the
# frames per second. No thresholds.
#
# Run it with python3; it launches NatronRenderer (or an AppImage) on itself:
#
#   python3 tools/bench/zdefocus_focus_rack.py --natron <NatronRenderer or .AppImage> [--cpu]
#       [--preset rack|4k-zero-alpha] [--lens thin|traced|<catalogue id>] [--frames N] [--quality high|draft]
#       [--threads N] [--label NAME] [--out-dir build/bench/zdefocus-focus-rack]
#       [--focal-length 50] [--f-stop 2] [--film-back 24.89] [--colour on|off] [--bake-limit-s 0]
#       [--warmup 0] [--time-limit-s S] [--pause-s 0]
#
#   --cpu       launches with NATRON_GPU=off: no GPU context, so the bake and the render run on the CPU
#   --threads   passed as --setting noRenderThreads=N (default: Natron's own)
#   --preset    rack (default): the rack320x180 format, Max Size 96, 48 frames. 4k-zero-alpha: UHD 4K,
#               Max Size 256, the left 40% of the plate at depth 0 (alpha 0) behind the depth ramp, 6
#               frames, a 360 s time limit. A zero-alpha background renders at full-size kernels on
#               black pixels, which is the slow case this preset exists to time.
#   --lens      thin: the thin-lens disc, no traced lens; runs on any build. traced: the Double-Gauss
#               50mm. Anything else is a catalogue lens id, traced; the run stops with an error when the
#               build has no such lens, and a build without the traced lens stops with an error naming
#               the missing parameter. Default: the preset's (rack traced, 4k-zero-alpha thin, so main
#               and a branch time the same algorithm)
#   --colour    lensColour; off traces green only
#   --bake-limit-s  stops the rack after the second frame once a frame's bakes took longer than this
#               many seconds (default 0: never); warm-up steps are exempt
#   --warmup    steps rendered first at their own focus distances and left out of every statistic: a build
#               whose lens kernels compile in the background bakes its first tables on the CPU
#   --time-limit-s  stops after the step that ends past this many seconds (0: never; default: the
#               preset's), so the summary is still written when a caller's timeout is near. --budget-s
#               is the same option
#   --pause-s   sleeps this many seconds before every step but the first, so the device idles between
#               bakes as it does in a user's session; the pauses are left out of the fps
#   --label     recorded in the results (default: the --natron file name)
#
# A bake is a device bake when its log line says device=1 and a CPU bake when it says device=0. A step is a
# device step when all its bakes ran on the device, a CPU step when none did, and a mixed step otherwise.
# The summary's median bake is over the counted device steps when there are any and over the counted CPU
# steps otherwise; it never mixes them, and it is null when no counted step is either. Stage fields come
# from the log line as they are, so a build whose line has none shows no stage times. The fields in
# PART_FIELDS are parts of a stage the line already counts, so they are kept out of the stages and
# reported as medians of their own.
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
#   BENCH_LENS        thin, traced or a catalogue lens id (default: the preset's)
#   BENCH_FRAMES      frames in the rack (default: the preset's)
#   BENCH_TIME_LIMIT_S  the --time-limit-s option (default: the preset's)
#   BENCH_LABEL       recorded in the results only
#   BENCH_QUALITY     lensQuality, high or draft (default high)
#   BENCH_GPU         recorded in the results only ("on", "off")
#   BENCH_FOCAL_LENGTH, BENCH_F_STOP, BENCH_FILM_BACK, BENCH_COLOUR (on, off),
#   BENCH_BAKE_LIMIT_S, BENCH_WARMUP    the matching options
#   BENCH_RENDER_DIR  absolute existing directory for the EXRs, each removed after its frame
#   BENCH_PAUSE_S     seconds slept before every step but the first (default 0)
#   BENCH_FORMAT      project format: rack320x180 (added to the project here), HD_720, 2K_DCP, PC_Video or
#                     UHD_4K (default: the preset's). The lens table depends on the film back and the format's
#                     aspect only, and 320x180 has HD_720's aspect exactly, so it bakes the same tables as
#                     HD_720 with far cheaper frames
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

FORMAT_SIZES = {"rack320x180": (320, 180), "2K_DCP": (2048, 1080), "HD_720": (1280, 720), "PC_Video": (640, 480),
                "UHD_4K": (3840, 2160)}
# Per preset: the default output format, Max Size, whether the plate's left part has alpha 0 (the
# depth), the default frames, the default time limit in seconds and the default lens.
PRESETS = {
    "rack": {"format": "rack320x180", "max_size": 96.0, "zero_alpha": False, "frames": 48, "time_limit_s": 0,
             "lens": "traced"},
    "4k-zero-alpha": {"format": "UHD_4K", "max_size": 256.0, "zero_alpha": True, "frames": 6,
                      "time_limit_s": 360, "lens": "thin"},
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

FIELD = re.compile(r"\b([A-Za-z_]+)=(\S+)")
STAGES = ("focus", "search", "tracer", "fit", "mesh", "extend", "reach", "other")
# Focus distances in metres of the warm-up steps, none of them on a counted step's ramp.
WARMUP_FOCUS = (2.5, 7.0, 12.5, 4.0, 9.0, 13.5)
PART_FIELDS = ("submits", "batch_work", "new_allocs", "acquire_ms", "pack_ms", "upload_ms", "record_ms", "wait_ms",
               "download_ms", "unpack_ms", "gpu_trace_ms", "gpu_outline_ms", "gpu_aim_ms", "gpu_sweep_ms",
               "gpu_finish_ms", "remade_norays", "remade_nobase", "remade_sliver")
STAGE_NOTE = ("stage times are wall milliseconds as the build's bake line reports them and add up to the bake; "
              "a build that moves work to the device may book it all under one stage")


def parse_bake_line(line):
    """The fields of one bake log line, or None: ms, device, ok, cancelled, the stage times by name and the PART_FIELDS."""
    if not line.lstrip().startswith("lens-table"):
        return None
    fields = dict(FIELD.findall(line))
    try:
        ms = float(fields["build_ms"])
    except (KeyError, ValueError):
        return None
    stages = {}
    parts = {}
    for name in PART_FIELDS:
        try:
            parts[name] = float(fields[name])
        except (KeyError, ValueError):
            pass
    for name, value in fields.items():
        if name.endswith("_ms") and name != "build_ms" and name not in PART_FIELDS:
            try:
                stages[name[:-3]] = float(value)
            except ValueError:
                pass
    return {"ms": ms, "device": fields.get("device") == "1", "ok": fields.get("ok", "1") == "1",
            "cancelled": fields.get("cancelled") == "1", "stages": stages, "parts": parts}


def step_kind(bakes):
    """device, cpu or mixed by where the step's finished bakes ran; none when it had no bake."""
    done = [b for b in bakes if not b["cancelled"]]
    if not done:
        return "none"
    on = sum(1 for b in done if b["device"])
    return "device" if on == len(done) else ("cpu" if on == 0 else "mixed")


def median(values):
    ordered = sorted(values)
    return ordered[len(ordered) // 2] if ordered else 0.0


def summarise(steps):
    """The rack's statistics from its steps, each a dict with warmup, kind, focus_m, bake_ms, stage_ms, part_ms, bake_list and
    end_s (seconds from the rack's start to the end of the step)."""
    counted = [s for s in steps if not s["warmup"]]
    if any(s["kind"] == "device" for s in counted):
        basis = "device"
    elif any(s["kind"] == "cpu" for s in counted):
        basis = "cpu"
    else:
        basis = "none"
    chosen = [s for s in counted if s["kind"] == basis]
    stage_median = {}
    staged = [s["stage_ms"] for s in chosen if s["stage_ms"]]
    for name in sorted({k for f in staged for k in f}, key=lambda k: (STAGES.index(k) if k in STAGES else len(STAGES), k)):
        stage_median[name] = round(median([f.get(name, 0.0) for f in staged]), 3)
    part_median = {}
    parted = [s["part_ms"] for s in chosen if s["part_ms"]]
    for name in PART_FIELDS:
        if any(name in f for f in parted):
            part_median[name] = round(median([f.get(name, 0.0) for f in parted]), 3)
    first_device = next((i for i, s in enumerate(steps) if any(b["device"] for b in s["bake_list"])), None)
    leading = []
    if first_device is not None:
        for s in steps[:first_device + 1]:
            leading += [round(b["ms"], 1) for b in s["bake_list"] if not b["device"] and not b["cancelled"]]
    return {
        "median_basis": basis,
        "median_bake_ms": round(median([s["bake_ms"] for s in chosen]), 3) if chosen else None,
        "steps_device": sum(1 for s in counted if s["kind"] == "device"),
        "steps_cpu": sum(1 for s in counted if s["kind"] == "cpu"),
        "steps_mixed": sum(1 for s in counted if s["kind"] == "mixed"),
        "steps_no_bake": sum(1 for s in counted if s["kind"] == "none"),
        "median_render_ms": round(median([s["render_ms"] for s in counted]), 3),
        "counted_focus_m": [round(s["focus_m"], 6) for s in counted],
        "stage_median_ms": stage_median,
        "part_median": part_median,
        "first_cpu_bakes_ms": leading,
        "first_device_step": None if first_device is None else first_device + 1,
        "first_device_end_s": None if first_device is None else round(steps[first_device]["end_s"], 1),
    }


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
    parser.add_argument("--lens", default="", help="thin, traced or a catalogue lens id; unset takes the preset's")
    parser.add_argument("--frames", type=int, default=0, help="0 takes the preset's")
    parser.add_argument("--label", default="")
    parser.add_argument("--quality", choices=("high", "draft"), default="high")
    parser.add_argument("--threads", type=int, default=0, help="noRenderThreads; 0 leaves Natron's own")
    parser.add_argument("--out-dir", default="")
    parser.add_argument("--focal-length", type=float, default=FOCAL_LENGTH, help="mm")
    parser.add_argument("--f-stop", type=float, default=F_STOP)
    parser.add_argument("--film-back", type=float, default=FILM_BACK, help="film back width, mm")
    parser.add_argument("--colour", choices=("on", "off"), default="on", help="lensColour")
    parser.add_argument("--bake-limit-s", type=float, default=0.0,
                        help="stop after the second frame once a frame's bakes exceed this many seconds; 0 never")
    parser.add_argument("--warmup", type=int, default=0, help="uncounted steps rendered first")
    parser.add_argument("--pause-s", type=float, default=0.0, help="sleep before every step but the first")
    parser.add_argument("--time-limit-s", "--budget-s", dest="time_limit_s", type=float, default=-1.0,
                        help="stop after the step that ends past this many seconds; 0 never; unset takes the preset's")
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
    time_limit = args.time_limit_s if args.time_limit_s >= 0 else preset["time_limit_s"]
    env = dict(os.environ)
    env.update({
        "BENCH_PRESET": args.preset,
        "BENCH_LENS": args.lens or preset["lens"],
        "BENCH_LABEL": args.label or os.path.basename(natron),
        "BENCH_FRAMES": str(frames),
        "BENCH_QUALITY": args.quality,
        "BENCH_GPU": "off" if args.cpu else "on",
        "BENCH_FOCAL_LENGTH": repr(args.focal_length),
        "BENCH_F_STOP": repr(args.f_stop),
        "BENCH_FILM_BACK": repr(args.film_back),
        "BENCH_COLOUR": args.colour,
        "BENCH_BAKE_LIMIT_S": repr(args.bake_limit_s),
        "BENCH_WARMUP": str(max(0, min(args.warmup, len(WARMUP_FOCUS)))),
        "BENCH_TIME_LIMIT_S": repr(float(time_limit)),
        "BENCH_PAUSE_S": repr(args.pause_s),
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
            log("%s %3d  focus %7.3f m  render %8.1f ms  bake %8.1f ms (%d bakes, %s)" %
                ("warm-up" if row.get("warmup") else "frame  ", row["frame"], row["focus_m"], row["render_ms"],
                 row["bake_ms"], row["bakes"], row.get("kind", "?")))
        else:
            log("summary: %s" % json.dumps(row))
            if row.get("stage_median_ms"):
                log("median bake stages (ms, %s steps): " % row["median_basis"] +
                    "  ".join("%s %.1f" % kv for kv in row["stage_median_ms"].items()))
                log(STAGE_NOTE)
            elif row.get("bakes"):
                log("the build's bake log carries no stage times")
            if row.get("part_median"):
                log("median bake parts (not additive, each inside a stage above): " +
                    "  ".join("%s %.1f" % kv for kv in row["part_median"].items()))
            if row.get("first_cpu_bakes_ms"):
                log("bakes on the CPU before the first device bake (ms): %s; the first device bake ended %s s into the rack" %
                    (", ".join("%.0f" % v for v in row["first_cpu_bakes_ms"]), row["first_device_end_s"]))
    if code != 0:
        with open(os.path.join(out, "renderer.log")) as f:
            for line in f:
                if line.startswith("[zdefocus-focus-rack] error"):
                    print(line.rstrip())
        log("the renderer exited with %d; see %s" % (code, os.path.join(out, "renderer.log")))
    elif not any(row.get("summary") for row in lines):
        with open(os.path.join(out, "renderer.log"), errors="replace") as f:
            errors = [line.strip() for line in f if "Error" in line]
        if errors:
            log("Error: " + errors[-1])
        log("no summary line; see %s" % os.path.join(out, "renderer.log"))
        return 1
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
    if preset_name not in PRESETS:
        raise RuntimeError("BENCH_PRESET must be one of %s, got %r" % (", ".join(sorted(PRESETS)), preset_name))
    preset = PRESETS[preset_name]
    fmt_name = os.environ.get("BENCH_FORMAT", preset["format"])
    if fmt_name not in FORMAT_SIZES:
        raise RuntimeError("BENCH_FORMAT must be one of %s, got %r" % (", ".join(sorted(FORMAT_SIZES)), fmt_name))
    width, height = FORMAT_SIZES[fmt_name]
    frames = int(os.environ.get("BENCH_FRAMES", str(preset["frames"])))
    label = os.environ.get("BENCH_LABEL", "")
    quality = os.environ.get("BENCH_QUALITY", "high")
    lens_choice = os.environ.get("BENCH_LENS", "") or preset["lens"]
    traced = lens_choice != "thin"
    lens_id = LENS if lens_choice == "traced" else lens_choice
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

    focal_length = float(os.environ.get("BENCH_FOCAL_LENGTH", FOCAL_LENGTH))
    f_stop = float(os.environ.get("BENCH_F_STOP", F_STOP))
    film_back = float(os.environ.get("BENCH_FILM_BACK", FILM_BACK))
    colour = os.environ.get("BENCH_COLOUR", "on") != "off"
    bake_limit_ms = 1000.0 * float(os.environ.get("BENCH_BAKE_LIMIT_S", "0"))
    warmup = max(0, min(int(os.environ.get("BENCH_WARMUP", "0")), len(WARMUP_FOCUS)))
    time_limit_s = float(os.environ.get("BENCH_TIME_LIMIT_S", str(preset["time_limit_s"])))
    pause_s = max(0.0, float(os.environ.get("BENCH_PAUSE_S", "0")))

    def result(**fields):
        fields.update({"preset": preset_name, "label": label, "frames": frames, "warmup_steps": warmup,
                       "quality": quality, "gpu": gpu, "lens": lens_id if traced else "thin", "width": width,
                       "height": height, "max_size": preset["max_size"], "time_limit_s": time_limit_s,
                       "focal_length": focal_length, "f_stop": f_stop, "film_back": film_back, "colour": colour,
                       "pause_s": pause_s, "format": fmt_name})
        if out:
            with open(out, "a") as f:
                f.write(json.dumps(fields) + "\n")

    if fmt_name == "rack320x180":
        app.addFormat("rack320x180 320x180 1")
    fmt = app.getProjectParam("outputFormat")
    fmt.set(fmt_name)
    if fmt.getOption(fmt.get()) != fmt_name:
        raise RuntimeError("output format is %s after setting %s" % (fmt.getOption(fmt.get()), fmt_name))
    app.getProjectParam("frameRange").set(1, frames + warmup)

    zd = create("ZDefocus")
    zd.connectInput(0, make_plate(width, height, preset["zero_alpha"]))
    param(zd, "depth").set("rgba.A")
    param(zd, "depthUnits").set("distance")
    param(zd, "mode").set("lens")
    param(zd, "sceneUnit").set("metres")
    param(zd, "focalLength").set(focal_length)
    param(zd, "fStop").set(f_stop)
    param(zd, "filmBackWidth").set(film_back)
    param(zd, "maxSize").set(preset["max_size"])
    if traced:
        param(zd, "lensModel").set("database")
        param(zd, "lens").set(lens_id)
        param(zd, "lensColour").set(colour)
        param(zd, "lensQuality").set(quality)
    focal = param(zd, "focalPlane")
    # One constant key per step: a smooth or linear curve would let the warm-up keys bend the counted ramp, and
    # the counted steps must bake the same focus distances with and without warm-up.
    constant = NatronEngine.Natron.KeyframeTypeEnum.eKeyframeTypeConstant
    wanted = {}
    for f in range(1, frames + 1):
        wanted[f] = FOCUS_START if frames == 1 else FOCUS_START + (FOCUS_END - FOCUS_START) * (f - 1) / (frames - 1)
    for k in range(warmup):
        wanted[frames + 1 + k] = WARMUP_FOCUS[k]
    for f, value in sorted(wanted.items()):
        focal.setValueAtTime(value, f)
        focal.setInterpolationAtTime(f, constant)

    writer = app.createWriter(os.path.join(render_dir, "zdefocus_focus_rack_####.exr"))
    writer.connectInput(0, zd)
    param(writer, "colorspace").set(param(writer, "ocioWorkingSpace").get())
    compression = writer.getParam("compression")
    if compression is not None:
        compression.set("none")

    offset = 0
    stats_offset = 0
    steps = []
    bake_count = device_count = failure_count = 0
    started = time.time()
    counted_started = started
    counted_pause = 0.0
    order = [("warmup", frames + 1 + k) for k in range(warmup)] + [("counted", f) for f in range(1, frames + 1)]
    for index, (phase, frame) in enumerate(order):
        is_warmup = phase == "warmup"
        if index > 0 and pause_s > 0:
            time.sleep(pause_s)
            if not is_warmup and any(not s["warmup"] for s in steps):
                counted_pause += pause_s
        if not is_warmup and not any(not s["warmup"] for s in steps):
            counted_started = time.time()
        t0 = time.time()
        app.render(writer, frame, frame)
        render_ms = 1000.0 * (time.time() - t0)
        path = os.path.join(render_dir, "zdefocus_focus_rack_%04d.exr" % frame)
        if os.path.isfile(path):
            os.remove(path)
        lines, offset = bake_lines(bake_log, offset)
        bakes = [b for b in (parse_bake_line(l) for l in lines) if b]
        done = [b for b in bakes if not b["cancelled"]]
        bake_ms = sum(b["ms"] for b in done)
        failed = sum(1 for b in done if not b["ok"])
        stage_ms = {}
        part_ms = {}
        for b in done:
            for name, value in b["parts"].items():
                part_ms[name] = part_ms.get(name, 0.0) + value
            for name, value in b["stages"].items():
                stage_ms[name] = stage_ms.get(name, 0.0) + value
        stat_lines, stats_offset = bake_lines(stats_log, stats_offset)
        stats = zdefocus_stats(stat_lines)
        if traced and index == 0 and bake_log and not any(b["ok"] for b in done):
            raise RuntimeError("lens %r did not bake a table: this build has no such lens, or the lens knob did not take it "
                               "(%d bake lines in %s)" % (lens_id, len(lines), bake_log))
        kind = step_kind(bakes)
        bake_count += len(done)
        device_count += sum(1 for b in done if b["device"])
        failure_count += failed
        end_s = time.time() - started
        focus_m = focal.getValueAtTime(frame)
        if abs(focus_m - wanted[frame]) > 1e-6:
            raise RuntimeError("frame %d reads back focus %.6f m after setting %.6f m" % (frame, focus_m, wanted[frame]))
        steps.append({"warmup": is_warmup, "kind": kind, "focus_m": focus_m, "bake_ms": bake_ms, "render_ms": render_ms,
                      "stage_ms": stage_ms, "part_ms": part_ms, "bake_list": bakes, "end_s": end_s})
        log("%s %d focus %.3f m render %.1f ms bake %.1f ms (%d bakes, %s)" %
            ("warm-up" if is_warmup else "frame", frame, focus_m, render_ms, bake_ms, len(done), kind))
        if stats["renders"]:
            log("frame %d zdefocus: %s" % (frame, " ".join("%s=%s" % (k, ",".join(v) if isinstance(v, list) else v)
                                                           for k, v in sorted(stats.items()))))
        result(frame=frame, warmup=is_warmup, focus_m=round(focus_m, 6), render_ms=round(render_ms, 3),
               bake_ms=round(bake_ms, 3), bakes=len(done), kind=kind, bake_failures=failed,
               bake_gpu=any(b["device"] for b in done),
               stage_ms={k: round(v, 3) for k, v in stage_ms.items()},
               part_ms={k: round(v, 3) for k, v in part_ms.items()}, zdefocus=stats)
        counted_so_far = sum(1 for s in steps if not s["warmup"])
        if not is_warmup and bake_limit_ms > 0 and counted_so_far >= 2 and bake_ms > bake_limit_ms:
            log("the bakes of frame %d took %.1f s, over the %.0f s limit: stopping after %d counted frames" %
                (frame, bake_ms / 1000.0, bake_limit_ms / 1000.0, counted_so_far))
            break
        if time_limit_s > 0 and end_s > time_limit_s and index + 1 < len(order):
            log("%.0f s into the rack, past the %.0f s limit: stopping after %d steps" % (end_s, time_limit_s, len(steps)))
            break
    counted = [s for s in steps if not s["warmup"]]
    elapsed = max(0.0, time.time() - counted_started - counted_pause) if counted else 0.0
    ran = len(counted)
    fps = ran / elapsed if elapsed > 0 else 0.0
    stats = summarise(steps)
    median_text = "no median" if stats["median_bake_ms"] is None else "median bake %.1f ms" % stats["median_bake_ms"]
    log("%d counted frames in %.2f s: %.3f fps; %s over %s steps (device %d, cpu %d, mixed %d, no bake %d)" %
        (ran, elapsed, fps, median_text, stats["median_basis"], stats["steps_device"], stats["steps_cpu"],
         stats["steps_mixed"], stats["steps_no_bake"]))
    result(summary=True, frames_run=ran, warmup_run=len(steps) - ran, elapsed_s=round(elapsed, 4), fps=round(fps, 4),
           bake_gpu=device_count > 0, bakes=bake_count, bakes_device=device_count, bakes_cpu=bake_count - device_count,
           bake_failures=failure_count, **stats)


if IN_NATRON:
    try:
        bench()
    except MissingParam as e:
        log("error: %s" % e)
        sys.exit(1)
elif __name__ == "__main__":
    sys.exit(launch())
