#!/usr/bin/env python3
"""Re-export manifest, conversion check, end-point error, staging and the trade-off report for
flow-convert-bench-vm.sh (SEA-RAFT unrolled at fixed refinement counts).

usage: python3 -I stage-flow.py manifest --package <optical-flow-searaft-m.dtmodel> --manifest <ai_models.json>
                                         --out <dir> [--tile-sizes 256x192,384x256]
                                         [--ncnn-sources <optical-flow-searaft-m.ncnn-source.zip>]
       python3 -I stage-flow.py check-convert --report <convert-report.json> --file model_i2.onnx
       python3 -I stage-flow.py epe --onnx-dir <dir> --ncnn-dir <dir> --out <flow-epe.json>
                                    [--threads N] [--skip-vulkan]
       python3 -I stage-flow.py stage --out <dir> --release-base-url <url> [--reexport <dir>] [--export <dir>]
                                      [--export-repeat <dir>] [--convert <dir>] [--convert-repeat <dir>]
                                      [--convert-first <dir>] [--bench <dir>] [--epe <json>] [--steps <file>]
                                      [--onnx-only] [--export-repeat-sha256 <hex>]
       python3 -I stage-flow.py self-test

manifest copies the unrolled package to <out>/packages/ and writes <out>/reexport-manifest.json: the
source manifest's optical-flow-searaft-m entry in the flat re-export layout convert-ncnn-models.py and
bench-inference.py read, its files the package's model_i<K>.onnx in increasing K (the counts come from
config.json's attributes.model_i<K>.iterations), licence and card fields copied, plus
  "referenceFiles"  each file's reference: the published Loop package's .onnx fed iterations=K
  "ncnnConvert"     {"tileSizes": [trace, inputshape2]} when --tile-sizes is given, and
                    "sourcePackage" (the ncnn-source zip, copied to <out>/packages/ too) and
                    "files": {"model_i<K>.onnx": {"source": "model_i<K>.ncnn-source.onnx"}}, so that
                    convert-ncnn-models.py hands pnnx each variant's ncnn source while ORT and OpenVINO
                    run the packaged model_i<K>.onnx. --ncnn-sources defaults to the zip beside --package;
                    each variant must have its source in it.

check-convert prints one file's conversion result from a convert-report.json (status, pnnx exit and
signal, peak RSS, unsupported ops, and pnnx's log tail on failure, which names the op it died on) and
exits 1 unless it converted.

epe runs every packaged model_i<K>.onnx on ORT CPU and its converted model_i<K>.ncnn.param/.bin on ncnn Vulkan
with every fp16 option off, on the 1024x576 pair whose second image is the first shifted by (7, -4)
(export-flow-model.py's shifted_pair), and writes, per engine and K, the end-point error (the length
of the flow difference, in pixels at that size) against the largest K on the same engine over the
whole frame, and against the true shift inside a 32-pixel margin; and per K, ncnn against ORT.

stage reads
  <reexport>/reexport-manifest.json        manifest's output (default <out>/reexport)
  <export>/<package>.dtmodel               the unrolled export, and the same export from a second process
  <export-repeat>/<package>.dtmodel        (defaults <out>/export/unrolled and <out>/export/unrolled-repeat),
                                           each with its <package>.ncnn-source.zip
  <convert>/convert-report.json, src/, ncnn/, packages/   the conversion (default <out>/convert)
  <convert-repeat>/convert-report.json     the conversion again (default <out>/convert-repeat)
  <convert-first>/convert-report.json      the K=2-only conversion run first (optional)
  <bench>/bench-report.json                bench-inference.py with --reference-manifest (default <out>/bench)
  <epe>                                    epe's output (default <out>/flow-epe.json)
A variant (one K) passes when it converted, ncnn Vulkan fp32 is within the node tolerances of the Loop
model fed iterations=K on ORT CPU on every case checked against it, ORT and OpenVINO f32 on the
unrolled ONNX are too, and the bench ran it at the node's usual frame (NODE_FRAME, a 1920x1080 frame
at the default Max Inference Size). ncnn runs what pnnx made of the ncnn source; ORT and OpenVINO run,
and are timed on, the packaged model_i<K>.onnx. The package is staged when any variant passes, the
unrolled export and its ncnn sources were byte-identical from two processes, the manifest's packages
are the export's and the conversion rerun gave byte-identical files and zip; the fragment's entries
then list only the passing variants' files, in increasing K, and fp16 / fp16Storage hold only when
every listed variant passed ncnn-vk16 / ncnn-vk16s. Writes
<out>/staged/flow/ (both packages and the fragment), <out>/ncnn-reexport-flow-fragment.json,
<out>/stage-report.json and <out>/flow-bench-report.md in every case, naming what is missing.

stage --onnx-only stages the unrolled ONNX package alone, for a flow model shipped without an ncnn
package. A variant passes when ORT and OpenVINO f32 on the packaged model_i<K>.onnx are within the node
tolerances of the Loop model fed iterations=K on every case checked and the bench ran the node's frame;
the package is staged when any variant passes and the export was byte-identical from two processes.
ncnn results, the ncnn sources and the conversion are not read for the decision (the report still
tabulates whatever ncnn cells the bench has), no ncnn package is staged and the fragment holds the ONNX
entry only. The package is read from --export (the manifest's file:// url need not exist) and the second
process's package from --export-repeat, or only its sha256 from --export-repeat-sha256.

self-test builds a fake run in a temporary directory (K=2 failing ncnn Vulkan, K=4 and K=8 passing),
writes a manifest from a fake package, stages the run and checks the decisions, the fragment, the
staged files, the report table and the end-point error arithmetic.
"""

import argparse
import json
import re
import shutil
import sys
import tempfile
import time
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PACKAGE = "optical-flow-searaft-m"
FRAGMENT_NAME = "ncnn-reexport-flow-fragment.json"
STAGED_SUBDIR = "flow"
VARIANT = re.compile(r"^model_i(\d+)\.onnx$")
SOURCES_ZIP = PACKAGE + ".ncnn-source.zip"


def ncnn_source_name(name):
    return Path(name).stem + ".ncnn-source.onnx"
# OpticalFlowSpec's maxInferenceSize (1024) on a 1920x1080 frame, as width and height.
NODE_FRAME = (1024, 576)
SHIFT = (7, -4)
MARGIN = 32
NCNN_FP32 = "ncnn-vk32"
PARITY_ENGINES = ["ncnn-vk32", "ncnn-vk16s", "ncnn-vk16", "ncnn-cpu", "ov", "ov-f32", "ort"]
TIMED_ENGINES = ["ncnn-vk32", "ncnn-vk16s", "ncnn-vk16", "ov", "ov-f32", "ort", "ort-reference"]


def load(name, path):
    import importlib.util

    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


seg = load("stage_segmentation", HERE / "stage-segmentation.py")


def count_of(name):
    m = VARIANT.match(Path(name).name)
    return int(m.group(1)) if m else None


def package_variants(package_path):
    """[(K, file name)] of an unrolled package, in increasing K, checked against its config.json."""
    with zipfile.ZipFile(package_path) as z:
        names = {Path(i.filename).name: i.filename for i in z.infolist() if not i.is_dir()}
        if "config.json" not in names:
            raise RuntimeError("%s has no config.json" % package_path)
        attributes = json.loads(z.read(names["config.json"])).get("attributes", {})
    variants = []
    for key, value in attributes.items():
        if not isinstance(value, dict) or "iterations" not in value:
            continue
        name = key + ".onnx"
        if count_of(name) != int(value["iterations"]):
            raise RuntimeError("config.json gives %s %d iterations" % (key, value["iterations"]))
        if name not in names:
            raise RuntimeError("config.json names %s, which the package lacks" % name)
        variants.append((int(value["iterations"]), name))
    if not variants:
        raise RuntimeError("config.json lists no model_i<K> iterations")
    return sorted(variants)


def cmd_manifest(args):
    convert = load("convert_ncnn_models", HERE.parent / "convert-ncnn-models.py")
    source = json.loads(Path(args.manifest).read_text())
    entry = next((e for e in source["models"] if e["id"] == PACKAGE), None)
    if entry is None:
        sys.exit("%s is not in %s" % (PACKAGE, args.manifest))
    reference_files = [f for f in convert.flat_entry(entry)["files"] if f.endswith(".onnx")]
    if len(reference_files) != 1:
        sys.exit("the source entry lists %s, not one .onnx" % reference_files)
    variants = package_variants(args.package)
    out = Path(args.out).resolve()
    packages = out / "packages"
    packages.mkdir(parents=True, exist_ok=True)
    target = packages / (PACKAGE + ".dtmodel")
    shutil.copyfile(args.package, target)
    flat = {"id": entry["id"], "task": entry["task"], "name": entry["name"], "package": PACKAGE,
            "files": [name for _, name in variants], "url": target.as_uri(), "sha256": seg.sha256_file(target),
            "size": target.stat().st_size}
    for key, value in entry.items():
        if key not in flat and key != "packages":
            flat[key] = value
    flat["referenceFiles"] = {name: {"file": reference_files[0], "feeds": {"iterations": [k]}} for k, name in variants}
    convert_opts = {}
    if args.tile_sizes:
        sizes = [t.strip().lower() for t in args.tile_sizes.split(",")]
        if len(sizes) != 2:
            sys.exit("--tile-sizes takes two sizes")
        convert_opts["tileSizes"] = sizes
    sources_path = Path(args.ncnn_sources) if args.ncnn_sources else Path(args.package).parent / SOURCES_ZIP
    if not sources_path.is_file():
        sys.exit("no ncnn sources at %s" % sources_path)
    with zipfile.ZipFile(sources_path) as z:
        members = {Path(i.filename).name for i in z.infolist() if not i.is_dir()}
    missing = [ncnn_source_name(name) for _, name in variants if ncnn_source_name(name) not in members]
    if missing:
        sys.exit("%s lacks %s" % (sources_path, ", ".join(missing)))
    sources_target = packages / SOURCES_ZIP
    shutil.copyfile(sources_path, sources_target)
    convert_opts["sourcePackage"] = {"url": sources_target.as_uri(), "sha256": seg.sha256_file(sources_target),
                                     "size": sources_target.stat().st_size}
    convert_opts["files"] = {name: {"source": ncnn_source_name(name)} for _, name in variants}
    flat["ncnnConvert"] = convert_opts
    manifest = {"schema": 2, "source": source.get("source"), "models": [flat]}
    (out / "reexport-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print("reexport-manifest.json: %s, %s, %d bytes, sha256 %s; ncnn sources %d bytes, sha256 %s" % (
        flat["id"], ", ".join(flat["files"]), flat["size"], flat["sha256"], convert_opts["sourcePackage"]["size"],
        convert_opts["sourcePackage"]["sha256"]))
    return flat


def find_model(report, fname):
    for package, rep in (report or {}).get("packages", {}).items():
        if fname in rep.get("models", {}):
            return package, rep["models"][fname]
    return None, None


def cmd_check_convert(args):
    report = seg.read_json(args.report)
    if report is None:
        print("no conversion report at %s" % args.report)
        return 1
    package, m = find_model(report, args.file)
    if m is None:
        for package, rep in report.get("packages", {}).items():
            print("%s: %s %s" % (package, rep.get("status"), rep.get("error", "")))
        print("%s: not converted (no entry in the report)" % args.file)
        return 1
    print("%s/%s: %s, pnnx exit %s%s, peak RSS %s MiB" % (
        package, args.file, m.get("status"), m.get("pnnxExit"),
        " (%s)" % m["pnnxSignal"] if m.get("pnnxSignal") else "", m.get("pnnxPeakRssMiB")))
    print("inputshape %s inputshape2 %s" % (m.get("inputshape"), m.get("inputshape2")))
    if m.get("unsupportedOps"):
        print("ops pnnx left unmapped: %s" % ", ".join("%s x%d" % kv for kv in m["unsupportedOps"].items()))
    if m.get("error"):
        print("error: %s" % m["error"])
    if m.get("status") != "ok":
        print("pnnx log tail:")
        for line in m.get("logTail", []):
            print("  " + line)
        for line in m.get("dmesgTail", [])[-5:]:
            print("  dmesg: " + line)
        return 1
    return 0


def epe_stats(a, b, margin=0):
    """End-point error between two [2, H, W] flows: mean, median, 99th percentile and max."""
    import numpy as np

    if margin:
        a = a[:, margin:-margin, margin:-margin]
        b = b[:, margin:-margin, margin:-margin]
    err = np.hypot(a[0].astype(np.float64) - b[0], a[1].astype(np.float64) - b[1])
    return {"mean": float(err.mean()), "median": float(np.median(err)), "p99": float(np.percentile(err, 99)),
            "max": float(err.max())}


def shift_field(height, width, dx, dy):
    import numpy as np

    field = np.empty((2, height, width), np.float32)
    field[0] = dx
    field[1] = dy
    return field


def cmd_epe(args):
    import numpy as np

    bench = load("bench_inference", HERE.parent / "bench-inference.py")
    export = load("export_flow_model", HERE.parent / "export-flow-model.py")
    onnx_dir, ncnn_dir = Path(args.onnx_dir), Path(args.ncnn_dir)
    variants = sorted((count_of(p.name), p) for p in onnx_dir.glob("model_i*.onnx") if count_of(p.name))
    if not variants:
        sys.exit("no model_i<K>.onnx under %s" % onnx_dir)
    width, height = NODE_FRAME
    first, second = export.shifted_pair(width, height, *SHIFT)
    feeds = {"image1": first, "image2": second}
    truth = shift_field(height, width, *SHIFT)
    threads = args.threads or bench.physical_cores()
    result = {"pair": {"width": width, "height": height, "shift": list(SHIFT), "margin": MARGIN},
              "threads": threads, "referenceCount": variants[-1][0], "engines": {}, "crossEngine": {}}
    flows = {}
    engines = ["ort"] + ([] if args.skip_vulkan else [NCNN_FP32])
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)

    def save():
        out_path.write_text(json.dumps(result, indent=2) + "\n")

    for engine in engines:
        per = result["engines"].setdefault(engine, {})
        for k, onnx_path in variants:
            runner = None
            try:
                inputs, outputs = bench.graph_io(onnx_path)
                case = bench.Case("shifted %dx%d" % NODE_FRAME, feeds, (height, width))
                if engine == "ort":
                    runner = bench.ort_runner(onnx_path, threads, inputs, outputs, case)
                else:
                    runner = bench.ncnn_runner(ncnn_dir / ("model_i%d.ncnn.param" % k),
                                               ncnn_dir / ("model_i%d.ncnn.bin" % k), inputs, outputs, case, "vk32",
                                               threads)
                runner.call()
                t0 = time.perf_counter()
                flow = np.asarray(runner.call()[0], np.float32).reshape(2, height, width)
                ms = (time.perf_counter() - t0) * 1000.0
                if not np.isfinite(flow).all():
                    raise RuntimeError("%d non-finite flow values" % int(np.count_nonzero(~np.isfinite(flow))))
                flows[(engine, k)] = flow
                per[str(k)] = {"ms": round(ms, 1), "vsShift": epe_stats(flow, truth, MARGIN)}
                print("%s K=%d: %.0f ms, EPE against the shift %.3f px (mean)" % (
                    engine, k, ms, per[str(k)]["vsShift"]["mean"]), flush=True)
            except Exception as exc:
                per[str(k)] = {"error": "%s: %s" % (type(exc).__name__, str(exc)[:300])}
                print("%s K=%d: %s" % (engine, k, per[str(k)]["error"]), flush=True)
            finally:
                if runner is not None and runner.close:
                    runner.close()
            save()
        top = variants[-1][0]
        for k, _ in variants:
            if (engine, k) in flows and (engine, top) in flows:
                per[str(k)]["vsTop"] = epe_stats(flows[(engine, k)], flows[(engine, top)])
                print("%s K=%d against K=%d: mean EPE %.4f px, p99 %.4f" % (
                    engine, k, top, per[str(k)]["vsTop"]["mean"], per[str(k)]["vsTop"]["p99"]), flush=True)
        save()
    for k, _ in variants:
        if ("ort", k) in flows and (NCNN_FP32, k) in flows:
            result["crossEngine"][str(k)] = epe_stats(flows[(NCNN_FP32, k)], flows[("ort", k)])
    save()
    print("end-point error: %s" % out_path)
    failed = [(e, k) for e in engines for k, _ in variants if "error" in result["engines"][e][str(k)]]
    return 1 if failed else 0


def checked_sizes(cases):
    """The WIDTHxHEIGHT sizes of a file's cases checked against the reference, from their labels."""
    sizes = set()
    for label, res in (cases or {}).items():
        if res.get("reference", "ort") != "ort":
            continue
        m = re.search(r"(\d+)x(\d+)", label)
        if m:
            sizes.add((int(m.group(1)), int(m.group(2))))
    return sorted(sizes)


def frame_case(cases):
    """The seeded case at the node's frame, else any case at it."""
    want = "%dx%d" % NODE_FRAME
    labels = [lbl for lbl in (cases or {}) if want in lbl and "error" not in cases[lbl]]
    seeded = [lbl for lbl in labels if lbl.startswith("seeded")]
    return (seeded or labels or [None])[0]


def ms_at_frame(cases, engine):
    label = frame_case(cases)
    if label is None:
        return "-"
    r = cases[label]["engines"].get(engine)
    if r is None:
        return "-"
    if r.get("status") != "ok":
        return r.get("status", "-")
    return "%.0f" % r["msMedian"]


def file_size(path):
    return path.stat().st_size if path.is_file() else None


def mb(size):
    return "-" if size is None else "%.1f MB" % (size / 1e6)


def stage(args):
    bench = load("bench_inference", HERE.parent / "bench-inference.py")
    out = args.out
    reexport = args.reexport or out / "reexport"
    export_dir = args.export or out / "export" / "unrolled"
    export_repeat = args.export_repeat or out / "export" / "unrolled-repeat"
    convert_dir = args.convert or out / "convert"
    repeat_dir = args.convert_repeat or out / "convert-repeat"
    bench_dir = args.bench or out / "bench"
    epe_path = args.epe or out / "flow-epe.json"
    manifest = seg.read_json(reexport / "reexport-manifest.json") or {"models": []}
    convert_rep = seg.read_json(convert_dir / "convert-report.json")
    repeat_rep = seg.read_json(repeat_dir / "convert-report.json")
    first_rep = seg.read_json(args.convert_first / "convert-report.json") if args.convert_first else None
    bench_rep = seg.read_json(bench_dir / "bench-report.json")
    epe = seg.read_json(epe_path) or {}
    steps = []
    if args.steps and args.steps.is_file():
        steps = [line.split(None, 1) for line in args.steps.read_text().splitlines() if line.strip()]
    max_tol, mean_tol = bench.NODE_MAX_TOL, bench.NODE_MEAN_TOL
    if bench_rep and "parityFilter" in bench_rep:
        max_tol = bench_rep["parityFilter"]["maxTol"]
        mean_tol = bench_rep["parityFilter"]["meanTol"]

    entry = next((e for e in manifest["models"] if e["id"] == PACKAGE), None)
    package_why = []
    files = list((entry or {}).get("files", []))
    if entry is None:
        package_why.append("no %s entry in %s" % (PACKAGE, reexport / "reexport-manifest.json"))
    onnx_zip = export_dir / (PACKAGE + ".dtmodel")
    onnx_staged_src = Path(entry["url"][len("file://"):]) if entry and entry.get("url", "").startswith("file://") else None
    only = getattr(args, "onnx_only", False)
    if only and onnx_zip.is_file():
        onnx_staged_src = onnx_zip
    export_sha = seg.sha256_file(onnx_zip) if onnx_zip.is_file() else None
    repeat_sha = seg.sha256_file(export_repeat / (PACKAGE + ".dtmodel")) if (export_repeat / (PACKAGE + ".dtmodel")).is_file() else None
    if repeat_sha is None:
        repeat_sha = getattr(args, "export_repeat_sha256", None)
    export_identical = export_sha is not None and export_sha == repeat_sha
    if not export_identical:
        package_why.append("unrolled export not byte-identical from two processes (%s against %s)" % (export_sha, repeat_sha))
    sources_sha = seg.sha256_file(export_dir / SOURCES_ZIP) if (export_dir / SOURCES_ZIP).is_file() else None
    sources_repeat_sha = seg.sha256_file(export_repeat / SOURCES_ZIP) if (export_repeat / SOURCES_ZIP).is_file() else None
    if not only and (sources_sha is None or sources_sha != sources_repeat_sha):
        package_why.append("ncnn sources not byte-identical from two processes (%s against %s)" % (
            sources_sha, sources_repeat_sha))
    manifest_sources = ((entry or {}).get("ncnnConvert") or {}).get("sourcePackage", {}).get("sha256")
    if not only and entry is not None and sources_sha is not None and manifest_sources != sources_sha:
        package_why.append("the manifest's ncnn sources are not the export's (%s against %s)" % (
            manifest_sources, sources_sha))
    if onnx_staged_src is None or not onnx_staged_src.is_file():
        package_why.append("re-exported package missing at %s" % (entry or {}).get("url"))
    elif entry and seg.sha256_file(onnx_staged_src) != entry["sha256"]:
        package_why.append("re-exported package does not match the manifest's sha256")
    elif export_sha is not None and entry and export_sha != entry["sha256"]:
        package_why.append("the manifest's package is not the export's")
    same = seg.determinism(convert_rep, repeat_rep).get(PACKAGE, {})
    if not only and same.get("identical") is not True:
        package_why.append("conversion rerun not byte-identical (%s)" % {False: "differs", None: "not checked"}[same.get("identical")])
    pkg_conv = (convert_rep or {}).get("packages", {}).get(PACKAGE, {})
    ncnn_zip = convert_dir / "packages" / (PACKAGE + ".ncnn.dtmodel")
    if not only and not ncnn_zip.is_file():
        package_why.append("converted package missing at %s" % ncnn_zip)

    bench_files = (bench_rep or {}).get("models", {}).get(PACKAGE, {})
    variants = {}
    for fname in files:
        k = count_of(fname)
        stem = Path(fname).stem
        conv = pkg_conv.get("models", {}).get(fname, {})
        cases = bench_files.get(fname)
        why = []
        if only:
            pass
        elif conv.get("status") != "ok":
            why.append("conversion %s" % (conv.get("status") or "not run"))
        elif conv.get("source") != ncnn_source_name(fname):
            why.append("converted %s, not its ncnn source %s" % (conv.get("source") or fname, ncnn_source_name(fname)))
        verdict = bench.parity_verdict({fname: cases}, max_tol, mean_tol) if cases else {
            "kept": False, "why": "not benched", "fp16": False, "fp16Storage": False}
        if not verdict["kept"] and not only:
            why.append("ncnn parity: %s" % verdict["why"])
        onnx_why = seg.onnx_parity(bench, {fname: cases} if cases else None, max_tol, mean_tol)
        if onnx_why:
            why.append("unrolled ONNX: %s" % onnx_why)
        sizes = checked_sizes(cases)
        if NODE_FRAME not in sizes:
            why.append("bench did not run the node's %dx%d frame (ran %s)" % (
                NODE_FRAME + (", ".join("%dx%d" % s for s in sizes) or "nothing",)))
        variants[fname] = {
            "iterations": k, "passed": not why, "why": why, "verdict": verdict,
            "fp16": verdict["fp16"], "fp16Storage": verdict["fp16Storage"],
            "pnnxPeakRssMiB": conv.get("pnnxPeakRssMiB", conv.get("pnnxPeakRssAtMostMiB")),
            "conversion": {k2: conv.get(k2) for k2 in ("status", "pnnxExit", "pnnxSignal", "inputshape", "inputshape2",
                                                       "tileSizes", "unsupportedOps", "error", "source",
                                                       "sourceSha256")},
            "onnxBytes": file_size(convert_dir / "src" / PACKAGE / fname),
            "ncnnBinBytes": file_size(convert_dir / "ncnn" / PACKAGE / (stem + ".ncnn.bin")),
            "ncnnParamBytes": file_size(convert_dir / "ncnn" / PACKAGE / (stem + ".ncnn.param")),
            "benchSizes": [list(s) for s in sizes],
        }

    passing = [f for f in files if variants[f]["passed"]]
    kept = passing if not package_why else []
    staged_dir = out / "staged" / STAGED_SUBDIR
    shutil.rmtree(staged_dir, ignore_errors=True)
    staged_dir.mkdir(parents=True)
    staged = {}
    ncnn_entries, onnx_entries = [], []
    if kept:
        copies = [(onnx_staged_src, entry["sha256"])] if only else [
            (ncnn_zip, pkg_conv.get("zipSha256")), (onnx_staged_src, entry["sha256"])]
        bad = []
        for src, want in copies:
            shutil.copyfile(src, staged_dir / src.name)
            if seg.sha256_file(staged_dir / src.name) != want:
                bad.append(src.name)
        if bad:
            for src, _ in copies:
                (staged_dir / src.name).unlink(missing_ok=True)
            package_why.append("staged %s does not match the recorded sha256" % ", ".join(bad))
            kept = []
        else:
            staged = {src.name: {"sha256": want, "size": src.stat().st_size} for src, want in copies}
    base = args.release_base_url.rstrip("/")
    if kept and not only:
        ncnn = {"id": entry["id"] + "-ncnn", "sourceId": entry["id"], "task": entry["task"], "name": entry["name"],
                "package": PACKAGE + ".ncnn",
                "files": [Path(f).stem + ".ncnn." + ext for f in kept for ext in ("param", "bin")],
                "url": "%s/%s" % (base, ncnn_zip.name), "sha256": pkg_conv["zipSha256"], "size": pkg_conv["zipSize"]}
        for key in ("weightsLicence", "trainingDataLicence", "osaid", "cardUrl"):
            if key in entry:
                ncnn[key] = entry[key]
        ncnn["default"] = entry.get("default", False)
        ncnn["fp16"] = all(variants[f]["fp16"] for f in kept)
        ncnn["fp16Storage"] = all(variants[f]["fp16Storage"] for f in kept)
        ncnn_entries.append({k: ncnn[k] for k in seg.NCNN_KEYS if k in ncnn})
    if kept:
        oent = {k: v for k, v in entry.items() if k not in ("ncnnConvert", "referenceFiles")}
        oent["files"] = list(kept)
        oent["url"] = "%s/%s" % (base, onnx_staged_src.name)
        onnx_entries.append(oent)
    fragment = {"models": ncnn_entries + onnx_entries}
    text = json.dumps(fragment, indent=2) + "\n"
    (out / FRAGMENT_NAME).write_text(text)
    (staged_dir / FRAGMENT_NAME).write_text(text)

    first_file = files[0] if files else "model_i2.onnx"
    first_pkg, first_conv = find_model(first_rep, first_file)
    loop_bytes = None
    loop_manifest = seg.read_json(args.loop_manifest) if args.loop_manifest else None
    for e in (loop_manifest or {}).get("models", []):
        if e["id"] == PACKAGE:
            loop_bytes = e.get("packages", {}).get("onnx", e).get("size")
    summary = {"maxTol": max_tol, "meanTol": mean_tol, "nodeFrame": list(NODE_FRAME), "packageWhy": package_why,
               "kept": kept, "variants": variants, "staged": staged, "exportSha256": export_sha,
               "exportRepeatSha256": repeat_sha, "ncnnSourcesSha256": sources_sha,
               "ncnnSourcesRepeatSha256": sources_repeat_sha, "determinism": same, "firstConversion": first_conv,
               "ncnnZipBytes": pkg_conv.get("zipSize"), "onnxPackageBytes": (entry or {}).get("size"), "loopPackageBytes": loop_bytes,
               "onnxOnly": getattr(args, "onnx_only", False), "steps": {s[0]: (s[1] if len(s) > 1 else "") for s in steps}}
    (out / "stage-report.json").write_text(json.dumps(summary, indent=2) + "\n")
    write_markdown(bench, out, args, summary, bench_files, bench_dir, epe, convert_rep, fragment, steps, first_file)
    print("kept %s; fragment %s; report %s" % (", ".join(kept) or "nothing", out / FRAGMENT_NAME,
                                               out / "flow-bench-report.md"))
    return summary, fragment


def epe_text(epe, engine, k, key):
    r = epe.get("engines", {}).get(engine, {}).get(str(k))
    if r is None:
        return "-"
    if "error" in r:
        return "error"
    if key not in r:
        return "-"
    return "%.3f / %.3f" % (r[key]["mean"], r[key]["p99"])


def write_markdown(bench, out, args, summary, bench_files, bench_dir, epe, convert_rep, fragment, steps, first_file):
    variants = summary["variants"]
    top = epe.get("referenceCount", max([v["iterations"] for v in variants.values()] or [8]))
    L = ["# SEA-RAFT unrolled: conversion, parity, speed and quality", ""]
    host = out / "machine.txt"
    if host.is_file():
        L += ["## Machine", "", "```", host.read_text().rstrip(), "```", ""]
    if steps:
        L += ["## Steps", ""] + seg.md_table(["step", "exit"], [[s[0], s[1] if len(s) > 1 else ""] for s in steps]) + [""]

    first = summary.get("firstConversion")
    if first is not None and first.get("status") != "ok":
        L += ["## %s did not convert" % first_file, "",
              "pnnx exit %s%s, peak RSS %s MiB. Its log tail names the op it stopped on:" % (
                  first.get("pnnxExit"), " (%s)" % first["pnnxSignal"] if first.get("pnnxSignal") else "",
                  first.get("pnnxPeakRssMiB")), "", "```"] + first.get("logTail", []) + ["```", ""]
        if first.get("unsupportedOps"):
            L += ["Unmapped ops: %s" % ", ".join("%s x%d" % kv for kv in first["unsupportedOps"].items()), ""]

    L += ["## Decision", "",
          "A variant passes when ncnn Vulkan fp32, ORT and OpenVINO f32 on it are within max rel %g / mean rel %g "
          "(the node tests' tolerances) of the published Loop model fed iterations=K on ORT CPU, on every case "
          "the bench checked, including the node's %dx%d frame. ncnn runs the conversion of each variant's ncnn "
          "source (alternate correlation lookup, batch 1); ORT and OpenVINO run, and are timed on, the packaged "
          "model_i<K>.onnx (the standard lookup, batch H*W)." % ((summary["maxTol"], summary["meanTol"]) + NODE_FRAME), ""]
    if summary.get("onnxOnly"):
        L += ["ONNX only: no ncnn package is staged. ORT and OpenVINO f32 on the packaged model_i<K>.onnx decide; "
              "ncnn columns below are reported and do not gate.", ""]
    L += ["- Kept (listed in the fragment): %s" % (", ".join(summary["kept"]) or "none")]
    for why in summary["packageWhy"]:
        L.append("- Package: %s" % why)
    for f, v in variants.items():
        if v["why"]:
            L.append("- %s: %s" % (f, "; ".join(v["why"])))
    L.append("")

    L += ["## Size and conversion", "",
          "Loop model package (ORT today): %s. Unrolled ONNX package: %s. ncnn package: %s." % (
              mb(summary.get("loopPackageBytes")), mb(summary.get("onnxPackageBytes")), mb(summary.get("ncnnZipBytes"))), ""]
    rows = []
    for f, v in variants.items():
        rss = v.get("pnnxPeakRssMiB")
        rows.append([v["iterations"], v["conversion"].get("status") or "-",
                     "-" if rss is None else "%.1f GB" % (rss / 1024.0), mb(v["onnxBytes"]), mb(v["ncnnBinBytes"]),
                     mb(v["ncnnParamBytes"]), "%s / %s" % (v["conversion"].get("inputshape") or "-",
                                                           v["conversion"].get("inputshape2") or "-")])
    L += seg.md_table(["K", "pnnx", "pnnx peak RSS", ".onnx", ".ncnn.bin", ".ncnn.param", "trace / inputshape2"], rows) + [""]

    L += ["## Parity against the Loop model at iterations=K", "",
          "Worst max rel / mean rel over the cases checked (seeded and real crop at %dx%d)." % NODE_FRAME, ""]
    rows = [[v["iterations"]] + [seg.worst(bench, {f: bench_files[f]} if f in bench_files else None, e) for e in PARITY_ENGINES]
            + ["%s / %s" % (v["fp16"], v["fp16Storage"]), "pass" if v["passed"] else "FAIL"]
            for f, v in variants.items()]
    L += seg.md_table(["K"] + PARITY_ENGINES + ["fp16 / fp16Storage", "verdict"], rows) + [""]

    L += ["## Speed at %dx%d and quality" % NODE_FRAME, "",
          "Median ms of the seeded %dx%d case (ort-reference: the Loop model on ORT CPU fed iterations=K; ort: the "
          "unrolled model on ORT CPU). End-point error in pixels at %dx%d, mean / 99th percentile, on the pair "
          "shifted by (%d, %d): against K=%s on the same engine over the whole frame, and against the true shift "
          "inside a %d-pixel margin." % (NODE_FRAME + NODE_FRAME + SHIFT + (top, MARGIN)), ""]
    rows = []
    for f, v in variants.items():
        k = v["iterations"]
        cases = bench_files.get(f)
        cross = epe.get("crossEngine", {}).get(str(k))
        rows.append([k] + [ms_at_frame(cases, e) for e in TIMED_ENGINES]
                    + [epe_text(epe, "ort", k, "vsTop"), epe_text(epe, NCNN_FP32, k, "vsTop"),
                       epe_text(epe, "ort", k, "vsShift"), epe_text(epe, NCNN_FP32, k, "vsShift"),
                       "-" if cross is None else "%.4f / %.4f" % (cross["mean"], cross["p99"])])
    L += seg.md_table(["K"] + ["ms " + e for e in TIMED_ENGINES]
                      + ["EPE vs K=%s ORT" % top, "EPE vs K=%s ncnn-vk32" % top, "EPE vs shift ORT",
                         "EPE vs shift ncnn-vk32", "ncnn-vk32 vs ORT"], rows) + [""]

    if convert_rep:
        L += ["pnnx %s (binary sha256 %s), onnx %s, fp32 weights. Conversion rerun identical: %s." % (
            convert_rep.get("pnnx"), convert_rep.get("pnnxBinSha256"), convert_rep.get("onnx"),
            summary["determinism"].get("identical", "not checked")), ""]
    L += ["Unrolled export from two processes: %s (sha256 %s)." % (
        "identical" if summary["exportSha256"] and summary["exportSha256"] == summary["exportRepeatSha256"] else "NOT identical",
        summary["exportSha256"]), ""]

    L += ["## Staged", "", "Under staged/%s/ with %s; urls under %s." % (STAGED_SUBDIR, FRAGMENT_NAME, args.release_base_url), ""]
    L += seg.md_table(["file", "sha256", "size"], [[n, i["sha256"], i["size"]] for n, i in summary["staged"].items()]) + [""]
    L += ["Fragment entries: %s" % (", ".join("%s (%s)" % (e["id"], ", ".join(e["files"])) for e in fragment["models"]) or "none"), ""]

    bench_md = bench_dir / "bench-report.md"
    if bench_md.is_file():
        L += ["## Full bench table", "", bench_md.read_text().rstrip(), ""]
    (out / "flow-bench-report.md").write_text("\n".join(L) + "\n")


def fake_cell(max_rel, ms=10.0):
    return {"status": "ok", "maxRel": max_rel, "meanRel": max_rel / 10, "maxAbs": max_rel, "msMedian": ms}


def self_test():
    import numpy as np

    a = np.zeros((2, 4, 6), np.float32)
    b = a.copy()
    b[0] += 3.0
    b[1] += 4.0
    stats = epe_stats(a, b)
    assert stats["mean"] == 5.0 and stats["max"] == 5.0, stats
    b[:, 1:3, 1:5] = 0.0
    assert epe_stats(a, b, margin=1)["mean"] == 0.0
    truth = shift_field(4, 6, 7, -4)
    assert truth[0].min() == 7 and truth[1].max() == -4

    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        export_dir, repeat_dir = out / "export" / "unrolled", out / "export" / "unrolled-repeat"
        counts = [2, 4, 8]
        config = {"attributes": {"multiple_of": 8, **{"model_i%d" % k: {"iterations": k} for k in counts}}}
        for d in (export_dir, repeat_dir):
            d.mkdir(parents=True)
            with zipfile.ZipFile(d / (PACKAGE + ".dtmodel"), "w") as z:
                info = zipfile.ZipInfo(PACKAGE + "/config.json", (1980, 1, 1, 0, 0, 0))
                z.writestr(info, json.dumps(config))
                for k in counts:
                    z.writestr(zipfile.ZipInfo(PACKAGE + "/model_i%d.onnx" % k, (1980, 1, 1, 0, 0, 0)), b"k%d" % k)
            with zipfile.ZipFile(d / SOURCES_ZIP, "w") as z:
                for k in counts:
                    z.writestr(zipfile.ZipInfo(PACKAGE + "/model_i%d.ncnn-source.onnx" % k, (1980, 1, 1, 0, 0, 0)),
                               b"s%d" % k)
        source = {"schema": 3, "source": "test", "models": [
            {"id": PACKAGE, "task": "optical-flow", "name": "SEA-RAFT M", "default": True, "weightsLicence": "BSD-3-Clause",
             "trainingDataLicence": "mixed", "osaid": "Open Source AI", "cardUrl": "https://example.invalid/card",
             "packages": {"onnx": {"package": PACKAGE, "files": ["model.onnx"], "url": "https://example.invalid/x",
                                   "sha256": "0" * 64, "size": 74374782}}}]}
        (out / "source.json").write_text(json.dumps(source))
        flat = cmd_manifest(argparse.Namespace(package=export_dir / (PACKAGE + ".dtmodel"), manifest=out / "source.json",
                                               out=out / "reexport", tile_sizes="256x192,384x256", ncnn_sources=None))
        assert flat["files"] == ["model_i2.onnx", "model_i4.onnx", "model_i8.onnx"], flat["files"]
        assert flat["referenceFiles"]["model_i4.onnx"] == {"file": "model.onnx", "feeds": {"iterations": [4]}}
        staged_sources = out / "reexport" / "packages" / SOURCES_ZIP
        assert flat["ncnnConvert"] == {
            "tileSizes": ["256x192", "384x256"],
            "sourcePackage": {"url": staged_sources.as_uri(), "sha256": seg.sha256_file(export_dir / SOURCES_ZIP),
                              "size": staged_sources.stat().st_size},
            "files": {"model_i%d.onnx" % k: {"source": "model_i%d.ncnn-source.onnx" % k} for k in counts}}, flat
        assert "packages" not in flat
        convert = load("convert_ncnn_models", HERE.parent / "convert-ncnn-models.py")
        settings, _ = convert.file_settings([flat], False, [256, 512])
        assert settings["model_i8.onnx"]["source"] == "model_i8.ncnn-source.onnx", settings
        with zipfile.ZipFile(out / "short.zip", "w") as z:
            z.writestr(PACKAGE + "/model_i2.ncnn-source.onnx", b"s2")
        try:
            cmd_manifest(argparse.Namespace(package=export_dir / (PACKAGE + ".dtmodel"), manifest=out / "source.json",
                                            out=out / "reexport-short", tile_sizes=None, ncnn_sources=out / "short.zip"))
        except SystemExit as exc:
            assert "model_i4.ncnn-source.onnx" in str(exc), exc
        else:
            raise AssertionError("ncnn sources lacking variants were accepted")
        assert flat["weightsLicence"] == "BSD-3-Clause" and flat["default"] is True

        convert_dir = out / "convert"
        models = {}
        for k in counts:
            stem = "model_i%d" % k
            (convert_dir / "src" / PACKAGE).mkdir(parents=True, exist_ok=True)
            (convert_dir / "ncnn" / PACKAGE).mkdir(parents=True, exist_ok=True)
            (convert_dir / "src" / PACKAGE / (stem + ".onnx")).write_bytes(b"o" * (1000 * k))
            (convert_dir / "ncnn" / PACKAGE / (stem + ".ncnn.bin")).write_bytes(b"b" * (900 * k))
            (convert_dir / "ncnn" / PACKAGE / (stem + ".ncnn.param")).write_bytes(b"p" * 10)
            models[stem + ".onnx"] = {"status": "ok", "pnnxExit": 0, "pnnxPeakRssMiB": 1024.0 * k,
                                      "source": stem + ".ncnn-source.onnx",
                                      "paramSha256": "p%d" % k, "binSha256": "b%d" % k,
                                      "inputshape": "[1,3,192,256]f32,[1,3,192,256]f32"}
        ncnn_zip = convert_dir / "packages" / (PACKAGE + ".ncnn.dtmodel")
        ncnn_zip.parent.mkdir(parents=True)
        ncnn_zip.write_bytes(b"ncnn package")
        conv = {"pnnx": "x", "packages": {PACKAGE: {"status": "ok", "zipSha256": seg.sha256_file(ncnn_zip),
                                                    "zipSize": ncnn_zip.stat().st_size, "models": models}}}
        bench_models = {}
        for k in counts:
            vk32 = 5e-2 if k == 2 else 1e-4
            vk16 = 5e-2 if k == 8 else 1e-3
            cell = {"engines": {"ort": fake_cell(1e-6, 2000), "ov-f32": fake_cell(1e-5, 900), "ov": fake_cell(1e-3, 600),
                                "ncnn-vk32": fake_cell(vk32, 100 * k), "ncnn-vk16s": fake_cell(1e-3, 80 * k),
                                "ncnn-vk16": fake_cell(vk16, 60 * k), "ncnn-cpu": fake_cell(1e-4, 5000),
                                "ort-reference": {"status": "ok", "msMedian": 2100.0},
                                "ort-self": {"status": "ok", "maxAbs": 0.0}}, "ortSelfOf": "reference"}
            bench_models["model_i%d.onnx" % k] = {"seeded 1024x576": cell, "real crop 1024x576": cell}
        epe = {"referenceCount": 8, "engines": {e: {str(k): {"vsTop": {"mean": 0.1 * (8 - k), "p99": 1.0},
                                                            "vsShift": {"mean": 0.05, "p99": 0.2}} for k in counts}
                                                for e in ("ort", NCNN_FP32)},
               "crossEngine": {str(k): {"mean": 0.001, "p99": 0.01} for k in counts}}
        for path, doc in ((convert_dir / "convert-report.json", conv), (out / "convert-repeat" / "convert-report.json", conv),
                          (out / "bench" / "bench-report.json", {"models": {PACKAGE: bench_models}}),
                          (out / "flow-epe.json", epe)):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(doc))
        args = argparse.Namespace(out=out, reexport=None, export=None, export_repeat=None, convert=None, convert_repeat=None,
                                  convert_first=None, bench=None, epe=None, steps=None, loop_manifest=out / "source.json",
                                  release_base_url="https://example.invalid/rel/")
        summary, fragment = stage(args)
        assert summary["kept"] == ["model_i4.onnx", "model_i8.onnx"], summary
        assert not summary["variants"]["model_i2.onnx"]["passed"]
        assert "ncnn-vk32" in summary["variants"]["model_i2.onnx"]["why"][0], summary["variants"]["model_i2.onnx"]["why"]
        ncnn, onnx_entry = fragment["models"]
        assert ncnn["id"] == PACKAGE + "-ncnn" and ncnn["sourceId"] == PACKAGE
        assert ncnn["files"] == ["model_i4.ncnn.param", "model_i4.ncnn.bin", "model_i8.ncnn.param", "model_i8.ncnn.bin"]
        assert ncnn["url"] == "https://example.invalid/rel/%s.ncnn.dtmodel" % PACKAGE
        assert ncnn["fp16"] is False and ncnn["fp16Storage"] is True, ncnn
        assert list(ncnn) == [k for k in seg.NCNN_KEYS if k in ncnn]
        assert onnx_entry["files"] == ["model_i4.onnx", "model_i8.onnx"] and onnx_entry["url"].endswith("/%s.dtmodel" % PACKAGE)
        assert "referenceFiles" not in onnx_entry and "ncnnConvert" not in onnx_entry
        assert onnx_entry["sha256"] == seg.sha256_file(export_dir / (PACKAGE + ".dtmodel"))
        staged = sorted(p.name for p in (out / "staged" / STAGED_SUBDIR).iterdir())
        assert staged == sorted([PACKAGE + ".ncnn.dtmodel", PACKAGE + ".dtmodel", FRAGMENT_NAME]), staged
        report = (out / "flow-bench-report.md").read_text()
        assert "| 4 | ok | 4.0 GB | 0.0 MB |" in report, report
        assert "Loop model package (ORT today): 74.4 MB" in report, report
        assert "| 2 | 200 | 160 | 120 | 600 | 900 | 2000 | 2100 | 0.600 / 1.000 |" in report, report
        assert "timed on, the packaged model_i<K>.onnx" in report, report

        only_args = argparse.Namespace(**{**vars(args), "onnx_only": True, "convert": out / "absent",
                                          "convert_repeat": out / "absent", "export_repeat": out / "absent",
                                          "export_repeat_sha256": seg.sha256_file(export_dir / (PACKAGE + ".dtmodel"))})
        summary, fragment = stage(only_args)
        assert summary["kept"] == ["model_i2.onnx", "model_i4.onnx", "model_i8.onnx"], summary["kept"]
        assert [e["id"] for e in fragment["models"]] == [PACKAGE] and fragment["models"][0]["files"] == summary["kept"]
        assert sorted(p.name for p in (out / "staged" / STAGED_SUBDIR).iterdir()) == sorted([PACKAGE + ".dtmodel", FRAGMENT_NAME])
        assert "ONNX only" in (out / "flow-bench-report.md").read_text()
        only_args.export_repeat_sha256 = "0" * 64
        summary, fragment = stage(only_args)
        assert not summary["kept"] and not fragment["models"]

        models["model_i4.onnx"].pop("source")
        (convert_dir / "convert-report.json").write_text(json.dumps(conv))
        summary, _ = stage(args)
        assert summary["kept"] == ["model_i8.onnx"], summary["kept"]
        assert "not its ncnn source" in summary["variants"]["model_i4.onnx"]["why"][0], summary["variants"]
        models["model_i4.onnx"]["source"] = "model_i4.ncnn-source.onnx"
        (convert_dir / "convert-report.json").write_text(json.dumps(conv))

        sources_bytes = (repeat_dir / SOURCES_ZIP).read_bytes()
        (repeat_dir / SOURCES_ZIP).write_bytes(b"other")
        summary, fragment = stage(args)
        assert not summary["kept"] and any("ncnn sources not byte-identical" in w for w in summary["packageWhy"])
        (repeat_dir / SOURCES_ZIP).write_bytes(sources_bytes)

        (repeat_dir / (PACKAGE + ".dtmodel")).write_bytes(b"other")
        summary, fragment = stage(args)
        assert not summary["kept"] and not fragment["models"], summary["kept"]
        assert any("two processes" in w for w in summary["packageWhy"]), summary["packageWhy"]

        failed = {"packages": {PACKAGE: {"status": "failed", "models": {"model_i2.onnx": {
            "status": "failed", "pnnxExit": -11, "pnnxSignal": "SIGSEGV", "pnnxPeakRssMiB": 3000.0,
            "logTail": ["############# pass_level2", "Segmentation fault in op GridSample"]}}}}}
        (out / "first" / "convert-report.json").parent.mkdir(parents=True)
        (out / "first" / "convert-report.json").write_text(json.dumps(failed))
        assert cmd_check_convert(argparse.Namespace(report=out / "first" / "convert-report.json", file="model_i2.onnx")) == 1
        assert cmd_check_convert(argparse.Namespace(report=convert_dir / "convert-report.json", file="model_i4.onnx")) == 0
        args.convert_first = out / "first"
        stage(args)
        assert "Segmentation fault in op GridSample" in (out / "flow-bench-report.md").read_text()
    print("self-test passed")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    man = sub.add_parser("manifest")
    man.add_argument("--package", type=Path, required=True)
    man.add_argument("--ncnn-sources", type=Path,
                     help="the export's %s; default the one beside --package" % SOURCES_ZIP)
    man.add_argument("--manifest", type=Path, required=True)
    man.add_argument("--out", type=Path, required=True)
    man.add_argument("--tile-sizes", help="trace and inputshape2 sizes for pnnx, each an edge or WIDTHxHEIGHT")
    chk = sub.add_parser("check-convert")
    chk.add_argument("--report", type=Path, required=True)
    chk.add_argument("--file", required=True)
    ep = sub.add_parser("epe")
    ep.add_argument("--onnx-dir", type=Path, required=True)
    ep.add_argument("--ncnn-dir", type=Path, required=True)
    ep.add_argument("--out", type=Path, required=True)
    ep.add_argument("--threads", type=int, default=0, help="default: physical cores available")
    ep.add_argument("--skip-vulkan", action="store_true")
    st = sub.add_parser("stage")
    st.add_argument("--out", type=Path, required=True)
    st.add_argument("--release-base-url", required=True)
    st.add_argument("--reexport", type=Path)
    st.add_argument("--export", type=Path, help="the unrolled export's folder; default <out>/export/unrolled")
    st.add_argument("--export-repeat", type=Path, help="the second export's folder; default <out>/export/unrolled-repeat")
    st.add_argument("--convert", type=Path)
    st.add_argument("--convert-repeat", type=Path)
    st.add_argument("--convert-first", type=Path, help="the K=2-only conversion's --out")
    st.add_argument("--bench", type=Path)
    st.add_argument("--epe", type=Path)
    st.add_argument("--loop-manifest", type=Path, help="manifest holding the Loop model's package size, for the report")
    st.add_argument("--onnx-only", action="store_true", help="stage the unrolled ONNX package only; ncnn does not gate")
    st.add_argument("--export-repeat-sha256", help="sha256 of the second process's package when it is not on disk")
    st.add_argument("--steps", type=Path, help="lines of '<step> <exit status>' from the driver script")
    sub.add_parser("self-test")
    args = ap.parse_args()
    if args.cmd == "manifest":
        cmd_manifest(args)
    elif args.cmd == "check-convert":
        sys.exit(cmd_check_convert(args))
    elif args.cmd == "epe":
        sys.exit(cmd_epe(args))
    elif args.cmd == "stage":
        stage(args)
    else:
        self_test()


if __name__ == "__main__":
    main()
