# A focus rack through a traced lens: a 2K ZDefocus of point highlights over a depth ramp, through
# the Double-Gauss 50mm with lensColour on, its focalPlane keyed across the frames so that every
# frame traces a new lens table. Reports each frame's render time and the table bake time
# LensTableCache logs, whether the bake ran on the GPU, and the frames per second. No thresholds.
#
# Run it with python3; it launches NatronRenderer (or an AppImage) on itself:
#
#   python3 tools/bench/zdefocus_focus_rack.py --natron <NatronRenderer or .AppImage> [--cpu]
#       [--frames 48] [--quality high|draft] [--threads N] [--out-dir build/bench/zdefocus-focus-rack]
#
#   --cpu       launches with NATRON_GPU=off: the CPU fallback for the bake and the render
#   --threads   passed as --setting noRenderThreads=N (default: Natron's own)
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
#   BENCH_RENDER_DIR  absolute existing directory for the EXRs, each removed after its frame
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
    if code != 0:
        log("the renderer exited with %d; see %s" % (code, os.path.join(out, "renderer.log")))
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

    def result(**fields):
        fields.update({"frames": frames, "quality": quality, "gpu": gpu, "lens": LENS, "width": WIDTH,
                       "height": HEIGHT})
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
    param(zd, "focalLength").set(FOCAL_LENGTH)
    param(zd, "fStop").set(F_STOP)
    param(zd, "filmBackWidth").set(FILM_BACK)
    param(zd, "maxSize").set(MAX_SIZE)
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
    renders, bakes_total = [], []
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
        for line in lines:
            m = BAKE_LINE.search(line)
            if not m:
                continue
            bake_ms += float(m.group(1))
            on_gpu = on_gpu or m.group(2) == "1"
            failed += 0 if m.group(3) == "1" else 1
        any_gpu = any_gpu or on_gpu
        renders.append(render_ms)
        bakes_total.append(bake_ms)
        log("frame %d focus %.3f m render %.1f ms bake %.1f ms (%d bakes, gpu %s)" %
            (frame, focal.getValueAtTime(frame), render_ms, bake_ms, len(lines), on_gpu))
        result(frame=frame, focus_m=round(focal.getValueAtTime(frame), 6), render_ms=round(render_ms, 3),
               bake_ms=round(bake_ms, 3), bakes=len(lines), bake_gpu=on_gpu, bake_failures=failed)
    elapsed = time.time() - started
    fps = frames / elapsed if elapsed > 0 else 0.0
    ordered = sorted(bakes_total)
    median_bake = ordered[len(ordered) // 2] if ordered else 0.0
    log("%d frames in %.2f s: %.3f fps; median bake %.1f ms; bakes on the GPU: %s" %
        (frames, elapsed, fps, median_bake, any_gpu))
    result(summary=True, elapsed_s=round(elapsed, 4), fps=round(fps, 4), median_bake_ms=round(median_bake, 3),
           median_render_ms=round(sorted(renders)[len(renders) // 2], 3), bake_gpu=any_gpu)


if IN_NATRON:
    bench()
elif __name__ == "__main__":
    sys.exit(launch())
