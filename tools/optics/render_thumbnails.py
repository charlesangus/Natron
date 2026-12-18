#!/usr/bin/env python3
"""Flare thumbnails of every lens in the bundled lens database, packed into thumbnails.zip.

Packaging (tools/release/stage-lens-thumbnails.sh) runs this twice:

  python3 render_thumbnails.py --check <thumbnails.zip> --database <hash> --renderer <version>
      exits 0 when the archive's header carries that database hash and renderer version, 1 otherwise.

  NatronRenderer -b render_thumbnails.py        (settings in THUMBS_* environment variables)
      renders one LensFlare per lens, all in this one process, at a fixed preset: one off-axis light,
      D65, 3 wavelengths, max divisions 32, the starburst on, 128 x 72. A lens whose render fails gets
      a placeholder image and a WARNING line; the script still exits 0 and still writes the archive.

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
import gzip
import hashlib
import json
import os
import struct
import sys
import time
import zipfile
import zlib

FORMAT_VERSION = 1
WIDTH = 128
HEIGHT = 72
LIGHT_POSITION = (96.0, 20.0)
WAVELENGTHS = 3
MAX_DIVISIONS = 32
ILLUMINANT = "D65"
LENS_MODEL = "Database"
PLACEHOLDER_GREY = 48
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def archive_lens_ids(archive):
    ids = []
    with gzip.open(archive, "rt", encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("#LENSID "):
                ids.append(line[len("#LENSID "):].rstrip("\r\n"))
    return ids


def placeholder_png():
    row = b"\x00" + bytes([PLACEHOLDER_GREY]) * (WIDTH * 3)
    raw = row * HEIGHT

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 2, 0, 0, 0)
    return PNG_SIGNATURE + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def png_problem(path):
    """Why the file at path is not a WIDTH x HEIGHT PNG, or None when it is."""
    if not os.path.isfile(path) or os.path.getsize(path) == 0:
        return "the Write produced no file"
    with open(path, "rb") as f:
        head = f.read(24)
    if len(head) < 24 or head[:8] != PNG_SIGNATURE:
        return "the file is not a PNG"
    width, height = struct.unpack(">II", head[16:24])
    if (width, height) != (WIDTH, HEIGHT):
        return "the PNG is %dx%d, not %dx%d" % (width, height, WIDTH, HEIGHT)
    return None


def header_of(path):
    try:
        with zipfile.ZipFile(path) as z:
            return json.loads(z.read("header.json").decode("utf-8"))
    except (OSError, KeyError, ValueError, zipfile.BadZipFile):
        return None


def check(argv):
    args = dict(zip(argv[0::2], argv[1::2]))
    header = header_of(args["--check"])
    ok = (header is not None
          and header.get("format") == FORMAT_VERSION
          and header.get("database") == args["--database"]
          and header.get("renderer") == args["--renderer"])
    return 0 if ok else 1


def render_all(app, ids, work, warn):
    """Returns {lens id: PNG bytes or None}; None marks a failed lens."""
    try:
        app.addFormat("lensThumb %dx%d %dx%d 1" % (WIDTH, HEIGHT, WIDTH, HEIGHT))
        output_format = app.getProjectParam("outputFormat")
        output_format.set("lensThumb")
        chosen = output_format.getOption(output_format.get())
        if chosen != "lensThumb":
            raise RuntimeError("the project format is %s after selecting lensThumb" % chosen)

        flare = app.createNode("LensFlare")
        if flare is None:
            raise RuntimeError("could not create a LensFlare node")
        out_path = os.path.join(work, "thumb.png")
        writer = app.createWriter(out_path)
        if writer is None:
            raise RuntimeError("could not create a Write node")
        if not writer.connectInput(0, flare):
            raise RuntimeError("could not connect the Write to the LensFlare")

        def knob(name):
            p = flare.getParam(name)
            if p is None:
                raise RuntimeError("LensFlare has no %s knob" % name)
            return p

        knob("lensModel").set(LENS_MODEL)
        knob("wavelengths").set(WAVELENGTHS)
        knob("maxDivisions").set(MAX_DIVISIONS)
        knob("light1Position").set(LIGHT_POSITION[0], LIGHT_POSITION[1])
        try:
            knob("light1Illuminant").set(ILLUMINANT)
        except Exception as e:
            warn("could not select the %s illuminant, the light keeps its default: %s" % (ILLUMINANT, e))
        lens_knob = knob("lens")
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
            problem = png_problem(out_path)
            if problem:
                raise RuntimeError(problem)
            with open(out_path, "rb") as f:
                results[lens_id] = f.read()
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
    ids = archive_lens_ids(archive) + builtin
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
    render_main()
elif __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "--check":
        sys.exit(check(sys.argv[1:]))
    sys.stderr.write("usage: render_thumbnails.py --check <zip> --database <hash> --renderer <version>\n"
                     "or run through NatronRenderer -b\n")
    sys.exit(2)
