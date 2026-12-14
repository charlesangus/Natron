#!/usr/bin/env python3
"""Populate and verify the natron-deps release-asset mirror.

Usage:
  mirror.py upload [names...] [--dry-run] [--workdir DIR] [--from-dir DIR]
  mirror.py verify [names...] [--hash]
  mirror.py --self-test
  mirror.py --snapshot-only <name> <out>   build a git pin's snapshot tarball locally; no upload

upload with no names handles every pin whose asset is missing from the mirror.
Needs the gh CLI authenticated with write access to the mirror repository.

Environment:
  NATRON_DEPS_MIRROR_REPO  owner/name of the mirror repository (default charlesangus/natron-deps)
  NATRON_DEPS_PINS         comma-separated pins files, as for fetch.py
"""
import argparse
import gzip
import hashlib
import json
import os
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fetch  # noqa: E402

MIRROR_REPO = os.environ.get("NATRON_DEPS_MIRROR_REPO", "charlesangus/natron-deps")
ASSET_LIMIT = 2 * 1024 ** 3
HASH_SIZE_LIMIT = 200 * 1024 ** 2


class MirrorError(Exception):
    pass


def tag_of(entry):
    return "%s-%s" % (entry["name"], entry["version"])


def upstream_ref(entry):
    if entry["kind"] == "git":
        return "%s @ %s" % (entry["repo"], entry["commit"])
    return entry["url"]


def gh(args, check=True):
    try:
        proc = subprocess.run(["gh"] + args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              universal_newlines=True)
    except FileNotFoundError:
        raise MirrorError("the gh CLI is not installed")
    if check and proc.returncode != 0:
        raise MirrorError("gh %s failed: %s" % (" ".join(args[:2]), proc.stdout.strip()[-400:]))
    return proc


def repo_state():
    """None if the repository is missing, else True when it has no commits."""
    proc = gh(["repo", "view", MIRROR_REPO, "--json", "isEmpty"], check=False)
    if proc.returncode != 0:
        return None
    try:
        return bool(json.loads(proc.stdout)["isEmpty"])
    except (ValueError, KeyError):
        raise MirrorError("unexpected gh repo view output: %s" % proc.stdout.strip()[-400:])


def release_assets(tag):
    """Return {asset name: size}, or None when the release does not exist."""
    proc = gh(["release", "view", tag, "--repo", MIRROR_REPO, "--json", "assets"], check=False)
    if proc.returncode != 0:
        if "not found" in proc.stdout.lower():
            return None
        raise MirrorError("gh release view %s failed: %s" % (tag, proc.stdout.strip()[-400:]))
    return {a["name"]: a["size"] for a in json.loads(proc.stdout)["assets"]}


def pins_file_of(name):
    for path in fetch.pins_files():
        with open(path) as f:
            if any(e["name"] == name for e in json.load(f)):
                return path
    raise MirrorError("no pin named %s" % name)


def record_sha256(name, sha256):
    record_field(name, "sha256", sha256)


def record_field(name, key, value):
    path = pins_file_of(name)
    with open(path) as f:
        entries = json.load(f)
    for e in entries:
        if e["name"] == name:
            e[key] = value
    with open(path, "w") as f:
        f.write(json.dumps(entries, indent=2) + "\n")


def snapshot_tar(src, out_path):
    """Write src as a tar.gz without .git entries, with sorted members and zeroed ownership and times."""
    members = []
    for dirpath, dirnames, filenames in os.walk(src):
        dirnames[:] = sorted(d for d in dirnames if d != ".git")
        rel = os.path.relpath(dirpath, src)
        if rel != ".":
            members.append(rel)
        members.extend(os.path.normpath(os.path.join(rel, f)) for f in sorted(filenames) if f != ".git")
        # os.walk reports a symlink to a directory in dirnames and never descends into it, so it
        # must be added here or it is silently lost.
        members.extend(os.path.normpath(os.path.join(rel, d)) for d in dirnames
                       if os.path.islink(os.path.join(dirpath, d)))
    members.sort()
    with open(out_path, "wb") as raw:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0, compresslevel=9) as gz:
            with tarfile.open(fileobj=gz, mode="w", format=tarfile.PAX_FORMAT) as tf:
                for rel in members:
                    full = os.path.join(src, rel)
                    info = tf.gettarinfo(full, arcname=rel)
                    info.mtime = 0
                    info.uid = info.gid = 0
                    info.uname = info.gname = ""
                    info.pax_headers = {}
                    if info.isdir():
                        info.mode = 0o755
                    elif info.isreg():
                        info.mode = 0o755 if os.lstat(full).st_mode & stat.S_IXUSR else 0o644
                    elif info.issym():
                        info.mode = 0o777
                    if info.isreg():
                        with open(full, "rb") as f:
                            tf.addfile(info, f)
                    else:
                        tf.addfile(info)


def build_git_asset(entry, workdir):
    src = os.path.join(workdir, "src")
    os.makedirs(src)
    fetch.git_checkout(entry, src)
    if isinstance(entry.get("submodules"), list) and entry["submodules"]:
        # The snapshot has no .git, so the pin must carry the commits the tree was built from.
        heads = fetch.submodule_heads(src, entry["submodules"])
        pinned = entry.get("submodule_commits")
        if pinned is not None and pinned != heads:
            raise MirrorError("%s: submodule_commits does not match the checked-out submodules"
                              % entry["name"])
        entry["submodule_commits"] = heads
    out = os.path.join(workdir, entry["asset"])
    snapshot_tar(src, out)
    shutil.rmtree(src)
    return out


def snapshot_only(name, out):
    pins = fetch.load_pins()
    if name not in pins or pins[name]["kind"] != "git":
        raise MirrorError("no git pin named %s" % name)
    if os.path.lexists(out) and os.listdir(out):
        raise MirrorError("%s must be a fresh, empty directory" % out)
    os.makedirs(out, exist_ok=True)
    path = build_git_asset(pins[name], out)
    sha = fetch.sha256_of(path)
    pinned = pins[name].get("sha256")
    print("%s\t%d bytes\tsha256 %s (pinned %s)" % (path, os.path.getsize(path), sha, pinned))
    return 0


def build_archive_asset(entry, workdir):
    out = os.path.join(workdir, entry["asset"])
    fetch.download_verified(entry["url"], out, entry.get("sha256"))
    return out


def build_staged_asset(entry, workdir, from_dir):
    if entry["kind"] != "archive":
        raise MirrorError("--from-dir handles archive pins only; %s is a %s pin" % (entry["name"], entry["kind"]))
    if entry.get("sha256") is None:
        raise MirrorError("%s has a null sha256; staged bytes cannot be verified" % entry["name"])
    src = os.path.join(from_dir, entry["asset"])
    if not os.path.isfile(src):
        raise MirrorError("%s not found in %s" % (entry["asset"], from_dir))
    got = fetch.sha256_of(src)
    if got != entry["sha256"]:
        raise MirrorError("sha256 mismatch for %s: expected %s, got %s" % (entry["asset"], entry["sha256"], got))
    out = os.path.join(workdir, entry["asset"])
    shutil.copyfile(src, out)
    return out


def upload_one(entry, workdir, dry_run, assets, from_dir=None):
    name = entry["name"]
    tag = tag_of(entry)
    present = assets is not None and entry["asset"] in assets
    if present and entry.get("sha256") is not None:
        return "already present"
    if dry_run:
        if present:
            return "would record sha256 from the mirrored copy"
        source = from_dir if from_dir else upstream_ref(entry)
        return "would upload %s (%s) from %s" % (entry["asset"], entry["kind"], source)

    had_commits = entry.get("submodule_commits") is not None
    os.makedirs(workdir)
    try:
        if present:
            path = os.path.join(workdir, entry["asset"])
            fetch.download(fetch.mirror_url(entry), path)
            sha = fetch.sha256_of(path)
            print("WARNING: %s had no pinned sha256; recorded %s from the mirrored copy" % (name, sha),
                  file=sys.stderr)
            record_sha256(name, sha)
            return "already present (sha256 recorded)"
        if from_dir:
            path = build_staged_asset(entry, workdir, from_dir)
        elif entry["kind"] == "git":
            path = build_git_asset(entry, workdir)
        else:
            path = build_archive_asset(entry, workdir)
        size = os.path.getsize(path)
        if size > ASSET_LIMIT:
            return "refused (%d bytes exceeds the 2 GB release-asset limit)" % size
        sha = fetch.sha256_of(path)
        if entry.get("sha256") is None and entry["kind"] == "archive":
            print("WARNING: %s had no pinned sha256; upstream bytes were NOT verified, recording %s"
                  % (name, sha), file=sys.stderr)
        if assets is None:
            gh(["release", "create", tag, "--repo", MIRROR_REPO, "--title", tag,
                "--notes", "Mirror of %s" % upstream_ref(entry)])
        proc = gh(["release", "upload", tag, path, "--repo", MIRROR_REPO], check=False)
        if proc.returncode != 0:
            if "already_exists" in proc.stdout or "already exists" in proc.stdout:
                return "refused (asset %s already exists in %s; the pinned bytes must not change)" % (
                    entry["asset"], tag)
            raise MirrorError("gh release upload %s failed: %s" % (tag, proc.stdout.strip()[-400:]))
        if entry.get("sha256") is None:
            record_sha256(name, sha)
        if entry["kind"] == "git" and entry.get("submodule_commits") and not had_commits:
            record_field(name, "submodule_commits", entry["submodule_commits"])
        return "uploaded (%d bytes, sha256 %s)" % (size, sha)
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


def select(pins, names):
    if not names:
        return list(pins.values())
    missing = [n for n in names if n not in pins]
    if missing:
        raise MirrorError("no pin named %s" % ", ".join(missing))
    return [pins[n] for n in names]


def cmd_upload(args):
    pins = fetch.load_pins()
    entries = select(pins, args.names)
    if args.from_dir:
        if not args.names:
            raise MirrorError("--from-dir needs explicit pin names")
        if not os.path.isdir(args.from_dir):
            raise MirrorError("--from-dir %s is not a directory" % args.from_dir)
        git_pins = [e["name"] for e in entries if e["kind"] == "git"]
        if git_pins:
            raise MirrorError("--from-dir handles archive pins only: %s" % ", ".join(git_pins))
    base = args.workdir or tempfile.mkdtemp(prefix="natron-deps-mirror-")
    os.makedirs(base, exist_ok=True)
    state = repo_state()
    if state is True:
        print("repository %s exists but is empty; GitHub refuses releases on an empty repository. "
              "Add an initial commit (for example a README) and rerun." % MIRROR_REPO, file=sys.stderr)
        return 1
    fresh_repo = state is None
    if fresh_repo:
        if args.dry_run:
            print("would create public repository %s" % MIRROR_REPO)
        else:
            gh(["repo", "create", MIRROR_REPO, "--public", "--add-readme", "--description",
                "Mirror of the pinned build downloads for Natron"])
            print("created repository %s" % MIRROR_REPO)
    status = 0
    refused = []
    for entry in entries:
        name = entry["name"]
        try:
            assets = None if fresh_repo else release_assets(tag_of(entry))
            if not args.names and assets is not None and entry["asset"] in assets \
                    and entry.get("sha256") is not None:
                print("%s: already present" % name)
                continue
            workdir = os.path.join(base, name)
            if os.path.lexists(workdir):
                raise MirrorError("workdir %s already exists; it must be fresh and empty" % workdir)
            result = upload_one(entry, workdir, args.dry_run, assets, args.from_dir)
        except (MirrorError, fetch.FetchError, OSError, tarfile.TarError) as exc:
            result = "refused (%s)" % exc
        if result.startswith("refused"):
            status = 1
            refused.append((name, result))
        print("%s: %s" % (name, result))
    if refused:
        print("\n%d of %d pins refused:" % (len(refused), len(entries)), file=sys.stderr)
        for name, result in refused:
            print("  %s: %s" % (name, result), file=sys.stderr)
        print("retry with: mirror.py upload %s" % " ".join(n for n, _ in refused), file=sys.stderr)
    if not args.workdir:
        shutil.rmtree(base, ignore_errors=True)
    return status


def cmd_verify(args):
    pins = fetch.load_pins()
    entries = select(pins, args.names)
    status = 0
    for entry in entries:
        name = entry["name"]
        problems = []
        note = ""
        try:
            assets = release_assets(tag_of(entry))
        except MirrorError as exc:
            assets = None
            problems.append(str(exc))
        if assets is None and not problems:
            problems.append("release %s is missing" % tag_of(entry))
        elif assets is not None and entry["asset"] not in assets:
            problems.append("asset %s is missing from %s" % (entry["asset"], tag_of(entry)))
        elif assets is not None:
            size = assets[entry["asset"]]
            if size <= 0:
                problems.append("asset is empty")
            if entry.get("sha256") is None:
                problems.append("pin has a null sha256")
            elif not problems:
                if args.hash or size < HASH_SIZE_LIMIT:
                    tmpdir = tempfile.mkdtemp(prefix="natron-deps-verify-")
                    try:
                        path = os.path.join(tmpdir, entry["asset"])
                        fetch.download(fetch.mirror_url(entry), path)
                        got = fetch.sha256_of(path)
                        if got != entry["sha256"]:
                            problems.append("sha256 mismatch: pinned %s, mirror has %s" % (
                                entry["sha256"], got))
                        else:
                            note = "hash ok, %d bytes" % size
                    except (OSError, ValueError) as exc:
                        problems.append("download failed: %s" % exc)
                    finally:
                        shutil.rmtree(tmpdir, ignore_errors=True)
                else:
                    note = "size-checked only, %d bytes" % size
        if problems:
            status = 1
            print("%s: FAIL (%s)" % (name, "; ".join(problems)))
        else:
            print("%s: ok (%s)" % (name, note))
    return status


def self_test():
    tmp = tempfile.mkdtemp(prefix="mirror-selftest-")
    saved = {k: os.environ.get(k) for k in
             ("GIT_CONFIG_COUNT", "GIT_CONFIG_KEY_0", "GIT_CONFIG_VALUE_0", "GIT_AUTHOR_NAME",
              "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL")}
    os.environ.update({"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "protocol.file.allow",
                       "GIT_CONFIG_VALUE_0": "always", "GIT_AUTHOR_NAME": "t",
                       "GIT_AUTHOR_EMAIL": "t@example.invalid", "GIT_COMMITTER_NAME": "t",
                       "GIT_COMMITTER_EMAIL": "t@example.invalid"})
    results = []

    def check(label, ok):
        results.append(ok)
        print("%s: %s" % ("PASS" if ok else "FAIL", label))

    def git(args, cwd):
        out = subprocess.run(["git"] + args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             universal_newlines=True)
        if out.returncode != 0:
            raise MirrorError("fixture git %s failed: %s" % (args[0], out.stdout.strip()))
        return out.stdout.strip()

    try:
        sub = os.path.join(tmp, "sub")
        top = os.path.join(tmp, "top")
        rel = os.path.join(tmp, "rel")
        for d in (sub, rel, top):
            os.makedirs(d)
            git(["init", "-q"], d)
        with open(os.path.join(sub, "inner.txt"), "w") as f:
            f.write("inner\n")
        git(["add", "."], sub)
        git(["commit", "-q", "-m", "sub"], sub)
        with open(os.path.join(rel, "relative.txt"), "w") as f:
            f.write("relative\n")
        git(["add", "."], rel)
        git(["commit", "-q", "-m", "rel"], rel)
        with open(os.path.join(top, "outer.txt"), "w") as f:
            f.write("outer\n")
        script = os.path.join(top, "run.sh")
        with open(script, "w") as f:
            f.write("#!/bin/sh\n")
        os.chmod(script, 0o755)
        os.makedirs(os.path.join(top, "lib", "util"))
        with open(os.path.join(top, "lib", "util", "header.h"), "w") as f:
            f.write("header\n")
        os.makedirs(os.path.join(top, "include"))
        os.symlink("../lib/", os.path.join(top, "include", "pkg"))
        os.symlink("lib/util/header.h", os.path.join(top, "alias.h"))
        git(["submodule", "add", "-q", "file://" + sub, "vendor/sub"], top)
        git(["submodule", "add", "-q", "file://" + rel, "vendor/rel"], top)
        git(["config", "-f", ".gitmodules", "submodule.vendor/rel.url", "../rel"], top)
        git(["add", "."], top)
        git(["commit", "-q", "-m", "top"], top)
        commit = git(["rev-parse", "HEAD"], top)
        entry = {"name": "fixture", "version": commit[:12], "kind": "git", "repo": "file://" + top,
                 "commit": commit, "submodules": True, "asset": "fixture.tar.gz", "sha256": None}

        shas = []
        paths = []
        for i in (1, 2):
            workdir = os.path.join(tmp, "work%d" % i)
            os.makedirs(workdir)
            path = build_git_asset(entry, workdir)
            keep = os.path.join(tmp, "snap%d.tar.gz" % i)
            shutil.move(path, keep)
            paths.append(keep)
            shas.append(fetch.sha256_of(keep))
        check("two snapshots hash identically", shas[0] == shas[1])
        with tarfile.open(paths[0]) as tf:
            names = tf.getnames()
            infos = tf.getmembers()
        check("no .git members", not any(".git" in n.split("/") for n in names))
        check("submodule content present", "vendor/sub/inner.txt" in names and "outer.txt" in names)
        check("relative-URL submodule content present", "vendor/rel/relative.txt" in names)
        check(".gitmodules kept", ".gitmodules" in names)
        check("members sorted", names == sorted(names))
        check("ownership and times fixed",
              all(m.uid == 0 and m.gid == 0 and m.uname == "" and m.mtime == 0 for m in infos))
        check("exec bit kept and normalised",
              {m.name: m.mode for m in infos}.get("run.sh") == 0o755)
        with open(paths[0], "rb") as f:
            check("gzip header mtime is zero", f.read(10)[4:8] == b"\0\0\0\0")
        links = {m.name: m.linkname for m in infos if m.issym()}
        check("directory and file symlinks kept",
              links == {"include/pkg": "../lib/", "alias.h": "lib/util/header.h"})
        extracted = os.path.join(tmp, "extracted")
        fetch.extract_archive(paths[0], extracted, {})
        check("header resolves through the directory symlink after extraction",
              os.path.isfile(os.path.join(extracted, "include", "pkg", "util", "header.h")))

        workdir = os.path.join(tmp, "work3")
        os.makedirs(workdir)
        listed = build_git_asset(dict(entry, submodules=["vendor/rel"]), workdir)
        with tarfile.open(listed) as tf:
            listed_names = tf.getnames()
        check("listed submodule paths only",
              "vendor/rel/relative.txt" in listed_names and "vendor/sub/inner.txt" not in listed_names)

        filled = dict(entry, submodules=["vendor/rel"])
        workdir = os.path.join(tmp, "work4")
        os.makedirs(workdir)
        build_git_asset(filled, workdir)
        check("submodule commit filled for a listed submodule",
              list(filled.get("submodule_commits", {})) == ["vendor/rel"]
              and len(filled["submodule_commits"]["vendor/rel"]) == 40)
        workdir = os.path.join(tmp, "work5")
        os.makedirs(workdir)
        try:
            build_git_asset(dict(filled, submodule_commits={"vendor/rel": "0" * 40}), workdir)
            refused = False
        except (MirrorError, fetch.FetchError):
            refused = True
        check("mismatched submodule_commits refused", refused)

        listed_entry = dict(entry, submodules=["vendor/sub", "vendor/rel"])
        workdir = os.path.join(tmp, "work6")
        os.makedirs(workdir)
        try:
            build_git_asset(dict(listed_entry, allowed_origins=["file://" + tmp + "/"]), workdir)
            accepted = True
        except (MirrorError, fetch.FetchError) as exc:
            print("  " + str(exc))
            accepted = False
        check("submodules under allowed_origins accepted", accepted)
        workdir = os.path.join(tmp, "work7")
        os.makedirs(workdir)
        try:
            build_git_asset(dict(listed_entry, allowed_origins=["file://%s/t" % tmp, "file://%s/r" % tmp]),
                            workdir)
            refused = False
        except fetch.FetchError as exc:
            refused = "/sub is not under an allowed origin" in str(exc)
        check("submodule outside allowed_origins refused before it is fetched",
              refused and not os.path.exists(os.path.join(workdir, "src", "vendor", "sub", "inner.txt")))

        pins = os.path.join(tmp, "pins.json")
        with open(pins, "w") as f:
            f.write(json.dumps([entry], indent=2) + "\n")
        os.environ["NATRON_DEPS_PINS"] = pins
        record_sha256("fixture", shas[0])
        with open(pins) as f:
            check("sha256 written back with formatting kept",
                  f.read() == json.dumps([dict(entry, sha256=shas[0])], indent=2) + "\n")

        staged = os.path.join(tmp, "staged")
        os.makedirs(staged)
        blob = b"staged bytes\n"
        with open(os.path.join(staged, "blob.bin"), "wb") as f:
            f.write(blob)
        arch = {"name": "blob", "version": "1", "kind": "archive", "url": "https://example.invalid/blob.bin",
                "asset": "blob.bin", "sha256": hashlib.sha256(blob).hexdigest()}
        calls = []
        real_gh = gh

        def fake_gh(args, check=True):
            calls.append(args)
            return subprocess.CompletedProcess(args, 0, stdout="")

        globals()["gh"] = fake_gh
        try:
            wd = os.path.join(tmp, "up-good")
            result = upload_one(arch, wd, False, {}, staged)
            uploaded = [c for c in calls if c[:2] == ["release", "upload"]]
            check("--from-dir uploads the staged file", result.startswith("uploaded") and len(uploaded) == 1
                  and os.path.basename(uploaded[0][3]) == "blob.bin")
            check("--from-dir dry run names the directory",
                  staged in upload_one(arch, os.path.join(tmp, "up-dry"), True, {}, staged))
            with open(os.path.join(staged, "blob.bin"), "wb") as f:
                f.write(b"tampered\n")
            calls[:] = []
            try:
                upload_one(arch, os.path.join(tmp, "up-bad"), False, {}, staged)
                refused = False
            except MirrorError as exc:
                refused = "sha256 mismatch" in str(exc)
            check("--from-dir refuses a wrong hash without uploading",
                  refused and not any(c[:2] == ["release", "upload"] for c in calls))
            try:
                upload_one(dict(arch, sha256=None), os.path.join(tmp, "up-null"), False, {}, staged)
                refused = False
            except MirrorError:
                refused = True
            check("--from-dir refuses a null sha256", refused)
            try:
                upload_one(entry, os.path.join(tmp, "up-git"), False, {}, staged)
                refused = False
            except MirrorError:
                refused = True
            check("--from-dir refuses a git pin", refused)

            upstream = os.path.join(tmp, "upstream.bin")
            with open(upstream, "wb") as f:
                f.write(b"first upload\n")
            fresh = dict(arch, name="fresh", url="file://" + upstream, sha256=None)
            fresh_pins = os.path.join(tmp, "fresh-pins.json")
            with open(fresh_pins, "w") as f:
                f.write(json.dumps([fresh], indent=2) + "\n")
            os.environ["NATRON_DEPS_PINS"] = fresh_pins
            calls[:] = []
            result = upload_one(fresh, os.path.join(tmp, "up-fresh"), False, None)
            with open(fresh_pins) as f:
                recorded = json.load(f)[0]["sha256"]
            check("first upload of a null-sha archive measures and records its sha256",
                  result.startswith("uploaded")
                  and recorded == hashlib.sha256(b"first upload\n").hexdigest()
                  and any(c[:2] == ["release", "upload"] for c in calls))
        finally:
            globals()["gh"] = real_gh
    except (MirrorError, fetch.FetchError, OSError) as exc:
        print("FAIL: self-test aborted: %s" % exc)
        results.append(False)
    finally:
        os.environ.pop("NATRON_DEPS_PINS", None)
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        shutil.rmtree(tmp, ignore_errors=True)
    print("%d of %d self-test cases passed" % (sum(results), len(results)))
    return 0 if results and all(results) else 1


def main(argv):
    if argv[1:] == ["--self-test"]:
        return self_test()
    if len(argv) == 4 and argv[1] == "--snapshot-only":
        try:
            return snapshot_only(argv[2], argv[3])
        except (MirrorError, fetch.FetchError, OSError) as exc:
            print("mirror.py: %s" % exc, file=sys.stderr)
            return 1
    parser = argparse.ArgumentParser(description="Populate and verify the natron-deps mirror.")
    sub = parser.add_subparsers(dest="cmd", required=True)
    up = sub.add_parser("upload", help="mirror pinned downloads as release assets")
    up.add_argument("names", nargs="*")
    up.add_argument("--dry-run", action="store_true", help="report what would be uploaded; no writes")
    up.add_argument("--workdir", help="parent directory for per-pin scratch directories")
    up.add_argument("--from-dir", help="take each named archive pin's asset from this directory "
                    "instead of downloading it; the bytes must match the pinned sha256")
    ve = sub.add_parser("verify", help="check mirrored assets against the pins")
    ve.add_argument("names", nargs="*")
    ve.add_argument("--hash", action="store_true", help="hash-check assets of any size")
    args = parser.parse_args(argv[1:])
    try:
        return cmd_upload(args) if args.cmd == "upload" else cmd_verify(args)
    except (MirrorError, fetch.FetchError) as exc:
        print("mirror.py: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
