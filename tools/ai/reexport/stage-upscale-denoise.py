#!/usr/bin/env python3
"""Reference unpacking, staging and the combined report for upscale-denoise-vm.sh.

usage: python3 -I stage-upscale-denoise.py reference --manifest <ai_models.json> --models <id>,...
                                                     --dest <dir> [--cache-dir <dir>]
       python3 -I stage-upscale-denoise.py stage --out <dir> --release-base-url <url> [--reexport <dir>]
                                                 [--reexport-repeat <dir>] [--convert <dir>] [--convert-repeat <dir>]
                                                 [--bench <dir>]
                                                 [--models <id>,...] [--steps <file>]
       python3 -I stage-upscale-denoise.py self-test

reference: stage-segmentation.py's: each model's original package, sha256- and size-checked, unpacked
to <dest>/<package>/ (its .onnx files and config.json) for bench-inference.py --reference-src.

stage reads
  <reexport>/reexport-manifest.json, package-report.json  reexport-upscale.py package (default <out>/reexport)
  <reexport-repeat>/package-report.json                    the package command again in a second process
                                                           (default <out>/reexport-repeat)
  <convert>/convert-report.json, src/, packages/           convert-ncnn-models.py on that manifest
                                                           (default <out>/convert)
  <convert-repeat>/convert-report.json                     the same conversion again (default <out>/convert-repeat)
  <bench>/bench-report.json, ncnn-manifest-fragment.parity-ok.json
                                                           bench-inference.py (default <out>/bench)
A model is kept when
  - the bench's parity filter kept its ncnn entry (ncnn-vk32 within the node tolerances on every case
    checked against the original package on ORT CPU; fp16 and fp16Storage as the filter set them),
  - ORT CPU and OpenVINO f32 (the precision the engine's OpenVINO backend asks for) on the re-exported
    ONNX are within the same tolerances of the original on every such case,
  - the bench checked it at the tile the upscale and denoise nodes cut for it: the first of
    config.json's input_sizes for the file (NODE_DEFAULT_TILE without one) is among those cases' sizes,
  - its ncnn entry lists <stem>.ncnn.param and <stem>.ncnn.bin for the source entry's .onnx files, in
    that order,
  - its re-export package came out byte-identical when written twice in one process, and, when
    <reexport-repeat>/package-report.json exists, with the same sha256 from a second process (a missing
    repeat report is noted, not a reason to drop),
  - the conversion rerun gave byte-identical files and zip.
A package (the .ncnn.dtmodel and the re-exported .dtmodel) is staged under <out>/staged/upscale-denoise/
when any of its models is kept; the files of a dropped model stay in it, and the report says so.
Writes <out>/ncnn-reexport-upscale-denoise-fragment.json (a copy goes beside the staged packages): the
kept ncnn entries in the layout of tools/ai/ncnn-manifest-fragment.json, then their re-exported ONNX
entries in the re-export manifest's flat layout without ncnnConvert, all with urls under
--release-base-url. Writes <out>/bench-report.md and <out>/stage-report.json in every case, naming
what is missing.

self-test builds a fake run (one package kept with a sibling dropped by the parity filter, one
dropped for a conversion rerun that differs and a tile the bench did not run) in a temporary
directory, stages it and checks the decisions, the fragment and the staged files.
"""

import argparse
import importlib.util
import json
import re
import shutil
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FRAGMENT_NAME = "ncnn-reexport-upscale-denoise-fragment.json"
STAGED_SUBDIR = "upscale-denoise"
# NeuralUpscale's and NeuralDenoise's kDefaultTile, used when config.json gives no input size.
NODE_DEFAULT_TILE = 512


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


seg = load("stage_segmentation", HERE / "stage-segmentation.py")


def node_tile(config, stem):
    """The tile edge the nodes use for a model file: its own input_sizes, else the package's."""
    attrs = (config or {}).get("attributes", {})
    own = attrs.get(stem) if isinstance(attrs.get(stem), dict) else {}
    sizes = own.get("input_sizes") or attrs.get("input_sizes")
    return int(sizes[0]) if sizes else NODE_DEFAULT_TILE


def checked_sizes(cases):
    """The square sizes of a file's cases checked against ORT, from their labels ("seeded 512x512")."""
    sizes = set()
    for label, res in (cases or {}).items():
        if res.get("reference", "ort") != "ort":
            continue
        m = re.search(r"(\d+)x(\d+)", label)
        if m:
            sizes.add((int(m.group(1)), int(m.group(2))))
    return sorted(sizes)


def tile_failure(convert_dir, package, onnx_files, files):
    """Why the bench did not run a model at the nodes' tile, or None; also {file: (tile, sizes)}."""
    config = seg.read_json(convert_dir / "src" / package / "config.json")
    seen = {}
    if config is None:
        return "no config.json under %s" % (convert_dir / "src" / package), seen
    for fname in onnx_files:
        tile = node_tile(config, Path(fname).stem)
        sizes = checked_sizes((files or {}).get(fname))
        seen[fname] = {"nodeTile": tile, "benchSizes": [list(s) for s in sizes]}
        if (tile, tile) not in sizes:
            return "%s: the nodes cut %dx%d tiles, the bench checked %s" % (
                fname, tile, tile, ", ".join("%dx%d" % s for s in sizes) or "no size"), seen
    return None, seen


def conversion_settings(convert_rep, package):
    out = {}
    for name, m in ((convert_rep or {}).get("packages", {}).get(package, {}).get("models", {})).items():
        out[name] = {k: m.get(k) for k in ("freeSpatial", "tileSizes", "inputshape", "inputshape2", "pnnxPeakRssMiB",
                                                                  "pnnxPeakRssAtMostMiB")}
    return out


def peak_text(c):
    if c.get("pnnxPeakRssMiB") is not None:
        return ", pnnx %.0f MiB" % c["pnnxPeakRssMiB"]
    if c.get("pnnxPeakRssAtMostMiB") is not None:
        return ", pnnx at most %.0f MiB" % c["pnnxPeakRssAtMostMiB"]
    return ""


def stage(args):
    bench = seg.load("bench_inference", HERE.parent / "bench-inference.py")
    out = args.out
    reexport = args.reexport or out / "reexport"
    convert_dir = args.convert or out / "convert"
    repeat_dir = args.convert_repeat or out / "convert-repeat"
    package_repeat = seg.read_json((args.reexport_repeat or out / "reexport-repeat") / "package-report.json")
    bench_dir = args.bench or out / "bench"
    manifest = seg.read_json(reexport / "reexport-manifest.json") or {"models": []}
    pkg_rep = seg.read_json(reexport / "package-report.json") or {"packages": {}}
    convert_rep = seg.read_json(convert_dir / "convert-report.json")
    repeat_rep = seg.read_json(repeat_dir / "convert-report.json")
    bench_rep = seg.read_json(bench_dir / "bench-report.json")
    parity_ok = seg.read_json(bench_dir / "ncnn-manifest-fragment.parity-ok.json") or {"models": []}
    steps = []
    if args.steps and args.steps.is_file():
        steps = [line.split(None, 1) for line in args.steps.read_text().splitlines() if line.strip()]

    max_tol, mean_tol = bench.NODE_MAX_TOL, bench.NODE_MEAN_TOL
    if bench_rep and "parityFilter" in bench_rep:
        max_tol = bench_rep["parityFilter"]["maxTol"]
        mean_tol = bench_rep["parityFilter"]["meanTol"]
    verdicts = (bench_rep or {}).get("parityFilter", {}).get("models", {})
    ncnn_kept = {e["sourceId"]: e for e in parity_ok["models"]}
    same = seg.determinism(convert_rep, repeat_rep)

    wanted = {m for m in (args.models or "").split(",") if m}
    entries = [e for e in manifest["models"] if not wanted or e["id"] in wanted]
    decisions = {}
    for entry in entries:
        mid, package = entry["id"], entry["package"]
        onnx_files = [f for f in entry.get("files", []) if f.endswith(".onnx")]
        why = []
        files = (bench_rep or {}).get("models", {}).get(mid)
        ncnn = ncnn_kept.get(mid)
        if ncnn is None:
            why.append("ncnn parity filter: %s" % verdicts.get(mid + "-ncnn", {}).get(
                "why", "no verdict (bench or conversion missing)"))
        else:
            want = [Path(f).stem + ".ncnn." + ext for f in onnx_files for ext in ("param", "bin")]
            got = [f for f in ncnn.get("files", []) if f.endswith((".param", ".bin"))]
            if got != want:
                why.append("ncnn entry lists %s, not %s" % (got, want))
        onnx_why = seg.onnx_parity(bench, files, max_tol, mean_tol)
        if onnx_why:
            why.append("re-exported ONNX: %s" % onnx_why)
        tile_why, tiles = tile_failure(convert_dir, package, onnx_files, files)
        if tile_why:
            why.append("bench size: %s" % tile_why)
        reexported = pkg_rep.get("packages", {}).get(package)
        if not reexported or not reexported.get("ok"):
            why.append("re-export package failed: %s" % "; ".join((reexported or {}).get("failures", ["no result"])))
        elif reexported.get("repeatIdentical") is not True:
            why.append("re-export package not byte-identical when written twice in one process")
        notes = []
        if reexported and reexported.get("ok"):
            if package_repeat is None:
                notes.append("re-export package not compared across processes")
            else:
                again = package_repeat.get("packages", {}).get(package, {}).get("sha256")
                if again is None:
                    notes.append("re-export package not compared across processes (no repeat result)")
                elif again != reexported.get("sha256"):
                    why.append("re-export package differs between two processes")
        onnx_src = Path(entry["url"][len("file://"):]) if entry.get("url", "").startswith("file://") else None
        ncnn_zip = convert_dir / "packages" / (package + ".ncnn.dtmodel")
        if onnx_src is None or not onnx_src.is_file():
            why.append("re-exported package missing at %s" % entry.get("url"))
        if not ncnn_zip.is_file():
            why.append("converted package missing at %s" % ncnn_zip)
        identical = same.get(package, {}).get("identical")
        if identical is not True:
            why.append("conversion rerun not byte-identical (%s)" % {False: "differs", None: "not checked"}[identical])
        kept = not why
        why += notes
        decisions[mid] = {"kept": kept, "why": why, "package": package, "deterministic": identical,
                          "tiles": tiles, "conversion": conversion_settings(convert_rep, package),
                          "fp16": (ncnn or {}).get("fp16", False), "fp16Storage": (ncnn or {}).get("fp16Storage", False),
                          "_ncnn": ncnn, "_onnxSrc": onnx_src, "_ncnnZip": ncnn_zip, "_entry": entry}

    staged_dir = out / "staged" / STAGED_SUBDIR
    shutil.rmtree(staged_dir, ignore_errors=True)
    staged_dir.mkdir(parents=True)
    packages = {}
    for mid, d in decisions.items():
        packages.setdefault(d["package"], []).append(mid)
    staged = {}
    for package, mids in packages.items():
        kept = [m for m in mids if decisions[m]["kept"]]
        if not kept:
            continue
        first = decisions[kept[0]]
        copies = [(first["_ncnnZip"], first["_ncnn"]["sha256"]), (first["_onnxSrc"], first["_entry"]["sha256"])]
        bad = []
        for src, want in copies:
            shutil.copyfile(src, staged_dir / src.name)
            if seg.sha256_file(staged_dir / src.name) != want:
                bad.append(src.name)
        if bad:
            for src, _ in copies:
                (staged_dir / src.name).unlink(missing_ok=True)
            for m in kept:
                decisions[m]["kept"] = False
                decisions[m]["why"].append("staged %s does not match the recorded sha256" % ", ".join(bad))
            continue
        staged[package] = {src.name: {"sha256": want, "size": src.stat().st_size} for src, want in copies}
        dropped = [m for m in mids if m not in kept]
        for m in kept:
            decisions[m]["staged"] = staged[package]
            if dropped:
                decisions[m]["why"].append("package also carries the files of dropped %s" % ", ".join(dropped))

    base = args.release_base_url.rstrip("/")
    ncnn_entries, onnx_entries = [], []
    for mid, d in decisions.items():
        if not d["kept"]:
            continue
        nent = {k: d["_ncnn"][k] for k in seg.NCNN_KEYS if k in d["_ncnn"]}
        nent["url"] = "%s/%s" % (base, d["_ncnnZip"].name)
        ncnn_entries.append(nent)
        oent = {k: v for k, v in d["_entry"].items() if k != "ncnnConvert"}
        oent["url"] = "%s/%s" % (base, d["_onnxSrc"].name)
        onnx_entries.append(oent)
    for d in decisions.values():
        for key in [k for k in d if k.startswith("_")]:
            del d[key]

    fragment = {"models": ncnn_entries + onnx_entries}
    text = json.dumps(fragment, indent=2) + "\n"
    (out / FRAGMENT_NAME).write_text(text)
    (staged_dir / FRAGMENT_NAME).write_text(text)
    summary = {"maxTol": max_tol, "meanTol": mean_tol, "models": decisions, "determinism": same,
               "reexportPackages": pkg_rep.get("packages", {}), "staged": staged,
               "steps": {s[0]: (s[1] if len(s) > 1 else "") for s in steps}}
    (out / "stage-report.json").write_text(json.dumps(summary, indent=2) + "\n")
    write_markdown(bench, out, args, bench_rep, bench_dir, convert_rep, pkg_rep, same, decisions, staged, steps,
                   max_tol, mean_tol, fragment)
    print("kept %d of %d; fragment %s; report %s" % (len(ncnn_entries), len(decisions), out / FRAGMENT_NAME,
                                                     out / "bench-report.md"))
    return decisions, fragment


def write_markdown(bench, out, args, bench_rep, bench_dir, convert_rep, pkg_rep, same, decisions, staged, steps,
                   max_tol, mean_tol, fragment):
    L = ["# Upscale and denoise re-exports: conversion, parity and staging", ""]
    host = out / "machine.txt"
    if host.is_file():
        L += ["## Machine", "", "```", host.read_text().rstrip(), "```", ""]
    if steps:
        L += ["## Steps", ""] + seg.md_table(["step", "exit"], [[s[0], s[1] if len(s) > 1 else ""] for s in steps]) + [""]

    L += ["## Decision", "",
          "Tolerances: max rel %g, mean rel %g (the node tests' NODE_MAX_TOL / NODE_MEAN_TOL), for ncnn Vulkan fp32, "
          "ORT and OpenVINO f32 on the re-export against the original package on ORT CPU. The nodes' tile is "
          "config.json's first input size." % (max_tol, mean_tol), ""]
    rows = []
    for mid, d in decisions.items():
        tiles = "; ".join("%s %d, bench %s" % (f, t["nodeTile"], ", ".join("%dx%d" % tuple(s) for s in t["benchSizes"]) or "-")
                          for f, t in d["tiles"].items()) or "-"
        conv = "; ".join("%s %s%s" % (f, "free spatial, traced %s" % c["inputshape"] if c.get("freeSpatial") else "fixed",
                                      peak_text(c))
                         for f, c in d["conversion"].items() if f in d["tiles"]) or "-"
        rows.append([mid, "kept" if d["kept"] else "dropped", "%s / %s" % (d["fp16"], d["fp16Storage"]), tiles, conv,
                     {True: "yes", False: "NO", None: "not checked"}[d["deterministic"]], "; ".join(d["why"]) or "-"])
    L += seg.md_table(["model", "decision", "fp16 / fp16Storage", "node tile, bench sizes", "conversion",
                       "conversion byte-identical on rerun", "why dropped or noted"], rows) + [""]

    if bench_rep:
        L += ["## Parity summary", "",
              "Worst max rel / mean rel error over each model's ORT-checked cases (seeded and real crop at the "
              "model's size), against the original package on ORT CPU.", ""]
        rows = [[mid] + [seg.worst(bench, files, e) for e in seg.ENGINE_SUMMARY]
                for mid, files in bench_rep.get("models", {}).items()]
        L += seg.md_table(["model"] + seg.ENGINE_SUMMARY, rows) + [""]
        verdicts = bench_rep.get("parityFilter", {}).get("models", {})
        if verdicts:
            L += ["Parity filter (ncnn):", ""]
            L += ["- %s: %s, fp16 %s, fp16Storage %s. %s" % (k, "keep" if v["kept"] else "drop", v.get("fp16"),
                                                            v.get("fp16Storage"), v.get("why", ""))
                  for k, v in verdicts.items()]
            L.append("")

    L += ["## Re-exported ONNX packages", ""]
    rows = []
    for package, p in pkg_rep.get("packages", {}).items():
        rows.append([package, p.get("ok"), p.get("repeatIdentical"), p.get("sha256"), p.get("size"),
                     ", ".join(p.get("unchangedFiles", [])) or "-", "; ".join(p.get("failures", [])) or "-"])
    L += seg.md_table(["package", "ok", "identical on in-process repeat", "sha256", "size", "unchanged files", "failures"], rows) + [""]

    if convert_rep:
        L += ["## Conversion", "", "pnnx %s (binary sha256 %s), onnx %s, fp32 weights." % (
            convert_rep.get("pnnx"), convert_rep.get("pnnxBinSha256"), convert_rep.get("onnx")), ""]
        rows = []
        for package, rep in convert_rep.get("packages", {}).items():
            for name, m in rep.get("models", {}).items():
                detail = m.get("error") or (", ".join("%s x%d" % kv for kv in m.get("unsupportedOps", {}).items())) or ""
                rss = m.get("pnnxPeakRssMiB", m.get("pnnxPeakRssAtMostMiB"))
                rows.append([package, name, m.get("status"), m.get("pnnxExit", ""),
                             "free %s" % m.get("tileSizes") if m.get("freeSpatial") else "fixed",
                             m.get("inputshape", ""), m.get("inputshape2", "") or "-", "" if rss is None else "%.0f" % rss,
                             m.get("paramSha256", "")[:16], m.get("binSha256", "")[:16],
                             same.get(package, {}).get("files", {}).get(name, "not checked"), detail])
            rows.append([package, "(package)", rep.get("status"), "", "", "", "", "", "", "",
                         same.get(package, {}).get("identical", "not checked"),
                         "zip %s, %s bytes" % (rep.get("zipSha256", "-"), rep.get("zipSize", "-"))])
        L += seg.md_table(["package", "file", "status", "pnnx exit", "spatial", "inputshape", "inputshape2",
                           "peak pnnx RSS MiB", "param sha256", "bin sha256", "identical on rerun", "detail"], rows) + [""]

    L += ["## Staged", "", "Under staged/%s/ with %s; urls under %s." % (STAGED_SUBDIR, FRAGMENT_NAME, args.release_base_url), ""]
    L += seg.md_table(["file", "sha256", "size"], [[n, i["sha256"], i["size"]] for s in staged.values() for n, i in s.items()]) + [""]
    L += ["Fragment entries: %s" % (", ".join(e["id"] for e in fragment["models"]) or "none"), ""]

    bench_md = bench_dir / "bench-report.md"
    if bench_md.is_file():
        L += ["## Full bench table", "", bench_md.read_text().rstrip(), ""]
    (out / "bench-report.md").write_text("\n".join(L) + "\n")


def fake_cell(max_rel):
    return {"status": "ok", "maxRel": max_rel, "meanRel": max_rel / 10, "maxAbs": max_rel}


def self_test():
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        reexport, convert_dir, repeat_dir, bench_dir = (out / n for n in ("reexport", "convert", "convert-repeat", "bench"))
        packages = {"up": {"up-x2": "model_x2.onnx", "up-x4": "model_x4.onnx"}, "dn": {"dn": "model.onnx"}}
        configs = {"up": {"attributes": {"model_x2": {"input_sizes": [512]}, "model_x4": {"input_sizes": [256]}}},
                   "dn": {"attributes": {"input_sizes": [768]}}}
        bench_sizes = {"up-x2": 512, "up-x4": 256, "dn": 512}
        models, pkg_rep, conv, repeat, bench_models, kept, verdicts = [], {}, {}, {}, {}, [], {}
        for package, ids in packages.items():
            (reexport / "packages").mkdir(parents=True, exist_ok=True)
            onnx_zip = reexport / "packages" / (package + ".dtmodel")
            onnx_zip.write_bytes(b"onnx " + package.encode())
            ncnn_zip = convert_dir / "packages" / (package + ".ncnn.dtmodel")
            ncnn_zip.parent.mkdir(parents=True, exist_ok=True)
            ncnn_zip.write_bytes(b"ncnn " + package.encode())
            (convert_dir / "src" / package).mkdir(parents=True)
            (convert_dir / "src" / package / "config.json").write_text(json.dumps(configs[package]))
            pkg_rep[package] = {"ok": True, "repeatIdentical": True, "sha256": seg.sha256_file(onnx_zip),
                                "size": onnx_zip.stat().st_size, "unchangedFiles": [], "failures": []}
            files = {f: {"paramSha256": "p" + f, "binSha256": "b" + f, "freeSpatial": f == "model_x2.onnx",
                         "tileSizes": [64, 128], "inputshape": "[1,3,64,64]f32",
                         **({"pnnxPeakRssAtMostMiB": 2048.0} if f == "model_x2.onnx" else {})} for f in ids.values()}
            conv[package] = {"status": "ok", "zipSha256": seg.sha256_file(ncnn_zip), "models": files}
            repeat[package] = {"status": "ok", "zipSha256": "other" if package == "dn" else seg.sha256_file(ncnn_zip),
                               "models": files}
            for mid, fname in ids.items():
                models.append({"id": mid, "task": "t", "name": mid, "package": package, "files": [fname],
                               "url": onnx_zip.as_uri(), "sha256": seg.sha256_file(onnx_zip), "size": 1,
                               "weightsLicence": "MIT", "default": False,
                               **({"ncnnConvert": {"freeSpatial": True, "tileSizes": [64, 128]}} if mid == "up-x2" else {})})
                s = bench_sizes[mid]
                vk32 = 5e-2 if mid == "up-x4" else 1e-4
                cell = {"engines": {"ort": fake_cell(1e-6), "ov-f32": fake_cell(1e-5), "ncnn-vk32": fake_cell(vk32)}}
                bench_models[mid] = {fname: {"seeded %dx%d" % (s, s): cell, "real crop %dx%d" % (s, s): cell,
                                             "seeded 256x256 resized (fixed)": {"engines": {}, "reference": "ov-f32"}}}
                stem = Path(fname).stem
                verdicts[mid + "-ncnn"] = {"kept": mid != "up-x4", "fp16": False, "fp16Storage": mid == "up-x2",
                                           "why": "ncnn-vk32 fails" if mid == "up-x4" else "ok"}
                if mid != "up-x4":
                    kept.append({"id": mid + "-ncnn", "sourceId": mid, "package": package + ".ncnn",
                                 "files": [stem + ".ncnn.param", stem + ".ncnn.bin"], "url": "x",
                                 "sha256": seg.sha256_file(ncnn_zip), "size": 1, "default": False,
                                 "fp16": False, "fp16Storage": mid == "up-x2"})
        for path, doc in ((reexport / "reexport-manifest.json", {"models": models}),
                          (reexport / "package-report.json", {"packages": pkg_rep}),
                          (convert_dir / "convert-report.json", {"packages": conv}),
                          (repeat_dir / "convert-report.json", {"packages": repeat}),
                          (out / "reexport-repeat" / "package-report.json", {"packages": {
                              "up": {"sha256": pkg_rep["up"]["sha256"]}, "dn": {"sha256": "other"}}}),
                          (bench_dir / "bench-report.json", {"models": bench_models, "parityFilter": {
                              "maxTol": 3e-2, "meanTol": 2e-3, "models": verdicts}}),
                          (bench_dir / "ncnn-manifest-fragment.parity-ok.json", {"models": kept})):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(doc))
        args = argparse.Namespace(out=out, reexport=None, reexport_repeat=None, convert=None, convert_repeat=None, bench=None,
                                  models="", steps=None, release_base_url="https://example.invalid/rel/")
        decisions, fragment = stage(args)

        assert decisions["up-x2"]["kept"], decisions["up-x2"]
        assert decisions["up-x2"]["why"] == ["package also carries the files of dropped up-x4"], decisions["up-x2"]
        assert not decisions["up-x4"]["kept"] and "parity filter" in decisions["up-x4"]["why"][0]
        dn = decisions["dn"]
        assert not dn["kept"]
        assert any("rerun not byte-identical (differs)" in w for w in dn["why"]), dn["why"]
        assert any("differs between two processes" in w for w in dn["why"]), dn["why"]
        assert any("nodes cut 768x768 tiles, the bench checked 512x512" in w for w in dn["why"]), dn["why"]
        ids = [e["id"] for e in fragment["models"]]
        assert ids == ["up-x2-ncnn", "up-x2"], ids
        ncnn, onnx_entry = fragment["models"]
        assert ncnn["files"] == ["model_x2.ncnn.param", "model_x2.ncnn.bin"] and ncnn["fp16Storage"] is True
        assert ncnn["url"] == "https://example.invalid/rel/up.ncnn.dtmodel"
        assert onnx_entry["url"] == "https://example.invalid/rel/up.dtmodel" and "ncnnConvert" not in onnx_entry
        staged = sorted(p.name for p in (out / "staged" / STAGED_SUBDIR).iterdir())
        assert staged == sorted(["up.ncnn.dtmodel", "up.dtmodel", FRAGMENT_NAME]), staged
        assert json.loads((out / "stage-report.json").read_text())["models"]["up-x2"]["tiles"] == {
            "model_x2.onnx": {"nodeTile": 512, "benchSizes": [[512, 512]]}}
        assert "free spatial, traced [1,3,64,64]f32, pnnx at most 2048 MiB" in (out / "bench-report.md").read_text()
        (out / "reexport-repeat" / "package-report.json").unlink()
        decisions, _ = stage(args)
        assert decisions["up-x2"]["kept"] and any("not compared across processes" in w for w in decisions["up-x2"]["why"])
    assert node_tile({"attributes": {"input_sizes": [768]}}, "model") == 768
    assert node_tile({"attributes": {"model_x4": {"input_sizes": [256]}, "input_sizes": [9]}}, "model_x4") == 256
    assert node_tile({}, "model") == NODE_DEFAULT_TILE
    print("self-test passed")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    ref = sub.add_parser("reference")
    ref.add_argument("--manifest", type=Path, required=True)
    ref.add_argument("--models", required=True)
    ref.add_argument("--dest", type=Path, required=True)
    ref.add_argument("--cache-dir", type=Path)
    st = sub.add_parser("stage")
    st.add_argument("--out", type=Path, required=True)
    st.add_argument("--release-base-url", required=True)
    st.add_argument("--reexport", type=Path, help="reexport-upscale.py package's --out; default <out>/reexport")
    st.add_argument("--reexport-repeat", type=Path, help="the package command's second --out; default <out>/reexport-repeat")
    st.add_argument("--convert", type=Path, help="the conversion's --out; default <out>/convert")
    st.add_argument("--convert-repeat", type=Path, help="the repeat conversion's --out; default <out>/convert-repeat")
    st.add_argument("--bench", type=Path, help="the bench's --out; default <out>/bench")
    st.add_argument("--models", default="", help="comma list of ids to stage; default every manifest entry")
    st.add_argument("--steps", type=Path, help="lines of '<step> <exit status>' from the driver script")
    sub.add_parser("self-test")
    args = ap.parse_args()
    if args.cmd == "reference":
        seg.reference(args)
    elif args.cmd == "stage":
        stage(args)
    else:
        self_test()


if __name__ == "__main__":
    main()
