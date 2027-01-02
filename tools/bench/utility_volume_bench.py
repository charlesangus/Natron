# Natron Utility volume cost: a spot-lit scene rendered bare, with a Fog Box, and with a smoke VDB, on the CPU and the
# GPU, each render timed through a one-frame Write. Every shot with a volume is reported against the bare shot it
# was made from, so the number says what the volume costs, not what the frame costs.
# Run inside NatronRenderer; utility_volume_bench.sh runs it from an AppImage:
#
#   BENCH_OUT=results.jsonl NATRON_UTILITY_PROFILE=profile.jsonl NatronRenderer -b tools/bench/utility_volume_bench.py
#
# Graph: USDRead of a generated stage (a camera, a backdrop card and a spot light whose cone crosses the middle of the
# frame) feeding three chains of USDRenderSettings, USDRender and a Write: the stage alone ("base"), the stage merged
# with a USDFogBox ("fog") and the stage merged with a USDVolume of volume-sphere.0001.vdb ("smoke").
#
# Environment:
#   BENCH_RENDER_DIR   absolute existing directory for the stage and the images (default /tmp)
#   BENCH_OUT          JSON-lines file the results are appended to: one "frame" record per timed render, one
#                      "summary" record per shot and device, one "relative" record per volume shot and device
#   BENCH_DEVICES      Natron Utility Device values, space separated (default "CPU GPU")
#   BENCH_REPS         timed renders per shot and device (default 5); the p95 of fewer than 20 is the slowest
#   BENCH_WARMUPS      untimed renders per shot and device first, for pipelines and device tables (default 1)
#   BENCH_SIZE         "W H" of the frame (default "640 360")
#   BENCH_SAMPLES      Natron Utility Pixel Samples, samples a pixel along one side (default 3)
#   BENCH_VDB          the VDB of the smoke shot (default Tests/fixtures/volume-sphere.0001.vdb under the
#                      working directory)
#   BENCH_VOLUME_ANISOTROPY  unset authors nothing, so the fog and smoke shots keep the volumes' own materials; a
#                      number binds a USDVolumeMaterial with that Anisotropy (-1 to 1) to both volumes through a
#                      USDAssignMaterial, so the same shot renders with a Henyey-Greenstein phase. Every record and
#                      the log name the value used ("none" when unset)
#   BENCH_VOLUME_ABSORPTION  "r g b", each 0 to 1: unset authors nothing; set binds the same USDVolumeMaterial route as
#                      BENCH_VOLUME_ANISOTROPY with that Absorption Color, so the march takes per-channel transmittance.
#                      Every record and the log name the value used ("none" when unset); the two variables combine
#   BENCH_VOLUME_EMISSION_RAMP  1: the same USDVolumeMaterial route as BENCH_VOLUME_ANISOTROPY with the Ramp emission mode and an
#                      Emission Strength of 1, so the march maps the density through the 16-stop ramp; unset or 0 authors
#                      nothing. Every record and the log name the value used ("none" when unset); the variables combine
#   NATRON_UTILITY_PROFILE  the renderer's profile, one JSON line a frame; its total is recorded when set
#   BENCH_DRY_RUN      1 writes the stage, prints the plan and renders nothing; needs no Natron
#   BENCH_COMPARE      "a.jsonl b.jsonl": prints each shot's median and p95 on the two sides and their ratio, and the
#                      volume cost against its twin on each side; needs no Natron
#   BENCH_NOISE        the ratio change BENCH_COMPARE calls noise at the least (default 0.05)
#   BENCH_NOISE_S      the seconds of change BENCH_COMPARE calls noise at the least (default 0.1)
#   BENCH_REP_OFFSET   added to the rep number when picking the shot order, so launches of one rep each do not all
#                      run the shots in the same order (default 0)
#
# A render that errors or writes no image is recorded with its message and makes the script exit 3. Every render
# changes Seed, which the settings hash includes, so none is served from the node cache. Exit 1 is an error in
# the script itself.

import json
import math
import os
import sys
import time

DRY_RUN = os.environ.get("BENCH_DRY_RUN") == "1"
RENDER_DIR = os.environ.get("BENCH_RENDER_DIR", "/tmp")
OUT = os.environ.get("BENCH_OUT", "")
DEVICES = os.environ.get("BENCH_DEVICES", "CPU GPU").split()
REPS = int(os.environ.get("BENCH_REPS", "5"))
WARMUPS = int(os.environ.get("BENCH_WARMUPS", "1"))
SIZE = tuple(int(s) for s in os.environ.get("BENCH_SIZE", "640 360").split())
SAMPLES = int(os.environ.get("BENCH_SAMPLES", "3"))
VDB = os.environ.get("BENCH_VDB", os.path.join(os.getcwd(), "Tests", "fixtures", "volume-sphere.0001.vdb"))
PROFILE = os.environ.get("NATRON_UTILITY_PROFILE", "")
COMPARE = os.environ.get("BENCH_COMPARE", "").split()
NOISE = float(os.environ.get("BENCH_NOISE", "0.05"))
NOISE_S = float(os.environ.get("BENCH_NOISE_S", "0.1"))
REP_OFFSET = int(os.environ.get("BENCH_REP_OFFSET", "0"))
ANISOTROPY = os.environ.get("BENCH_VOLUME_ANISOTROPY", "").strip()
ANISOTROPY_LABEL = ANISOTROPY if ANISOTROPY else "none"
ABSORPTION = os.environ.get("BENCH_VOLUME_ABSORPTION", "").split()
if ABSORPTION and len(ABSORPTION) != 3:
    raise RuntimeError("BENCH_VOLUME_ABSORPTION must be three numbers, \"r g b\", got %r" % " ".join(ABSORPTION))
ABSORPTION_LABEL = " ".join(ABSORPTION) if ABSORPTION else "none"
EMISSION_RAMP = os.environ.get("BENCH_VOLUME_EMISSION_RAMP", "").strip() == "1"
EMISSION_RAMP_LABEL = "on" if EMISSION_RAMP else "none"
UTILITY_ID = "HdNatronUtilityRendererPlugin"
SHOTS = ("base", "fog", "smoke")
TWIN = {"fog": "base", "smoke": "base"}

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    renderSettingsPrimPath = "/Render/rendersettings"
    upAxis = "Y"
)

def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel camera = </World/Cam>
    }
}

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 24
        float horizontalAperture = 36
        float verticalAperture = 20.25
        float2 clippingRange = (0.1, 200)
        double3 xformOp:translate = (0, 0, 12)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "Backdrop"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-12, -12, -4), (12, -12, -4), (12, 12, -4), (-12, 12, -4)]
        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (interpolation = "vertex")
        color3f[] primvars:displayColor = [(0.6, 0.6, 0.6)]
    }

    def SphereLight "Spot" (
        prepend apiSchemas = ["ShapingAPI"]
    )
    {
        float inputs:intensity = 30000
        float inputs:radius = 0.1
        float inputs:shaping:cone:angle = 20
        float inputs:shaping:cone:softness = 0.2
        double3 xformOp:translate = (5, 0, 8)
        float xformOp:rotateY = 35
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateY"]
    }
}
"""


def log(msg):
    print("[utility-volume] " + msg)
    sys.stdout.flush()


def median(values):
    s = sorted(values)
    n = len(s)
    return s[n // 2] if n % 2 else 0.5 * (s[n // 2 - 1] + s[n // 2])


def percentile(values, p):
    s = sorted(values)
    return s[min(len(s) - 1, max(0, int(math.ceil(p * len(s))) - 1))]


def emit(record):
    if OUT:
        with open(OUT, "a") as f:
            f.write(json.dumps(record) + "\n")


def write_stage():
    path = os.path.join(RENDER_DIR, "utility_volume_bench.usda")
    with open(path, "w") as f:
        f.write(STAGE)
    return path


def relative_records(frames):
    """Summary and relative records of frame records: per (shot, device) median and p95, volume shots over their twin."""
    by_key = {}
    for r in frames:
        by_key.setdefault((r["shot"], r["device"]), []).append(r["seconds"])
    records = []
    for (shot, device), seconds in sorted(by_key.items()):
        records.append({"record": "summary", "shot": shot, "device": device, "frames": len(seconds),
                        "median_s": round(median(seconds), 4), "p95_s": round(percentile(seconds, 0.95), 4)})
    medians = {(r["shot"], r["device"]): r for r in records}
    for shot, twin in TWIN.items():
        for device in sorted(set(d for _, d in by_key)):
            a, b = medians.get((shot, device)), medians.get((twin, device))
            if a and b and b["median_s"] > 0:
                records.append({"record": "relative", "shot": shot, "twin": twin, "device": device,
                                "extra_s": round(a["median_s"] - b["median_s"], 4),
                                "median_ratio": round(a["median_s"] / b["median_s"], 3),
                                "p95_ratio": round(a["p95_s"] / b["p95_s"], 3) if b["p95_s"] > 0 else None})
    return records


def table(records):
    log("%-6s %-4s %6s %10s %10s" % ("shot", "dev", "frames", "median s", "p95 s"))
    for r in records:
        if r["record"] == "summary":
            log("%-6s %-4s %6d %10.3f %10.3f" % (r["shot"], r["device"], r["frames"], r["median_s"], r["p95_s"]))
    for r in records:
        if r["record"] == "relative":
            log("%-6s on %-4s against %-5s: %+.3fs, %.2fx at the median, %s at p95" % (
                r["shot"], r["device"], r["twin"], r["extra_s"], r["median_ratio"],
                ("%.2fx" % r["p95_ratio"]) if r["p95_ratio"] is not None else "-"))


def read_frames(paths):
    frames = []
    for path in paths:
        with open(path) as f:
            for line in f:
                try:
                    r = json.loads(line)
                except ValueError:
                    continue
                if r.get("record") == "frame" and r.get("seconds") is not None:
                    frames.append(r)
    return frames


def median_error(values):
    """Standard error of the median of a normal sample, with sigma taken from the median absolute deviation."""
    m = median(values)
    mad = median([abs(v - m) for v in values])
    return 1.4826 * mad * 1.2533 / math.sqrt(len(values))


def compare(paths):
    """Each shot's median and p95 on side A against side B, with whether the change is beyond the noise band."""
    sides = []
    for group in paths:
        files = group.split(",")
        sides.append(read_frames(files))
    if len(sides) != 2 or not sides[0] or not sides[1]:
        log("BENCH_COMPARE needs two result files with frame records")
        return 1
    for label, frames in zip("AB", sides):
        log("side %s, volume anisotropy %s, absorption colour %s, emission ramp %s" % (label, ", ".join(sorted(set(r.get("anisotropy", "none") for r in frames))),
                                                                                   ", ".join(sorted(set(r.get("absorption", "none") for r in frames))),
                                                                                   ", ".join(sorted(set(r.get("emission_ramp", "none") for r in frames)))))
        table(relative_records(frames))
    log("%-6s %-4s %10s %10s %7s %10s %10s %7s  %s" % ("shot", "dev", "A med s", "B med s", "ratio", "A p95 s", "B p95 s", "ratio", "verdict"))
    keys = sorted(set((r["shot"], r["device"]) for r in sides[0]) & set((r["shot"], r["device"]) for r in sides[1]))
    for key in keys:
        a = [r["seconds"] for r in sides[0] if (r["shot"], r["device"]) == key]
        b = [r["seconds"] for r in sides[1] if (r["shot"], r["device"]) == key]
        ma, mb = median(a), median(b)
        pa, pb = percentile(a, 0.95), percentile(b, 0.95)
        if ma <= 0 or mb <= 0:
            continue
        # The band is a rough 95% interval on the difference of the two medians. The standard error comes from the median absolute deviation, so one
        # slow rep cannot widen it the way a min-to-max range would; the floor in seconds covers short shots, where launch-to-launch variation of ~0.1 s
        # is several percent.
        se = math.hypot(median_error(a), median_error(b))
        spread = max(NOISE, NOISE_S / min(ma, mb), 2.0 * se / ma)
        change = mb / ma - 1.0 if ma > 0 else 0.0
        verdict = "within noise (%.0f%%)" % (100 * spread) if abs(change) <= spread else ("slower" if change > 0 else "faster")
        log("%-6s %-4s %10.3f %10.3f %7.2f %10.3f %10.3f %7.2f  %s" % (key[0], key[1], ma, mb, mb / ma if ma > 0 else 0, pa, pb, pb / pa if pa > 0 else 0, verdict))
        emit({"record": "compare", "shot": key[0], "device": key[1], "a_median_s": round(ma, 4), "b_median_s": round(mb, 4),
              "median_ratio": round(mb / ma, 3) if ma > 0 else None, "a_p95_s": round(pa, 4), "b_p95_s": round(pb, 4), "verdict": verdict,
              "a_anisotropy": sorted(set(r.get("anisotropy", "none") for r in sides[0])),
              "b_anisotropy": sorted(set(r.get("anisotropy", "none") for r in sides[1])),
              "a_absorption": sorted(set(r.get("absorption", "none") for r in sides[0])),
              "b_absorption": sorted(set(r.get("absorption", "none") for r in sides[1])),
              "a_emission_ramp": sorted(set(r.get("emission_ramp", "none") for r in sides[0])),
              "b_emission_ramp": sorted(set(r.get("emission_ramp", "none") for r in sides[1]))})
    return 0


def make(plugin_id):
    node = app.createNode(plugin_id)
    if node is None:
        raise RuntimeError("could not create " + plugin_id)
    return node


def utility_knobs(settings):
    names = [str(p.getScriptName()) for p in settings.getParams()]
    device = next((n for n in names if n.lower().startswith("natronutility") and n.endswith("Device")), None)
    if device is None:
        raise RuntimeError("the settings node has no Natron Utility Device parameter")
    prefix = device[:-len("Device")]
    knobs = {}
    for suffix in ("Device", "PixelSamples", "Seed"):
        param = settings.getParam(prefix + suffix)
        if param is None:
            raise RuntimeError("the settings node has no %s parameter" % (prefix + suffix))
        knobs[suffix] = param
    return knobs


def build(stage):
    """One chain per shot; returns {shot: (settings, render, writer, knobs, image path)}."""
    read = make("USDRead")
    read.getParam("filename").setValue(stage)
    fog = make("USDFogBox")
    fog.getParam("size").set(8.0, 8.0, 8.0)
    fog.getParam("center").set(0.0, 0.0, 0.0)
    fog.getParam("density").set(0.5)
    smoke = make("USDVolume")
    smoke.getParam("file").setValue(VDB)
    scenes = {"base": read}
    for shot, volume in (("fog", fog), ("smoke", smoke)):
        merge = make("USDMerge")
        merge.connectInput(0, read)
        merge.connectInput(1, volume)
        scenes[shot] = merge
        if ANISOTROPY or ABSORPTION or EMISSION_RAMP:
            # The Fog Box and USDVolume each bind a material of their own and expose no anisotropy, absorption
            # colour or emission ramp, so a material assigned downstream to the volume's prim is the only way to set them.
            material = make("USDVolumeMaterial")
            if ANISOTROPY:
                material.getParam("anisotropy").set(float(ANISOTROPY))
            if ABSORPTION:
                # ColorParam.set always takes r, g, b and a; a 3-channel colour ignores the a.
                material.getParam("absorptionColor").set(*([float(v) for v in ABSORPTION] + [1.0]))
            if EMISSION_RAMP:
                material.getParam("emissionMode").set(1)
                material.getParam("emissionStrength").set(1.0)
            assign = make("USDAssignMaterial")
            assign.getParam("primPattern").setValue(volume.getParam("primPath").getValue())
            assign.connectInput(0, merge)
            assign.connectInput(1, material)
            scenes[shot] = assign
    chains = {}
    for shot in SHOTS:
        settings = make("USDRenderSettings")
        settings.connectInput(0, scenes[shot])
        render = make("USDRender")
        render.connectInput(0, settings)
        path = os.path.join(RENDER_DIR, "utility_volume_%s.png" % shot)
        writer = app.createWriter(path)
        writer.connectInput(0, render)
        working = writer.getParam("ocioWorkingSpace")
        colorspace = writer.getParam("colorspace")
        if working is not None and colorspace is not None:
            colorspace.set(working.get())
        chains[shot] = [settings, render, writer, None, path]
    app.getProjectParam("frameRange").set(1, 1)
    for shot in SHOTS:
        settings = chains[shot][0]
        settings.getParam("defaultRenderer").set(UTILITY_ID)
        settings.getParam("NatronParamFormatSize").set(SIZE[0], SIZE[1])
        chains[shot][3] = utility_knobs(settings)
    return chains


def profile_total_ms(path, offset):
    """(total_ms of the last finished profile record past offset, the new offset)."""
    if not path or not os.path.isfile(path):
        return None, offset
    with open(path, "rb") as f:
        f.seek(offset)
        data = f.read()
    cut = data.rfind(b"\n") + 1
    total = None
    for line in data[:cut].decode("utf-8", "replace").splitlines():
        try:
            r = json.loads(line)
        except ValueError:
            continue
        if r.get("record") == "utility_profile" and r.get("finished"):
            total = r.get("total_ms")
    return total, offset + cut


def run():
    stage = write_stage()
    chains = build(stage)
    failures = []
    state = {"seed": 0, "offset": os.path.getsize(PROFILE) if PROFILE and os.path.isfile(PROFILE) else 0}

    def render_once(shot, device):
        settings, render, writer, knobs, path = chains[shot]
        state["seed"] += 1
        knobs["Device"].set(device)
        knobs["PixelSamples"].set(SAMPLES)
        knobs["Seed"].set(state["seed"])
        if os.path.isfile(path):
            os.remove(path)
        t0 = time.time()
        app.render(writer, 1, 1)
        elapsed = time.time() - t0
        message = str(render.getPersistentMessage() or "")
        total, state["offset"] = profile_total_ms(PROFILE, state["offset"])
        if not os.path.isfile(path):
            failures.append("%s on %s: %s" % (shot, device, message or "no image written"))
            return None, message, total
        return elapsed, message, total

    for device in DEVICES:
        for shot in SHOTS:
            for _ in range(WARMUPS):
                render_once(shot, device)
    log("volume anisotropy: " + ANISOTROPY_LABEL)
    log("volume absorption colour: " + ABSORPTION_LABEL)
    log("volume emission ramp: " + EMISSION_RAMP_LABEL)
    frames = []
    for rep in range(REPS):
        order = SHOTS if (rep + REP_OFFSET) % 2 == 0 else tuple(reversed(SHOTS))
        for device in DEVICES:
            for shot in order:
                elapsed, message, total = render_once(shot, device)
                if elapsed is None:
                    continue
                record = {"record": "frame", "shot": shot, "device": device, "rep": rep, "seconds": round(elapsed, 4),
                          "profile_total_ms": total, "message": message, "width": SIZE[0], "height": SIZE[1], "samples": SAMPLES, "anisotropy": ANISOTROPY_LABEL, "absorption": ABSORPTION_LABEL, "emission_ramp": EMISSION_RAMP_LABEL}
                frames.append(record)
                emit(record)
                log("%-6s %-4s rep %d: %.3fs%s" % (shot, device, rep, elapsed, "" if total is None else " (profile %.0f ms)" % total))
    records = relative_records(frames)
    for r in records:
        r["anisotropy"] = ANISOTROPY_LABEL
        r["absorption"] = ABSORPTION_LABEL
        r["emission_ramp"] = EMISSION_RAMP_LABEL
        emit(r)
    if records:
        table(records)
    for failure in failures:
        log("FAILED " + failure)
    return 3 if failures else 0


def main():
    if COMPARE:
        return compare(COMPARE)
    if not os.path.isabs(RENDER_DIR) or not os.path.isdir(RENDER_DIR):
        raise RuntimeError("BENCH_RENDER_DIR must be an absolute existing directory, got %r" % RENDER_DIR)
    if DRY_RUN:
        log("stage " + write_stage())
        for device in DEVICES:
            log("would render %s on %s: %d warmup and %d timed at %dx%d, %d pixel samples, volume anisotropy %s, absorption colour %s, emission ramp %s" % (", ".join(SHOTS), device, WARMUPS, REPS, SIZE[0], SIZE[1], SAMPLES, ANISOTROPY_LABEL, ABSORPTION_LABEL, EMISSION_RAMP_LABEL))
        return 0
    return run()


# A script that returns makes NatronRenderer render every Write over the project's range afterwards; leaving through
# os._exit skips that.
try:
    code = main()
except Exception:
    import traceback
    traceback.print_exc()
    code = 1
sys.stdout.flush()
sys.stderr.flush()
os._exit(code)
