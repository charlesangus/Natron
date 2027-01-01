# Particle solver, one run per process inside NatronRenderer from the repo root:
#
#   BENCH_OUT=out.jsonl NATRON_GPU=off NatronRenderer -b tools/bench/particle_gpu_bench.py
#
# tools/bench/particle_gpu_bench.sh runs it twice, CPU then GPU, and prints the comparison.
#
# The graph is an emptied cube (the empty stream) -> ParticleSolverBegin -> ParticleEmit ->
# ParticleForce (gravity) -> ParticleDrag -> [ParticleInteract] -> ParticleSolverEnd -> GeoDelete -> GeoFileCache.
# The emitter's source is, by BENCH_EMISSION:
#   points   BENCH_SOURCE_POINTS points a GeoScatter spreads over a grid
#   surface  the grid
#   volume   a sphere a VDBFromPolygons turns into a signed distance field
#
# Without BENCH_BIRTH_RATE, particles live BENCH_RAMP_FRAMES frames and are born at
# BENCH_PARTICLES / BENCH_RAMP_FRAMES per frame, so the live count reaches BENCH_PARTICLES after
# BENCH_RAMP_FRAMES frames and stays there, with as many births and deaths every frame after that.
# With a BENCH_BIRTH_RATE above 0, particles are born at that rate and live BENCH_PARTICLES / rate
# seconds, which settles the live count at BENCH_PARTICLES. With a rate of 0, a GeoScatter seeds
# BENCH_PARTICLES immortal particles through the begin's Initial Particles and nothing is born.
#
# The frames before the live count settles are warm-up: the steady_* fields and the profile means
# leave them out, and warmup_frames records how many there were. At most half the frames are
# warm-up; "settled" is false when the live count settles later than that.
#
# When NATRON_PARTICLE_PROFILE names a file, the solver appends one line per solved frame to it,
# and the record holds the mean of each breakdown field over the frames after the warm-up.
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
#   BENCH_RAMP_FRAMES    particle life in frames, and so the frames to reach BENCH_PARTICLES (default 10),
#                        when BENCH_BIRTH_RATE is unset
#   BENCH_EMISSION       points, surface or volume (default surface)
#   BENCH_BIRTH_RATE     particles born per second; unset keeps the ramp above
#   BENCH_SOURCE_POINTS  the points of the points emission source (default 100000)
#   BENCH_WARMUP_FRAMES  overrides the warm-up frame count
#   BENCH_SUBSTEPS       solver substeps per frame (default 1)
#   BENCH_INTERACT       1 to add a ParticleInteract (default 0); it is by far the heaviest node
#   BENCH_INTERACT_RADIUS  its radius (default 0.01)
#   BENCH_WORK_DIR       where the GeoFileCache writes (default build/bench/particle-gpu/work)
#   BENCH_LABEL          free text recorded as "label"
#   BENCH_OUT            JSON-lines file the record is appended to

import json
import glob
import math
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
EMISSION = os.environ.get("BENCH_EMISSION", "surface")
BIRTH_RATE = os.environ.get("BENCH_BIRTH_RATE", "")
BIRTH_RATE = float(BIRTH_RATE) if BIRTH_RATE.strip() else None
SOURCE_POINTS = int(os.environ.get("BENCH_SOURCE_POINTS", "100000"))
WARMUP = os.environ.get("BENCH_WARMUP_FRAMES", "")
PROFILE = os.environ.get("NATRON_PARTICLE_PROFILE", "")

if EMISSION not in ("points", "surface", "volume"):
    raise SystemExit("BENCH_EMISSION must be points, surface or volume, not %r" % EMISSION)

# GeoPrimitive's Type, GeoKernel's Run Over, GeoDelete's Group Type, ParticleEmit's Emission Type.
SHAPE_GRID = 1
SHAPE_CUBE = 2
SHAPE_SPHERE = 3
EMISSION_TYPES = {"points": 0, "surface": 1, "volume": 3}
RUN_OVER_POINTS = 0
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


def grid():
    node = make("GeoPrimitive")
    param(node, "type").setValue(SHAPE_GRID)
    return node


def scatter(count):
    node = make("GeoScatter")
    connect(node, 0, grid())
    # Builds before and after the GeoScatter knob rename are benched against each other.
    (node.getParam("totalCount") or param(node, "count")).setValue(count)
    relax = node.getParam("relaxPoints")
    if relax is not None:
        relax.setValue(False)
    return node


def emission_source():
    if EMISSION == "points":
        return scatter(SOURCE_POINTS)
    if EMISSION == "surface":
        return grid()
    sphere = make("GeoPrimitive")
    param(sphere, "type").setValue(SHAPE_SPHERE)
    sdf = make("VDBFromPolygons")
    connect(sdf, 0, sphere)
    param(sdf, "distanceVDB").setValue(True)
    param(sdf, "fogVDB").setValue(False)
    param(sdf, "useVoxelCount").setValue(True)
    param(sdf, "voxelCount").setValue(100)
    return sdf


def warmup_frames(fps):
    """The frames before the live count settles, and whether it settles within half the frames."""
    if BIRTH_RATE is None:
        settle = RAMP
    elif BIRTH_RATE <= 0:
        settle = 1
    else:
        settle = int(math.ceil(PARTICLES / BIRTH_RATE * fps))
    if WARMUP.strip():
        return int(WARMUP), True
    cap = FRAMES // 2
    return min(settle, cap), settle <= cap


def build():
    app.getProjectParam("frameRange").set(1, FRAMES)
    fps = float(app.getProjectParam("frameRate").getValue())

    emitter = emission_source()

    if BIRTH_RATE is not None and BIRTH_RATE <= 0:
        initial = scatter(PARTICLES)
    else:
        empty = make("GeoPrimitive")
        param(empty, "type").setValue(SHAPE_CUBE)
        initial = make("GeoKernel")
        connect(initial, 0, empty)
        param(initial, "runOver").setValue(RUN_OVER_POINTS)
        param(initial, "snippet").setValue(EMPTY_STREAM)

    pair = app.createLoopPair("ParticleSolver", None, emitter)
    if len(pair) != 3:
        raise RuntimeError("createLoopPair(ParticleSolver) returned %d nodes" % len(pair))
    begin, end, source = pair
    connect(begin, 0, initial)
    param(end, "substeps").setValue(SUBSTEPS)

    param(source, "emissionType").setValue(EMISSION_TYPES[EMISSION])
    if BIRTH_RATE is None:
        param(source, "birthRate").setValue(float(PARTICLES) / RAMP * fps)
        # Half a frame over, so a particle born on frame k is still alive on frame k + RAMP - 1.
        param(source, "life").setValue((RAMP + 0.5) / fps)
    elif BIRTH_RATE <= 0:
        param(source, "birthRate").setValue(0.0)
    else:
        param(source, "birthRate").setValue(BIRTH_RATE)
        param(source, "life").setValue(float(PARTICLES) / BIRTH_RATE)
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

    # Every point, so the writer's cost stays negligible whichever attributes the particles have.
    drop = make("GeoDelete")
    connect(drop, 0, end)
    param(drop, "groupType").setValue(GROUP_TYPE_POINTS)
    param(drop, "group").setValue("*")

    writer = make("GeoFileCache")
    connect(writer, 0, drop)
    param(writer, "filename").setValue(os.path.join(WORK, "particles_####.ngeo"))
    return writer, fps


def read_profile(warmup):
    """Means of the profile lines of the frames after the warm-up, the last line of a frame winning."""
    if not PROFILE or not os.path.exists(PROFILE):
        return {}
    by_frame = {}
    with open(PROFILE) as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                record = json.loads(line)
            except ValueError:
                continue
            by_frame[record.get("frame")] = record
    rows = [r for frame, r in by_frame.items() if isinstance(frame, int) and frame > warmup]
    if not rows:
        return {"profiled_frames": 0}

    def mean(key):
        return round(statistics.mean(float(r.get(key, 0)) for r in rows), 3)

    return {
        "profiled_frames": len(rows),
        "gpu_frames": sum(1 for r in rows if r.get("path") == "gpu"),
        "live_mean": mean("live"),
        "births_mean": mean("births"),
        "upload_ms": mean("upload_ms"),
        "upload_bytes": mean("upload_bytes"),
        "readback_ms": mean("readback_ms"),
        "readback_sync_ms": mean("readback_sync_ms"),
        "readback_dma_ms": mean("readback_dma_ms"),
        "readback_build_ms": mean("readback_build_ms"),
        "readback_bytes": mean("readback_bytes"),
        "sync_counts_calls": mean("sync_counts_calls"),
        "sync_counts_ms": mean("sync_counts_ms"),
        "wait_ms": mean("wait_ms"),
        "rebase_ms": mean("rebase_ms"),
        "birth_cpu_ms": mean("birth_cpu_ms"),
        "record_ms": mean("record_ms"),
        "solve_ms": mean("total_ms"),
        "submits": mean("submits"),
        "resident_hits": sum(1 for r in rows if r.get("resident_hit")),
    }


def clean_work():
    for path in glob.glob(os.path.join(WORK, "particles_*.ngeo*")):
        os.remove(path)


def main():
    if not os.path.isdir(WORK):
        os.makedirs(WORK)
    clean_work()
    if PROFILE:
        open(PROFILE, "w").close()
    t0 = time.time()
    writer, fps = build()
    build_s = time.time() - t0
    warmup, settled = warmup_frames(fps)
    log("built, %d particles over %d frames, %d substep(s), %s emission, birth rate %s, NATRON_GPU=%s" % (
        PARTICLES, FRAMES, SUBSTEPS, EMISSION, "ramp" if BIRTH_RATE is None else "%g/s" % BIRTH_RATE,
        os.environ.get("NATRON_GPU", "")))

    frames = []
    for frame in range(1, FRAMES + 1):
        t = time.time()
        app.render(writer, frame, frame)
        frames.append(time.time() - t)
        clean_work()
        if frame % 10 == 0:
            log("frame %d: %.1f ms" % (frame, frames[-1] * 1000.0))

    ms = [v * 1000.0 for v in frames]
    steady = ms[warmup:] or ms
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
        "emission": EMISSION, "birth_rate": BIRTH_RATE,
        "warmup_frames": warmup, "settled": settled,
        "steady_mean_ms": round(statistics.mean(steady), 3),
        "steady_median_ms": round(statistics.median(steady), 3),
        "steady_p95_ms": round(percentile(steady, 0.95), 3),
    }
    result.update(read_profile(warmup))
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
