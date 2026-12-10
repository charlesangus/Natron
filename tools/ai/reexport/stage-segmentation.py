#!/usr/bin/env python3
"""Reference unpacking, staging and the combined report for convert-bench-vm.sh.

usage: python3 -I stage-segmentation.py reference --manifest <ai_models.json> --models <id>,...
                                                  --dest <dir> [--cache-dir <dir>]
       python3 -I stage-segmentation.py stage --out <dir> --release-base-url <url> [--models <id>,...]
                                              [--steps <file>]

reference: downloads each model's original package from the manifest (sha256- and size-checked, with
convert-ncnn-models.py's download and unpack) and leaves <dest>/<package>/ holding its .onnx files
and config.json, which bench-inference.py --reference-src and host-path-iou.py read.

stage: reads, under --out, reexport-manifest.json, convert/ and convert-repeat/ (convert-ncnn-models.py
runs on the same manifest), bench/bench-report.json and bench/ncnn-manifest-fragment.parity-ok.json,
and host-path-iou.json. A model is kept when
  - the bench's parity filter kept its ncnn entry (ncnn-vk32 within the node tolerances; fp16 and
    fp16Storage as the filter set them),
  - ORT CPU and OpenVINO f32 on the re-exported ONNX are within the same tolerances of the original
    package on ORT CPU on every case (OpenVINO's default precision is reported, not judged), and
  - for SAM, the host path reached the IoU target on both ort-reexport and ncnn-vk32 for every prompt,
  - the conversion rerun was byte-identical, and
  - the first model file of each entry is the encoder (Segmenter's callers take the encoder first).
For every kept model it copies <package>.ncnn.dtmodel and the re-exported <id>.dtmodel to
<out>/staged/segmentation/ and writes <out>/ncnn-reexport-segmentation-fragment.json (a copy goes
beside the staged packages): the ncnn entries in the layout of tools/ai/ncnn-manifest-fragment.json,
then the re-exported ONNX entries in ai_models.json's layout, both with urls under
--release-base-url. Writes <out>/bench-report.md and <out>/stage-report.json in every case, with what
is missing named.
"""

import argparse
import hashlib
import importlib.util
import json
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
FRAGMENT_NAME = "ncnn-reexport-segmentation-fragment.json"
NCNN_KEYS = ["id", "sourceId", "task", "name", "package", "files", "url", "sha256", "size", "weightsLicence",
             "trainingDataLicence", "osaid", "cardUrl", "default", "fp16", "fp16Storage"]
ONNX_JUDGED = ["ort", "ov-f32"]
PROMPTS = ("click", "box")
ENGINE_SUMMARY = ["ort", "ov", "ov-f32", "ncnn-cpu", "ncnn-vk32", "ncnn-vk16s", "ncnn-vk16"]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def read_json(path):
    try:
        return json.loads(Path(path).read_text())
    except (OSError, ValueError):
        return None


def reference(args):
    convert = load("convert_ncnn_models", HERE.parent / "convert-ncnn-models.py")
    entries = {e["id"]: convert.flat_entry(e) for e in json.loads(args.manifest.read_text())["models"]}
    failed = []
    for model_id in [m for m in args.models.split(",") if m]:
        entry = entries.get(model_id)
        if entry is None:
            print("%s: not in %s" % (model_id, args.manifest), flush=True)
            failed.append(model_id)
            continue
        dest = args.dest / entry["package"]
        shutil.rmtree(dest, ignore_errors=True)
        dest.mkdir(parents=True)
        work = convert.fresh_dir(args.dest / ".work", model_id + "-")
        try:
            dl = convert.fresh_dir(work, "dl-")
            ex = convert.fresh_dir(work, "unpack-")
            archive = convert.download(entry["url"], entry["sha256"], entry["size"], dl, args.cache_dir)
            for f in convert.unpack(archive, ex):
                if f.suffix == ".onnx" or f.name == "config.json":
                    shutil.copyfile(f, dest / f.name)
            print("%s: %s" % (model_id, ", ".join(sorted(p.name for p in dest.iterdir()))), flush=True)
        except Exception as exc:
            print("%s: %s: %s" % (model_id, type(exc).__name__, exc), flush=True)
            failed.append(model_id)
        finally:
            shutil.rmtree(work, ignore_errors=True)
    shutil.rmtree(args.dest / ".work", ignore_errors=True)
    sys.exit(1 if failed else 0)


def determinism(first, second):
    """Per package: zip sha256 in both runs and whether every file and the zip match."""
    out = {}
    if first is None or second is None:
        return out
    for package, rep in first.get("packages", {}).items():
        other = second.get("packages", {}).get(package, {})
        files = {}
        for name, m in rep.get("models", {}).items():
            o = other.get("models", {}).get(name, {})
            files[name] = all(m.get(k) is not None and m.get(k) == o.get(k) for k in ("paramSha256", "binSha256"))
        out[package] = {"zipSha256": rep.get("zipSha256"), "repeatZipSha256": other.get("zipSha256"),
                        "files": files,
                        "identical": bool(rep.get("zipSha256")) and rep.get("zipSha256") == other.get("zipSha256")
                        and all(files.values())}
    return out


def onnx_parity(bench, files, max_tol, mean_tol):
    """Why the re-exported ONNX fails on ORT or OpenVINO f32 against the original, or None."""
    if not files:
        return "not benched"
    counted = 0
    for fname, cases in files.items():
        if not bench.is_model_file(fname):
            continue
        for label, res in cases.items():
            if "error" in res:
                return "%s: %s" % (fname, res["error"])
            if res.get("reference", "ort") != "ort":
                continue
            counted += 1
            for engine in ONNX_JUDGED:
                why = bench.cell_failure(res["engines"].get(engine), max_tol, mean_tol)
                if why:
                    return "%s %s %s: %s" % (fname, label, engine, why)
    return None if counted else "no case checked against ORT"


def worst(bench, files, engine):
    """Largest max rel and mean rel error of one engine over a model's ORT-checked cases, or the first
    cell status that is not ok."""
    max_rel = mean_rel = 0.0
    for fname, cases in (files or {}).items():
        if not bench.is_model_file(fname):
            continue
        for label, res in cases.items():
            if "error" in res:
                return "error"
            if res.get("reference", "ort") != "ort":
                continue
            r = res["engines"].get(engine)
            if r is None:
                return "-"
            if r.get("status") != "ok":
                return r.get("status", "-")
            if "maxRel" not in r:
                return "no comparison"
            max_rel = max(max_rel, r["maxRel"])
            mean_rel = max(mean_rel, r.get("meanRel", 0.0))
    return "%.1e / %.1e" % (max_rel, mean_rel)


def md_table(header, rows):
    lines = ["| " + " | ".join(header) + " |", "|" + "---|" * len(header)]
    lines += ["| " + " | ".join(str(c) for c in row) + " |" for row in rows]
    return lines


def host_path_failure(iou_rep, mid, engine):
    """Why an engine's host-path cell cannot back a precision option for a model: it is missing, errored,
    lacks a prompt, or is below the target. "" when every prompt reached the target."""
    res = (iou_rep or {}).get("models", {}).get(mid, {})
    cell = res.get("engines", {}).get(engine)
    if not cell:
        return "%s host path not measured" % engine
    if "error" in cell:
        return "%s host path errored: %s" % (engine, cell["error"])
    target = iou_rep.get("target", 0.0)
    missing = [p for p in PROMPTS if not isinstance(cell.get(p), dict) or "iou" not in cell[p]]
    if missing:
        return "%s host path lacks %s" % (engine, ", ".join(missing))
    low = [p for p in PROMPTS if cell[p]["iou"] < target]
    if low:
        return "%s IoU below %s on %s" % (engine, target, ", ".join(low))
    return ""


def first_stem(files, suffixes):
    return next((Path(f).stem.split(".")[0] for f in files if f.endswith(suffixes)), None)


def stage(args):
    bench = load("bench_inference", HERE.parent / "bench-inference.py")
    out = args.out
    manifest = read_json(out / "reexport-manifest.json") or {"models": []}
    convert_rep = read_json(out / "convert" / "convert-report.json")
    repeat_rep = read_json(out / "convert-repeat" / "convert-report.json")
    bench_rep = read_json(out / "bench" / "bench-report.json")
    parity_ok = read_json(out / "bench" / "ncnn-manifest-fragment.parity-ok.json") or {"models": []}
    iou_rep = read_json(out / "host-path-iou.json")
    steps = []
    if args.steps and args.steps.is_file():
        steps = [line.split(None, 1) for line in args.steps.read_text().splitlines() if line.strip()]

    max_tol = bench.NODE_MAX_TOL
    mean_tol = bench.NODE_MEAN_TOL
    if bench_rep and "parityFilter" in bench_rep:
        max_tol = bench_rep["parityFilter"]["maxTol"]
        mean_tol = bench_rep["parityFilter"]["meanTol"]
    verdicts = (bench_rep or {}).get("parityFilter", {}).get("models", {})
    ncnn_kept = {e["sourceId"]: e for e in parity_ok["models"]}
    same = determinism(convert_rep, repeat_rep)

    staged_dir = out / "staged" / "segmentation"
    shutil.rmtree(staged_dir, ignore_errors=True)
    staged_dir.mkdir(parents=True)
    base = args.release_base_url.rstrip("/")
    ncnn_entries, onnx_entries, decisions = [], [], {}

    wanted = {m for m in (args.models or "").split(",") if m}
    for entry in manifest["models"]:
        mid = entry["id"]
        if wanted and mid not in wanted:
            continue
        package = entry["package"]
        why = []
        files = (bench_rep or {}).get("models", {}).get(mid)
        ncnn = ncnn_kept.get(mid)
        if ncnn is None:
            why.append("ncnn parity filter: %s" % verdicts.get(mid + "-ncnn", {}).get("why", "no verdict (bench or conversion missing)"))
        for label, names, suffixes in (("re-exported entry", entry.get("files", []), (".onnx",)),
                                       ("ncnn entry", (ncnn or {}).get("files", []), (".param",))):
            if names and first_stem(names, suffixes) != "encoder":
                why.append("%s lists %s first, not the encoder" % (label, first_stem(names, suffixes)))
        onnx_why = onnx_parity(bench, files, max_tol, mean_tol)
        if onnx_why:
            why.append("re-exported ONNX: %s" % onnx_why)
        if mid.startswith("mask-object-sam"):
            iou = (iou_rep or {}).get("models", {}).get(mid)
            if iou is None:
                why.append("host path: not run")
            elif not iou.get("pass"):
                why.append("host path: below IoU %s on %s" % ((iou_rep or {}).get("target"), (iou_rep or {}).get("judged")))
            if ncnn is not None and "prompt_encoder.bin" not in ncnn.get("files", []):
                why.append("ncnn entry lacks prompt_encoder.bin")
        onnx_src = Path(entry["url"].replace("file://", "", 1)) if entry["url"].startswith("file://") else None
        ncnn_zip = out / "convert" / "packages" / (package + ".ncnn.dtmodel")
        if onnx_src is None or not onnx_src.is_file():
            why.append("re-exported package missing at %s" % entry["url"])
        if not ncnn_zip.is_file():
            why.append("converted package missing at %s" % ncnn_zip)
        if same.get(package, {}).get("identical") is not True:
            why.append("conversion rerun not byte-identical (%s)" % {False: "differs", None: "not checked"}[same.get(package, {}).get("identical")])
        decision = {"kept": not why, "why": why, "deterministic": same.get(package, {}).get("identical")}
        decisions[mid] = decision
        if why:
            continue

        shutil.copyfile(ncnn_zip, staged_dir / ncnn_zip.name)
        shutil.copyfile(onnx_src, staged_dir / onnx_src.name)
        ncnn_sha = sha256_file(staged_dir / ncnn_zip.name)
        onnx_sha = sha256_file(staged_dir / onnx_src.name)
        if ncnn_sha != ncnn["sha256"] or onnx_sha != entry["sha256"]:
            decision["kept"] = False
            decision["why"].append("staged copy does not match the recorded sha256")
            (staged_dir / ncnn_zip.name).unlink()
            (staged_dir / onnx_src.name).unlink()
            continue
        nent = {k: ncnn[k] for k in NCNN_KEYS if k in ncnn}
        if mid.startswith("mask-object-sam"):
            for option, engine in (("fp16Storage", "ncnn-vk16s"), ("fp16", "ncnn-vk16")):
                if not nent.get(option):
                    continue
                failure = host_path_failure(iou_rep, mid, engine)
                if failure:
                    nent[option] = False
                    decision["why"].append("%s dropped: %s" % (option, failure))
        nent["url"] = "%s/%s" % (base, ncnn_zip.name)
        ncnn_entries.append(nent)
        oent = dict(entry)
        oent["url"] = "%s/%s" % (base, onnx_src.name)
        onnx_entries.append(oent)
        decision["staged"] = {ncnn_zip.name: {"sha256": ncnn_sha, "size": ncnn_zip.stat().st_size},
                              onnx_src.name: {"sha256": onnx_sha, "size": onnx_src.stat().st_size}}

    fragment = {"models": ncnn_entries + onnx_entries}
    text = json.dumps(fragment, indent=2) + "\n"
    (out / FRAGMENT_NAME).write_text(text)
    (staged_dir / FRAGMENT_NAME).write_text(text)
    summary = {"maxTol": max_tol, "meanTol": mean_tol, "models": decisions, "determinism": same,
               "steps": {s[0]: (s[1] if len(s) > 1 else "") for s in steps}}
    (out / "stage-report.json").write_text(json.dumps(summary, indent=2) + "\n")
    write_markdown(bench, out, args, bench_rep, convert_rep, iou_rep, same, decisions, steps, max_tol, mean_tol, fragment)
    print("kept %d of %d; fragment %s; report %s" % (len(ncnn_entries), len(decisions),
                                                     out / FRAGMENT_NAME, out / "bench-report.md"))


def write_markdown(bench, out, args, bench_rep, convert_rep, iou_rep, same, decisions, steps, max_tol, mean_tol, fragment):
    L = ["# Segmentation re-exports: conversion, parity and staging", ""]
    host = out / "machine.txt"
    if host.is_file():
        L += ["## Machine", "", "```", host.read_text().rstrip(), "```", ""]
    if steps:
        L += ["## Steps", ""] + md_table(["step", "exit"], [[s[0], s[1] if len(s) > 1 else ""] for s in steps]) + [""]

    L += ["## Decision", "",
          "Tolerances: max rel %g, mean rel %g (the node tests' NODE_MAX_TOL / NODE_MEAN_TOL), for ncnn Vulkan fp32, "
          "ORT and OpenVINO f32 on the re-export against the original package on ORT CPU." % (max_tol, mean_tol), ""]
    rows = []
    for mid, d in decisions.items():
        rows.append([mid, "kept" if d["kept"] else "dropped", {True: "yes", False: "NO", None: "not checked"}[d["deterministic"]],
                     "; ".join(d["why"]) or "-"])
    L += md_table(["model", "decision", "conversion byte-identical on rerun", "why dropped or changed"], rows) + [""]

    if bench_rep:
        L += ["## Parity summary", "",
              "Worst max rel / mean rel error over each model's ORT-checked cases (encoder seeded and real crop, decoder on the "
              "original encoder's outputs), against the original package on ORT CPU.", ""]
        rows = []
        for mid, files in bench_rep.get("models", {}).items():
            rows.append([mid] + [worst(bench, files, e) for e in ENGINE_SUMMARY])
        L += md_table(["model"] + ENGINE_SUMMARY, rows) + [""]
        verdicts = bench_rep.get("parityFilter", {}).get("models", {})
        if verdicts:
            L += ["Parity filter (ncnn):", ""]
            L += ["- %s: %s, fp16 %s, fp16Storage %s. %s" % (k, "keep" if v["kept"] else "drop", v.get("fp16"), v.get("fp16Storage"),
                                                            v.get("why", "")) for k, v in verdicts.items()]
            L.append("")

    if iou_rep:
        L += ["## SAM host path", "",
              "Crop %s (%dx%d), fitted into 1024 as Segmenter::preprocess does; mask = highest iou_prediction, %s. "
              "Reference: original package on ORT CPU with point_coords/point_labels. Target IoU >= %s on %s, every prompt." % (
                  iou_rep["crop"], iou_rep["cropSize"][0], iou_rep["cropSize"][1], iou_rep["threshold"], iou_rep["target"],
                  iou_rep["judged"]), ""]
        rows = []
        for mid, res in iou_rep.get("models", {}).items():
            if "error" in res:
                rows.append([mid, "error", res["error"], ""])
                continue
            for engine, cell in res.get("engines", {}).items():
                if "error" in cell:
                    rows.append([mid, engine, cell["error"], ""])
                    continue
                for prompt in ("click", "box"):
                    c = cell.get(prompt)
                    if c is None:
                        continue
                    rows.append([mid, engine, prompt, "%.4f%s (per mask %s; %d vs %d px)" % (
                        c["iou"], "" if c["sameIndex"] else ", other mask picked",
                        ", ".join("%.4f" % v for v in c["perIndexIou"]), c["maskPixels"], c["referenceMaskPixels"])])
        L += md_table(["model", "engine", "prompt", "IoU"], rows) + [""]

    if convert_rep:
        L += ["## Conversion", "", "pnnx %s (binary sha256 %s), onnx %s, fp32 weights." % (
            convert_rep.get("pnnx"), convert_rep.get("pnnxBinSha256"), convert_rep.get("onnx")), ""]
        rows = []
        for package, rep in convert_rep.get("packages", {}).items():
            for name, m in rep.get("models", {}).items():
                detail = m.get("error") or (", ".join("%s x%d" % kv for kv in m.get("unsupportedOps", {}).items())) or ""
                rows.append([package, name, m.get("status"), m.get("pnnxExit", ""), m.get("paramSha256", "")[:16],
                             m.get("binSha256", "")[:16], same.get(package, {}).get("files", {}).get(name, "not checked"), detail])
            rows.append([package, "(package)", rep.get("status"), "", "", "", same.get(package, {}).get("identical", "not checked"),
                         "zip %s, %s bytes" % (rep.get("zipSha256", "-"), rep.get("zipSize", "-"))])
        L += md_table(["package", "file", "status", "pnnx exit", "param sha256", "bin sha256", "identical on rerun", "detail"], rows) + [""]

    staged = [(name, info) for d in decisions.values() for name, info in d.get("staged", {}).items()]
    L += ["## Staged", "", "Under staged/segmentation/ with %s; urls under %s." % (FRAGMENT_NAME, args.release_base_url), ""]
    L += md_table(["file", "sha256", "size"], [[n, i["sha256"], i["size"]] for n, i in staged]) + [""]
    L += ["Fragment entries: %s" % (", ".join(e["id"] for e in fragment["models"]) or "none"), ""]

    bench_md = out / "bench" / "bench-report.md"
    if bench_md.is_file():
        L += ["## Full bench table", "", bench_md.read_text().rstrip(), ""]
    (out / "bench-report.md").write_text("\n".join(L) + "\n")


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
    st.add_argument("--models", default="", help="comma list of ids to stage; default every manifest entry")
    st.add_argument("--steps", type=Path, help="lines of '<step> <exit status>' from the driver script")
    args = ap.parse_args()
    if args.cmd == "reference":
        reference(args)
    else:
        stage(args)


if __name__ == "__main__":
    main()
