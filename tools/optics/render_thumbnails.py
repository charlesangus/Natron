#!/usr/bin/env python3
"""Flare thumbnails of every lens in the bundled lens database, packed into thumbnails.zip.

Packaging (tools/release/stage-lens-thumbnails.sh) runs this twice:

  python3 render_thumbnails.py --check <thumbnails.zip> --database <hash> --renderer <version>
      exits 0 when the archive's header carries that database hash and renderer version, 1 otherwise.

  NatronRenderer -b render_thumbnails.py        (settings in THUMBS_* environment variables)
      renders one LensFlare per lens, all in this one process, at a fixed preset: one off-axis light,
      D65, 3 wavelengths, max divisions 32, the starburst on, 128 x 72, the light at (96, 20) pixels
      from the bottom left. Each float render is exposed as the lens browser's flare preview is (see
      exposure_of) and sRGB-encoded. A lens whose render fails gets a placeholder image and a WARNING
      line; the script still exits 0 and still writes the archive. It exits 1 only when the script
      itself raises, and leaves NatronRenderer before it would render the project's Writes again.

Environment of the render run:
  THUMBS_OUT            path of the thumbnails.zip to write
  THUMBS_ARCHIVE        path of lenses.zmx.gz, whose "#LENSID" lines name the lenses
  THUMBS_DATABASE_HASH  sha256 of that archive, stored in the header
  THUMBS_RENDERER       the renderer version, stored in the header
  THUMBS_BUILTIN_IDS    newline-separated ids of the built-in prescriptions ("Classic Designs/<id>")
  THUMBS_WORK           scratch directory for the rendered PNGs

thumbnails.zip layout:
  header.json   {"format": 1, "database": <sha256>, "renderer": <version>, "width": 128, "height": 72,
                 "count": <lenses>, "placeholders": [<lens id>, ...]}
  index.json    {<lens id>: <entry name>, ...}, every lens of the database, in database order
  png/NNNNN.png one 128 x 72 PNG per lens, NNNNN a zero-padded running number; the entry of a lens in
                "placeholders" is a flat grey stand-in
"""
import array
import gzip
import hashlib
import json
import math
import os
import struct
import sys
import time
import traceback
import zipfile
import zlib

FORMAT_VERSION = 1
WIDTH = 128
HEIGHT = 72
LIGHT_POSITION = (96.0, 20.0)
WAVELENGTHS = 3
MAX_DIVISIONS = 32
ILLUMINANT = "D65"
LENS_MODEL = "database"
EXPOSURE_PERCENTILE = 0.99
EXPOSURE_TARGET = 0.5
# A fraction of WIDTH; the browser's preview excludes the same disc around its lights.
EXPOSURE_LIGHT_RADIUS = 0.05
PLACEHOLDER_GREY = 48
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
SRGB_STEPS = 65535


def archive_lens_ids(archive):
    ids = []
    with gzip.open(archive, "rt", encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("#LENSID "):
                ids.append(line[len("#LENSID "):].rstrip("\r\n"))
    return ids


def png_bytes(raw_rows):
    """An 8-bit RGB WIDTH x HEIGHT PNG of raw_rows, the top row first, each WIDTH * 3 bytes."""
    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + bytes(row) for row in raw_rows)
    ihdr = struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 2, 0, 0, 0)
    return PNG_SIGNATURE + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")


def placeholder_png():
    return png_bytes([[PLACEHOLDER_GREY] * (WIDTH * 3)] * HEIGHT)


def read_pfm(path):
    """The rows of the WIDTH x HEIGHT colour PFM at path, the top row first, each WIDTH * 3 floats."""
    if not os.path.isfile(path) or os.path.getsize(path) == 0:
        raise RuntimeError("the Write produced no file")
    with open(path, "rb") as f:
        data = f.read()
    fields = []
    pos = 0
    while len(fields) < 4:
        while data[pos:pos + 1].isspace():
            pos += 1
        end = pos
        while end < len(data) and not data[end:end + 1].isspace():
            end += 1
        if end == pos:
            raise RuntimeError("the file is not a PFM")
        fields.append(data[pos:end])
        pos = end + 1
    if fields[0] != b"PF":
        raise RuntimeError("the file is not a colour PFM")
    width, height, scale = int(fields[1]), int(fields[2]), float(fields[3])
    if (width, height) != (WIDTH, HEIGHT):
        raise RuntimeError("the PFM is %dx%d, not %dx%d" % (width, height, WIDTH, HEIGHT))
    values = array.array("f")
    values.frombytes(data[pos:pos + 4 * width * height * 3])
    if len(values) != width * height * 3:
        raise RuntimeError("the PFM is truncated")
    if (scale < 0) != (sys.byteorder == "little"):
        values.byteswap()
    stride = width * 3
    return [values[y * stride:(y + 1) * stride] for y in range(height - 1, -1, -1)]


def srgb_table():
    table = bytearray(SRGB_STEPS + 1)
    for i in range(SRGB_STEPS + 1):
        v = i / SRGB_STEPS
        encoded = 12.92 * v if v <= 0.0031308 else 1.055 * v ** (1.0 / 2.4) - 0.055
        table[i] = int(round(encoded * 255.0))
    return table


def exposure_reference(peaks):
    peaks = sorted(peaks)
    if not peaks:
        return 0.0
    reference = peaks[min(len(peaks) - 1, int(EXPOSURE_PERCENTILE * len(peaks)))]
    if not (reference > 0.0):
        lit = [p for p in peaks if p > 0.0]
        reference = lit[min(len(lit) - 1, int(EXPOSURE_PERCENTILE * len(lit)))] if lit else 0.0
    return reference


def exposure_of(rows):
    """The scale the browser's flare preview applies too: the ghosts of a light of Intensity 1 are a
    thousandth of it or less while the light's own pixels are hundreds, so unscaled linear values
    show only the light. The EXPOSURE_PERCENTILE brightest pixel's largest channel, among the pixels
    farther than EXPOSURE_LIGHT_RADIUS from the light, maps to EXPOSURE_TARGET; the light and the
    starburst core above it clip. Counting the light's own pixels would expose a lens with small
    ghosts for the light alone. An image lit only near the light is exposed for it."""
    radius = EXPOSURE_LIGHT_RADIUS * WIDTH
    every = []
    away = []
    for r, row in enumerate(rows):
        y = len(rows) - 1 - r
        for i in range(0, len(row), 3):
            peak = max(row[i], row[i + 1], row[i + 2])
            value = peak if math.isfinite(peak) and peak > 0.0 else 0.0
            every.append(value)
            if math.hypot(i // 3 + 0.5 - LIGHT_POSITION[0], y + 0.5 - LIGHT_POSITION[1]) > radius:
                away.append(value)
    reference = exposure_reference(away)
    if not (reference > 0.0):
        reference = exposure_reference(every)
    return EXPOSURE_TARGET / reference if reference > 0.0 else 1.0


def thumbnail_png(rows, table):
    exposure = exposure_of(rows)
    out = []
    for row in rows:
        encoded = bytearray(len(row))
        for i, v in enumerate(row):
            v *= exposure
            encoded[i] = table[SRGB_STEPS if v >= 1.0 else int(v * SRGB_STEPS + 0.5)] if v > 0.0 else 0
        out.append(encoded)
    return png_bytes(out)


def archive_complete(z, header):
    """Whether every lens the header counts has a readable member, which the browser assumes."""
    index = json.loads(z.read("index.json").decode("utf-8"))
    if not isinstance(index, dict) or len(index) != header.get("count"):
        return False
    names = set(z.namelist())
    if not all(isinstance(k, str) and isinstance(v, str) and v in names for k, v in index.items()):
        return False
    placeholders = header.get("placeholders")
    if not isinstance(placeholders, list) or not set(placeholders) <= set(index):
        return False
    return z.testzip() is None


def check(argv):
    args = dict(zip(argv[0::2], argv[1::2]))
    try:
        with zipfile.ZipFile(args["--check"]) as z:
            header = json.loads(z.read("header.json").decode("utf-8"))
            ok = (isinstance(header, dict)
                  and header.get("format") == FORMAT_VERSION
                  and header.get("database") == args["--database"]
                  and header.get("renderer") == args["--renderer"]
                  and archive_complete(z, header))
    except (OSError, KeyError, ValueError, zipfile.BadZipFile):
        ok = False
    return 0 if ok else 1


def render_all(app, ids, work, warn):
    """Returns {lens id: PNG bytes or None}; None marks a failed lens."""
    def knob(node, name):
        p = node.getParam(name)
        if p is None:
            raise RuntimeError("%s has no %s knob" % (node.getScriptName(), name))
        return p

    def choose(node, name, option):
        p = knob(node, name)
        p.set(option)
        chosen = p.getOption(p.get())
        if chosen != option:
            raise RuntimeError("%s is %s after selecting %s" % (name, chosen, option))

    try:
        flare = app.createNode("LensFlare")
        if flare is None:
            raise RuntimeError("could not create a LensFlare node")
        # The generator's own extent, reformatted, sets the format the flare's film and light
        # position are measured in, whatever the project's format is.
        choose(flare, "extent", "size")
        knob(flare, "bottomLeft").set(0.0, 0.0)
        knob(flare, "size").set(float(WIDTH), float(HEIGHT))
        knob(flare, "reformat").set(True)

        out_path = os.path.join(work, "thumb.pfm")
        writer = app.createWriter(out_path)
        if writer is None:
            raise RuntimeError("could not create a Write node")
        if not writer.connectInput(0, flare):
            raise RuntimeError("could not connect the Write to the LensFlare")
        working = knob(writer, "ocioWorkingSpace").get()
        if not working:
            raise RuntimeError("the Write has no working colourspace to keep the PFM in")
        knob(writer, "colorspace").set(working)

        choose(flare, "lensModel", LENS_MODEL)
        knob(flare, "wavelengths").set(WAVELENGTHS)
        knob(flare, "maxDivisions").set(MAX_DIVISIONS)
        knob(flare, "light1Position").set(LIGHT_POSITION[0], LIGHT_POSITION[1])
        try:
            choose(flare, "light1Illuminant", ILLUMINANT)
        except Exception as e:
            warn("could not select the %s illuminant, the light keeps its default: %s" % (ILLUMINANT, e))
        lens_knob = knob(flare, "lens")
        table = srgb_table()
    except Exception as e:
        warn("could not set up the thumbnail graph, every lens gets a placeholder: %s" % e)
        return {i: None for i in ids}

    results = {}
    for n, lens_id in enumerate(ids, 1):
        try:
            if os.path.exists(out_path):
                os.remove(out_path)
            lens_knob.set(lens_id)
            app.render(writer, 1, 1)
            results[lens_id] = thumbnail_png(read_pfm(out_path), table)
        except Exception as e:
            warn("thumbnail of lens %s failed, using a placeholder: %s" % (lens_id, e))
            results[lens_id] = None
        if n % 100 == 0:
            print("[thumbnails] %d / %d lenses" % (n, len(ids)))
            sys.stdout.flush()
    return results


def write_archive(out, ids, results, database_hash, renderer):
    placeholder = placeholder_png()
    placeholders = [i for i in ids if results.get(i) is None]
    header = {"format": FORMAT_VERSION, "database": database_hash, "renderer": renderer,
              "width": WIDTH, "height": HEIGHT, "count": len(ids), "placeholders": placeholders}
    index = {}
    tmp = out + ".part"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_STORED) as z:
        for n, lens_id in enumerate(ids, 1):
            name = "png/%05d.png" % n
            index[lens_id] = name
            z.writestr(name, results.get(lens_id) or placeholder)
        z.writestr("index.json", json.dumps(index, indent=0, ensure_ascii=False))
        z.writestr("header.json", json.dumps(header, indent=0))
    os.replace(tmp, out)
    return len(placeholders)


def render_main():
    out = os.environ["THUMBS_OUT"]
    archive = os.environ["THUMBS_ARCHIVE"]
    work = os.environ["THUMBS_WORK"]
    database_hash = os.environ["THUMBS_DATABASE_HASH"]
    renderer = os.environ["THUMBS_RENDERER"]
    builtin = os.environ.get("THUMBS_BUILTIN_IDS", "").splitlines()

    def warn(msg):
        print("WARNING: lens thumbnails: " + msg)
        sys.stdout.flush()

    start = time.perf_counter()
    ids = list(dict.fromkeys(archive_lens_ids(archive) + builtin))
    os.makedirs(work, exist_ok=True)
    print("[thumbnails] rendering %d lenses at %dx%d" % (len(ids), WIDTH, HEIGHT))
    sys.stdout.flush()
    results = render_all(app, ids, work, warn)
    failed = write_archive(out, ids, results, database_hash, renderer)
    print("[thumbnails] %d thumbnails (%d placeholders) written to %s in %.1fs"
          % (len(ids), failed, out, time.perf_counter() - start))
    if failed:
        warn("%d of %d lenses have a placeholder thumbnail" % (failed, len(ids)))


if "app" in globals():
    # NatronRenderer renders every Write in the project once the script returns, and fails when
    # there is none; leaving here keeps it from rendering the last lens again or failing after a
    # setup error.
    try:
        render_main()
    except Exception:
        traceback.print_exc()
        sys.stdout.flush()
        os._exit(1)
    sys.stdout.flush()
    os._exit(0)
elif __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "--check":
        sys.exit(check(sys.argv[1:]))
    sys.stderr.write("usage: render_thumbnails.py --check <zip> --database <hash> --renderer <version>\n"
                     "or run through NatronRenderer -b\n")
    sys.exit(2)
