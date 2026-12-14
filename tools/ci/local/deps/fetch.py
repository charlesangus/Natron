#!/usr/bin/env python3
"""Fetch a pinned download from the project mirror first, then upstream.

Usage:
  fetch.py <name> <dest> [--extract]
  fetch.py --list
  fetch.py --url <name>
  fetch.py --self-test

Environment:
  NATRON_DEPS_MIRROR_ONLY=1    never contact upstream
  NATRON_DEPS_UPSTREAM_ONLY=1  skip the mirror
  NATRON_DEPS_MIRROR_BASE      release download base URL
  NATRON_DEPS_PINS             comma-separated pins files (default: the two next to this script)
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PINS = [os.path.join(HERE, "pins-image.json"), os.path.join(HERE, "pins-assets.json")]
DEFAULT_MIRROR_BASE = "https://github.com/charlesangus/natron-deps/releases/download"
RETRIES = 3
RETRY_DELAY = 2.0


class FetchError(Exception):
    pass


def env_flag(name):
    return os.environ.get(name, "") not in ("", "0")


def pins_files():
    override = os.environ.get("NATRON_DEPS_PINS")
    return override.split(",") if override else DEFAULT_PINS


def load_pins():
    pins = {}
    for path in pins_files():
        with open(path) as f:
            for entry in json.load(f):
                if entry["name"] in pins:
                    raise FetchError("duplicate pin name %s in %s" % (entry["name"], path))
                pins[entry["name"]] = entry
    return pins


def mirror_url(entry):
    base = os.environ.get("NATRON_DEPS_MIRROR_BASE", DEFAULT_MIRROR_BASE).rstrip("/")
    return "%s/%s-%s/%s" % (base, entry["name"], entry["version"], entry["asset"])


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def download(url, path):
    req = urllib.request.Request(url, headers={"User-Agent": "natron-deps-fetch"})
    with urllib.request.urlopen(req, timeout=60) as resp, open(path, "wb") as out:
        shutil.copyfileobj(resp, out)


def download_verified(url, path, sha256):
    """Download with retries; a hash mismatch is not retried because the bytes will not change."""
    last = None
    for attempt in range(1, RETRIES + 1):
        try:
            download(url, path)
        except Exception as exc:
            last = "%s: %s" % (type(exc).__name__, exc)
            if attempt < RETRIES:
                time.sleep(RETRY_DELAY * attempt)
            continue
        if sha256 is not None:
            got = sha256_of(path)
            if got != sha256:
                raise FetchError("sha256 mismatch: expected %s, got %s" % (sha256, got))
        return
    raise FetchError("download failed after %d attempts (%s)" % (RETRIES, last))


def safe_members(tf, dest, strip):
    root = os.path.realpath(dest)
    for m in tf.getmembers():
        parts = [p for p in m.name.split("/") if p not in ("", ".")]
        if len(parts) <= strip:
            continue
        m.name = "/".join(parts[strip:])
        target = os.path.realpath(os.path.join(dest, m.name))
        if target != root and not target.startswith(root + os.sep):
            raise FetchError("archive member escapes destination: %s" % m.name)
        if m.islnk():
            link_parts = [p for p in m.linkname.split("/") if p not in ("", ".")]
            if len(link_parts) <= strip:
                raise FetchError("archive hard link target is stripped away: %s" % m.name)
            m.linkname = "/".join(link_parts[strip:])
        if m.issym() or m.islnk():
            link = m.linkname if m.islnk() else os.path.join(os.path.dirname(m.name), m.linkname)
            link_target = os.path.realpath(os.path.join(dest, link))
            if link_target != root and not link_target.startswith(root + os.sep):
                raise FetchError("archive link escapes destination: %s" % m.name)
        yield m


def extract_archive(path, dest, hint):
    hint = hint or {}
    os.makedirs(dest, exist_ok=True)
    if hint.get("format") == "zip" or zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as zf:
            root = os.path.realpath(dest)
            for name in zf.namelist():
                target = os.path.realpath(os.path.join(dest, name))
                if target != root and not target.startswith(root + os.sep):
                    raise FetchError("archive member escapes destination: %s" % name)
            zf.extractall(dest)
        return
    with tarfile.open(path) as tf:
        members = safe_members(tf, dest, int(hint.get("strip", 0)))
        # The "tar" filter keeps symlinks and executable bits, which source trees need and the
        # Python 3.14 default "data" filter can reject; safe_members already confines every path.
        if hasattr(tarfile, "tar_filter"):
            tf.extractall(dest, members=members, filter="tar")
        else:
            tf.extractall(dest, members=members)


def place_file(src, dest):
    os.makedirs(os.path.dirname(os.path.abspath(dest)), exist_ok=True)
    os.replace(src, dest)


def place_dir(src, dest):
    if os.path.lexists(dest):
        shutil.rmtree(dest)
    os.makedirs(os.path.dirname(os.path.abspath(dest)), exist_ok=True)
    os.replace(src, dest)


def run_git(args, cwd):
    proc = subprocess.run(["git"] + args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          universal_newlines=True)
    if proc.returncode != 0:
        raise FetchError("git %s failed: %s" % (" ".join(args[:2]), proc.stdout.strip()[-400:]))


def git_checkout(entry, dest_tmp):
    run_git(["init", "-q"], dest_tmp)
    last = None
    for attempt in range(1, RETRIES + 1):
        try:
            run_git(["fetch", "-q", "--depth", "1", entry["repo"], entry["commit"]], dest_tmp)
            break
        except FetchError as exc:
            last = exc
            if attempt == RETRIES:
                raise last
            time.sleep(RETRY_DELAY * attempt)
    run_git(["checkout", "-q", "FETCH_HEAD"], dest_tmp)
    submodules = entry.get("submodules")
    if submodules:
        # Relative submodule URLs resolve against the origin remote.
        run_git(["remote", "add", "origin", entry["repo"]], dest_tmp)
        if submodules is True:
            run_git(["submodule", "update", "-q", "--init", "--recursive", "--depth", "1"], dest_tmp)
        else:
            run_git(["submodule", "update", "-q", "--init", "--depth", "1", "--"] + list(submodules),
                    dest_tmp)
            check_submodule_commits(entry, dest_tmp)


def submodule_heads(src, paths):
    """Path -> checked-out commit for each submodule path under src."""
    heads = {}
    for path in paths:
        proc = subprocess.run(["git", "-C", os.path.join(src, path), "rev-parse", "HEAD"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
        if proc.returncode != 0:
            raise FetchError("submodule %s has no checked-out commit: %s" % (path, proc.stderr.strip()[-200:]))
        heads[path] = proc.stdout.strip()
    return heads


def check_submodule_commits(entry, src):
    """Refuse a checkout whose submodule commits differ from the pin's submodule_commits map."""
    pinned = entry.get("submodule_commits")
    if pinned is None:
        return
    heads = submodule_heads(src, entry["submodules"])
    if heads != pinned:
        bad = sorted(k for k in set(heads) | set(pinned) if heads.get(k) != pinned.get(k))
        raise FetchError("%s: submodule commits differ from the pin's submodule_commits for %s"
                         % (entry["name"], ", ".join(bad)))


def stage_dir(dest):
    parent = os.path.dirname(os.path.abspath(dest))
    os.makedirs(parent, exist_ok=True)
    return tempfile.mkdtemp(prefix=".deps-", dir=parent)


def fetch_archive_source(entry, url, sha256, dest, extract):
    tmpdir = stage_dir(dest)
    try:
        tmp = os.path.join(tmpdir, "download")
        download_verified(url, tmp, sha256)
        if extract:
            out = os.path.join(tmpdir, "out")
            extract_archive(tmp, out, entry.get("extract"))
            place_dir(out, dest)
        else:
            place_file(tmp, dest)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


def fetch_git_mirror(entry, dest):
    tmpdir = stage_dir(dest)
    try:
        tmp = os.path.join(tmpdir, "snapshot.tar.gz")
        download_verified(mirror_url(entry), tmp, entry["sha256"])
        out = os.path.join(tmpdir, "out")
        extract_archive(tmp, out, {})
        place_dir(out, dest)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


def fetch_git_upstream(entry, dest):
    tmpdir = stage_dir(dest)
    try:
        out = os.path.join(tmpdir, "out")
        os.makedirs(out)
        git_checkout(entry, out)
        place_dir(out, dest)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


def fetch(name, dest, extract=False):
    pins = load_pins()
    if name not in pins:
        raise FetchError("no pin named %s" % name)
    entry = pins[name]
    kind = entry["kind"]
    mirror_only = env_flag("NATRON_DEPS_MIRROR_ONLY")
    upstream_only = env_flag("NATRON_DEPS_UPSTREAM_ONLY")
    if mirror_only and upstream_only:
        raise FetchError("NATRON_DEPS_MIRROR_ONLY and NATRON_DEPS_UPSTREAM_ONLY are both set")
    sha256 = entry.get("sha256")
    if mirror_only and sha256 is None:
        raise FetchError("%s has no sha256 pinned and NATRON_DEPS_MIRROR_ONLY forbids unverified downloads" % name)

    attempts = []
    if not upstream_only:
        try:
            if kind == "git":
                if sha256 is None:
                    raise FetchError("no snapshot sha256 pinned yet")
                fetch_git_mirror(entry, dest)
            else:
                fetch_archive_source(entry, mirror_url(entry), sha256, dest, extract)
            print("fetched %s from mirror %s" % (name, mirror_url(entry)), file=sys.stderr)
            return
        except (FetchError, OSError, tarfile.TarError, zipfile.BadZipFile) as exc:
            attempts.append("mirror %s: %s" % (mirror_url(entry), exc))
    if mirror_only:
        attempts.append("upstream: skipped (NATRON_DEPS_MIRROR_ONLY=1)")
    else:
        where = entry["repo"] + " @ " + entry["commit"] if kind == "git" else entry["url"]
        if sha256 is None and kind != "git":
            print("WARNING: %s has no pinned sha256; the upstream download is NOT verified" % name,
                  file=sys.stderr)
        try:
            if kind == "git":
                fetch_git_upstream(entry, dest)
            else:
                fetch_archive_source(entry, entry["url"], sha256, dest, extract)
            print("fetched %s from upstream %s" % (name, where), file=sys.stderr)
            return
        except (FetchError, OSError, tarfile.TarError, zipfile.BadZipFile) as exc:
            attempts.append("upstream %s: %s" % (where, exc))
    raise FetchError("could not fetch %s:\n  %s" % (name, "\n  ".join(attempts)))


def extract_case(tmp, results):
    """Links and the executable bit survive extraction, with and without a stripped top directory."""
    src = os.path.join(tmp, "linktree", "top")
    os.makedirs(os.path.join(src, "lib", "util"))
    with open(os.path.join(src, "lib", "util", "header.h"), "w") as f:
        f.write("header\n")
    script = os.path.join(src, "run.sh")
    with open(script, "w") as f:
        f.write("#!/bin/sh\n")
    os.chmod(script, 0o755)
    os.makedirs(os.path.join(src, "include"))
    os.symlink("../lib/", os.path.join(src, "include", "pkg"))
    os.symlink("lib/util/header.h", os.path.join(src, "alias.h"))
    archive = os.path.join(tmp, "linktree.tar")
    with tarfile.open(archive, "w") as tf:
        for rel in ("top", "top/lib", "top/lib/util", "top/lib/util/header.h", "top/run.sh",
                    "top/include", "top/include/pkg", "top/alias.h"):
            tf.add(os.path.join(tmp, "linktree", rel), arcname=rel, recursive=False)
        info = tf.gettarinfo(os.path.join(src, "lib", "util", "header.h"), arcname="top/hard.h")
        info.type = tarfile.LNKTYPE
        info.linkname = "top/lib/util/header.h"
        info.size = 0
        tf.addfile(info)
    for strip, root in ((0, "top"), (1, "")):
        dest = os.path.join(tmp, "linkout%d" % strip)
        label = "links and exec bit survive extraction (strip %d)" % strip
        try:
            extract_archive(archive, dest, {"strip": strip})
            base = os.path.join(dest, root)
            via_link = os.path.join(base, "include", "pkg", "util", "header.h")
            good = (os.path.islink(os.path.join(base, "include", "pkg"))
                    and os.path.isfile(via_link)
                    and os.path.islink(os.path.join(base, "alias.h"))
                    and os.path.isfile(os.path.join(base, "hard.h"))
                    and os.stat(os.path.join(base, "run.sh")).st_mode & 0o111 == 0o111)
        except (FetchError, OSError, tarfile.TarError) as exc:
            print("  " + str(exc))
            good = False
        results.append((label, good))
        print("%s: %s" % ("PASS" if good else "FAIL", label))


def self_test():
    results = []
    tmp = tempfile.mkdtemp(prefix="deps-selftest-")
    saved = {k: os.environ.get(k) for k in
             ("NATRON_DEPS_MIRROR_ONLY", "NATRON_DEPS_UPSTREAM_ONLY", "NATRON_DEPS_MIRROR_BASE",
              "NATRON_DEPS_PINS")}

    def case(label, expect_ok, expect_content, expect_in_error=(), mirror_only=False,
             mirror_bytes=b"mirror-bytes", upstream_bytes=b"upstream-bytes", pin_sha=None):
        d = tempfile.mkdtemp(dir=tmp)
        up_dir = os.path.join(d, "up")
        mi_dir = os.path.join(d, "mirror", "thing-1.0")
        os.makedirs(up_dir)
        os.makedirs(mi_dir)
        if upstream_bytes is not None:
            with open(os.path.join(up_dir, "thing.bin"), "wb") as f:
                f.write(upstream_bytes)
        if mirror_bytes is not None:
            with open(os.path.join(mi_dir, "thing.bin"), "wb") as f:
                f.write(mirror_bytes)
        sha = pin_sha or hashlib.sha256(b"upstream-bytes").hexdigest()
        pins = os.path.join(d, "pins.json")
        with open(pins, "w") as f:
            json.dump([{"name": "thing", "version": "1.0", "kind": "archive",
                        "url": "file://" + os.path.join(up_dir, "thing.bin"),
                        "asset": "thing.bin", "sha256": sha}], f)
        os.environ["NATRON_DEPS_PINS"] = pins
        os.environ["NATRON_DEPS_MIRROR_BASE"] = "file://" + os.path.join(d, "mirror")
        os.environ.pop("NATRON_DEPS_UPSTREAM_ONLY", None)
        if mirror_only:
            os.environ["NATRON_DEPS_MIRROR_ONLY"] = "1"
        else:
            os.environ.pop("NATRON_DEPS_MIRROR_ONLY", None)
        dest = os.path.join(d, "out", "thing.bin")
        err = ""
        ok = True
        try:
            fetch("thing", dest)
        except FetchError as exc:
            ok = False
            err = str(exc)
        good = ok == expect_ok
        if good and ok:
            with open(dest, "rb") as f:
                good = f.read() == expect_content
        if good and not ok:
            good = all(s in err for s in expect_in_error) and not os.path.exists(dest)
        results.append((label, good))
        print("%s: %s" % ("PASS" if good else "FAIL", label))
        if not good and err:
            print("  " + err.replace("\n", "\n  "))

    global RETRY_DELAY
    old_delay = RETRY_DELAY
    RETRY_DELAY = 0.0
    try:
        good_sha = hashlib.sha256(b"mirror-bytes").hexdigest()
        case("mirror hit", True, b"mirror-bytes", mirror_bytes=b"mirror-bytes", pin_sha=good_sha)
        case("mirror hash mismatch falls back to upstream", True, b"upstream-bytes",
             mirror_bytes=b"corrupt")
        case("mirror miss falls back to upstream", True, b"upstream-bytes", mirror_bytes=None)
        case("mirror-only refuses upstream", False, None, ("mirror", "upstream: skipped"),
             mirror_only=True, mirror_bytes=None)
        case("both sources failing lists both attempts", False, None,
             ("mirror file://", "upstream file://", "sha256 mismatch"),
             mirror_bytes=b"corrupt", upstream_bytes=b"also-corrupt")
        extract_case(tmp, results)
    finally:
        RETRY_DELAY = old_delay
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        shutil.rmtree(tmp, ignore_errors=True)
    failed = [label for label, good in results if not good]
    print("%d of %d self-test cases passed" % (len(results) - len(failed), len(results)))
    return 1 if failed else 0


def main(argv):
    args = argv[1:]
    try:
        if args == ["--self-test"]:
            return self_test()
        if args == ["--list"]:
            for e in load_pins().values():
                print("%s\t%s\t%s\t%s" % (e["name"], e["version"], e["kind"], mirror_url(e)))
            return 0
        if len(args) == 2 and args[0] == "--url":
            pins = load_pins()
            if args[1] not in pins:
                raise FetchError("no pin named %s" % args[1])
            print(mirror_url(pins[args[1]]))
            return 0
        extract = "--extract" in args
        pos = [a for a in args if a != "--extract"]
        if len(pos) != 2 or any(a.startswith("--") for a in pos):
            print(__doc__, file=sys.stderr)
            return 2
        fetch(pos[0], pos[1], extract)
        return 0
    except FetchError as exc:
        print("fetch.py: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
