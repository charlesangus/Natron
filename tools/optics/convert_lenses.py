#!/usr/bin/env python3
"""Convert the OpticsDatabase photographic lenses into Gui/Resources/Optics/lenses.zmx.gz.

usage: convert_lenses.py <OpticsDatabase checkout> <commit> --checker <check_lenses binary>
                         [--output <lenses.zmx.gz>] [--patent-lenses <directory>]

The checkout must be at <commit> of https://github.com/amegahed/OpticsDatabase (MIT). Every
Optics/Photography/<Vendor>/**/*.zmx becomes one lens with the id "<Vendor>/<file stem>": the
file is decoded (UTF-16 or UTF-8) and cut down to the lines the .zmx parser in
Engine/Optics/ZemaxParser.cpp reads, NOTE included for attribution, under "#LENSID <id>" and
"#SOURCE <path in the checkout>" lines. The archive's first line is
"#OPTICSDATABASE <commit> <url>".

The checker (tools/optics/check_lenses.cpp, see its header for the build line) loads the archive
through the same code Natron uses and names every lens that fails to parse, has no paraxial focus
or parses differently from its original file; those are left out with a warning and the archive
is checked again. Lenses are sorted by id and the gzip header carries no name or time, so a rerun
on the same checkout is byte-identical.

The .zmx files under tools/optics/patent-lenses/<vendor>/ (see its README.md) follow the
OpticsDatabase lenses, sorted by id, as "#LENSID <vendor>/<file stem>" with their "#META <key>: <value>"
header lines in a fixed key order and no #SOURCE line. An id already taken by an OpticsDatabase lens is
an error.

The surfaces in CORRECTIONS are corrected after that check, so every other lens and the originals of the
corrected ones are still held to their files; the last check has to name exactly the corrected lenses.

tools/optics/patent-lenses/overlay.txt (see the README there) adds "#META" lines to OpticsDatabase lenses
and adds renamed alias entries that copy an OpticsDatabase lens's prescription under a new id.

The checkout is only read as data: nothing in it is executed or imported.
"""
import argparse
import gzip
import hashlib
import io
import math
import os
import re
import subprocess
import sys
import tempfile

SOURCE_URL = "https://github.com/amegahed/OpticsDatabase"
PINNED_COMMIT = "1b007269eda014b9e4d23670d5d5d7dd2dfe6de5"
PHOTOGRAPHY = os.path.join("Optics", "Photography")
PATENT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "patent-lenses")
META_KEYS = ("product", "patent", "example", "confidence", "basis", "method", "source", "blades", "character", "efl", "fnum", "squeeze", "imageCircle", "frame", "notes")
META_REQUIRED = ("product", "patent", "example", "confidence", "source")
RECONSTRUCTED_REQUIRED = ("product", "confidence", "basis", "method", "source")
METHODS = (b"composed", b"optimised")
OVERLAY_NAME = "overlay.txt"
META_PREFIX = b"#META "

# Lens id to the SURF numbers whose asphere terms OpticsDatabase files under the wrong powers, and the
# SHA-256 of those surfaces' lines. The consecutive terms r^3, r^4, r^5, ... stand in XASPHERE entries,
# which mean r^4, r^6, r^8, ..., so entry i, read as r^(2i), is the coefficient of r^(i+1). As filed these
# lenses do not focus: their on-axis spots are millimetres wide. The hash is there because a surface fixed
# upstream may still be an XASPHERE, and correcting it again would move right terms to wrong powers.
CORRECTIONS = {
    "Sigma/Sigma 12-24mm F4 DG HSM A": (
        (5, 6, 27, 28),
        "50056afb680be51f50ee642cc9951259a78fa27e4274a636d6722198a83541b2"),
    "Sigma/Sigma 14-24mm F2.8 DG DN A": (
        (5, 6, 31, 32),
        "22a1be22956a5abebb1b79503ddd1af83b328ddd21f2384bd2815e3f17b17b1e"),
    "Sigma/Sigma 14-24mm F2.8 DG HSM Art": (
        (5, 6, 28, 29),
        "7655651cc7d52e3f03c0a800b589cfad5d51e5d655f886cf804a151a69e89861"),
    "Zeiss/Zeiss Touit 2.8 50M": (
        (7,),
        "beefd270d664999fd3801276bceff32a0a4d7291e1d749b4bc9085d274bc2a89"),
}
CORRECTED_REASON = "parses differently from the original: surface "
XDAT_LINE = re.compile(rb"([ \t]*XDAT[ \t]+)([0-9]+)([ \t]+)([^ \t]+)(.*)")

# The keys ZemaxParser.cpp reads before the first surface, and inside one.
TOP_KEYS = {b"UNIT", b"NAME", b"NOTE", b"FNUM"}
SURFACE_KEYS = {b"TYPE", b"STOP", b"CURV", b"DISZ", b"GLAS", b"DIAM", b"CONI", b"PARM", b"XDAT"}


def decode(data):
    """The file as UTF-8 bytes, decoded the way ZemaxParser.cpp's decodeText() does."""
    if data.startswith(b"\xef\xbb\xbf"):
        return data[3:]
    if data.startswith(b"\xff\xfe"):
        return data[2:].decode("utf-16-le", "surrogatepass").encode("utf-8", "surrogatepass")
    if data.startswith(b"\xfe\xff"):
        return data[2:].decode("utf-16-be", "surrogatepass").encode("utf-8", "surrogatepass")
    if len(data) >= 2 and data[0] != 0 and data[1] == 0:
        return data[:len(data) // 2 * 2].decode("utf-16-le", "surrogatepass").encode("utf-8", "surrogatepass")
    if len(data) >= 2 and data[0] == 0 and data[1] != 0:
        return data[:len(data) // 2 * 2].decode("utf-16-be", "surrogatepass").encode("utf-8", "surrogatepass")
    return data


def strip(text):
    """The lines of a decoded .zmx the parser reads, in order.

    The parser ends a surface at the first unindented line, so the first unindented line after a
    surface that is otherwise dropped becomes an "END" line, which ends the surface at the same place.
    """
    kept = []
    in_surface = False
    for raw in text.split(b"\n"):
        line = raw[:-1] if raw.endswith(b"\r") else raw
        body = line.lstrip(b" \t")
        if not body:
            continue
        indented = len(body) < len(line)
        end = len(body)
        for sep in (b" ", b"\t"):
            at = body.find(sep)
            if at != -1:
                end = min(end, at)
        key = body[:end]
        if key == b"SURF":
            kept.append(line)
            in_surface = True
        elif not indented and in_surface:
            kept.append(line if key in TOP_KEYS else b"END")
            in_surface = False
        elif in_surface:
            if key in SURFACE_KEYS:
                kept.append(line)
        elif key in TOP_KEYS:
            kept.append(line)
    return kept


def head_commit(checkout):
    try:
        out = subprocess.run(["git", "-C", checkout, "rev-parse", "HEAD"],
                             check=True, capture_output=True, text=True)
    except (OSError, subprocess.CalledProcessError):
        return None
    return out.stdout.strip()


def collect(checkout):
    root = os.path.join(checkout, PHOTOGRAPHY)
    lenses = {}
    duplicates = []
    for vendor in sorted(os.listdir(root)):
        vendor_dir = os.path.join(root, vendor)
        if not os.path.isdir(vendor_dir) or os.path.islink(vendor_dir):
            continue
        for directory, subdirs, files in os.walk(vendor_dir):
            subdirs.sort()
            for filename in sorted(files):
                if not filename.lower().endswith(".zmx"):
                    continue
                path = os.path.join(directory, filename)
                if os.path.islink(path):
                    continue
                lens_id = "%s/%s" % (vendor, filename[:-len(".zmx")])
                if lens_id in lenses:
                    duplicates.append(lens_id)
                    continue
                with open(path, "rb") as f:
                    lines = strip(decode(f.read()))
                lenses[lens_id] = (os.path.relpath(path, checkout), lines)
    return lenses, duplicates


def positive_number(value):
    try:
        number = float(value)
    except ValueError:
        return False

    return math.isfinite(number) and number > 0


def validate_meta(where, meta, complete):
    """Exits naming where when meta breaks the key rules; complete asks for the keys a patent lens needs."""
    reconstructed = meta.get("confidence") == b"reconstructed"
    if complete:
        for key in RECONSTRUCTED_REQUIRED if reconstructed else META_REQUIRED:
            if not meta.get(key):
                raise SystemExit("convert_lenses.py: %s: missing #META %s" % (where, key))
    if "confidence" in meta and meta["confidence"] not in (b"confirmed", b"likely", b"reconstructed"):
        raise SystemExit("convert_lenses.py: %s: #META confidence is confirmed, likely or reconstructed" % where)
    if reconstructed:
        for key in ("basis", "method"):
            if not meta.get(key):
                raise SystemExit("convert_lenses.py: %s: a reconstructed lens needs #META %s" % (where, key))
    if "method" in meta and meta["method"] not in METHODS:
        raise SystemExit("convert_lenses.py: %s: #META method is composed or optimised" % where)
    if "blades" in meta and not (meta["blades"].isdigit() and int(meta["blades"]) > 0):
        raise SystemExit("convert_lenses.py: %s: #META blades is a positive integer" % where)
    for key in ("efl", "fnum", "squeeze", "imageCircle"):
        if key in meta and not positive_number(meta[key]):
            raise SystemExit("convert_lenses.py: %s: #META %s is a positive number" % (where, key))
    if "frame" in meta:
        sides = meta["frame"].split(b"x")
        if len(sides) != 2 or not all(positive_number(side) for side in sides):
            raise SystemExit("convert_lenses.py: %s: #META frame is <width>x<height> in mm, two positive numbers" % where)


def meta_lines(meta):
    return [META_PREFIX + key.encode("utf-8") + b": " + meta[key] for key in META_KEYS if key in meta]


def parse_overlay(path):
    """Overlay entries as [(kind, id, source id or None, meta)] from a "lens <id>" or "alias <id>" block.

    Blocks are separated by blank lines; the lines after the header are "key: value", and an alias
    also has "from: <OpticsDatabase lens id>". Lines starting with "#" are comments.
    """
    entries = []
    current = None
    with open(path, "rb") as f:
        text = f.read().decode("utf-8")
    for number, raw in enumerate(text.split("\n"), 1):
        line = raw.strip()
        where = "%s:%d" % (path, number)
        if line.startswith("#"):
            continue
        if not line:
            current = None
            continue
        kind, space, rest = line.partition(" ")
        if kind in ("lens", "alias") and space and current is None:
            current = [kind, rest.strip(), None, {}]
            entries.append(current)
            continue
        if current is None:
            raise SystemExit("convert_lenses.py: %s: expected \"lens <id>\" or \"alias <id>\"" % where)
        key, colon, value = line.partition(":")
        key = key.strip()
        value = value.strip()
        if not colon or not value:
            raise SystemExit("convert_lenses.py: %s: bad line %r" % (where, line))
        if key == "from" and current[0] == "alias":
            current[2] = value
        elif key in META_KEYS and key not in current[3]:
            current[3][key] = value.encode("utf-8")
        else:
            raise SystemExit("convert_lenses.py: %s: unknown or repeated key %r" % (where, key))
    for kind, lens_id, source, meta in entries:
        where = "%s: %s %s" % (path, kind, lens_id)
        if kind == "alias" and (not source or "product" not in meta):
            raise SystemExit("convert_lenses.py: %s: an alias needs from and product" % where)
        validate_meta(where, meta, False)
    return [tuple(entry) for entry in entries]


def apply_overlay(entries, lenses):
    """Adds each entry's #META lines to its OpticsDatabase lens, or the alias as a copy under its own id.

    Returns {id: meta lines}. A copy keeps the original's #SOURCE path.
    """
    overlay = {}
    for kind, lens_id, source, meta in entries:
        if kind == "lens":
            if lens_id not in lenses or lens_id in overlay:
                raise SystemExit("convert_lenses.py: overlay: lens %s is not an OpticsDatabase lens or is listed twice" % lens_id)
            overlay[lens_id] = meta_lines(meta)
    for kind, lens_id, source, meta in entries:
        if kind == "alias":
            if source not in lenses:
                raise SystemExit("convert_lenses.py: overlay: alias %s: %s is not an OpticsDatabase lens" % (lens_id, source))
            if lens_id in lenses:
                raise SystemExit("convert_lenses.py: overlay: alias %s: the id is already taken" % lens_id)
            lenses[lens_id] = lenses[source]
            overlay[lens_id] = meta_lines(meta)
    return overlay


def parse_meta(path, text):
    """The "#META key: value" lines of a patent lens as canonical archive lines, and the file's other lines."""
    meta = {}
    rest = []
    for raw in text.split(b"\n"):
        line = raw[:-1] if raw.endswith(b"\r") else raw
        if not line.startswith(META_PREFIX):
            rest.append(line)
            continue
        key, colon, value = line[len(META_PREFIX):].partition(b":")
        key = key.strip().decode("utf-8")
        value = value.strip()
        if not colon or key not in META_KEYS:
            raise SystemExit("convert_lenses.py: %s: bad #META line %r" % (path, line.decode("utf-8", "replace")))
        if key in meta:
            raise SystemExit("convert_lenses.py: %s: #META %s given twice" % (path, key))
        meta[key] = value
    validate_meta(path, meta, True)
    lines = [META_PREFIX + key.encode("utf-8") + b": " + meta[key] for key in META_KEYS if key in meta]

    return lines, rest


def collect_patents(directory, taken):
    """Patent lenses as {id: (meta lines, zmx lines)} from <directory>/<vendor>/**/*.zmx."""
    lenses = {}
    if not os.path.isdir(directory):
        return lenses
    for vendor in sorted(os.listdir(directory)):
        vendor_dir = os.path.join(directory, vendor)
        if not os.path.isdir(vendor_dir) or os.path.islink(vendor_dir):
            continue
        for current, subdirs, files in os.walk(vendor_dir):
            subdirs.sort()
            for filename in sorted(files):
                if not filename.lower().endswith(".zmx"):
                    continue
                path = os.path.join(current, filename)
                if os.path.islink(path):
                    continue
                lens_id = "%s/%s" % (vendor, filename[:-len(".zmx")])
                if lens_id in lenses or lens_id in taken:
                    raise SystemExit("convert_lenses.py: patent lens %s: the id is already taken" % lens_id)
                with open(path, "rb") as f:
                    meta, rest = parse_meta(path, decode(f.read()))
                lenses[lens_id] = (meta, strip(b"\n".join(rest)))
    return lenses


def correct_surface(where, lines):
    """The lines of one XASPHERE surface as an XOSPHERE whose coefficient of r^(2i) is that of r^(i+1)."""
    out = []
    types = []
    leading = {}
    for line in lines:
        words = line.split()
        match = XDAT_LINE.fullmatch(line)
        if words[0] == b"TYPE":
            types.append(words[1:2])
            line = line.replace(b"XASPHERE", b"XOSPHERE", 1)
        elif match:
            head, index, gap, value, tail = match.groups()
            number = int(index)
            if number in (1, 2):
                leading[number] = value
            if number == 1:
                # The new r^1 entry, left out and so zero, counts as a term.
                if not value.isdigit():
                    raise SystemExit("convert_lenses.py: %s: the term count %r is not an integer" % (where, value))
                value = b"%d" % (int(value) + 1)
            elif number >= 3:
                index = b"%d" % (number + 1)
            line = head + index + gap + value + tail
        elif words[0] == b"XDAT":
            raise SystemExit("convert_lenses.py: %s: bad line %r" % (where, line))
        out.append(line)
    if types != [[b"XASPHERE"]]:
        raise SystemExit("convert_lenses.py: %s: not an XASPHERE surface" % where)
    if 1 not in leading:
        raise SystemExit("convert_lenses.py: %s: no term count" % where)
    # With another normalisation radius the coefficients would need rescaling to their new powers.
    if 2 not in leading or float(leading[2]) != 1:
        raise SystemExit("convert_lenses.py: %s: the normalisation radius is not 1" % where)
    return out


def apply_corrections(lenses):
    """Replaces the lines of every surface in CORRECTIONS."""
    for lens_id, (surfaces, expected) in CORRECTIONS.items():
        if lens_id not in lenses:
            raise SystemExit("convert_lenses.py: correction: %s is not in the archive" % lens_id)
        source, lines = lenses[lens_id]
        # An alias holds its own copy of the lines, so it would keep the fault.
        sharing = sorted(other for other in lenses if other != lens_id and lenses[other][0] == source)
        if sharing:
            raise SystemExit("convert_lenses.py: correction: %s has the same source as %s" % (sharing[0], lens_id))
        starts = [i for i, line in enumerate(lines) if line.split()[0] == b"SURF"]
        ends = starts[1:] + [len(lines)]
        blocks = {}
        for start, end in zip(starts, ends):
            blocks.setdefault(int(lines[start].split()[1]), []).append((start, end))
        corrected = list(lines)
        digest = hashlib.sha256()
        for surface in surfaces:
            where = "correction: %s: surface %d" % (lens_id, surface)
            if len(blocks.get(surface, [])) != 1:
                raise SystemExit("convert_lenses.py: %s: expected once in the file" % where)
            start, end = blocks[surface][0]
            digest.update(b"".join(line + b"\n" for line in lines[start:end]))
            corrected[start:end] = correct_surface(where, lines[start:end])
        if digest.hexdigest() != expected:
            raise SystemExit("convert_lenses.py: correction: %s: the surfaces are not as they were when the correction "
                             "was made; check whether it still applies (SHA-256 now %s)" % (lens_id, digest.hexdigest()))
        lenses[lens_id] = (source, corrected)


def archive(lenses, commit, patents=None, overlay=None):
    out = [("#OPTICSDATABASE %s %s" % (commit, SOURCE_URL)).encode("utf-8")]
    for lens_id in sorted(lenses):
        source, lines = lenses[lens_id]
        out.append(("#LENSID %s" % lens_id).encode("utf-8"))
        out.append(("#SOURCE %s" % source.replace(os.sep, "/")).encode("utf-8"))
        out.extend((overlay or {}).get(lens_id, []))
        out.extend(lines)
    for lens_id in sorted(patents or {}):
        meta, lines = patents[lens_id]
        out.append(("#LENSID %s" % lens_id).encode("utf-8"))
        out.extend(meta)
        out.extend(lines)
    raw = b"\n".join(out) + b"\n"
    buffer = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buffer, compresslevel=9, mtime=0) as f:
        f.write(raw)
    return buffer.getvalue()


def check(checker, data, checkout):
    with tempfile.TemporaryDirectory() as scratch:
        path = os.path.join(scratch, "lenses.zmx.gz")
        with open(path, "wb") as f:
            f.write(data)
        result = subprocess.run([checker, path, checkout], capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise SystemExit("convert_lenses.py: the checker failed")
    excluded = {}
    for line in result.stdout.splitlines():
        parts = line.split("\t", 2)
        if len(parts) == 3 and parts[0] == "EXCLUDE":
            excluded[parts[1]] = parts[2]
    return excluded


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("checkout")
    parser.add_argument("commit")
    parser.add_argument("--checker", required=True)
    parser.add_argument("--patent-lenses", default=PATENT_DIR)
    parser.add_argument("--output", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "..", "Gui", "Resources", "Optics", "lenses.zmx.gz"))
    args = parser.parse_args()

    commit = head_commit(args.checkout)
    if commit != args.commit:
        sys.stderr.write("convert_lenses.py: %s is at %s, expected %s\n" % (args.checkout, commit, args.commit))
        return 1
    if commit != PINNED_COMMIT:
        sys.stderr.write("convert_lenses.py: warning: %s is not the pinned commit %s; update PINNED_COMMIT "
                         "and Gui/Resources/Optics/README.md\n" % (commit, PINNED_COMMIT))

    lenses, duplicates = collect(args.checkout)
    for lens_id in duplicates:
        sys.stderr.write("convert_lenses.py: warning: excluded %s: a second file with the same vendor and stem\n" % lens_id)
    found = len(lenses) + len(duplicates)

    overlay_path = os.path.join(args.patent_lenses, OVERLAY_NAME)
    overlay = apply_overlay(parse_overlay(overlay_path), lenses) if os.path.isfile(overlay_path) else {}
    patents = collect_patents(args.patent_lenses, lenses)

    excluded = check(args.checker, archive(lenses, commit, patents, overlay), args.checkout)
    failed = sorted(lens_id for lens_id in excluded if lens_id in patents)
    if failed:
        for lens_id in failed:
            sys.stderr.write("convert_lenses.py: patent lens %s fails: %s\n" % (lens_id, excluded[lens_id]))
        return 1
    for lens_id in sorted(excluded):
        sys.stderr.write("convert_lenses.py: warning: excluded %s: %s\n" % (lens_id, excluded[lens_id]))
        lenses.pop(lens_id, None)
        patents.pop(lens_id, None)
    apply_corrections(lenses)
    data = archive(lenses, commit, patents, overlay)
    again = check(args.checker, data, args.checkout)
    unchanged = sorted(lens_id for lens_id in CORRECTIONS if lens_id not in again)
    failed = sorted(lens_id for lens_id in again
                    if lens_id not in CORRECTIONS or not again[lens_id].startswith(CORRECTED_REASON))
    for lens_id in failed:
        sys.stderr.write("convert_lenses.py: %s still fails: %s\n" % (lens_id, again[lens_id]))
    for lens_id in unchanged:
        sys.stderr.write("convert_lenses.py: %s parses like its original in spite of its correction\n" % lens_id)
    if failed or unchanged:
        return 1

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(data)
    sys.stdout.write("%d of %d lenses and %d patent lenses written to %s (%d bytes)\n" % (
        len(lenses), found, len(patents), os.path.normpath(args.output), len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
