# A focus rack through a traced lens: a 2K ZDefocus of point highlights over a depth ramp, through
# the Double-Gauss 50mm with lensColour on, its focalPlane keyed across the frames so that every
# frame traces a new lens table. Reports each frame's render time and the table bake time
# LensTableCache logs, whether the bake ran on the GPU, and the frames per second. No thresholds.
#
# Run it with python3; it launches NatronRenderer (or an AppImage) on itself:
#
#   python3 tools/bench/zdefocus_focus_rack.py --natron <NatronRenderer or .AppImage> [--cpu]
#       [--frames 48] [--quality high|draft] [--threads N] [--out-dir build/bench/zdefocus-focus-rack]
#       [--lens "Classic Designs/dgauss50"] [--focal-length 50] [--f-stop 2] [--film-back 24.89]
#       [--colour on|off] [--bake-limit-s 0]
#
#   --cpu       launches with NATRON_GPU=off: the CPU fallback for the bake and the render
#   --threads   passed as --setting noRenderThreads=N (default: Natron's own)
#   --lens      a catalogue lens id; the run stops with an error when the build has no such lens
#   --colour    lensColour; off traces green only
#   --bake-limit-s  stops the rack after the second frame once a frame's bakes took longer than this
#               many seconds (default 0: never)
#
# Results land in <out-dir>/results.jsonl (one line per frame and one summary line), the bake log
# in <out-dir>/lens-table.log and the renderer's output in <out-dir>/renderer.log. The AppImage
# runs with --appimage-extract-and-run (the host has no FUSE) and LD_LIBRARY_PATH removed, since a
# host Qt on that path shadows the one inside.
#
# Inside NatronRenderer it reads:
#   BENCH_FRAMES      frames in the rack (default 48)
#   BENCH_QUALITY     lensQuality, high or draft (default high)
#   BENCH_GPU         recorded in the results only ("on", "off")
#   BENCH_LENS, BENCH_FOCAL_LENGTH, BENCH_F_STOP, BENCH_FILM_BACK, BENCH_COLOUR (on, off),
#   BENCH_BAKE_LIMIT_S    the matching options
#   BENCH_RENDER_DIR  absolute existing directory for the EXRs, each removed after its frame
#   BENCH_FORMAT      project format: 2K_DCP (default), HD_720 or PC_Video; a smaller one only to smoke-test
#   BENCH_OUT         JSON-lines file the results are appended to (default none)
#   NATRON_LENS_TABLE_LOG  the file LensTableCache appends one line per table bake to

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

WIDTH, HEIGHT = 2048, 1080
FORMAT = "2K_DCP"
FORMAT_SIZES = {"2K_DCP": (2048, 1080), "HD_720": (1280, 720), "PC_Video": (640, 480)}
LENS = "Classic Designs/dgauss50"
FOCAL_LENGTH = 50.0
F_STOP = 2.0
FILM_BACK = 24.89
MAX_SIZE = 96.0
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
STAGE_FIELD = re.compile(r"\b(focus|search|tracer|fit|mesh|extend|reach|other)_ms=([0-9.eE+-]+)")
STAGES = ("focus", "search", "tracer", "fit", "mesh", "extend", "reach", "other")
STAGE_NOTE = ("stages are wall milliseconds of the bake and add up to it: focus is the paraxial setup, search the "
              "chief ray solves, tracer the grid trace (device or CPU), fit and mesh together are the entry pool's wall "
              "time split by the thread time each used (fit includes the field maps and any fallback trace), extend "
              "and reach are the passes after it, other is the rest (copying, lookup terms)")


def log(msg):
    print("[zdefocus-focus-rack] " + msg)
    sys.stdout.flush()


# ---- launcher ----------------------------------------------------------------------------


def launch():
    parser = argparse.ArgumentParser(description="Times a traced-lens focus rack through ZDefocus.")
    parser.add_argument("--natron", required=True, help="NatronRenderer, or a Natron AppImage")
    parser.add_argument("--cpu", action="store_true", help="launch with NATRON_GPU=off")
    parser.add_argument("--frames", type=int, default=48)
    parser.add_argument("--quality", choices=("high", "draft"), default="high")
    parser.add_argument("--threads", type=int, default=0, help="noRenderThreads; 0 leaves Natron's own")
    parser.add_argument("--out-dir", default="")
    parser.add_argument("--lens", default=LENS, help="catalogue lens id")
    parser.add_argument("--focal-length", type=float, default=FOCAL_LENGTH, help="mm")
    parser.add_argument("--f-stop", type=float, default=F_STOP)
    parser.add_argument("--film-back", type=float, default=FILM_BACK, help="film back width, mm")
    parser.add_argument("--colour", choices=("on", "off"), default="on", help="lensColour")
    parser.add_argument("--bake-limit-s", type=float, default=0.0,
                        help="stop after the second frame once a frame's bakes exceed this many seconds; 0 never")
    args = parser.parse_args()

    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    out = os.path.abspath(args.out_dir or os.path.join(repo, "build", "bench", "zdefocus-focus-rack"))
    render_dir = os.path.join(out, "render")
    os.makedirs(render_dir, exist_ok=True)
    bake_log = os.path.join(out, "lens-table.log")
    results = os.path.join(out, "results.jsonl")
    for path in (bake_log, results):
        open(path, "w").close()

    natron = os.path.abspath(args.natron)
    env = dict(os.environ)
    env.update({
        "BENCH_FRAMES": str(args.frames),
        "BENCH_QUALITY": args.quality,
        "BENCH_GPU": "off" if args.cpu else "on",
        "BENCH_LENS": args.lens,
        "BENCH_FOCAL_LENGTH": repr(args.focal_length),
        "BENCH_F_STOP": repr(args.f_stop),
        "BENCH_FILM_BACK": repr(args.film_back),
        "BENCH_COLOUR": args.colour,
        "BENCH_BAKE_LIMIT_S": repr(args.bake_limit_s),
        "BENCH_RENDER_DIR": render_dir,
        "BENCH_OUT": results,
        "NATRON_LENS_TABLE_LOG": bake_log,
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
            if row.get("stage_median_ms"):
                log("median bake stages (ms): " + "  ".join("%s %.1f" % (k, row["stage_median_ms"][k]) for k in STAGES))
                log(STAGE_NOTE)
            elif row.get("bakes"):
                log("the build's bake log carries no stage times")
    if code != 0:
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


def param(node, name):
    p = node.getParam(name)
    if p is None:
        raise RuntimeError("%s has no parameter %s" % (node.getPluginID(), name))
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


def make_plate():
    """Point highlights where a row line crosses a column line, with the depth ramp in the alpha."""
    box_w, box_h = float(WIDTH) / LIGHTS_X, float(HEIGHT) / LIGHTS_Y
    rows = line_checker(4.0 * WIDTH, box_h)
    columns = line_checker(box_w, 4.0 * HEIGHT)
    lights = create("Merge")
    param(lights, "operation").set("multiply")
    lights.connectInput(0, columns)
    lights.connectInput(1, rows)
    ramp = create("Ramp")
    param(ramp, "point0").set(0.0, 0.0)
    param(ramp, "point1").set(float(WIDTH), float(HEIGHT))
    param(ramp, "color0").set(DEPTH_NEAR, DEPTH_NEAR, DEPTH_NEAR, 1.0)
    param(ramp, "color1").set(DEPTH_FAR, DEPTH_FAR, DEPTH_FAR, 1.0)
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


def bench():
    global WIDTH, HEIGHT, FORMAT
    FORMAT = os.environ.get("BENCH_FORMAT", FORMAT)
    if FORMAT not in FORMAT_SIZES:
        raise RuntimeError("BENCH_FORMAT must be one of %s, got %r" % (", ".join(sorted(FORMAT_SIZES)), FORMAT))
    WIDTH, HEIGHT = FORMAT_SIZES[FORMAT]
    frames = int(os.environ.get("BENCH_FRAMES", "48"))
    quality = os.environ.get("BENCH_QUALITY", "high")
    gpu = os.environ.get("BENCH_GPU", "")
    render_dir = os.environ.get("BENCH_RENDER_DIR", "")
    out = os.environ.get("BENCH_OUT", "")
    bake_log = os.environ.get("NATRON_LENS_TABLE_LOG", "")
    if not os.path.isabs(render_dir) or not os.path.isdir(render_dir):
        raise RuntimeError("BENCH_RENDER_DIR must be an absolute existing directory, got %r" % render_dir)
    if not bake_log:
        log("NATRON_LENS_TABLE_LOG is not set: no bake times")

    lens_id = os.environ.get("BENCH_LENS", LENS)
    focal_length = float(os.environ.get("BENCH_FOCAL_LENGTH", FOCAL_LENGTH))
    f_stop = float(os.environ.get("BENCH_F_STOP", F_STOP))
    film_back = float(os.environ.get("BENCH_FILM_BACK", FILM_BACK))
    colour = os.environ.get("BENCH_COLOUR", "on") != "off"
    bake_limit_ms = 1000.0 * float(os.environ.get("BENCH_BAKE_LIMIT_S", "0"))

    def result(**fields):
        fields.update({"frames": frames, "quality": quality, "gpu": gpu, "lens": lens_id, "width": WIDTH,
                       "height": HEIGHT, "focal_length": focal_length, "f_stop": f_stop, "film_back": film_back,
                       "colour": colour})
        if out:
            with open(out, "a") as f:
                f.write(json.dumps(fields) + "\n")

    fmt = app.getProjectParam("outputFormat")
    fmt.set(FORMAT)
    if fmt.getOption(fmt.get()) != FORMAT:
        raise RuntimeError("output format is %s after setting %s" % (fmt.getOption(fmt.get()), FORMAT))
    app.getProjectParam("frameRange").set(1, frames)

    zd = create("ZDefocus")
    zd.connectInput(0, make_plate())
    param(zd, "depth").set("rgba.A")
    param(zd, "depthUnits").set("distance")
    param(zd, "mode").set("lens")
    param(zd, "sceneUnit").set("metres")
    param(zd, "focalLength").set(focal_length)
    param(zd, "fStop").set(f_stop)
    param(zd, "filmBackWidth").set(film_back)
    param(zd, "maxSize").set(MAX_SIZE)
    param(zd, "lensModel").set("database")
    lens = param(zd, "lens")
    lens.set(lens_id)
    param(zd, "lensColour").set(colour)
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
    renders, bakes_total = [], []
    stage_frames = []
    bake_count = device_count = failure_count = 0
    any_gpu = False
    started = time.time()
    for frame in range(1, frames + 1):
        t0 = time.time()
        app.render(writer, frame, frame)
        render_ms = 1000.0 * (time.time() - t0)
        path = os.path.join(render_dir, "zdefocus_focus_rack_%04d.exr" % frame)
        if os.path.isfile(path):
            os.remove(path)
        lines, offset = bake_lines(bake_log, offset)
        bake_ms, on_gpu, failed = 0.0, False, 0
        stage_ms = dict.fromkeys(STAGES, 0.0)
        staged = False
        for line in lines:
            m = BAKE_LINE.search(line)
            if not m:
                continue
            bake_ms += float(m.group(1))
            on_gpu = on_gpu or m.group(2) == "1"
            failed += 0 if m.group(3) == "1" else 1
            bake_count += 1
            device_count += 1 if m.group(2) == "1" else 0
            for name, value in STAGE_FIELD.findall(line):
                stage_ms[name] += float(value)
                staged = True
        failure_count += failed
        if frame == 1 and bake_log and not any(BAKE_LINE.search(l) and BAKE_LINE.search(l).group(3) == "1" for l in lines):
            raise RuntimeError("lens %r did not bake a table: this build has no such lens, or the lens knob did not take it "
                               "(%d bake lines in %s)" % (lens_id, len(lines), bake_log))
        if staged:
            stage_frames.append(stage_ms)
        any_gpu = any_gpu or on_gpu
        renders.append(render_ms)
        bakes_total.append(bake_ms)
        log("frame %d focus %.3f m render %.1f ms bake %.1f ms (%d bakes, gpu %s)" %
            (frame, focal.getValueAtTime(frame), render_ms, bake_ms, len(lines), on_gpu))
        result(frame=frame, focus_m=round(focal.getValueAtTime(frame), 6), render_ms=round(render_ms, 3),
               bake_ms=round(bake_ms, 3), bakes=len(lines), bake_gpu=on_gpu, bake_failures=failed,
               stage_ms={k: round(v, 3) for k, v in stage_ms.items()} if staged else {})
        if bake_limit_ms > 0 and frame >= 2 and bake_ms > bake_limit_ms:
            log("the bakes of frame %d took %.1f s, over the %.0f s limit: stopping after %d frames" %
                (frame, bake_ms / 1000.0, bake_limit_ms / 1000.0, frame))
            break
    elapsed = time.time() - started
    ran = len(renders)
    fps = ran / elapsed if elapsed > 0 else 0.0
    ordered = sorted(bakes_total)
    median_bake = ordered[len(ordered) // 2] if ordered else 0.0
    stage_median = {}
    for name in STAGES if stage_frames else ():
        values = sorted(f[name] for f in stage_frames)
        stage_median[name] = round(values[len(values) // 2], 3)
    log("%d frames in %.2f s: %.3f fps; median bake %.1f ms; bakes on the GPU: %s (%d of %d)" %
        (ran, elapsed, fps, median_bake, any_gpu, device_count, bake_count))
    result(summary=True, frames_run=ran, elapsed_s=round(elapsed, 4), fps=round(fps, 4),
           median_bake_ms=round(median_bake, 3), median_render_ms=round(sorted(renders)[len(renders) // 2], 3),
           bake_gpu=any_gpu, bakes=bake_count, bakes_device=device_count, bake_failures=failure_count,
           stage_median_ms=stage_median)


if IN_NATRON:
    bench()
elif __name__ == "__main__":
    sys.exit(launch())
