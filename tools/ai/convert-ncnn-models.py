#!/usr/bin/env python3
"""Convert the packages of Engine/Ai/data/ai_models.json from ONNX to ncnn with pnnx.

usage: python3 -I convert-ncnn-models.py --out <dir> [--models <id|package>,...] [--files <name.onnx>,...]
                                         [--tile-sizes 256,512] [--cache-dir <dir>]
                                         [--weights-fp16] [--timeout <seconds>] [--free-spatial]
                                         [--keep-intermediates <dir>]
                                         [--fragment-out ncnn-manifest-fragment.json
                                          --release-base-url <url>]
       python3 -I convert-ncnn-models.py --self-test

Needs a venv holding the pinned pnnx wheel plus onnx and numpy:
    pip install pnnx==20261020 onnx==1.23.2 numpy
Run it with that venv's python; the ELF inside the installed pnnx package is used, or pass --pnnx.

For each package it downloads the asset into a fresh empty directory, checks its sha256 and size,
unpacks it with zipfile (nothing in it is ever executed), runs pnnx on every .onnx and writes
  <out>/packages/<package>.ncnn.dtmodel   zip of <package>/*.ncnn.param, *.ncnn.bin, config.json
                                          and the upstream LICENSE*/README* files
                                          plus any non-ONNX files the manifest lists (e.g. prompt_encoder.bin), unchanged
  <out>/ncnn/<package>/                   the same param/bin files, loose
  <out>/src/<package>/                    the original .onnx, config.json and the listed non-ONNX files
                                          (bench-inference.py reads these)
  <out>/convert-report.json               per-file status, shapes, unsupported ops, pnnx peak RSS,
                                          pnnx log tail on failure
  <fragment-out>                          manifest entries for the converted models, for the ncnn backend
  <keep-intermediates>/<package>/<stem>/  with --keep-intermediates, for every attempted file whatever the
                                          outcome: pnnx's full output (pnnx-output.log, stdout and stderr
                                          interleaved), its .pnnx.param, _pnnx.py, .pnnx.onnx, .ncnn.param and
                                          _ncnn.py as far as it wrote them, and pnnx-gdb.log, a backtrace from a
                                          second run under gdb, when pnnx aborted on std::stoi and gdb is on PATH

Models with a dynamic axis are traced at the first tile size (and two prompt points) and given the
second tile size (and three points) as pnnx's inputshape2, so the converted network keeps a dynamic shape.
A tile size is an edge (256, square) or WIDTHxHEIGHT (384x256); a model whose height and width are
different symbols should be traced at sizes whose sides differ, or pnnx may take one axis for the
other. Fixed-size models are
converted at their own size, unless --free-spatial is given: then the height and width of every 4D
graph input and output are cleared and the graph's recorded intermediate shapes dropped before pnnx
runs, so the model is traced at the tile sizes like a dynamic one. That is only right for a fully
convolutional graph exported at one size, whose ops take their sizes from scales or Shape rather than
from constants (BSRGAN: Conv, LeakyRelu, Concat and a Resize by scales); pnnx folds the trace size
into everything else. The report records the original dims under "freedSpatial", and each model's
inputshape and inputshape2 are printed and recorded.

--files converts only the named .onnx files of the selected packages (e.g. one model of a package that
holds two). The manifest may be flat (package, files, url, sha256, size on each entry, as a re-export
manifest) or per-format (those fields under packages.onnx, as Engine/Ai/data/ai_models.json).

Each pnnx run's peak RSS is its own (wait4), recorded as pnnxPeakRssMiB.

A manifest entry may carry "ncnnConvert": {"freeSpatial": bool, "tileSizes": [trace, inputshape2]};
those settings apply to that entry's .onnx files in place of --free-spatial and --tile-sizes (any
entry of the package counts, selected or not), so one package can hold a model traced at its own size
beside one traced with free spatial axes. The report records each file's settings under "freeSpatial"
and "tileSizes".

ncnnConvert may also name, per file, a different ONNX graph to hand pnnx:
  "ncnnConvert": {"sourcePackage": {"url", "sha256", "size"},
                  "files": {"model_i2.onnx": {"source": "model_i2.ncnn-source.onnx"}}}
The source package is downloaded, checked and unpacked like the package, and the named member is converted
in place of the listed file, under the listed file's name, so the outputs keep its stem
(model_i2.ncnn.param). That is for a model whose packaged graph runs best on ONNX Runtime and OpenVINO in a
form pnnx cannot convert, beside an equivalent graph that it can. src/ keeps the packaged graph, which
bench-inference.py compares the ncnn output against; the report records "source" and "sourceSha256".
"""

import argparse
import hashlib
import http.client
import importlib.metadata
import json
import os
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

# pnnx is a prebuilt binary shipped in a PyPI wheel; the pin is the release plus the sha256 of the
# executable inside it, which is what this script runs, so a wheel hash would add nothing.
PNNX_VERSION = "20261020"
PNNX_BIN_SHA256 = "4db234cb90a27dc15e04e0d0edf5706c7a488ab8e6235cf8c146c6ec80fd9355"
# The input shapes and element types handed to pnnx are read with this onnx.
ONNX_VERSION = "1.23.2"

REPO = Path(__file__).resolve().parent.parent.parent
DEFAULT_MANIFEST = REPO / "Engine" / "Ai" / "data" / "ai_models.json"
LOG_TAIL_LINES = 40
ZIP_DATE = (1980, 1, 1, 0, 0, 0)

# Release assets run to hundreds of MB and a read can stall on a busy link, so reads get a long
# timeout and a failed fetch is retried with backoff.
DOWNLOAD_ATTEMPTS = 5
DOWNLOAD_READ_TIMEOUT = 600
DOWNLOAD_BACKOFF = 15

ONNX_DTYPES = {1: "f32", 10: "f16", 6: "i32", 7: "i64", 2: "u8", 3: "i8"}


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fresh_dir(parent, prefix):
    parent.mkdir(parents=True, exist_ok=True)
    return Path(tempfile.mkdtemp(prefix=prefix, dir=parent))


class ShortRead(Exception):
    pass


def transient(exc):
    """Whether a failed fetch is worth retrying: network errors, server-side HTTP errors, short bodies."""
    if isinstance(exc, urllib.error.HTTPError):
        return exc.code >= 500 or exc.code in (408, 429)
    return isinstance(exc, (OSError, http.client.HTTPException, ShortRead))


def fetch(url, size, target):
    req = urllib.request.Request(url, headers={"User-Agent": "convert-ncnn-models"})
    with urllib.request.urlopen(req, timeout=DOWNLOAD_READ_TIMEOUT) as resp, open(target, "wb") as out:
        written = 0
        for chunk in iter(lambda: resp.read(1 << 20), b""):
            written += len(chunk)
            if written > size:
                raise RuntimeError("more than the manifest's %d bytes" % size)
            out.write(chunk)
    if target.stat().st_size != size:
        raise ShortRead("size %d, manifest says %d" % (target.stat().st_size, size))


def download(url, sha256, size, dest_dir, cache_dir):
    """Fetch url into dest_dir (a new empty directory); returns the verified file."""
    name = url.rsplit("/", 1)[-1]
    target = dest_dir / name
    if cache_dir is not None:
        cached = cache_dir / (sha256 + ".dtmodel")
        if cached.is_file() and sha256_file(cached) == sha256:
            shutil.copyfile(cached, target)
            return target
    attempts = 1 if url.startswith("file:") else DOWNLOAD_ATTEMPTS
    for attempt in range(attempts):
        try:
            fetch(url, size, target)
            break
        except Exception as exc:
            if attempt + 1 == attempts or not transient(exc):
                raise
            delay = DOWNLOAD_BACKOFF * 2 ** attempt
            print("download %s: %s: %s; retrying in %d s" % (name, type(exc).__name__, exc, delay), flush=True)
            time.sleep(delay)
    got = sha256_file(target)
    if got != sha256:
        raise RuntimeError("sha256 %s, manifest says %s" % (got, sha256))
    if cache_dir is not None:
        cache_dir.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(target, cache_dir / (sha256 + ".dtmodel"))
    return target


def unpack(archive, dest_dir):
    """Extract regular files flat by basename; refuses anything that is not a plain member."""
    files = []
    with zipfile.ZipFile(archive) as z:
        for info in z.infolist():
            if info.is_dir():
                continue
            parts = info.filename.replace("\\", "/").split("/")
            if ".." in parts or info.filename.startswith("/"):
                raise RuntimeError("unsafe member name " + info.filename)
            # Writers that store only permission bits leave the file type 0, which means a regular file.
            kind = stat.S_IFMT(info.external_attr >> 16)
            if kind and kind != stat.S_IFREG:
                raise RuntimeError("non-regular member " + info.filename)
            name = parts[-1]
            if name in {p.name for p in files}:
                raise RuntimeError("duplicate member name " + name)
            out = dest_dir / name
            with z.open(info) as src, open(out, "wb") as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
            files.append(out)
    return files


def graph_inputs(onnx_path):
    import onnx

    model = onnx.load(str(onnx_path), load_external_data=False)
    inits = {i.name for i in model.graph.initializer}
    result = []
    for value in model.graph.input:
        if value.name in inits:
            continue
        tt = value.type.tensor_type
        dims = []
        for d in tt.shape.dim:
            dims.append(d.dim_value if d.HasField("dim_value") and d.dim_value > 0 else None)
        result.append({"name": value.name, "dtype": ONNX_DTYPES.get(tt.elem_type), "dims": dims})
    return result


ALWAYS_SIZE_BAKING = ("Reshape", "Expand", "ConstantOfShape", "Flatten", "Shape")


def constant_values(graph):
    """name -> numpy array for the initializers and Constant nodes of a graph."""
    from onnx import numpy_helper

    values = {i.name: numpy_helper.to_array(i) for i in graph.initializer}
    for node in graph.node:
        if node.op_type == "Constant":
            for a in node.attribute:
                if a.name == "value":
                    values[node.output[0]] = numpy_helper.to_array(a.t)
    return values


def check_fully_convolutional(model):
    """Raises RuntimeError naming the first op that would bake a spatial size into the traced graph.

    Refused: Reshape, Expand, ConstantOfShape, Flatten and Shape; Resize or Upsample given `sizes`
    (`scales` is fine); Slice, Pad, Tile and Gather whose operands are not constants or touch the
    height and width axes (2 and 3, or a negative axis)."""
    consts = constant_values(model.graph)
    attrs_of = lambda node: {a.name: a for a in node.attribute}

    def refuse(node, why):
        raise RuntimeError("--free-spatial needs a fully convolutional graph: %s node %s %s" % (
            node.op_type, node.name or node.output[0], why))

    def const_list(node, index):
        name = node.input[index] if len(node.input) > index else ""
        if not name:
            return None
        if name not in consts:
            refuse(node, "has a computed operand %d" % index)
        return [int(v) for v in consts[name].ravel()]

    for node in model.graph.node:
        op = node.op_type
        if op in ALWAYS_SIZE_BAKING:
            refuse(node, "fixes the shape")
        elif op == "Resize":
            if len(node.input) > 3 and node.input[3]:
                refuse(node, "is given sizes, not scales")
        elif op == "Upsample":
            pass
        elif op == "Slice":
            axes = const_list(node, 3)
            if axes is None or any(a in (2, 3) or a < 0 for a in axes):
                refuse(node, "cuts the height or width, or its axes are not given")
        elif op == "Pad":
            pads = const_list(node, 1) if len(node.input) > 1 else None
            if pads is None and "pads" in attrs_of(node):
                pads = list(attrs_of(node)["pads"].ints)
            if pads is None or len(pads) != 8 or any(pads[i] for i in (2, 3, 6, 7)):
                refuse(node, "pads the height or width by a constant")
        elif op == "Tile":
            repeats = const_list(node, 1)
            if repeats is None or len(repeats) != 4 or repeats[2] != 1 or repeats[3] != 1:
                refuse(node, "repeats the height or width")
        elif op == "Gather":
            axis = attrs_of(node)["axis"].i if "axis" in attrs_of(node) else 0
            if axis not in (0, 1):
                refuse(node, "indexes the height or width")


def free_spatial(src, dest):
    """Writes src to dest with the height and width of its 4D inputs and outputs cleared and no
    intermediate shapes; returns {name: original dims} of the tensors it changed. Raises RuntimeError
    when the graph is not fully convolutional (see check_fully_convolutional)."""
    import onnx

    model = onnx.load(str(src))
    check_fully_convolutional(model)
    g = model.graph
    inits = {i.name for i in g.initializer}
    fixed = {}
    for value in list(g.input) + list(g.output):
        dims = value.type.tensor_type.shape.dim
        if value.name in inits or len(dims) != 4:
            continue
        fixed[value.name] = [d.dim_value if d.HasField("dim_value") else d.dim_param or None for d in dims]
        for d in dims[2:]:
            d.Clear()
    del g.value_info[:]
    onnx.save(model, str(dest))
    return fixed


def tile_hw(size):
    """(height, width) of a tile size: an edge (int or "256") or "WIDTHxHEIGHT"."""
    if isinstance(size, (tuple, list)):
        return int(size[0]), int(size[1])
    text = str(size).strip().lower()
    if "x" in text:
        width, height = text.split("x", 1)
        return int(height), int(width)
    return int(text), int(text)


def size_token(text):
    """A --tile-sizes element as given: an int edge or a "WIDTHxHEIGHT" string; raises ValueError."""
    tile_hw(text)
    return int(text) if text.strip().isdigit() else text.strip().lower()


def shapes_for(inputs, tile, other=2):
    """One shape per input. Dynamic axes: batch 1, channels 3, height and width the tile, others `other`."""
    hw = tile_hw(tile)
    shapes = []
    for inp in inputs:
        dims = inp["dims"]
        out = []
        for i, d in enumerate(dims):
            if d is not None:
                out.append(d)
            elif i == 0:
                out.append(1)
            elif len(dims) == 4 and i == 1:
                out.append(3)
            elif len(dims) == 4:
                out.append(hw[i - 2])
            else:
                out.append(other)
        shapes.append(out)
    return shapes


def has_dynamic_axes(inputs):
    return any(d is None for i in inputs for d in i["dims"][1:])


def shape_arg(inputs, shapes):
    parts = []
    for inp, shape in zip(inputs, shapes):
        if inp["dtype"] is None:
            raise RuntimeError("input %s has an element type pnnx cannot be told" % inp["name"])
        parts.append("[" + ",".join(str(d) for d in shape) + "]" + inp["dtype"])
    return ",".join(parts)


def unsupported_ops(param_path):
    """Layer types in an ncnn .param that are not ncnn layers: pnnx leaves what it cannot map as torch names."""
    bad = {}
    with open(param_path) as f:
        lines = f.read().splitlines()[2:]
    for line in lines:
        fields = line.split()
        if fields and ("." in fields[0] or ":" in fields[0]):
            bad[fields[0]] = bad.get(fields[0], 0) + 1
    return bad


def run_pnnx(pnnx, onnx_path, inputs, tiles, weights_fp16, timeout, work, keep=None):
    """Convert one .onnx in a fresh directory; returns (ok, info, files). With keep, copies pnnx's
    intermediates and log there, and a gdb backtrace when pnnx aborted on std::stoi."""
    shapes = shapes_for(inputs, tiles[0])
    cmd = [str(pnnx), onnx_path.name, "inputshape=" + shape_arg(inputs, shapes), "fp16=%d" % int(weights_fp16)]
    info = {"inputs": inputs, "inputshape": shape_arg(inputs, shapes)}
    if has_dynamic_axes(inputs):
        shapes2 = shapes_for(inputs, tiles[1], 3)
        cmd.append("inputshape2=" + shape_arg(inputs, shapes2))
        info["inputshape2"] = shape_arg(inputs, shapes2)
    info["command"] = cmd[1:]
    shutil.copyfile(onnx_path, work / onnx_path.name)
    log_path = work / "pnnx-output.log"
    with open(log_path, "wb") as log_file:
        proc = subprocess.Popen(cmd, cwd=work, stdout=log_file, stderr=subprocess.STDOUT,
                                env={"PATH": os.environ.get("PATH", ""), "HOME": str(work)})
        code, rss_kib = wait_with_rusage(proc, timeout)
    log = log_path.read_bytes().decode("utf-8", "replace")
    info["pnnxExit"] = code
    info["pnnxPeakRssMiB"] = round(rss_kib / 1024.0, 1)
    stem = onnx_path.stem
    if keep is not None:
        info["intermediates"] = keep_intermediates(work, onnx_path.name, keep)
        if code == -signal.SIGABRT and "stoi" in log:
            info["gdbLog"] = gdb_backtrace(cmd, work, timeout, keep / "pnnx-gdb.log")
    param = work / (stem + ".ncnn.param")
    binf = work / (stem + ".ncnn.bin")
    if code != 0 or not param.is_file() or not binf.is_file():
        info["logTail"] = log.splitlines()[-LOG_TAIL_LINES:]
        info.update(failure_context(code))
        return False, info, []
    bad = unsupported_ops(param)
    if bad:
        info["unsupportedOps"] = bad
        info["logTail"] = log.splitlines()[-LOG_TAIL_LINES:]
        return False, info, []
    info["paramSha256"] = sha256_file(param)
    info["binSha256"] = sha256_file(binf)
    return True, info, [param, binf]


def keep_intermediates(work, onnx_name, keep):
    """Copies what pnnx wrote in work, except the input and the weight .bin files, to keep; returns the names.
    pnnx writes .pnnx.param, _pnnx.py and .pnnx.onnx before its ncnn pass, so they exist after a crash there."""
    shutil.rmtree(keep, ignore_errors=True)
    keep.mkdir(parents=True)
    kept = []
    for f in sorted(work.iterdir()):
        if f.is_file() and f.name != onnx_name and not f.name.endswith(".bin"):
            shutil.copyfile(f, keep / f.name)
            kept.append(f.name)
    return kept


def gdb_backtrace(cmd, work, timeout, log_path):
    """Runs cmd once more under gdb in batch mode and writes its output, ending in the backtrace of the abort,
    to log_path; returns log_path's name, or why there is none."""
    gdb = shutil.which("gdb")
    if gdb is None:
        return "no gdb on PATH"
    with open(log_path, "wb") as log_file:
        proc = subprocess.Popen([gdb, "-batch", "-ex", "run", "-ex", "bt", "--args"] + cmd, cwd=work,
                                stdout=log_file, stderr=subprocess.STDOUT,
                                env={"PATH": os.environ.get("PATH", ""), "HOME": str(work)})
        code, _ = wait_with_rusage(proc, timeout)
    return log_path.name if code != "timeout" else log_path.name + " (gdb timed out)"


def wait_with_rusage(proc, timeout):
    """(exit code, or "timeout" after a kill; peak RSS in KiB) of a child, from its own rusage.

    getrusage(RUSAGE_CHILDREN) only holds the largest peak of every child so far, so a later, smaller
    run could not be measured; wait4 reports the one child. Linux carries the parent's RSS at the fork
    into the child's peak, so the figure is never below this script's own size."""
    deadline = time.monotonic() + timeout
    timed_out = False
    while True:
        pid, status, usage = os.wait4(proc.pid, os.WNOHANG)
        if pid:
            break
        if time.monotonic() > deadline:
            proc.kill()
            pid, status, usage = os.wait4(proc.pid, 0)
            timed_out = True
            break
        time.sleep(0.2)
    # Popen must not wait for a pid that is already reaped.
    proc.returncode = os.waitstatus_to_exitcode(status)
    return ("timeout" if timed_out else proc.returncode), usage.ru_maxrss


def failure_context(code):
    """Why a pnnx run died: signal name and the kernel log tail (an OOM kill shows there)."""
    ctx = {}
    if isinstance(code, int) and code < 0:
        try:
            ctx["pnnxSignal"] = signal.Signals(-code).name
        except ValueError:
            ctx["pnnxSignal"] = "signal %d" % -code
    try:
        dm = subprocess.run(["dmesg"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=10)
        if dm.returncode == 0:
            ctx["dmesgTail"] = dm.stdout.decode("utf-8", "replace").splitlines()[-20:]
    except Exception:
        pass
    return ctx


def flat_entry(entry):
    """The entry with its ONNX package's fields (package, files, url, sha256, size) at the top level."""
    if "package" in entry:
        return entry
    onnx_pkg = entry["packages"]["onnx"]
    return {**entry, **onnx_pkg, "package": onnx_pkg.get("package", entry["id"])}


def file_settings(entries, free_spatial, tiles):
    """({onnx file name: {"freeSpatial", "tileSizes"[, "source"]}} for the files of entries that carry
    ncnnConvert, the source package {"url", "sha256", "size"} or None)."""
    out = {}
    source_package = None
    for e in entries:
        opts = e.get("ncnnConvert")
        if not opts:
            continue
        sizes = [size_token(str(t)) for t in opts.get("tileSizes", tiles)]
        if len(sizes) != 2:
            raise ValueError("%s: ncnnConvert.tileSizes takes two sizes, not %s" % (e["id"], sizes))
        per_file = opts.get("files", {})
        onnx_names = {Path(f).name for f in e["files"] if f.endswith(".onnx")}
        if set(per_file) - onnx_names:
            raise ValueError("%s: ncnnConvert.files names %s, not among its .onnx files"
                             % (e["id"], sorted(set(per_file) - onnx_names)))
        for name in onnx_names:
            out[name] = {"freeSpatial": bool(opts.get("freeSpatial", free_spatial)), "tileSizes": sizes}
            source = per_file.get(name, {}).get("source")
            if source is not None:
                if Path(source).name != source or not source.endswith(".onnx"):
                    raise ValueError("%s: ncnnConvert source %r is not a bare .onnx name" % (e["id"], source))
                out[name]["source"] = source
        pkg = opts.get("sourcePackage")
        if pkg is not None:
            if set(pkg) != {"url", "sha256", "size"}:
                raise ValueError("%s: ncnnConvert.sourcePackage takes url, sha256 and size" % e["id"])
            if source_package not in (None, pkg):
                raise ValueError("%s: a second ncnnConvert.sourcePackage for the package" % e["id"])
            source_package = pkg
    if any("source" in v for v in out.values()) and source_package is None:
        raise ValueError("ncnnConvert names a source but no sourcePackage")
    return out, source_package


def write_zip(path, package, files):
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for f in sorted(files, key=lambda p: p.name):
            zi = zipfile.ZipInfo(package + "/" + f.name, ZIP_DATE)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = (stat.S_IFREG | 0o644) << 16
            z.writestr(zi, f.read_bytes(), compresslevel=6)


def installed_pnnx():
    # The bin/pnnx console script is a wrapper whose shebang names the venv, so its hash differs per machine.
    try:
        dist = importlib.metadata.distribution("pnnx")
    except importlib.metadata.PackageNotFoundError:
        return None
    for f in dist.files or []:
        if f.parts == ("pnnx", "pnnx"):
            return Path(dist.locate_file(f))
    return None


def check_versions():
    try:
        onnx_version = importlib.metadata.version("onnx")
    except importlib.metadata.PackageNotFoundError:
        sys.exit("onnx not installed (install onnx==%s in the venv)" % ONNX_VERSION)
    if onnx_version != ONNX_VERSION:
        sys.exit("onnx %s is installed, the pin is %s" % (onnx_version, ONNX_VERSION))


def find_pnnx(arg):
    path = Path(arg) if arg else installed_pnnx()
    if path is None:
        sys.exit("pnnx package not installed (install pnnx==%s in the venv or pass --pnnx)" % PNNX_VERSION)
    if not arg and importlib.metadata.version("pnnx") != PNNX_VERSION:
        sys.exit("pnnx %s is installed, the pin is %s" % (importlib.metadata.version("pnnx"), PNNX_VERSION))
    if not path.is_file():
        sys.exit("pnnx not found at %s (install pnnx==%s in the venv or pass --pnnx)" % (path, PNNX_VERSION))
    got = sha256_file(path)
    if got != PNNX_BIN_SHA256:
        sys.exit("%s has sha256 %s, not the pinned pnnx %s (%s)" % (path, got, PNNX_VERSION, PNNX_BIN_SHA256))
    return path


def self_test():
    import numpy as np
    from onnx import TensorProto, helper, numpy_helper

    def model(nodes, inits=()):
        x = helper.make_tensor_value_info("x", TensorProto.FLOAT, [1, 3, 8, 8])
        y = helper.make_tensor_value_info("y", TensorProto.FLOAT, None)
        return helper.make_model(helper.make_graph(nodes, "g", [x], [y], list(inits)))

    def i64(name, values):
        return numpy_helper.from_array(np.array(values, dtype=np.int64), name)

    scales = numpy_helper.from_array(np.array([1, 1, 2, 2], dtype=np.float32), "scales")
    ok = model([helper.make_node("Relu", ["x"], ["r"]),
                helper.make_node("Resize", ["r", "", "scales"], ["y"], mode="nearest")], [scales])
    check_fully_convolutional(ok)
    bad = {
        "Reshape": model([helper.make_node("Reshape", ["x", "shape"], ["y"])], [i64("shape", [1, -1])]),
        "Flatten": model([helper.make_node("Flatten", ["x"], ["y"])]),
        "Resize": model([helper.make_node("Resize", ["x", "", "", "sizes"], ["y"])], [i64("sizes", [1, 3, 16, 16])]),
        "Slice": model([helper.make_node("Slice", ["x", "st", "en", "ax"], ["y"])],
                       [i64("st", [0]), i64("en", [4]), i64("ax", [2])]),
        "Tile": model([helper.make_node("Tile", ["x", "rep"], ["y"])], [i64("rep", [1, 1, 2, 1])]),
        "Gather": model([helper.make_node("Gather", ["x", "idx"], ["y"], axis=3)], [i64("idx", [0])]),
        "Pad": model([helper.make_node("Pad", ["x", "pads"], ["y"])], [i64("pads", [0, 0, 1, 1, 0, 0, 1, 1])]),
    }
    for op, m in bad.items():
        try:
            check_fully_convolutional(m)
        except RuntimeError as exc:
            assert op in str(exc), str(exc)
        else:
            raise AssertionError("%s was not refused" % op)
    print("self-test: fully convolutional graphs accepted, size-baking %s refused" % ", ".join(bad))

    assert tile_hw(256) == (256, 256) and tile_hw("384x256") == (256, 384), tile_hw("384x256")
    assert size_token("384X256") == "384x256" and size_token("64") == 64
    flow_inputs = [{"name": "image1", "dtype": "f32", "dims": [None, 3, None, None]}]
    assert shapes_for(flow_inputs, "256x192") == [[1, 3, 192, 256]], shapes_for(flow_inputs, "256x192")
    proc = subprocess.Popen([sys.executable, "-c", "b = bytearray(96 << 20); b[::4096] = b'x' * len(b[::4096])"])
    code, rss = wait_with_rusage(proc, 60)
    assert code == 0 and rss >= 90 * 1024, (code, rss)
    small = subprocess.Popen([sys.executable, "-c", "pass"])
    code, small_rss = wait_with_rusage(small, 60)
    assert code == 0 and small_rss < rss, (code, small_rss, rss)
    slow = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
    code, _ = wait_with_rusage(slow, 0.5)
    assert code == "timeout", code
    print("self-test: WIDTHxHEIGHT tile sizes, per-run peak RSS (%.0f then %.0f MiB) and the timeout kill"
          % (rss / 1024.0, small_rss / 1024.0))

    source_pkg = {"url": "file:///s.zip", "sha256": "0" * 64, "size": 1}
    flow = {"id": "flow", "files": ["model_i2.onnx", "model_i4.onnx", "config.json"],
            "ncnnConvert": {"tileSizes": ["256x192", "384x256"], "sourcePackage": source_pkg,
                            "files": {"model_i2.onnx": {"source": "model_i2.ncnn-source.onnx"}}}}
    settings, pkg = file_settings([flow], False, [256, 512])
    assert pkg == source_pkg, pkg
    assert settings == {"model_i2.onnx": {"freeSpatial": False, "tileSizes": ["256x192", "384x256"],
                                          "source": "model_i2.ncnn-source.onnx"},
                        "model_i4.onnx": {"freeSpatial": False, "tileSizes": ["256x192", "384x256"]}}, settings
    for broken in ({"files": {"model_i8.onnx": {"source": "x.onnx"}}, "sourcePackage": source_pkg},
                   {"files": {"model_i2.onnx": {"source": "x.onnx"}}},
                   {"files": {"model_i2.onnx": {"source": "../x.onnx"}}, "sourcePackage": source_pkg},
                   {"sourcePackage": {"url": "file:///s.zip"}}):
        try:
            file_settings([dict(flow, ncnnConvert=broken)], False, [256, 512])
        except ValueError:
            continue
        raise AssertionError("ncnnConvert %s was not refused" % broken)
    print("self-test: per-file ncnnConvert sources read, malformed ones refused")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--self-test", action="store_true", help="check the --free-spatial graph check and exit")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    ap.add_argument("--models", default="", help="comma list of manifest ids or package names; default all")
    ap.add_argument("--files", default="", help="comma list of .onnx file names to convert; default all in each package")
    ap.add_argument("--tile-sizes", default="256,512",
                    help="trace size and inputshape2 size for dynamic-shape models, each an edge or WIDTHxHEIGHT")
    ap.add_argument("--cache-dir", type=Path, help="keeps verified downloads, keyed by sha256, between runs")
    ap.add_argument("--pnnx", help="pnnx ELF binary; default is the one in the installed pnnx package")
    ap.add_argument("--weights-fp16", action="store_true", help="store weights as fp16 (pnnx's own default); halves the size, costs parity")
    ap.add_argument("--timeout", type=int, default=3600, help="seconds allowed per pnnx run")
    ap.add_argument("--free-spatial", action="store_true",
                    help="trace fixed-size 4D models at --tile-sizes too (fully convolutional graphs only)")
    ap.add_argument("--keep-intermediates", type=Path,
                    help="copy pnnx's log, intermediate files and any stoi backtrace here, per package and file")
    ap.add_argument("--fragment-out", type=Path, help="write the manifest fragment here (needs --release-base-url)")
    ap.add_argument("--release-base-url", help="where the .ncnn.dtmodel assets will be published, no trailing slash")
    args = ap.parse_args()
    if args.self_test:
        sys.exit(self_test())
    if args.out is None:
        ap.error("--out is required")

    try:
        tiles = [size_token(t) for t in args.tile_sizes.split(",")]
    except ValueError:
        sys.exit("--tile-sizes takes two sizes, each an edge or WIDTHxHEIGHT")
    if len(tiles) != 2:
        sys.exit("--tile-sizes takes two sizes")
    if args.fragment_out and not args.release_base_url:
        sys.exit("--fragment-out needs --release-base-url")
    check_versions()
    pnnx = find_pnnx(args.pnnx)

    models = [flat_entry(e) for e in json.loads(args.manifest.read_text())["models"]]
    wanted = {m for m in args.models.split(",") if m}
    wanted_files = {f for f in args.files.split(",") if f}
    entries = [e for e in models if not wanted or e["id"] in wanted or e["package"] in wanted]
    known = {e["id"] for e in models} | {e["package"] for e in models}
    if wanted - known:
        sys.exit("unknown model(s): " + ", ".join(sorted(wanted - known)))

    out = args.out.resolve()
    work_root = out / "work"
    packages = {}
    for e in entries:
        packages.setdefault(e["package"], []).append(e)

    report = {"pnnx": PNNX_VERSION, "pnnxBinSha256": PNNX_BIN_SHA256, "onnx": ONNX_VERSION,
              "weightsFp16": args.weights_fp16, "tileSizes": tiles, "freeSpatial": args.free_spatial,
              "files": sorted(wanted_files), "packages": {}}
    fragment = []

    for package, members in packages.items():
        prep = {"models": {}}
        report["packages"][package] = prep
        first = members[0]
        print("== %s" % package, flush=True)
        src_dir = out / "src" / package
        ncnn_dir = out / "ncnn" / package
        zip_path = out / "packages" / (package + ".ncnn.dtmodel")
        # A failed package must not leave an earlier run's files to be benched or uploaded.
        for d in (src_dir, ncnn_dir):
            shutil.rmtree(d, ignore_errors=True)
        zip_path.unlink(missing_ok=True)
        dl_dir = fresh_dir(work_root, "dl-")
        ex_dir = fresh_dir(work_root, "unpack-")
        try:
            archive = download(first["url"], first["sha256"], first["size"], dl_dir, args.cache_dir)
            extracted = unpack(archive, ex_dir)
        except Exception as exc:
            prep["status"] = "download-failed"
            prep["error"] = str(exc)
            print("   download/unpack failed: %s" % exc, flush=True)
            shutil.rmtree(ex_dir, ignore_errors=True)
            continue
        finally:
            shutil.rmtree(dl_dir, ignore_errors=True)

        try:
            settings, source_package = file_settings([e for e in models if e["package"] == package],
                                                     args.free_spatial, tiles)
        except ValueError as exc:
            prep["status"] = "failed"
            prep["error"] = str(exc)
            print("   %s" % exc, flush=True)
            shutil.rmtree(ex_dir, ignore_errors=True)
            continue
        sources = {}
        source_dir = None
        if source_package is not None:
            source_dl = fresh_dir(work_root, "dl-")
            source_dir = fresh_dir(work_root, "unpack-")
            try:
                source_archive = download(source_package["url"], source_package["sha256"], source_package["size"],
                                          source_dl, args.cache_dir)
                sources = {p.name: p for p in unpack(source_archive, source_dir)}
                missing = sorted({v["source"] for v in settings.values() if "source" in v} - set(sources))
                if missing:
                    raise RuntimeError("the source package holds none of %s" % missing)
            except Exception as exc:
                prep["status"] = "download-failed"
                prep["error"] = "source package: %s" % exc
                print("   source package download/unpack failed: %s" % exc, flush=True)
                for d in (ex_dir, source_dir):
                    shutil.rmtree(d, ignore_errors=True)
                continue
            finally:
                shutil.rmtree(source_dl, ignore_errors=True)
        source_names = {v["source"] for v in settings.values() if "source" in v}

        for d in (src_dir, ncnn_dir):
            d.mkdir(parents=True)
        onnx_files = sorted(p for p in extracted if p.suffix == ".onnx" and p.name not in source_names
                            and (not wanted_files or p.name in wanted_files))
        if not onnx_files:
            prep["status"] = "failed"
            prep["error"] = "none of %s in the package" % sorted(wanted_files)
            print("   %s" % prep["error"], flush=True)
            for d in (ex_dir, source_dir):
                if d is not None:
                    shutil.rmtree(d, ignore_errors=True)
            continue
        extra_names = {Path(f).name for e in members for f in e["files"] if not f.endswith(".onnx")}
        config_path = next((p for p in extracted if p.name == "config.json"), None)
        if config_path is not None:
            try:
                prompt_file = json.loads(config_path.read_text()).get("attributes", {}).get("prompt_encoder")
            except (ValueError, AttributeError):
                prompt_file = None
            if isinstance(prompt_file, str):
                extra_names.add(Path(prompt_file).name)
        keep = [p for p in extracted if p.name == "config.json" or p.name in extra_names
                or p.name.upper().startswith(("LICENSE", "README", "COPYING"))]
        for p in onnx_files + [k for k in keep if k.name == "config.json" or k.name in extra_names]:
            shutil.copyfile(p, src_dir / p.name)

        zip_members = []
        for onnx_path in onnx_files:
            print("   %s" % onnx_path.name, flush=True)
            setting = settings.get(onnx_path.name, {"freeSpatial": args.free_spatial, "tileSizes": tiles})
            file_tiles = setting["tileSizes"]
            entry = dict(setting)
            prep["models"][onnx_path.name] = entry
            traced = onnx_path
            scratch = []
            try:
                if "source" in setting:
                    source = sources[setting["source"]]
                    entry["sourceSha256"] = sha256_file(source)
                    scratch.append(fresh_dir(work_root, "source-"))
                    traced = scratch[-1] / onnx_path.name
                    shutil.copyfile(source, traced)
                    print("      converting %s in its place" % setting["source"], flush=True)
                if setting["freeSpatial"]:
                    scratch.append(fresh_dir(work_root, "free-"))
                    freed = scratch[-1] / onnx_path.name
                    entry["freedSpatial"] = free_spatial(traced, freed)
                    traced = freed
                inputs = graph_inputs(traced)
            except Exception as exc:
                entry.update(status="failed", error="reading the ONNX graph: %s" % exc)
                for d in scratch:
                    shutil.rmtree(d, ignore_errors=True)
                continue
            work = fresh_dir(work_root, "pnnx-")
            try:
                print("      inputshape %s inputshape2 %s" % (
                    shape_arg(inputs, shapes_for(inputs, file_tiles[0])),
                    shape_arg(inputs, shapes_for(inputs, file_tiles[1], 3)) if has_dynamic_axes(inputs) else "-"),
                    flush=True)
                keep_dir = (args.keep_intermediates.resolve() / package / onnx_path.stem
                            if args.keep_intermediates else None)
                ok, info, files = run_pnnx(pnnx, traced, inputs, file_tiles, args.weights_fp16, args.timeout, work,
                                           keep_dir)
                entry.update(info)
                for f in files:
                    shutil.copyfile(f, ncnn_dir / f.name)
                entry["status"] = "ok" if ok else "failed"
                zip_members += [ncnn_dir / f.name for f in files]
            except Exception as exc:
                entry.update(status="failed", error="%s: %s" % (type(exc).__name__, exc))
            finally:
                shutil.rmtree(work, ignore_errors=True)
                for d in scratch:
                    shutil.rmtree(d, ignore_errors=True)
            print("      %s" % entry["status"], flush=True)

        if source_dir is not None:
            shutil.rmtree(source_dir, ignore_errors=True)
        if not zip_members:
            shutil.rmtree(ex_dir, ignore_errors=True)
            prep["status"] = "failed"
            continue
        for p in keep:
            shutil.copyfile(p, ncnn_dir / p.name)
            zip_members.append(ncnn_dir / p.name)
        shutil.rmtree(ex_dir, ignore_errors=True)
        write_zip(zip_path, package + ".ncnn", zip_members)
        prep["status"] = "ok" if all(m["status"] == "ok" for m in prep["models"].values()) else "partial"
        prep["zip"] = str(zip_path)
        prep["zipSha256"] = sha256_file(zip_path)
        prep["zipSize"] = zip_path.stat().st_size

        if not args.fragment_out:
            continue
        for e in members:
            stems = [Path(f).stem for f in e["files"] if f.endswith(".onnx")]
            converted = [prep["models"].get(s + ".onnx", {}).get("status") == "ok" for s in stems]
            if not converted or not all(converted):
                continue
            fragment.append({
                "id": e["id"] + "-ncnn",
                "sourceId": e["id"],
                "task": e["task"],
                "name": e["name"],
                "package": package + ".ncnn",
                "files": [s + ".ncnn." + ext for s in stems for ext in ("param", "bin")]
                         + sorted(n for n in extra_names if n != "config.json" and any(k.name == n for k in keep)),
                "url": "%s/%s.ncnn.dtmodel" % (args.release_base_url, package),
                "sha256": prep["zipSha256"],
                "size": prep["zipSize"],
                "default": e.get("default", False),
                "weightsLicence": e.get("weightsLicence"),
                "trainingDataLicence": e.get("trainingDataLicence"),
                "osaid": e.get("osaid"),
                "cardUrl": e.get("cardUrl"),
            })

    out.mkdir(parents=True, exist_ok=True)
    (out / "convert-report.json").write_text(json.dumps(report, indent=2) + "\n")
    if args.fragment_out:
        args.fragment_out.parent.mkdir(parents=True, exist_ok=True)
        args.fragment_out.write_text(json.dumps({"models": fragment}, indent=2) + "\n")
    shutil.rmtree(work_root, ignore_errors=True)

    failed = [(p, n) for p, r in report["packages"].items() for n, m in r["models"].items() if m["status"] != "ok"]
    failed += [(p, "") for p, r in report["packages"].items()
               if r.get("status") == "download-failed" or (r.get("status") == "failed" and not r["models"])]
    print("%d package(s); %d failure(s)%s" % (len(packages), len(failed), "".join("\n  %s/%s" % f for f in failed)))
    print("report: %s" % (out / "convert-report.json"))


if __name__ == "__main__":
    main()
