#!/usr/bin/env python3
"""Repack .dtmodel files whose members sit at the zip root into the <package>/<member> layout.

usage: repack-dtmodel.py --out <dir> <package>.dtmodel...

ModelPackage's unpack only takes members under a folder named after the package, the file name less
.dtmodel. Each input is rewritten into <out> under the same file name by the writer the re-export
scripts use (reexport/package_zip.py), so a package repacked here is byte-identical to one the fixed
writer builds from the same files, and a second run gives the same bytes. Prints each output's
sha256 and size as JSON lines. Inputs are never modified; <out> must not be an input's directory.
Standard library only; run with python3 -I.
"""

import argparse
import importlib.util
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load_file_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


package_zip = load_file_module("reexport_package_zip", HERE / "reexport" / "package_zip.py")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("packages", type=Path, nargs="+")
    args = ap.parse_args()
    out = args.out.resolve()
    sources = [p.resolve() for p in args.packages]
    for src in sources:
        if src.suffix != ".dtmodel" or not src.is_file():
            sys.exit("%s is not a .dtmodel file" % src)
        if src.parent == out:
            sys.exit("%s: --out is its own directory" % src)
    out.mkdir(parents=True, exist_ok=True)
    for src in sources:
        dest = out / src.name
        members = package_zip.repack_flat(src, dest, src.stem)
        print(json.dumps({"file": dest.name, "package": src.stem, "members": members,
                          "sha256": package_zip.sha256_file(dest), "size": dest.stat().st_size}), flush=True)


if __name__ == "__main__":
    main()
