# Natron Utility, Ray mode against Raster mode, on a card carrying a projected plate, seen by a camera that pans
# while the card slides and turns, over an open shutter. Each session renders frames 1 to BENCH_FRAMES one after the
# other in one mode at one pass count, each frame its own one-frame render of a Write, so every frame is timed on
# its own while the renderer keeps its state from frame to frame as an artist's sequence render does. Ray draws
# passes samples a pixel, Raster passes passes, so both modes take the same number of samples.
# Run inside NatronRenderer; utility_raster_bench.sh runs it from an AppImage:
#
#   BENCH_OUT=results.jsonl NATRON_UTILITY_PROFILE=profile.jsonl NatronRenderer -b tools/bench/utility_raster_bench.py
#
# Graph: USDRead of a generated stage (a camera whose translation is time-sampled, a quad whose translation and
# rotation are time-sampled) into USDAssignMaterial, which binds a USDProject3D (a CheckerBoard seen through a
# static USDCamera) to the quad, into USDRenderSettings (Natron Utility, Override Shutter on, a one-frame shutter
# centred on the frame by the default Shutter Offset) into USDRender into a timing Write (an uncompressed half-float
# EXR by default) and a PNG Write the blur gate reads.
#
# The projector stands still while the render camera pans, so the plate, fixed in the world, smears across the
# frame; a projector moving with the camera, or a card moving alone under a static projector, renders a sharp plate
# whatever the shutter does. The card's own move blurs its silhouette against the empty background. The moves swing
# back and forth between half frames, so every frame's shutter sees the same amount of motion.
#
# Each mode's frame times are fitted to fixed + per_pass * passes over the pass counts, separating what a frame costs
# whatever its samples from what each pass or sample adds. With NATRON_UTILITY_PROFILE set, the renderer's stage
# timings of every frame are read back and fitted the same way, stage by stage, for frame 1 and for frames 2+ apart;
# the profile's spans inside each render's wall are tabled by their own time, with the share of the wall they cover.
#
# Environment:
#   BENCH_RENDER_DIR   absolute existing directory for the stage, the EXRs and the blur gate's PNGs (default /tmp)
#   BENCH_OUT          JSON-lines file the results are appended to: one "frame" record per timed frame, one "fit"
#                      record per mode, one "stage_fit" record per mode when profiled, one "ray_per_sample" and one
#                      "speedup" record, then one "blur" record per mode and gated pass count and one "difference"
#                      record per gated pass count (default none)
#   BENCH_PASSES       pass counts, space separated, each a square as Ray takes side * side samples (default
#                      "1 4 16 64")
#   BENCH_FRAMES       consecutive frames a session renders, from frame 1 (default 6)
#   BENCH_SESSIONS     sessions per mode and pass count (default 3); the modes and pass counts alternate session by
#                      session, so clock and thermal drift lands on all of them
#   BENCH_WARMUPS      untimed renders of frame 1 per mode and pass count first, for pipelines and device tables
#                      (default 1)
#   BENCH_OUTPUT       exr (default) or png, what the timing Write encodes; png pays a 1080p PNG encode a frame
#   BENCH_BLUR_PASSES  the smallest pass count the blur gate checks (default 16); fewer samples cannot show a smear
#   BENCH_SPEEDUP_AT   the sample count the fitted Ray over Raster speedup is given at (default 32)
#   BENCH_RAY_BASELINE_MS  the Ray per-sample cost the fitted one is compared with (default 97, the RTX 3060 figure
#                      at 1920x1080 with a PNG Write), and its target, a third of it
#   BENCH_SIZE         "W H" of the frame (default "1920 1080")
#   BENCH_DEVICE       Natron Utility Device, GPU or CPU (default GPU); on the CPU Raster falls back to Ray, which
#                      fails the bench, so CPU only checks the scene and the blur gate
#   BENCH_PIXEL_FILTER Natron Utility Pixel Filter label, e.g. Box (default: the renderer's default)
#   BENCH_VIEWER       1 also runs the viewer-equivalent sessions after the others, "only" runs nothing else: Raster,
#                      colour only, BENCH_VIEWER_FRAMES consecutive frames (default 12) a session, BENCH_SESSIONS
#                      sessions at each of BENCH_VIEWER_PASSES (default "1 4"). Each frame is reported as the Write's
#                      wall time and as the wall time of the renderer's HydraRender call from the profile, which is
#                      what a viewer waits for without the graph around it or any encode; one "viewer_frame" record a
#                      frame, one "viewer" record a pass count with the medians and the per-stage means
#   BENCH_SEQUENCE     1 also renders, after the timed sessions, frames 1 to BENCH_FRAMES as one render per mode and
#                      pass count, one "sequence" record each: its wall against the one-frame renders, and from the
#                      profile's spans whether the Write of each frame ran while the next frame's region rendered
#   BENCH_PLATES       N > 0 renders the heavy animated-texture case instead: the card becomes N strips, each with its
#                      own USDProject3D whose plate is a CheckerBoard of the project format BENCH_PLATE_FORMAT (default
#                      4K_DCP, 4096x2160) with its colour keyed at every frame, so every plate is a new texture every
#                      frame, as a projected image sequence is. Raster only, BENCH_PASSES default "1 32" (the pass
#                      counts need not be squares), no blur gate. After the stage tables, a "texture cost" table
#                      sets the texture path (the plates' renders and exports, decode, convert, mips, texel pack and
#                      upload with its device time) against the passes and the Write, for frame 1 and frames 2+,
#                      and one "texture_cost" record a mode, pass count and frame group is written
#   BENCH_PLATES_STATIC  1 leaves the plates' colour unkeyed, so the same table shows what unchanged textures cost
#   NATRON_UTILITY_PROFILE  the renderer's profile, one JSON line a frame; read back when set
#   BENCH_DRY_RUN      1 writes the stage, prints the plan and renders nothing; needs no Natron
#   BENCH_BLUR_CHECK   space-separated PNG paths: prints each one's blur record and exits 3 if any shows no blur;
#                      needs no Natron
#   BENCH_PROFILE_REPORT  a profile JSON-lines file: prints its per-stage tables and fits; needs no Natron
#   BENCH_ANALYTIC     the Tests binary (build/release/Tests/Tests): runs its BenchAnalyticRasterQualityAndCost
#                      test, which draws four scenes as Raster frames a pass a time at 32 and 64 passes and from
#                      analytic lists of 4 and 8 slots at 32 and 64 passes, and approximately from 4 and 8 real
#                      steps spread along their motion, against a frame drawn a pass a time at many passes, then
#                      prints each record and tables them, the shaded column an approximate mode's real steps;
#                      needs no Natron. With
#                      NATRON_UTILITY_PROFILE unset the renderer's profile goes to a temporary file, so the records
#                      carry GPU time and stages. NATRON_UTILITY_RASTER_BENCH_FULL=1 makes it HD frames against a
#                      1024-pass reference. Modes are the lines of benchModes() in the test. Exits 3 when the test
#                      fails or prints no record
#   BENCH_ANALYTIC_LOG  the saved output of that test: prints its records and table; needs no Natron
#
# A render that comes back with the "Render Mode is Raster, but the frame was rendered in Ray mode" warning, or
# that errors, is recorded with its message and makes the script exit 3, so a Ray time is never read as Raster.
# So does a PNG of either mode at a gated pass count whose plate edges or card silhouette are not smeared wider than
# the blur gate, or a Ray and a Raster image that are identical. Exit 1 is an error in the script itself.
# Every session changes Seed, which the settings hash includes, so no frame is served from the node cache.

import json
import math
import os
import struct
import sys
import time
import zlib

DRY_RUN = os.environ.get("BENCH_DRY_RUN") == "1"
RENDER_DIR = os.environ.get("BENCH_RENDER_DIR", "/tmp")
OUT = os.environ.get("BENCH_OUT", "")
PLATES = int(os.environ.get("BENCH_PLATES", "0"))
PLATE_FORMAT = os.environ.get("BENCH_PLATE_FORMAT", "4K_DCP")
PLATES_STATIC = os.environ.get("BENCH_PLATES_STATIC", "0") == "1"
PASSES = [int(s) for s in os.environ.get("BENCH_PASSES", "1 32" if PLATES else "1 4 16 64").split()]
FRAMES = int(os.environ.get("BENCH_FRAMES", "6"))
SESSIONS = int(os.environ.get("BENCH_SESSIONS", "3"))
WARMUPS = int(os.environ.get("BENCH_WARMUPS", "1"))
OUTPUT = os.environ.get("BENCH_OUTPUT", "exr")
BLUR_PASSES = int(os.environ.get("BENCH_BLUR_PASSES", "16"))
SPEEDUP_AT = int(os.environ.get("BENCH_SPEEDUP_AT", "32"))
RAY_BASELINE_MS = float(os.environ.get("BENCH_RAY_BASELINE_MS", "97"))
SIZE = tuple(int(s) for s in os.environ.get("BENCH_SIZE", "1920 1080").split())
DEVICE = os.environ.get("BENCH_DEVICE", "GPU")
BLUR_CHECK = os.environ.get("BENCH_BLUR_CHECK", "").split()
PROFILE_REPORT = os.environ.get("BENCH_PROFILE_REPORT", "")
PROFILE = os.environ.get("NATRON_UTILITY_PROFILE", "")
PIXEL_FILTER = os.environ.get("BENCH_PIXEL_FILTER", "")
VIEWER = os.environ.get("BENCH_VIEWER", "0")
VIEWER_FRAMES = int(os.environ.get("BENCH_VIEWER_FRAMES", "12"))
VIEWER_PASSES = [int(s) for s in os.environ.get("BENCH_VIEWER_PASSES", "1 4").split()]
SEQUENCE = os.environ.get("BENCH_SEQUENCE", "0") == "1"
UTILITY_ID = "HdNatronUtilityRendererPlugin"
FALLBACK_TEXT = "Render Mode is Raster, but"
MODES = ("Raster",) if PLATES else ("Ray", "Raster")

STAGE_HEAD = """#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 24
        float horizontalAperture = 36
        float verticalAperture = 20.25
        float2 clippingRange = (0.1, 200)
        double shutter:open = -0.5
        double shutter:close = 0.5
        double3 xformOp:translate.timeSamples = {%(camera)s}
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

%(cards)s}
"""


CARD_BODY = """        double3 xformOp:translate.timeSamples = {%(card)s}
        float xformOp:rotateY.timeSamples = {%(turn)s}
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateY"]
"""
MESH_BODY = """        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = %(points)s
"""


def stage_text(frames):
    # Each frame's shutter runs from one half frame to the next, so the samples sit there and alternate.
    times = [k + 0.5 for k in range(-1, frames + 1)]

    def sign(k):
        return 1 if k % 2 == 0 else -1

    camera = ", ".join("%g: (%g, 0, 10)" % (t, 0.25 * sign(k)) for k, t in enumerate(times, -1))
    card = ", ".join("%g: (%g, 0, 0)" % (t, -0.3 * sign(k)) for k, t in enumerate(times, -1))
    turn = ", ".join("%g: %g" % (t, 4 * sign(k)) for k, t in enumerate(times, -1))
    moves = {"card": card, "turn": turn}
    if PLATES == 0:
        cards = '    def Mesh "Card"\n    {\n' + MESH_BODY % {"points": "[(-6, -4, 0), (6, -4, 0), (6, 4, 0), (-6, 4, 0)]"} + CARD_BODY % moves + "    }\n"
    else:
        # The plates tile the same 12 by 8 card, one strip each, so every plate is seen and none hides another.
        width = 12.0 / PLATES
        cards = '    def Xform "Card"\n    {\n' + CARD_BODY % moves
        for k in range(PLATES):
            left = -6.0 + k * width
            points = "[(%g, -4, 0), (%g, -4, 0), (%g, 4, 0), (%g, 4, 0)]" % (left, left + width, left + width, left)
            cards += '        def Mesh "Tile%d"\n        {\n' % k + MESH_BODY % {"points": points} + "        }\n"
        cards += "    }\n"
    return STAGE_HEAD % {"camera": camera, "cards": cards}


# Over the one-frame shutter of any frame the camera pans 0.5 units, so the plate at the card's depth moves 0.5 / 15
# of the frame width (a 24 mm lens on a 36 mm back, 10 units away): its edges smear over about W / 30 pixels, of
# which the 20 to 80 percent span is 60 percent. The card's slide and turn both carry its left and right edges the
# other way from the pan, so its silhouette smears further. A sharp edge spans one or two pixels.
# The rows cross the middles of checker squares (120 px boxes on the 1080-line plate, which fills the frame
# height), so no row runs along a horizontal edge, which would read as one long smear.
ROWS = (300 / 1080.0, 420 / 1080.0, 660 / 1080.0)
EXTREME = 0.2


def blur_gate_px(width):
    return max(3.0, width / 240.0)


def log(msg):
    print("[utility-raster] " + msg)
    sys.stdout.flush()


def median(values):
    s = sorted(values)
    n = len(s)
    return s[n // 2] if n % 2 else 0.5 * (s[n // 2 - 1] + s[n // 2])


def percentile(values, p):
    """The p quantile of values, p a fraction in [0, 1]; None for no values."""
    if not values:
        return None
    s = sorted(values)
    return s[min(len(s) - 1, max(0, int(math.ceil(p * len(s))) - 1))]


def summary(values):
    return {"median_s": round(median(values), 4), "p95_s": round(percentile(values, 0.95), 4), "min_s": round(min(values), 4),
            "mean_s": round(sum(values) / len(values), 4)}


def read_png_rows(path, rows):
    # Natron's Python has no imaging module, so the rows the blur gate reads are decoded here.
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise RuntimeError(path + " is not a PNG")
    pos = 8
    idat = []
    header = None
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
    width, height, depth, color, _, _, interlace = header
    if color not in (2, 6) or depth not in (8, 16) or interlace:
        raise RuntimeError("%s: colour type %d, depth %d, interlace %d is not read here" % (path, color, depth, interlace))
    channels = 4 if color == 6 else 3
    bpp = channels * depth // 8
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat))
    last = max(rows)
    prev = bytearray(stride)
    out = {}
    for y in range(last + 1):
        start = y * (stride + 1)
        kind = raw[start]
        line = bytearray(raw[start + 1:start + 1 + stride])
        if kind == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 0xFF
        elif kind == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif kind == 3:
            for i in range(stride):
                left = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif kind == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else (b if pb <= pc else c))) & 0xFF
        if y in rows:
            step = depth // 8
            rgba = []
            for x in range(width):
                px = [line[x * bpp + k * step] for k in range(channels)]
                rgba.append(tuple(px) if channels == 4 else tuple(px) + (255,))
            out[y] = rgba
        prev = line
    return width, height, out


def transitions(values, low, high):
    count = 0
    side = None
    for v in values:
        if v is None:
            side = None
            continue
        here = "low" if v <= low else ("high" if v >= high else None)
        if here is None:
            continue
        if side is not None and here != side:
            count += 1
        side = here
    return count


def smoothed(values, radius):
    out = []
    for i in range(len(values)):
        window = [v for v in values[max(0, i - radius):i + radius + 1] if v is not None]
        out.append(None if values[i] is None or not window else sum(window) / len(window))
    return out


def edge_width(values, low, high, radius):
    # Ray mode gives each sample its own shutter time, so a smear is dithered rather than a ramp: edges are counted
    # on a smoothed row, where the dither cannot flip a pixel from one side to the other, and the pixels between
    # the extremes on the row itself.
    edges = transitions(smoothed(values, radius), low, high)
    between = sum(1 for v in values if v is not None and low < v < high)
    return edges, between


def blur_record(path):
    with open(path, "rb") as f:
        f.seek(16)
        width, height = struct.unpack(">II", f.read(8))
    rows = sorted(set(int(height * r) for r in ROWS))
    width, height, decoded = read_png_rows(path, rows)
    radius = max(1, width // 160)
    plate = [0, 0]
    silhouette = [0, 0]
    for y in rows:
        line = decoded[y]
        edges, between = edge_width([p[3] for p in line], 8, 247, radius)
        silhouette[0] += edges
        silhouette[1] += between
        luma = [(0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) if p[3] == 255 else None for p in line]
        covered = sorted(v for v in luma if v is not None)
        if not covered:
            continue
        lo = covered[len(covered) // 20]
        hi = covered[-1 - len(covered) // 20]
        if hi - lo < 20:
            continue
        span = hi - lo
        edges, between = edge_width(luma, lo + EXTREME * span, hi - EXTREME * span, radius)
        plate[0] += edges
        plate[1] += between
    gate = blur_gate_px(width)
    plate_px = float(plate[1]) / plate[0] if plate[0] else 0.0
    silhouette_px = float(silhouette[1]) / silhouette[0] if silhouette[0] else 0.0
    return {"record": "blur", "path": path, "width": width, "height": height, "rows": rows, "gate_px": round(gate, 2),
            "plate_edges": plate[0], "plate_edge_px": round(plate_px, 2), "silhouette_edges": silhouette[0],
            "silhouette_edge_px": round(silhouette_px, 2), "blurred": plate_px >= gate and silhouette_px >= gate,
            "luma": [[(0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) * p[3] / 255.0 for p in decoded[y]] for y in rows]}


def blur_failure(record):
    if record["blurred"]:
        return None
    return "%s: too little motion blur, plate edges %.1f px over %d edges, silhouette %.1f px over %d edges, gate %.1f px" % (
        record["path"], record["plate_edge_px"], record["plate_edges"], record["silhouette_edge_px"], record["silhouette_edges"], record["gate_px"])


def mean_difference(a, b):
    total, count = 0.0, 0
    for row_a, row_b in zip(a["luma"], b["luma"]):
        for va, vb in zip(row_a, row_b):
            total += abs(va - vb)
            count += 1
    return total / count if count else 0.0


def public(record):
    return dict((k, v) for k, v in record.items() if k != "luma")


def write_stage():
    path = os.path.join(RENDER_DIR, "utility_raster_bench.usda")
    with open(path, "w") as f:
        f.write(stage_text(FRAMES))
    return path


def side_of(passes):
    if PLATES:
        return passes
    side = int(round(math.sqrt(passes)))
    if passes < 1 or side * side != passes:
        raise RuntimeError("BENCH_PASSES holds %d, which is not a square: Ray draws side * side samples a pixel" % passes)
    return side


def gated(passes):
    return not PLATES and passes >= BLUR_PASSES


def plan():
    lines = []
    for passes in VIEWER_PASSES if VIEWER in ("1", "only") else []:
        lines.append("viewer-equivalent Raster %d passes: %d sessions of frames 1-%d, colour only, at %dx%d" % (
            passes, SESSIONS, VIEWER_FRAMES, SIZE[0], SIZE[1]))
    if VIEWER == "only":
        return lines
    for passes in PASSES:
        for m in MODES:
            lines.append("%s %d passes (Pixel Samples %d): %d sessions of frames 1-%d to %s after %d warmups at %dx%d" % (
                m, passes, side_of(passes), SESSIONS, FRAMES, OUTPUT.upper(), WARMUPS, SIZE[0], SIZE[1]))
    if SEQUENCE:
        for passes in PASSES:
            for m in MODES:
                lines.append("%s %d passes: frames 1-%d as one render to %s" % (m, passes, FRAMES, OUTPUT.upper()))
    for passes in PASSES:
        if gated(passes):
            lines.append("blur gate: frame 1 of both modes at %d passes to PNG" % passes)
    return lines


def emit(record):
    if OUT:
        with open(OUT, "a") as f:
            f.write(json.dumps(record) + "\n")


def fit(points):
    """Least squares of y = fixed + per_pass * x; None without two distinct x."""
    if len(set(x for x, _ in points)) < 2:
        return None
    n = float(len(points))
    mx = sum(x for x, _ in points) / n
    my = sum(y for _, y in points) / n
    sxx = sum((x - mx) ** 2 for x, _ in points)
    sxy = sum((x - mx) * (y - my) for x, y in points)
    slope = sxy / sxx
    fixed = my - slope * mx
    total = sum((y - my) ** 2 for _, y in points)
    residual = sum((y - fixed - slope * x) ** 2 for x, y in points)
    return {"fixed": fixed, "per_pass": slope, "r2": 1.0 - residual / total if total > 0 else 1.0, "points": len(points)}


class ProfileTail(object):
    """The profile records the renderer appended since the last read."""

    def __init__(self, path):
        self.path = path
        self.hydra = []
        self.spans = []
        self.offset = os.path.getsize(path) if os.path.isfile(path) else 0

    def read_new(self):
        if not os.path.isfile(self.path):
            return []
        with open(self.path, "rb") as f:
            f.seek(self.offset)
            data = f.read()
        # A line still being written is left for the next read.
        cut = data.rfind(b"\n") + 1
        self.offset += cut
        text = data[:cut].decode("utf-8", "replace")
        self.hydra = parse_profile(text, "hydra_profile")
        self.spans = parse_profile(text, "span")
        return parse_profile(text)


def parse_profile(text, kind="utility_profile"):
    records = []
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            record = json.loads(line)
        except ValueError:
            continue
        if record.get("record") == kind:
            records.append(record)
    return records


def frame_profile(records):
    """The finished record of one render; a frame restarted by a cancel leaves unfinished ones before it."""
    done = [r for r in records if r.get("finished")]
    return done[-1] if done else None


def unstaged_per_pass(r):
    """The time inside a frame's passes that no stage covers, a pass."""
    passes = len(r.get("pass_times_ms", [])) or 1
    staged = sum(stage.get("in_passes_ms", 0.0) for stage in r["stages"].values())
    return (r["pass_ms"]["sum"] - staged) / passes


def stage_report(records, label="all frames"):
    """Prints a per-stage table per mode from finished profile records and returns each mode's stage fits."""
    fits = {}
    for mode in MODES:
        mine = [r for r in records if r.get("finished") and r.get("mode") == mode]
        if not mine:
            continue
        counts = sorted(set(int(r["passes_wanted"]) for r in mine))
        stages = []
        for r in mine:
            for name in r["stages"]:
                if name not in stages:
                    stages.append(name)
        rows = [("total", lambda r: r["total_ms"]), ("outside passes", lambda r: r["outside_passes_ms"]),
                ("pass mean", lambda r: r["pass_ms"]["mean"]), ("unstaged", lambda r: r["unstaged_ms"]),
                ("unstaged per pass", unstaged_per_pass), ("submits", lambda r: float(r["submits"]))]
        rows += [(name, (lambda n: lambda r: r["stages"].get(n, {}).get("ms", 0.0))(name)) for name in stages]
        devices = sorted(set(r.get("device", "") for r in mine))
        log("%s per-stage profile, %s, ms per frame (mean over %d frames; device %s; fixed and per pass fitted over passes)" % (
            mode, label, len(mine), ", ".join(devices)))
        header = "  %-20s %10s %10s %6s" % ("stage", "fixed", "per pass", "r2") + "".join(" %10s" % ("%d p" % c) for c in counts)
        log(header)
        mode_fits = {}
        for name, value in rows:
            by_count = {}
            points = []
            for r in mine:
                v = value(r)
                c = int(r["passes_wanted"])
                by_count.setdefault(c, []).append(v)
                points.append((c, v))
            f = fit(points)
            if f is not None and name not in ("pass mean", "unstaged per pass"):
                mode_fits[name] = {"fixed_ms": round(f["fixed"], 3), "per_pass_ms": round(f["per_pass"], 4), "r2": round(f["r2"], 4)}
            cells = "".join(" %10.3f" % (sum(by_count[c]) / len(by_count[c])) for c in counts)
            if f is None or name in ("pass mean", "unstaged per pass"):
                log("  %-20s %10s %10s %6s%s" % (name, "-", "-", "-", cells))
            else:
                log("  %-20s %10.3f %10.4f %6.3f%s" % (name, f["fixed"], f["per_pass"], f["r2"], cells))
        fits[mode] = mode_fits
    return fits


TEXTURE_STAGES = ("texture_decode", "texture_convert", "texture_mips", "texel_pack", "texture_upload")
TEXTURE_SPANS = ("live_texture_render", "live_texture_export")


def texture_cost(profile, attribution, writer_name):
    """One frame's texture path, from its profile record and its span attribution: each texture stage's and span's own
    time, the upload's device time, and the passes and the Write to set them against."""
    stages = profile["stages"] if profile else {}
    own = attribution["own_ms"] if attribution else {}
    cost = dict((name, stages.get(name, {}).get("ms", 0.0)) for name in TEXTURE_STAGES)
    cost.update((name, own.get(name, 0.0)) for name in TEXTURE_SPANS)
    cost["texture_upload_gpu_ms"] = stages.get("texture_upload", {}).get("gpu_ms", 0.0)
    cost["passes_ms"] = profile["pass_ms"]["sum"] if profile else 0.0
    cost["raster_gpu_ms"] = profile.get("raster_gpu_ms", 0.0) if profile else 0.0
    cost["write_ms"] = own.get("scheduler_task " + writer_name, 0.0)
    cost["wall_ms"] = attribution["wall_ms"] if attribution else 0.0
    cost["textures_ms"] = sum(cost[name] for name in TEXTURE_STAGES + TEXTURE_SPANS)
    return cost


def texture_report(frames, label):
    """Prints, per pass count, the mean texture path against the passes and the Write over frames that carry one, and
    says whether the textures cost more than every other part; one "texture_cost" record each."""
    mine = [r for r in frames if r.get("texture")]
    if not mine:
        return
    rows = list(TEXTURE_SPANS) + list(TEXTURE_STAGES) + ["texture_upload_gpu_ms"]
    for mode in MODES:
        counts = sorted(set(r["passes"] for r in mine if r["mode"] == mode))
        if not counts:
            continue
        log("%s texture cost, %s, ms per frame (mean over frames; %d plates of %s, %s)" % (
            mode, label, PLATES, PLATE_FORMAT, "unchanged" if PLATES_STATIC else "new every frame"))
        log("  %-28s" % "" + "".join(" %10s" % ("%d p" % c) for c in counts))
        means = {}
        for c in counts:
            here = [r["texture"] for r in mine if r["mode"] == mode and r["passes"] == c]
            means[c] = dict((k, sum(t[k] for t in here) / len(here)) for k in here[0])
            means[c]["frames"] = len(here)
        table = [(name, name) for name in rows] + [("texture path total (cpu)", "textures_ms"), ("raster passes (host)", "passes_ms"),
                                                    ("raster passes (device)", "raster_gpu_ms"), ("Write", "write_ms"), ("wall", "wall_ms")]
        for title, key in table:
            log("  %-28s%s" % (title, "".join(" %10.3f" % means[c][key] for c in counts)))
        for c in counts:
            m = means[c]
            others = {"raster passes": m["passes_ms"], "Write": m["write_ms"]}
            biggest = max(others, key=others.get)
            verdict = "textures cost more than %s" % biggest if m["textures_ms"] > others[biggest] else "%s costs more than the textures" % biggest
            share = 100.0 * m["textures_ms"] / m["wall_ms"] if m["wall_ms"] > 0 else float("nan")
            log("  %d passes: texture path %.1f ms of %.1f ms wall (%.0f%%), passes %.1f ms, Write %.1f ms: %s" % (
                c, m["textures_ms"], m["wall_ms"], share, m["passes_ms"], m["write_ms"], verdict))
            emit({"record": "texture_cost", "mode": mode, "frames_group": label, "passes": c, "plates": PLATES, "plate_format": PLATE_FORMAT,
                  "static": PLATES_STATIC, "mean_ms": dict((k, round(v, 3)) for k, v in m.items())})


def span_key(span):
    # A scheduler task is one node's: tasks of different nodes are told apart.
    if span["name"] == "scheduler_task" and span.get("node"):
        return "scheduler_task " + span["node"]
    return span["name"]


def union_ms(intervals):
    total, end = 0.0, None
    for a, b in sorted(intervals):
        if end is None or a > end:
            total += b - a
            end = b
        elif b > end:
            total += b - end
            end = b
    return total


def span_attribution(spans, start, end):
    """What the profile's spans say about one render's wall, start to end on the steady clock in ms: each span name's
    own time (less the spans nested in it on its thread), summed over threads, and how much of the wall any span
    covers."""
    inside = []
    for span in spans:
        a = max(start, float(span["start_mono_ms"]))
        b = min(end, float(span["mono_ms"]))
        if b > a:
            inside.append((a, b, span.get("tid"), span_key(span)))
    own = {}
    by_thread = {}
    for a, b, tid, key in inside:
        by_thread.setdefault(tid, []).append((a, -b, key))
    for items in by_thread.values():
        items.sort()
        stack = []
        for a, negative_b, key in items:
            b = -negative_b
            while stack and stack[-1][1] <= a:
                stack.pop()
            if stack and b <= stack[-1][1]:
                own[stack[-1][2]] = own.get(stack[-1][2], 0.0) - (b - a)
            own[key] = own.get(key, 0.0) + (b - a)
            stack.append((a, b, key))
    wall = end - start
    covered = union_ms([(a, b) for a, b, _, _ in inside])
    first = min([a for a, _, _, _ in inside]) if inside else end
    last = max([b for _, b, _, _ in inside]) if inside else start
    return {"wall_ms": round(wall, 3), "covered_ms": round(covered, 3), "uncovered_ms": round(wall - covered, 3),
            "covered_fraction": round(covered / wall, 4) if wall > 0 else None, "before_first_span_ms": round(first - start, 3),
            "after_last_span_ms": round(end - last, 3), "spans": len(inside), "own_ms": dict((k, round(v, 3)) for k, v in own.items())}


def span_report(frames, label):
    """Prints, per mode, each span's own time a frame and the share of the wall the spans cover, by pass count."""
    for mode in MODES:
        mine = [r for r in frames if r["mode"] == mode and r.get("attribution")]
        if not mine:
            continue
        counts = sorted(set(r["passes"] for r in mine))
        names = {}
        for r in mine:
            for name, ms in r["attribution"]["own_ms"].items():
                names[name] = names.get(name, 0.0) + ms
        log("%s span attribution, %s, ms per frame (mean over %d frames; own time, nested spans taken out, summed over threads)" % (
            mode, label, len(mine)))
        log("  %-36s" % "span" + "".join(" %10s" % ("%d p" % c) for c in counts))
        rows = [("wall", "wall_ms"), ("covered by spans", "covered_ms"), ("covered by none", "uncovered_ms"),
                ("before the first span", "before_first_span_ms"), ("after the last span", "after_last_span_ms")]
        for title, field in rows:
            cells = []
            for c in counts:
                values = [r["attribution"][field] for r in mine if r["passes"] == c]
                cells.append(" %10.3f" % (sum(values) / len(values)))
            log("  %-36s%s" % (title, "".join(cells)))
        cells = []
        for c in counts:
            values = [r["attribution"]["covered_fraction"] for r in mine if r["passes"] == c and r["attribution"]["covered_fraction"] is not None]
            cells.append(" %9.1f%%" % (100.0 * sum(values) / len(values)) if values else " %10s" % "-")
        log("  %-36s%s" % ("covered share", "".join(cells)))
        for name in sorted(names, key=lambda n: -names[n]):
            cells = []
            for c in counts:
                here = [r for r in mine if r["passes"] == c]
                cells.append(" %10.3f" % (sum(r["attribution"]["own_ms"].get(name, 0.0) for r in here) / len(here)))
            log("  %-36s%s" % (name[:36], "".join(cells)))


def sequence_overlap(spans, writer_name):
    """Pairs each Write task of a sequence with the region of the frame after it, in the order they started, and
    measures how long each pair ran at once."""
    writes = sorted((float(s["start_mono_ms"]), float(s["mono_ms"])) for s in spans
                    if s["name"] == "scheduler_task" and s.get("node") == writer_name)
    regions = sorted((float(s["start_mono_ms"]), float(s["mono_ms"])) for s in spans if s["name"] == "scheduler_region")
    pairs = []
    for k in range(min(len(writes), len(regions) - 1)):
        w, r = writes[k], regions[k + 1]
        pairs.append(round(max(0.0, min(w[1], r[1]) - max(w[0], r[0])), 3))
    return {"writes": len(writes), "regions": len(regions), "overlap_ms": pairs, "overlapped": any(p > 0 for p in pairs),
            "write_ms": [round(b - a, 3) for a, b in writes], "region_ms": [round(b - a, 3) for a, b in regions]}


def make(plugin_id):
    node = app.createNode(plugin_id)
    if node is None:
        raise RuntimeError("could not create " + plugin_id)
    return node


def set_if_present(node, name, value):
    param = node.getParam(name)
    if param is None:
        return False
    try:
        param.set(value)
    except Exception:
        return False
    return True


def make_writer(path, source):
    writer = app.createWriter(path)
    writer.connectInput(0, source)
    working = writer.getParam("ocioWorkingSpace")
    if working is not None:
        set_if_present(writer, "colorspace", working.get())
    if path.endswith(".exr"):
        set_if_present(writer, "compression", "none")
        set_if_present(writer, "bitDepth", "16f")
    return writer


def build_plate(index):
    plate = make("CheckerBoard")
    extent = plate.getParam("extent")
    extent.set("project")
    if extent.getOption(extent.get()) != "project":
        raise RuntimeError("the plate's extent is not the project's format")
    plate.getParam("boxSize").set(160.0, 160.0)
    plate.getParam("lineWidth").set(0.0)
    color = plate.getParam("color0")
    if not PLATES_STATIC:
        for frame in range(0, FRAMES + 2):
            color.setValueAtTime(0.1 + 0.03 * frame + 0.05 * index, frame, 0)
    return plate


def build(stage):
    read = make("USDRead")
    read.getParam("filename").setValue(stage)
    if PLATES:
        app.getProjectParam("outputFormat").set(PLATE_FORMAT)
    checker = None if PLATES else make("CheckerBoard")
    if checker is not None:
        checker.getParam("boxSize").set(120.0, 120.0)
        checker.getParam("lineWidth").set(0.0)
        centerline = checker.getParam("centerlineWidth")
        if centerline is not None:
            centerline.set(0.0)
    camera = make("USDCamera")
    camera.getParam("translate").set(0.0, 0.0, 10.0)
    camera.getParam("focalLength").set(24.0)
    camera.getParam("horizontalAperture").set(36.0)
    camera.getParam("verticalAperture").set(20.25)
    assign = read
    for index in range(max(PLATES, 1)):
        project = make("USDProject3D")
        project.connectInput(0, build_plate(index) if PLATES else checker)
        project.connectInput(1, camera)
        following = make("USDAssignMaterial")
        following.getParam("primPattern").set("/World/Card/Tile%d" % index if PLATES else "/World/Card")
        following.connectInput(0, assign)
        following.connectInput(1, project)
        assign = following
    settings = make("USDRenderSettings")
    settings.connectInput(0, assign)
    render = make("USDRender")
    render.connectInput(0, settings)
    app.getProjectParam("frameRange").set(1, FRAMES)
    extension = "exr" if OUTPUT == "exr" else "png"
    timing = make_writer(os.path.join(RENDER_DIR, "utility_raster_timing.####." + extension), render)
    gate = make_writer(os.path.join(RENDER_DIR, "utility_raster_gate.png"), render)

    camera_param = settings.getParam("camera")
    deadline = time.time() + 60.0
    while time.time() < deadline and "/World/Cam" not in [str(o) for o in camera_param.getOptions()]:
        time.sleep(0.2)
    camera_param.set("/World/Cam")
    settings.getParam("defaultRenderer").set(UTILITY_ID)
    if SIZE != (1920, 1080) or PLATES:
        settings.getParam("NatronParamFormatSize").set(SIZE[0], SIZE[1])
    return settings, render, timing, gate


def utility_knobs(settings):
    names = [str(p.getScriptName()) for p in settings.getParams()]
    mode = next((n for n in names if n.lower().startswith("natronutility") and n.endswith("RenderMode")), None)
    if mode is None:
        raise RuntimeError("the settings node has no Natron Utility Render Mode parameter; this build has no Raster mode")
    prefix = mode[:-len("RenderMode")]
    knobs = {}
    for suffix in ("Device", "RenderMode", "RasterSamples", "PixelSamples", "Seed", "OverrideShutter", "Shutter", "PixelFilter"):
        param = settings.getParam(prefix + suffix)
        if param is None:
            raise RuntimeError("the settings node has no %s parameter" % (prefix + suffix))
        knobs[suffix] = param
    return knobs


def timing_path(frame):
    return os.path.join(RENDER_DIR, "utility_raster_timing.%04d.%s" % (frame, "exr" if OUTPUT == "exr" else "png"))


def report_times(frames):
    """Prints per mode and pass count frame times and the fits; returns the fit of each mode in seconds."""
    fits = {}
    for mode in MODES:
        mine = [r for r in frames if r["mode"] == mode]
        for passes in PASSES:
            here = [r["seconds"] for r in mine if r["passes"] == passes]
            first = [r["seconds"] for r in mine if r["passes"] == passes and r["frame"] == 1]
            later = [r["seconds"] for r in mine if r["passes"] == passes and r["frame"] > 1]
            if not here:
                continue
            s = summary(here)
            log("%-6s %3d passes: %d frames, median %.3fs p95 %.3fs min %.3fs; frame 1 median %.3fs, frames 2+ median %s" % (
                mode, passes, len(here), s["median_s"], s["p95_s"], s["min_s"], median(first) if first else float("nan"),
                ("%.3fs" % median(later)) if later else "-"))
        f = fit([(r["passes"], r["seconds"]) for r in mine])
        steady = fit([(r["passes"], r["seconds"]) for r in mine if r["frame"] > 1])
        if f is None:
            continue
        fits[mode] = f
        record = {"record": "fit", "mode": mode, "fixed_s": round(f["fixed"], 4), "per_pass_ms": round(1000 * f["per_pass"], 3),
                  "r2": round(f["r2"], 4), "frames": f["points"], "passes": PASSES, "output": OUTPUT, "width": SIZE[0], "height": SIZE[1]}
        if steady is not None:
            record.update({"steady_fixed_s": round(steady["fixed"], 4), "steady_per_pass_ms": round(1000 * steady["per_pass"], 3)})
        emit(record)
        log("%-6s fit: %.3fs fixed + %.2f ms per pass (r2 %.3f over %d frames)%s" % (
            mode, f["fixed"], 1000 * f["per_pass"], f["r2"], f["points"],
            "; frames 2+ only: %.3fs + %.2f ms" % (steady["fixed"], 1000 * steady["per_pass"]) if steady else ""))
    return fits


def report_targets(fits, frames):
    if "Ray" in fits:
        per_sample = 1000 * fits["Ray"]["per_pass"]
        target = RAY_BASELINE_MS / 3.0
        profiled = [r["profile_pass_mean_ms"] for r in frames if r["mode"] == "Ray" and r.get("profile_pass_mean_ms") is not None and r["passes"] == max(PASSES)]
        record = {"record": "ray_per_sample", "per_sample_ms": round(per_sample, 3), "baseline_ms": RAY_BASELINE_MS, "target_ms": round(target, 3),
                  "met": per_sample <= target, "profile_pass_mean_ms": round(median(profiled), 3) if profiled else None,
                  "width": SIZE[0], "height": SIZE[1]}
        emit(record)
        log("Ray per sample: %.2f ms fitted%s against %.1f ms before, target %.1f ms: %s" % (
            per_sample, (", %.2f ms profiled at %d samples" % (record["profile_pass_mean_ms"], max(PASSES))) if profiled else "",
            RAY_BASELINE_MS, target, "met" if record["met"] else "not met"))
    if "Ray" in fits and "Raster" in fits:
        ray = fits["Ray"]["fixed"] + fits["Ray"]["per_pass"] * SPEEDUP_AT
        raster = fits["Raster"]["fixed"] + fits["Raster"]["per_pass"] * SPEEDUP_AT
        per_pass = 1000 * fits["Raster"]["per_pass"]
        record = {"record": "speedup", "samples": SPEEDUP_AT, "ray_s": round(ray, 4), "raster_s": round(raster, 4),
                  "ray_over_raster": round(ray / raster, 3) if raster > 0 else None, "raster_per_pass_ms": round(per_pass, 3),
                  "raster_per_pass_single_digit": per_pass < 10.0}
        emit(record)
        log("at %d samples (fitted): Ray %.3fs, Raster %.3fs, Ray/Raster %.2fx; Raster %.2f ms per pass" % (
            SPEEDUP_AT, ray, raster, ray / raster if raster > 0 else float("nan"), per_pass))


def run_viewer(configure, render_frame, tail, failures):
    """The viewer-equivalent sessions: Raster frames whose wall time is also read off the HydraRender call."""
    for passes in VIEWER_PASSES:
        side_of(passes)
        for _ in range(WARMUPS):
            configure("Raster", passes)
            render_frame("Raster", passes, 1)
        walls = []
        renders = []
        stages = {}
        for session in range(SESSIONS):
            configure("Raster", passes)
            for frame in range(1, VIEWER_FRAMES + 1):
                elapsed, message, _ = render_frame("Raster", passes, frame)
                # USDRender renders through a whole-frame call on the CPU path, a device window on the GPU one.
                calls = list(tail.hydra) if tail else []
                call = calls[-1] if calls else None
                walls.append(elapsed)
                if call:
                    renders.append(call["total_ms"])
                    for name, stage in call.get("stages", {}).items():
                        stages.setdefault(name, []).append(stage.get("ms", 0.0))
                emit({"record": "viewer_frame", "passes": passes, "session": session, "frame": frame, "write_wall_ms": round(1000 * elapsed, 3),
                      "render_wall_ms": call["total_ms"] if call else None, "hydra_calls": len(calls), "width": SIZE[0], "height": SIZE[1],
                      "device": DEVICE, "message": message, "hydra": call})
            log("viewer Raster %3d passes session %d: Write %s ms" % (
                passes, session, " ".join("%.1f" % (1000 * w) for w in walls[-VIEWER_FRAMES:])))
        means = dict((name, round(sum(v) / len(walls), 3)) for name, v in stages.items())
        record = {"record": "viewer", "passes": passes, "frames": len(walls), "write_wall_median_ms": round(1000 * median(walls), 3),
                  "write_wall_p95_ms": round(1000 * percentile(walls, 0.95), 3),
                  "render_wall_median_ms": round(median(renders), 3) if renders else None,
                  "render_wall_p95_ms": round(percentile(renders, 0.95), 3) if renders else None,
                  "stage_mean_ms": means, "width": SIZE[0], "height": SIZE[1]}
        emit(record)
        log("viewer Raster %3d passes: Write median %.1f ms (p95 %.1f); HydraRender call median %s ms (p95 %s) over %d frames" % (
            passes, record["write_wall_median_ms"], record["write_wall_p95_ms"],
            "%.1f" % record["render_wall_median_ms"] if renders else "-", "%.1f" % record["render_wall_p95_ms"] if renders else "-", len(walls)))
        for name in sorted(means, key=lambda n: -means[n]):
            log("  %-20s %10.3f ms a frame" % (name, means[name]))
        if tail and not renders:
            failures.append("viewer %d passes: no hydra_profile record came back; this build does not time its HydraRender calls" % passes)


def run_sequences(configure, render, timing, frames, tail, failures):
    """One render of frames 1 to FRAMES per mode and pass count, against the same frames rendered one per render, and
    whether the Write of each frame ran while the next frame's region rendered."""
    writer_name = str(timing.getScriptName())
    for passes in PASSES:
        for m in MODES:
            configure(m, passes)
            for frame in range(1, FRAMES + 1):
                if os.path.isfile(timing_path(frame)):
                    os.remove(timing_path(frame))
            start = 1000.0 * time.monotonic()
            app.render(timing, 1, FRAMES)
            end = 1000.0 * time.monotonic()
            if tail:
                tail.read_new()
            message = str(render.getPersistentMessage() or "")
            missing = [f for f in range(1, FRAMES + 1) if not os.path.isfile(timing_path(f))]
            if missing:
                failures.append("%s %d passes sequence: frames %s were not written: %s" % (m, passes, " ".join(str(f) for f in missing), message))
            if m == "Raster" and FALLBACK_TEXT in message:
                failures.append("%s %d passes sequence: %s" % (m, passes, message))
            single = [r["seconds"] for r in frames if r["mode"] == m and r["passes"] == passes]
            record = {"record": "sequence", "mode": m, "passes": passes, "frames": FRAMES, "seconds": round((end - start) / 1000.0, 4),
                      "seconds_per_frame": round((end - start) / 1000.0 / FRAMES, 4),
                      "single_frame_median_s": round(median(single), 4) if single else None, "output": OUTPUT, "width": SIZE[0],
                      "height": SIZE[1], "device": DEVICE, "message": message}
            if tail:
                spans = [sp for sp in tail.spans if float(sp["mono_ms"]) > start and float(sp["start_mono_ms"]) < end]
                record["overlap"] = sequence_overlap(spans, writer_name)
                record["attribution"] = span_attribution(tail.spans, start, end)
            emit(record)
            overlap = record.get("overlap")
            log("%-6s %3d passes sequence of %d frames: %.3fs, %.3fs a frame against %s one frame a render; %s" % (
                m, passes, FRAMES, record["seconds"], record["seconds_per_frame"],
                ("%.3fs" % record["single_frame_median_s"]) if single else "-",
                ("Write(n) and region(n+1) overlapped %s ms over %d pairs (%d Write tasks, %d regions)" % (
                    " ".join("%.1f" % o for o in overlap["overlap_ms"]), len(overlap["overlap_ms"]), overlap["writes"], overlap["regions"]))
                if overlap else "no profile to tell overlap"))
            if overlap and overlap["writes"] < FRAMES:
                log("%-6s %3d passes sequence: %d Write tasks for %d frames; the overlap pairs are partial" % (m, passes, overlap["writes"], FRAMES))


def run():
    for passes in PASSES:
        side_of(passes)
    stage = write_stage()
    settings, render, timing, gate = build(stage)
    knobs = utility_knobs(settings)
    knobs["Device"].set(DEVICE)
    knobs["OverrideShutter"].set(True)
    knobs["Shutter"].set(1.0)
    if PIXEL_FILTER:
        knobs["PixelFilter"].set(PIXEL_FILTER)
    tail = ProfileTail(PROFILE) if PROFILE else None
    state = {"seed": 0}
    failures = []

    def configure(mode, passes):
        state["seed"] += 1
        knobs["RenderMode"].set(mode)
        if not PLATES:
            knobs["PixelSamples"].set(side_of(passes))
        knobs["RasterSamples"].set(passes)
        knobs["Seed"].set(state["seed"])

    def render_frame(writer, out_path, mode, passes, frame):
        if os.path.isfile(out_path):
            os.remove(out_path)
        t0 = time.time()
        state["window"] = (1000.0 * time.monotonic(), None)
        app.render(writer, frame, frame)
        elapsed = time.time() - t0
        state["window"] = (state["window"][0], 1000.0 * time.monotonic())
        message = str(render.getPersistentMessage() or "")
        if not os.path.isfile(out_path) or (mode == "Raster" and FALLBACK_TEXT in message):
            failures.append("%s %d passes frame %d: %s" % (mode, passes, frame, message or "no image written"))
        return elapsed, message, tail.read_new() if tail else []

    if VIEWER == "only":
        run_viewer(configure, lambda m, passes, frame: render_frame(timing, timing_path(frame), m, passes, frame), tail, failures)
        for failure in failures:
            log("FAILED " + failure)
        return 3 if failures else 0

    for passes in PASSES:
        for m in MODES:
            for _ in range(WARMUPS):
                configure(m, passes)
                render_frame(timing, timing_path(1), m, passes, 1)

    frames = []
    timed_profiles = []
    first_profiles = []
    for session in range(SESSIONS):
        order = PASSES if session % 2 == 0 else list(reversed(PASSES))
        for passes in order:
            for m in (MODES if session % 2 == 0 else tuple(reversed(MODES))):
                configure(m, passes)
                for frame in range(1, FRAMES + 1):
                    elapsed, message, profiles = render_frame(timing, timing_path(frame), m, passes, frame)
                    profile = frame_profile(profiles)
                    record = {"record": "frame", "mode": m, "passes": passes, "session": session, "frame": frame, "seconds": round(elapsed, 4),
                              "seed": state["seed"], "output": OUTPUT, "width": SIZE[0], "height": SIZE[1], "device": DEVICE,
                              "pixelFilter": PIXEL_FILTER or None, "message": message, "profiles": len(profiles),
                              "profile_total_ms": profile["total_ms"] if profile else None,
                              "profile_pass_mean_ms": profile["pass_ms"]["mean"] if profile else None,
                              "profile_device": profile.get("device") if profile else None}
                    if tail:
                        record["attribution"] = span_attribution(tail.spans, state["window"][0], state["window"][1])
                        if PLATES:
                            record["texture"] = texture_cost(profile, record["attribution"], str(timing.getScriptName()))
                    frames.append(record)
                    record = dict(record)
                    if profile:
                        record["profile"] = profile
                        (first_profiles if frame == 1 else timed_profiles).append(profile)
                    emit(record)
                log("%-6s %3d passes session %d: %s" % (m, passes, session, " ".join("%.3f" % r["seconds"] for r in frames[-FRAMES:])))
                profiled = [r for r in frames[-FRAMES:] if r["profile_total_ms"] is not None]
                if tail and len(profiled) < FRAMES:
                    log("%-6s %3d passes session %d: %d of %d frames came back without a profile record" % (m, passes, session, FRAMES - len(profiled), FRAMES))

    fits = report_times(frames)
    report_targets(fits, frames)
    if tail:
        if timed_profiles or first_profiles:
            for label, records in (("frame 1", first_profiles), ("frames 2+", timed_profiles)):
                stage_fits = stage_report(records, label)
                for mode, by_stage in stage_fits.items():
                    emit({"record": "stage_fit", "mode": mode, "frames": label, "stages": by_stage})
        else:
            log("no profile records came back: this build has no NATRON_UTILITY_PROFILE support")
        span_report([r for r in frames if r["frame"] == 1], "frame 1")
        span_report([r for r in frames if r["frame"] > 1], "frames 2+")
        texture_report([r for r in frames if r["frame"] == 1], "frame 1")
        texture_report([r for r in frames if r["frame"] > 1], "frames 2+")

    if SEQUENCE:
        run_sequences(configure, render, timing, frames, tail, failures)

    if VIEWER == "1":
        run_viewer(configure, lambda m, passes, frame: render_frame(timing, timing_path(frame), m, passes, frame), tail, failures)

    for passes in PASSES:
        if not gated(passes):
            continue
        blurs = {}
        for m in MODES:
            path = os.path.join(RENDER_DIR, "utility_raster_%s_%d.png" % (m.lower(), passes))
            configure(m, passes)
            gate.getParam("filename").setValue(path)
            render_frame(gate, path, m, passes, 1)
            if not os.path.isfile(path):
                continue
            blurs[m] = blur_record(path)
            blurs[m].update({"mode": m, "passes": passes})
            emit(public(blurs[m]))
            log("%-6s %3d passes: plate edges %.1f px, silhouette %.1f px, gate %.1f px" % (
                m, passes, blurs[m]["plate_edge_px"], blurs[m]["silhouette_edge_px"], blurs[m]["gate_px"]))
            failure = blur_failure(blurs[m])
            if failure:
                failures.append("%s %d passes: %s" % (m, passes, failure))
            if (blurs[m]["width"], blurs[m]["height"]) != SIZE:
                failures.append("%s %d passes: the image is %dx%d, not %dx%d" % (m, passes, blurs[m]["width"], blurs[m]["height"], SIZE[0], SIZE[1]))
        if len(blurs) == 2:
            difference = mean_difference(blurs["Ray"], blurs["Raster"])
            emit({"record": "difference", "passes": passes, "mean_abs_luma": round(difference, 4)})
            log("%3d passes: Ray and Raster differ by %.3f luma on average" % (passes, difference))
            if difference == 0.0:
                failures.append("%d passes: the Ray and Raster images are identical" % passes)
    for failure in failures:
        log("FAILED " + failure)
    return 3 if failures else 0


def check_blur(paths):
    failures = []
    for path in paths:
        record = blur_record(path)
        print(json.dumps(public(record)))
        failure = blur_failure(record)
        if failure:
            failures.append(failure)
    for failure in failures:
        log("FAILED " + failure)
    return 3 if failures else 0


def report_profile(path):
    with open(path) as f:
        records = parse_profile(f.read())
    if not records:
        log("%s holds no profile records" % path)
        return 1
    stage_report(records)
    for mode in MODES:
        mine = [r for r in records if r.get("finished") and r.get("mode") == mode]
        f = fit([(int(r["passes_wanted"]), r["total_ms"]) for r in mine])
        if f is not None:
            log("%-6s profiled fit: %.1f ms fixed + %.2f ms per pass (r2 %.3f over %d frames)" % (mode, f["fixed"], f["per_pass"], f["r2"], f["points"]))
    return 0


ANALYTIC = os.environ.get("BENCH_ANALYTIC", "")
ANALYTIC_LOG = os.environ.get("BENCH_ANALYTIC_LOG", "")
ANALYTIC_MARK = "[   BENCH  ] "
ANALYTIC_RECORD = "utility_raster_analytic"


def analytic_records(lines):
    records = []
    for line in lines:
        at = line.find(ANALYTIC_MARK + "{")
        if at < 0:
            continue
        try:
            record = json.loads(line[at + len(ANALYTIC_MARK):])
        except ValueError:
            log("unparsed bench line: " + line.strip())
            continue
        if record.get("record") == ANALYTIC_RECORD:
            records.append(record)
    return records


def analytic_ms(record, key):
    return "%8.2f" % record[key] if record.get("profiled") and key in record else "%8s" % "-"


def stage_gpu_ms(record, name):
    stage = record.get("stages", {}).get(name)
    return "%9.2f" % stage["gpu_ms"] if record.get("profiled") and stage else "%9s" % "-"


def split_table(records):
    log("%-34s %-18s %9s %9s %9s %9s" % ("scene", "mode", "raster", "hits", "shade", "film"))
    for r in records:
        log("%-34s %-18s %s %s %s %s" % (
            r["scene"], r["mode"], stage_gpu_ms(r, "raster"), stage_gpu_ms(r, "raster_hits"),
            stage_gpu_ms(r, "shade"), stage_gpu_ms(r, "film_accumulate")))


def analytic_table(records):
    head = "%-34s %-18s %6s %6s %7s %8s %9s %9s %9s %9s %9s %9s %6s %6s %4s %5s %8s %8s %8s %8s" % (
        "scene", "mode", "passes", "shaded", "submits", "seconds", "rmse", "mean_err", "overlap", "edge",
        "raster_ms", "gpu_ms", "tiles", "fallbk", "J", "tile", "build", "build_gp", "resolve", "resol_gp")
    log(head)
    for r in records:
        overlap = "%9.5f" % r["overlap_rmse"] if r["overlap_pixels"] else "%9s" % "-"
        edge = "%9.5f" % r["edge_rmse"] if r["edge_pixels"] else "%9s" % "-"
        raster = "%9.2f" % r["raster_gpu_ms"] if r.get("profiled") else "%9s" % "-"
        total = "%9.2f" % r["frame_gpu_ms"] if r.get("profiled") else "%9s" % "-"
        tiles = "%6d" % r["tiles"] if r["slots"] else "%6s" % "-"
        fallback = "%6d" % r["fallback_tiles"] if r["slots"] else "%6s" % "-"
        shaded = "%6.1f" % r["shading_samples_per_pixel"] if "shading_samples_per_pixel" in r else "%6s" % "-"
        jitters = "%4d" % r["analytic_jitters"] if r["slots"] and "analytic_jitters" in r else "%4s" % "-"
        tile = "%5d" % r["analytic_tile"] if r["slots"] and "analytic_tile" in r else "%5s" % "-"
        resolve = "-"
        resolve_gpu = "-"
        if r.get("profiled") and "analytic_resolve_ms" in r:
            resolve = "%.2f" % (r["analytic_plan_ms"] + r["analytic_resolve_ms"])
            resolve_gpu = "%.2f" % (r["analytic_plan_gpu_ms"] + r["analytic_resolve_gpu_ms"])
        log("%-34s %-18s %6d %s %7d %8.3f %9.5f %9.5f %s %s %s %s %s %s %s %s %s %s %8s %8s" % (
            r["scene"], r["mode"], r["passes"], shaded, r["submits"], r["seconds"], r["rmse"], r["mean_error"],
            overlap, edge, raster, total, tiles, fallback, jitters, tile, analytic_ms(r, "analytic_build_ms"),
            analytic_ms(r, "analytic_build_gpu_ms"), resolve, resolve_gpu))
    split_table(records)
    for r in records:
        if r["slots"] and r["analytic_frames_fallen_back"]:
            reasons = []
            for key, why in (("frames_unbinned", "its passes share no bins"),
                             ("frames_over_budget", "its lists outgrow the memory budget"),
                             ("frames_over_vertices", "its hulls outgrow the vertex budget")):
                if r.get(key):
                    reasons.append("%d %s" % (r[key], why))
            log("%s, %s: %d frames drawn a pass a time, not from lists%s" % (
                r["scene"], r["mode"], r["analytic_frames_fallen_back"],
                " (" + "; ".join(reasons) + ")" if reasons else ""))
        elif r.get("approximate_fallbacks"):
            log("%s, %s: %d frames drawn a pass a time, not in approximate steps" % (
                r["scene"], r["mode"], r["approximate_fallbacks"]))
        elif r["slots"] and r["fallback_tiles"]:
            log("%s, %s: %d of %d tiles drawn a pass a time (%d overflowed, %d reached the near plane)" % (
                r["scene"], r["mode"], r["fallback_tiles"], r["tiles"], r["overflow_tiles"], r["near_plane_tiles"]))


def report_analytic(lines):
    records = analytic_records(lines)
    for record in records:
        print(json.dumps(record))
        emit(record)
    if records:
        analytic_table(records)
    return records


def run_analytic(binary):
    import subprocess
    import tempfile

    env = dict(os.environ)
    env["NATRON_UTILITY_RASTER_BENCH"] = "1"
    scratch = None
    if not env.get("NATRON_UTILITY_PROFILE"):
        scratch = tempfile.mkdtemp(prefix="utility-raster-bench-")
        env["NATRON_UTILITY_PROFILE"] = os.path.join(scratch, "profile.jsonl")
    command = [binary, "--gtest_filter=*BenchAnalyticRasterQualityAndCost*"]
    log("running " + " ".join(command))
    process = subprocess.Popen(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    lines = []
    for line in process.stdout:
        lines.append(line)
        if not line.startswith(ANALYTIC_MARK):
            sys.stdout.write(line)
    status = process.wait()
    records = report_analytic(lines)
    if scratch:
        log("profile left in " + env["NATRON_UTILITY_PROFILE"])
    if status != 0:
        log("FAILED the test exited %d" % status)
        return 3
    if not records:
        log("FAILED the test printed no record; is a GPU device present?")
        return 3
    return 0


def main():
    if ANALYTIC:
        return run_analytic(ANALYTIC)
    if ANALYTIC_LOG:
        with open(ANALYTIC_LOG) as f:
            return 0 if report_analytic(f.readlines()) else 3
    if BLUR_CHECK:
        return check_blur(BLUR_CHECK)
    if PROFILE_REPORT:
        return report_profile(PROFILE_REPORT)
    if VIEWER not in ("0", "1", "only"):
        raise RuntimeError("BENCH_VIEWER must be 0, 1 or only, got %r" % VIEWER)
    if OUTPUT not in ("exr", "png"):
        raise RuntimeError("BENCH_OUTPUT must be exr or png, got %r" % OUTPUT)
    if not os.path.isabs(RENDER_DIR) or not os.path.isdir(RENDER_DIR):
        raise RuntimeError("BENCH_RENDER_DIR must be an absolute existing directory, got %r" % RENDER_DIR)
    if DRY_RUN:
        log("stage " + write_stage())
        for line in plan():
            log("would render " + line)
        others = 0 if VIEWER == "only" else 1
        log("%d timed frames, %d warmup, %d sequence and %d blur-gate renders" % (
            others * len(PASSES) * len(MODES) * SESSIONS * FRAMES + (len(VIEWER_PASSES) * SESSIONS * VIEWER_FRAMES if VIEWER != "0" else 0),
            others * len(PASSES) * len(MODES) * WARMUPS + (len(VIEWER_PASSES) * WARMUPS if VIEWER != "0" else 0),
            others * len(PASSES) * len(MODES) if SEQUENCE else 0,
            others * len(MODES) * len([p for p in PASSES if gated(p)])))
        return 0
    return run()


# A script that returns makes NatronRenderer render every Write over the project's range afterwards, which would
# overwrite the last images; leaving through os._exit skips that.
try:
    code = main()
except Exception:
    import traceback
    traceback.print_exc()
    code = 1
sys.stdout.flush()
sys.stderr.flush()
os._exit(code)
