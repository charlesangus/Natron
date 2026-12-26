"""The .dtmodel writer of the re-export scripts: a zip of a package's files under <package>/, the
folder ModelPackage's unpack requires, whose bytes depend only on the package name and the members'
names and contents (sorted members, fixed timestamp and permissions, one compression level).

Load with importlib from a file path (tools/ai/reexport/package_zip.py), since the scripts run under
python -I and so do not have their own directory on sys.path. Standard library only.
"""

import hashlib
import shutil
import stat
import tempfile
import zipfile
from pathlib import Path

ZIP_TIME = (1980, 1, 1, 0, 0, 0)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def write_package(path, package, members):
    """Writes members ({name: Path}) as <package>/<name>, in sorted name order."""
    with open(path, "wb") as raw, zipfile.ZipFile(raw, "w") as z:
        for name in sorted(members):
            info = zipfile.ZipInfo(package + "/" + name, date_time=ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3
            info.external_attr = (stat.S_IFREG | 0o644) << 16
            with open(members[name], "rb") as src, z.open(info, "w", force_zip64=True) as dst:
                shutil.copyfileobj(src, dst, 1 << 20)


def check_package(path, package, members):
    with zipfile.ZipFile(path) as z:
        if z.testzip() is not None:
            raise RuntimeError("%s fails its CRC check" % path.name)
        want = sorted(package + "/" + n for n in members)
        if z.namelist() != want:
            raise RuntimeError("%s holds %s, want %s" % (path.name, z.namelist(), want))
        for name, src in members.items():
            h = hashlib.sha256()
            with z.open(package + "/" + name) as f:
                for chunk in iter(lambda: f.read(1 << 20), b""):
                    h.update(chunk)
            if h.hexdigest() != sha256_file(src):
                raise RuntimeError("%s: %s differs from its source" % (path.name, name))


def repack_flat(src, dest, package):
    """Rewrites src, whose members sit at the zip root, as dest with them under <package>/."""
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp, zipfile.ZipFile(src) as z:
        members = {}
        for info in z.infolist():
            name = info.filename
            if info.is_dir() or "/" in name or "\\" in name or name in ("", ".", "..") or name in members:
                raise RuntimeError("%s: member %s is not a unique file at the zip root" % (src.name, name))
            kind = stat.S_IFMT(info.external_attr >> 16)
            if kind and kind != stat.S_IFREG:
                raise RuntimeError("%s: member %s is not a regular file" % (src.name, name))
            out = Path(tmp) / name
            with z.open(info) as f, open(out, "wb") as dst:
                shutil.copyfileobj(f, dst, 1 << 20)
            members[name] = out
        write_package(dest, package, members)
        check_package(dest, package, members)
        return sorted(members)
