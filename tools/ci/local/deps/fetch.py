#!/usr/bin/env python3
"""Fetch a pinned download from the project mirror first, then upstream.

Usage:
  fetch.py <name> <dest> [--extract [--only <path>]...]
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


def selected(name, only):
    if not only:
        return True
    name = name.rstrip("/")
    return any(name == p or name.startswith(p + "/") for p in only)


def extract_archive(path, dest, hint, only=None):
    """Extract into dest; with only, just the members at or under those paths (after stripping)."""
    hint = hint or {}
    only = [p.strip("/") for p in only or []]
    os.makedirs(dest, exist_ok=True)
    if hint.get("format") == "zip" or zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as zf:
            root = os.path.realpath(dest)
            for name in zf.namelist():
                target = os.path.realpath(os.path.join(dest, name))
                if target != root and not target.startswith(root + os.sep):
                    raise FetchError("archive member escapes destination: %s" % name)
            names = [n for n in zf.namelist() if selected(n, only)]
            if only and not names:
                raise FetchError("no archive member is at or under %s" % ", ".join(only))
            zf.extractall(dest, members=names)
        return
    with tarfile.open(path) as tf:
        members = [m for m in safe_members(tf, dest, int(hint.get("strip", 0))) if selected(m.name, only)]
        if only and not members:
            raise FetchError("no archive member is at or under %s" % ", ".join(only))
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


def resolve_submodule_url(repo, url):
    """Resolve a .gitmodules URL the way git does: ./ and ../ are relative to the super-repository."""
    if not url.startswith(("./", "../")):
        return url
    base = repo.rstrip("/")
    while url.startswith(("./", "../")):
        if url.startswith("../"):
            base = base.rsplit("/", 1)[0]
            url = url[3:]
        else:
            url = url[2:]
    return base + "/" + url


def check_origin(entry, url):
    allowed = entry.get("allowed_origins")
    if allowed is None:
        return
    parts = url.split("/")
    if ".." in parts or "." in parts or not any(url.startswith(p) and len(url) > len(p) for p in allowed):
        raise FetchError("%s: %s is not under an allowed origin (%s)" % (entry["name"], url, ", ".join(allowed)))


def check_submodule_origins(entry, src, paths):
    """Refuse submodule URLs outside the pin's allowed_origins before git contacts them."""
    proc = subprocess.run(["git", "config", "-f", os.path.join(src, ".gitmodules"), "--get-regexp",
                           r"^submodule\..*\.(path|url)$"],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
    fields = {}
    for line in proc.stdout.splitlines():
        key, _, value = line.partition(" ")
        section, field = key.rsplit(".", 1)
        fields.setdefault(section, {})[field] = value
    urls = {f["path"]: f.get("url", "") for f in fields.values() if "path" in f}
    for path in paths:
        if not urls.get(path):
            raise FetchError("%s: %s is not a submodule at %s" % (entry["name"], path, entry["commit"]))
        check_origin(entry, resolve_submodule_url(entry["repo"], urls[path]))


def git_checkout(entry, dest_tmp):
    check_origin(entry, entry["repo"])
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
        if entry.get("allowed_origins") is not None:
            if submodules is True:
                raise FetchError("%s: allowed_origins needs a list of submodule paths, not true" % entry["name"])
            check_submodule_origins(entry, dest_tmp, submodules)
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


def fetch_archive_source(entry, url, sha256, dest, extract, only):
    tmpdir = stage_dir(dest)
    try:
        tmp = os.path.join(tmpdir, "download")
        download_verified(url, tmp, sha256)
        if extract:
            out = os.path.join(tmpdir, "out")
            extract_archive(tmp, out, entry.get("extract"), only)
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


def fetch(name, dest, extract=False, only=None):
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
    if kind != "git" and sha256 is None:
        raise FetchError("%s has no sha256 pinned; measure it with mirror.py upload first" % name)
    if mirror_only and sha256 is None:
        raise FetchError("%s has no snapshot sha256 pinned and NATRON_DEPS_MIRROR_ONLY forbids the git fallback"
                         % name)
    if only and (kind == "git" or not extract):
        raise FetchError("--only needs --extract and an archive pin")

    attempts = []
    if not upstream_only:
        try:
            if kind == "git":
                if sha256 is None:
                    raise FetchError("no snapshot sha256 pinned yet")
                fetch_git_mirror(entry, dest)
            else:
                fetch_archive_source(entry, mirror_url(entry), sha256, dest, extract, only)
            print("fetched %s from mirror %s" % (name, mirror_url(entry)), file=sys.stderr)
            return
        except (FetchError, OSError, tarfile.TarError, zipfile.BadZipFile) as exc:
            attempts.append("mirror %s: %s" % (mirror_url(entry), exc))
    if mirror_only:
        attempts.append("upstream: skipped (NATRON_DEPS_MIRROR_ONLY=1)")
    else:
        where = entry["repo"] + " @ " + entry["commit"] if kind == "git" else entry["url"]
        try:
            if kind == "git":
                fetch_git_upstream(entry, dest)
            else:
                fetch_archive_source(entry, entry["url"], sha256, dest, extract, only)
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

    dest = os.path.join(tmp, "onlyout")
    label = "--only extracts just the named subtree"
    try:
        extract_archive(archive, dest, {"strip": 1}, ["lib/util"])
        good = (os.path.isfile(os.path.join(dest, "lib", "util", "header.h"))
                and not os.path.lexists(os.path.join(dest, "run.sh"))
                and not os.path.lexists(os.path.join(dest, "include")))
    except (FetchError, OSError, tarfile.TarError) as exc:
        print("  " + str(exc))
        good = False
    results.append((label, good))
    print("%s: %s" % ("PASS" if good else "FAIL", label))
    label = "--only matching nothing is an error"
    try:
        extract_archive(archive, os.path.join(tmp, "onlymiss"), {"strip": 1}, ["lib/missing"])
        good = False
    except FetchError:
        good = True
    results.append((label, good))
    print("%s: %s" % ("PASS" if good else "FAIL", label))


def origin_cases(results):
    entry = {"name": "o", "allowed_origins": ["https://github.com/good/"]}
    repo = "https://github.com/good/top.git"

    def refused(url):
        try:
            check_origin(entry, url)
            return False
        except FetchError:
            return True

    for label, ok in (
            ("relative submodule URL resolves against the repository",
             resolve_submodule_url(repo, "../sub.git") == "https://github.com/good/sub.git"
             and resolve_submodule_url(repo, "./sub.git") == "https://github.com/good/top.git/sub.git"),
            ("allowed origin accepted", not refused("https://github.com/good/sub.git")),
            ("other origin refused", refused("https://github.com/evil/sub.git")),
            ("bare allowed prefix refused", refused("https://github.com/good/")),
            ("dot-dot escape from an allowed origin refused", refused("https://github.com/good/../evil/x.git")),
            ("relative URL climbing out of the allowed owner refused",
             refused(resolve_submodule_url(repo, "../../evil/sub.git"))),
            ("no allowed_origins checks nothing", check_origin({"name": "o"}, "https://x.invalid/y") is None)):
        results.append((label, ok))
        print("%s: %s" % ("PASS" if ok else "FAIL", label))


def self_test():
    results = []
    tmp = tempfile.mkdtemp(prefix="deps-selftest-")
    saved = {k: os.environ.get(k) for k in
             ("NATRON_DEPS_MIRROR_ONLY", "NATRON_DEPS_UPSTREAM_ONLY", "NATRON_DEPS_MIRROR_BASE",
              "NATRON_DEPS_PINS")}

    def case(label, expect_ok, expect_content, expect_in_error=(), mirror_only=False,
             mirror_bytes=b"mirror-bytes", upstream_bytes=b"upstream-bytes", pin_sha=None, null_sha=False):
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
        sha = None if null_sha else pin_sha or hashlib.sha256(b"upstream-bytes").hexdigest()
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
        case("null-sha archive refused even when upstream serves it", False, None, ("no sha256 pinned",),
             mirror_bytes=None, null_sha=True)
        extract_case(tmp, results)
        origin_cases(results)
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
        extract = False
        only = []
        pos = []
        rest = list(args)
        while rest:
            a = rest.pop(0)
            if a == "--extract":
                extract = True
            elif a == "--only" and rest:
                only.append(rest.pop(0))
            else:
                pos.append(a)
        if len(pos) != 2 or any(a.startswith("--") for a in pos) or (only and not extract):
            print(__doc__, file=sys.stderr)
            return 2
        fetch(pos[0], pos[1], extract, only)
        return 0
    except FetchError as exc:
        print("fetch.py: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
