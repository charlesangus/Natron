#!/usr/bin/env python3
"""Regenerate Engine/Ai/data/ai_models.json from a darktable-ai release.

usage: update-manifest.py [--tag <release tag>] [--out <file>] [--check]

The manifest pins one release of github.com/darktable-org/darktable-ai: its
tag is recorded under "source", and every entry carries the .dtmodel asset's
download URL, sha256 and size from that release. The licences come from the
package itself: the weight and training-data licences from the model_card in
the package's config.json, read from the remote zip with HTTP range requests
so no package is downloaded whole, and the OSAID v1.0 classification from the
model card README at the tag.

darktable-ai ships some packages that hold several models (RealPLKSR and
BSRGAN at 2x and 4x, RawNIND's Bayer and linear variants). Natron lists each
model as its own entry, naming the package it comes from and the files in it
it uses, so a node picks a model by task. VARIANTS below is that list.

Models darktable-ai does not ship are hosted on Natron's own releases and
listed in NATRON_MODELS, which carries each one's entry as is; they follow the
darktable-ai models in the manifest. tools/ai/export-flow-model.py writes the
optical-flow package and prints the sha256 and size recorded there.

A model may also carry an ncnn package, hosted on Natron's own releases. Those
come from the manifest fragments in FRAGMENTS, read in order. A fragment entry
that names the model it converts in "sourceId" is that model's ncnn package,
merged into its "packages" next to its onnx one; an entry without "sourceId"
is a re-exported onnx package for the model of its own "id", replacing the one
built above. A later fragment's package supersedes an earlier fragment's for
the same model and format (the re-exported BSRGAN ncnn package holds 2x and
4x, the ncnn-models-1 one only 4x). Each fragment entry's task, name, licences
and default must agree with the model it extends.

Every model must end with an onnx package, and an ncnn package must resolve
against it: each .ncnn.param followed by its .ncnn.bin, the graphs' stems those
of the onnx files in the same order, and the same data files (SAM's
prompt_encoder.bin) in both.

An entry whose weight licence is not on the GPL-3-compatible allow-list is
refused, as darktable-ai's selection criteria require.

Without --tag, the tag pinned in the existing --out file is used, so a plain
run reproduces the committed file. --check writes nothing and exits non-zero
when the committed file differs from what the script would write.

Set GITHUB_TOKEN to lift the GitHub API's anonymous rate limit.
"""

import argparse
import io
import json
import os
import re
import sys
import urllib.request
import zipfile

REPOSITORY = "darktable-org/darktable-ai"
SCHEMA = 3

# GPL-3.0-compatible licences, as SPDX identifiers.
WEIGHTS_LICENCE_ALLOW_LIST = {
    "Apache-2.0",
    "BSD-2-Clause",
    "BSD-3-Clause",
    "CC0-1.0",
    "GPL-3.0",
    "GPL-3.0-only",
    "GPL-3.0-or-later",
    "ISC",
    "LGPL-3.0",
    "LGPL-3.0-only",
    "LGPL-3.0-or-later",
    "MIT",
    "MPL-2.0",
    "Zlib",
}

# (id, task, name, package, files, default). The order is the order the
# manifest lists them in, and so the order a task's models are offered in.
VARIANTS = [
    ("mask-object-segnext-b2hq", "mask-object", "SegNext ViT-B SAx2 HQ",
     "mask-object-segnext-b2hq", ["encoder.onnx", "decoder.onnx"], True),
    ("mask-object-sam21-tiny", "mask-object", "SAM 2.1 Hiera Tiny",
     "mask-object-sam21-tiny", ["encoder.onnx", "decoder.onnx"], False),
    ("mask-object-sam21-small", "mask-object", "SAM 2.1 Hiera Small",
     "mask-object-sam21-small", ["encoder.onnx", "decoder.onnx"], False),
    ("mask-object-sam21-base-plus", "mask-object", "SAM 2.1 Hiera Base Plus",
     "mask-object-sam21-base-plus", ["encoder.onnx", "decoder.onnx"], False),
    ("denoise-nind", "denoise", "NIND UNet",
     "denoise-nind", ["model.onnx"], True),
    ("denoise-nafnet", "denoise", "NAFNet SIDD",
     "denoise-nafnet", ["model.onnx"], False),
    ("rawdenoise-nind-bayer", "denoise-raw-bayer", "RawNIND UtNet2 Bayer",
     "rawdenoise-nind", ["model_bayer.onnx"], True),
    ("rawdenoise-nind-linear", "denoise-linear", "RawNIND UtNet2 Linear",
     "rawdenoise-nind", ["model_linear.onnx"], True),
    ("upscale-realplksr-x2", "upscale-2x", "RealPLKSR 2x",
     "upscale-realplksr", ["model_x2.onnx"], True),
    ("upscale-realplksr-x4", "upscale-4x", "RealPLKSR 4x",
     "upscale-realplksr", ["model_x4.onnx"], True),
    ("upscale-bsrgan-x2", "upscale-2x", "BSRGAN 2x",
     "upscale-bsrgan", ["model_x2.onnx"], False),
    ("upscale-bsrgan-x4", "upscale-4x", "BSRGAN 4x",
     "upscale-bsrgan", ["model_x4.onnx"], False),
]

NATRON_RELEASES = "https://github.com/charlesangus/natron-models/releases/download/ai-models-1/"

ONNX_PACKAGE_KEYS = ["package", "files", "url", "sha256", "size"]

NATRON_MODELS = [
    {
        "id": "optical-flow-searaft-m",
        "task": "optical-flow",
        "name": "SEA-RAFT M (Spring)",
        "package": "optical-flow-searaft-m",
        "files": ["model.onnx"],
        "url": NATRON_RELEASES + "optical-flow-searaft-m.dtmodel",
        "sha256": "9518b14a1ddef48e874201f00cb0945f7fc58a8afe49216ebf877ecd08e50f13",
        "size": 74374782,
        "weightsLicence": "BSD-3-Clause",
        "trainingDataLicence": (
            "TartanAir: CC BY 4.0; Spring: CC BY 4.0; FlyingChairs: research use only, no commercial use; "
            "FlyingThings3D: research use (terms unconfirmed); MPI Sintel: research use (MPI PS:License 1.0, unconfirmed); "
            "KITTI 2015: CC BY-NC-SA 3.0; HD1K: terms unconfirmed"),
        "osaid": "Open Source AI",
        "cardUrl": "https://github.com/princeton-vl/SEA-RAFT/blob/9137517ba24e628442aec097d3afe71d03503b75/README.md",
        "default": True,
    },
]


FRAGMENTS = [os.path.join(os.path.dirname(os.path.abspath(__file__)), name) for name in [
    "ncnn-manifest-fragment.json",
    "ncnn-reexport-segmentation-fragment.json",
    "ncnn-reexport-upscale-denoise-fragment.json",
    "ncnn-reexport-flow-fragment.json",
]]

NCNN_PACKAGE_KEYS = ["package", "files", "url", "sha256", "size", "fp16", "fp16Storage"]
SHARED_KEYS = ["task", "name", "weightsLicence", "trainingDataLicence", "osaid", "cardUrl", "default"]


def request(url, headers=None, method="GET"):
    headers = dict(headers or {})
    headers.setdefault("User-Agent", "Natron tools/ai/update-manifest.py")
    return urllib.request.urlopen(urllib.request.Request(url, headers=headers, method=method))


def github_api(path):
    headers = {"Accept": "application/vnd.github+json"}
    token = os.environ.get("GITHUB_TOKEN")
    if token:
        headers["Authorization"] = "Bearer " + token
    with request("https://api.github.com/" + path, headers) as r:
        return json.load(r)


class RemoteFile(io.RawIOBase):
    """A seekable read-only view of a remote file, fetched with HTTP range requests."""

    def __init__(self, url):
        super().__init__()
        with request(url, method="HEAD") as r:
            self.size = int(r.headers["Content-Length"])
            # Release assets redirect to a signed URL: range-read that directly.
            self.url = r.url
        self.pos = 0

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, offset, whence=io.SEEK_SET):
        if whence == io.SEEK_SET:
            self.pos = offset
        elif whence == io.SEEK_CUR:
            self.pos += offset
        else:
            self.pos = self.size + offset
        return self.pos

    def readinto(self, buffer):
        end = min(self.size, self.pos + len(buffer))
        if end <= self.pos:
            return 0
        with request(self.url, {"Range": "bytes=%d-%d" % (self.pos, end - 1)}) as r:
            data = r.read()
        buffer[:len(data)] = data
        self.pos += len(data)
        return len(data)


def package_contents(url, package):
    """The package's config.json and the names of its members, relative to its folder."""
    with zipfile.ZipFile(io.BufferedReader(RemoteFile(url), 1 << 16)) as archive:
        prefix = package + "/"
        names = [n[len(prefix):] if n.startswith(prefix) else n for n in archive.namelist()]
        config_name = prefix + "config.json" if prefix + "config.json" in archive.namelist() else "config.json"
        config = json.loads(archive.read(config_name))
    return config, names


def osaid(tag, package):
    url = "https://raw.githubusercontent.com/%s/%s/models/%s/README.md" % (REPOSITORY, tag, package)
    with request(url) as r:
        card = r.read().decode("utf-8")
    match = re.search(r"^\|\s*OSAID v1\.0\s*\|\s*([^|]+?)\s*\|", card, re.MULTILINE)
    if not match:
        sys.exit("%s: the model card at %s has no OSAID v1.0 row" % (package, url))
    return match.group(1)


def add_fragment_packages(models):
    by_id = {m["id"]: m for m in models}
    set_by = {}
    for path in FRAGMENTS:
        with open(path, encoding="utf-8") as f:
            fragment = json.load(f)["models"]
        merged = set()
        for entry in fragment:
            target_id = entry.get("sourceId", entry["id"])
            fmt = "ncnn" if "sourceId" in entry else "onnx"
            target = by_id.get(target_id)
            if target is None:
                sys.exit("%s: %s is not a model in the manifest" % (entry["id"], target_id))
            if (target_id, fmt) in merged:
                sys.exit("%s: %s gives %s a second %s package" % (entry["id"], os.path.basename(path), target_id, fmt))
            merged.add((target_id, fmt))
            earlier = set_by.get((target_id, fmt))
            if earlier is not None:
                sys.exit("%s: %s replaces the %s package %s already gave %s" % (entry["id"], os.path.basename(path), fmt, earlier, target_id))
            set_by[(target_id, fmt)] = os.path.basename(path)
            for key in SHARED_KEYS:
                if entry[key] != target[key]:
                    sys.exit("%s: %s differs from %s's" % (entry["id"], key, target_id))
            keys = NCNN_PACKAGE_KEYS if fmt == "ncnn" else ONNX_PACKAGE_KEYS
            target["packages"][fmt] = {k: entry[k] for k in keys if k in entry}


def model_stem(name):
    for suffix in (".onnx", ".ncnn.param"):
        if name.endswith(suffix):
            return name[:-len(suffix)]
    return None


def is_data_file(name):
    return name.endswith(".bin") and not name.endswith(".ncnn.bin")


def check_packages(models):
    shared = {}
    for model in models:
        packages = model["packages"]
        onnx = packages.get("onnx")
        if onnx is None:
            sys.exit("%s: no onnx package" % model["id"])
        for f in onnx["files"]:
            if not f.endswith(".onnx") and not is_data_file(f):
                sys.exit("%s: onnx package file %s is neither an .onnx nor a data file" % (model["id"], f))
        ncnn = packages.get("ncnn")
        if ncnn is not None:
            files = ncnn["files"]
            for i, f in enumerate(files):
                if f.endswith(".ncnn.param"):
                    if i + 1 >= len(files) or files[i + 1] != f[:-len(".param")] + ".bin":
                        sys.exit("%s: ncnn file %s is not followed by its .ncnn.bin" % (model["id"], f))
                elif f.endswith(".ncnn.bin"):
                    if i == 0 or files[i - 1] != f[:-len(".bin")] + ".param":
                        sys.exit("%s: ncnn file %s does not follow its .ncnn.param" % (model["id"], f))
                elif not is_data_file(f):
                    sys.exit("%s: ncnn package file %s is neither an ncnn nor a data file" % (model["id"], f))
            graphs = [model_stem(f) for f in files if model_stem(f)]
            if not graphs or graphs != [model_stem(f) for f in onnx["files"] if model_stem(f)]:
                sys.exit("%s: the ncnn graphs %s do not match the onnx files %s" % (model["id"], graphs, onnx["files"]))
            if [f for f in files if is_data_file(f)] != [f for f in onnx["files"] if is_data_file(f)]:
                sys.exit("%s: the ncnn and onnx packages carry different data files" % model["id"])
        for ref in packages.values():
            pinned = (ref["url"], ref["sha256"], ref["size"])
            if shared.setdefault(ref["package"], pinned) != pinned:
                sys.exit("%s: package %s has another url, sha256 or size in an earlier model" % (model["id"], ref["package"]))


def build(tag):
    release = github_api("repos/%s/releases/tags/%s" % (REPOSITORY, tag))
    assets = {a["name"]: a for a in release["assets"]}

    packages = {}
    for _, _, _, package, _, _ in VARIANTS:
        if package in packages:
            continue
        asset = assets.get(package + ".dtmodel")
        if asset is None:
            sys.exit("%s: release %s has no %s.dtmodel" % (package, tag, package))
        digest = asset.get("digest") or ""
        if not digest.startswith("sha256:"):
            sys.exit("%s: release %s gives no sha256 for %s.dtmodel" % (package, tag, package))
        config, names = package_contents(asset["browser_download_url"], package)
        card = config.get("model_card", {})
        packages[package] = {
            "url": asset["browser_download_url"],
            "sha256": digest[len("sha256:"):],
            "size": asset["size"],
            "weightsLicence": card.get("license", ""),
            "trainingDataLicence": card.get("training_data_license", ""),
            "osaid": osaid(tag, package),
            "cardUrl": "https://github.com/%s/blob/%s/models/%s/README.md" % (REPOSITORY, tag, package),
            "names": names,
        }

    models = []
    for model_id, task, name, package, files, default in VARIANTS:
        p = packages[package]
        if p["weightsLicence"] not in WEIGHTS_LICENCE_ALLOW_LIST:
            sys.exit("%s: weight licence %r is not on the GPL-3-compatible allow-list"
                     % (model_id, p["weightsLicence"]))
        for f in files:
            if f not in p["names"]:
                sys.exit("%s: %s.dtmodel at %s holds no %s" % (model_id, package, tag, f))
        models.append({
            "id": model_id,
            "task": task,
            "name": name,
            "packages": {"onnx": {
                "package": package,
                "files": files,
                "url": p["url"],
                "sha256": p["sha256"],
                "size": p["size"],
            }},
            "weightsLicence": p["weightsLicence"],
            "trainingDataLicence": p["trainingDataLicence"],
            "osaid": p["osaid"],
            "cardUrl": p["cardUrl"],
            "default": default,
        })

    for entry in NATRON_MODELS:
        if entry["weightsLicence"] not in WEIGHTS_LICENCE_ALLOW_LIST:
            sys.exit("%s: weight licence %r is not on the GPL-3-compatible allow-list"
                     % (entry["id"], entry["weightsLicence"]))
        natron = {k: entry[k] for k in ["id", "task", "name"]}
        natron["packages"] = {"onnx": {k: entry[k] for k in ONNX_PACKAGE_KEYS}}
        natron.update((k, entry[k]) for k in SHARED_KEYS[2:])
        models.append(natron)

    add_fragment_packages(models)
    check_packages(models)

    manifest = {
        "schema": SCHEMA,
        "source": {"repository": REPOSITORY, "tag": tag},
        "models": models,
    }
    return json.dumps(manifest, indent=2, ensure_ascii=False) + "\n"


def main():
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--tag", help="darktable-ai release tag (default: the one pinned in --out)")
    parser.add_argument("--out", default=os.path.join(root, "Engine", "Ai", "data", "ai_models.json"))
    parser.add_argument("--check", action="store_true",
                        help="compare against --out instead of writing it")
    args = parser.parse_args()

    tag = args.tag
    if not tag:
        try:
            with open(args.out, encoding="utf-8") as f:
                tag = json.load(f)["source"]["tag"]
        except (OSError, ValueError, KeyError):
            sys.exit("no --tag given and %s pins none" % args.out)

    text = build(tag)
    if args.check:
        try:
            with open(args.out, encoding="utf-8") as f:
                current = f.read()
        except FileNotFoundError:
            current = None
        if current != text:
            print("%s is out of date for %s" % (args.out, tag), file=sys.stderr)
            return 1
        return 0

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(text)
    print("%s: %d models from %s %s" % (args.out, len(json.loads(text)["models"]), REPOSITORY, tag))
    return 0


if __name__ == "__main__":
    sys.exit(main())
