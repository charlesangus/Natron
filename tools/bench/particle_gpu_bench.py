# Particle solver, one run per process inside NatronRenderer from the repo root:
#
#   BENCH_OUT=out.jsonl NATRON_GPU=off NatronRenderer -b tools/bench/particle_gpu_bench.py
#
# tools/bench/particle_gpu_bench.sh runs it twice, CPU then GPU, and prints the comparison.
#
# The graph is an emptied cube (the empty stream) -> ParticleLoopBegin -> ParticleEmit (a grid) ->
# ParticleForce (gravity) -> ParticleDrag -> [ParticleInteract] -> ParticleLoopEnd -> GeoDelete -> GeoFileCache.
# Particles live BENCH_RAMP_FRAMES frames and are born at BENCH_PARTICLES / BENCH_RAMP_FRAMES per
# frame, so the live count reaches BENCH_PARTICLES after BENCH_RAMP_FRAMES frames and stays there,
# with as many births and deaths every frame after that.
#
# Frames 1..BENCH_FRAMES render one at a time, in order, each timed around app.render. The solver
# is the only thing the render pulls on that costs anything: the GeoDelete drops every point so the
# GeoFileCache writes an empty detail. CPU or GPU is NATRON_GPU (off or auto), read at startup;
# the solver block itself has no placement knob, the weight-based placement picks the GPU for a
# block this large.
#
# Environment:
#   BENCH_PARTICLES      live particles once the ramp is over (default 1000000)
#   BENCH_FRAMES         frames rendered (default 100)
#   BENCH_RAMP_FRAMES    particle life in frames, and so the frames to reach BENCH_PARTICLES (default 10)
#   BENCH_SUBSTEPS       solver substeps per frame (default 1)
#   BENCH_INTERACT       1 to add a ParticleInteract (default 0); it is by far the heaviest node
#   BENCH_INTERACT_RADIUS  its radius (default 0.01)
#   BENCH_WORK_DIR       where the GeoFileCache writes (default build/bench/particle-gpu/work)
#   BENCH_LABEL          free text recorded as "label"
#   BENCH_OUT            JSON-lines file the record is appended to

import json
import glob
import os
import statistics
import sys
import time

ROOT = os.getcwd()
PARTICLES = int(os.environ.get("BENCH_PARTICLES", "1000000"))
FRAMES = int(os.environ.get("BENCH_FRAMES", "100"))
RAMP = int(os.environ.get("BENCH_RAMP_FRAMES", "10"))
SUBSTEPS = int(os.environ.get("BENCH_SUBSTEPS", "1"))
INTERACT = os.environ.get("BENCH_INTERACT", "0") == "1"
INTERACT_RADIUS = float(os.environ.get("BENCH_INTERACT_RADIUS", "0.01"))
WORK = os.path.abspath(os.environ.get("BENCH_WORK_DIR") or os.path.join(ROOT, "build", "bench", "particle-gpu", "work"))
LABEL = os.environ.get("BENCH_LABEL", "")
OUT = os.environ.get("BENCH_OUT", "")

# GeoPrimitive's Type, GeoWrangle's Run Over, ParticleLoopBegin's Method, GeoDelete's Group Type.
SHAPE_GRID = 1
SHAPE_CUBE = 2
RUN_OVER_POINTS = 0
METHOD_PREV_FRAME = 0
GROUP_TYPE_POINTS = 0
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
DRAG = 0.5


def log(msg):
    print("[particle_gpu_bench] " + msg)
    sys.stdout.flush()


def make(plugin_id):
    node = app.createNode(plugin_id)
    if node is None:
        raise RuntimeError("could not create " + plugin_id)
    return node


def param(node, name):
    p = node.getParam(name)
    if p is None:
        raise RuntimeError("%s has no param %s" % (node.getPluginID(), name))
    return p


def connect(node, index, source):
    if not node.connectInput(index, source):
        raise RuntimeError("could not connect input %d of %s" % (index, node.getScriptName()))


def percentile(values, q):
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(round(q * (len(ordered) - 1))))]


def vm(key):
    with open("/proc/self/status") as f:
        for line in f:
            if line.startswith(key + ":"):
                return int(line.split()[1]) // 1024
    return None


def build():
    app.getProjectParam("frameRange").set(1, FRAMES)
    fps = float(app.getProjectParam("frameRate").getValue())

    emitter = make("GeoPrimitive")
    param(emitter, "type").setValue(SHAPE_GRID)

    empty = make("GeoPrimitive")
    param(empty, "type").setValue(SHAPE_CUBE)
    clear = make("GeoWrangle")
    connect(clear, 0, empty)
    param(clear, "runOver").setValue(RUN_OVER_POINTS)
    param(clear, "snippet").setValue(EMPTY_STREAM)

    pair = app.createLoopPair("ParticleLoop")
    if len(pair) != 2:
        raise RuntimeError("createLoopPair(ParticleLoop) returned %d nodes" % len(pair))
    begin, end = pair
    connect(begin, 0, clear)
    param(begin, "method").setValue(METHOD_PREV_FRAME)
    param(end, "substeps").setValue(SUBSTEPS)

    source = make("ParticleEmit")
    connect(source, 0, begin)
    connect(source, 1, emitter)
    param(source, "birthRate").setValue(float(PARTICLES) / RAMP * fps)
    # Half a frame over, so a particle born on frame k is still alive on frame k + RAMP - 1.
    param(source, "life").setValue((RAMP + 0.5) / fps)
    param(source, "lifeVariance").setValue(0.0)
    param(source, "initialVelocity").set(0.0, 2.0, 0.0)
    param(source, "velocityVariance").set(1.0, 1.0, 1.0)

    force = make("ParticleForce")
    connect(force, 0, source)
    param(force, "gravity").set(0.0, -9.8, 0.0)
    drag = make("ParticleDrag")
    connect(drag, 0, force)
    param(drag, "drag").setValue(DRAG)
    last = drag
    if INTERACT:
        interact = make("ParticleInteract")
        connect(interact, 0, drag)
        param(interact, "radius").setValue(INTERACT_RADIUS)
        param(interact, "usePscale").setValue(False)
        last = interact
    end.disconnectInput(0)
    connect(end, 0, last)

    drop = make("GeoDelete")
    connect(drop, 0, end)
    param(drop, "groupType").setValue(GROUP_TYPE_POINTS)
    param(drop, "group").setValue("@id>=0")

    writer = make("GeoFileCache")
    connect(writer, 0, drop)
    param(writer, "filename").setValue(os.path.join(WORK, "particles_####.ngeo"))
    return writer


def clean_work():
    for path in glob.glob(os.path.join(WORK, "particles_*.ngeo*")):
        os.remove(path)


def main():
    if not os.path.isdir(WORK):
        os.makedirs(WORK)
    clean_work()
    t0 = time.time()
    writer = build()
    build_s = time.time() - t0
    log("built, %d particles over %d frames, %d substep(s), NATRON_GPU=%s" % (
        PARTICLES, FRAMES, SUBSTEPS, os.environ.get("NATRON_GPU", "")))

    frames = []
    for frame in range(1, FRAMES + 1):
        t = time.time()
        app.render(writer, frame, frame)
        frames.append(time.time() - t)
        clean_work()
        if frame % 10 == 0:
            log("frame %d: %.1f ms" % (frame, frames[-1] * 1000.0))

    ms = [v * 1000.0 for v in frames]
    result = {
        "bench": "particle_gpu", "label": LABEL, "gpu": os.environ.get("NATRON_GPU", ""),
        "particles": PARTICLES, "frames": FRAMES, "ramp_frames": RAMP, "substeps": SUBSTEPS,
        "interact": INTERACT, "build_s": round(build_s, 3),
        "frame_first_ms": round(ms[0], 3),
        "frame_mean_ms": round(statistics.mean(ms), 3),
        "frame_median_ms": round(statistics.median(ms), 3),
        "frame_p95_ms": round(percentile(ms, 0.95), 3),
        "total_s": round(sum(frames), 3),
        "frames_ms": [round(v, 3) for v in ms],
        "rss_peak_mb": vm("VmHWM"), "cpus": os.cpu_count(),
    }
    line = json.dumps(result)
    print("[particle_gpu_bench] RESULT " + line)
    if OUT:
        with open(OUT, "a") as f:
            f.write(line + "\n")


try:
    main()
except Exception:
    import traceback
    traceback.print_exc()
    sys.stdout.flush()
    os._exit(3)
sys.stdout.flush()
os._exit(0)
