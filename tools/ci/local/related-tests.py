#!/usr/bin/env python3
"""Select the gtest suites and test targets a branch's test changes touch.

Suites are every suite defined in a Tests/**/*.cpp the branch changed (committed since the merge
base with the base ref, modified in the working tree, or untracked; with --committed-only, only
committed changes), plus whatever --tests matches. Prints JSON {"regex", "targets", "suites"}: regex is for `ctest -R`, targets are the
test binaries to build.

Base ref: --base if given; else the current branch's upstream when that is a feature/* branch;
else origin/main (main when there is no origin/main).

Targets: each changed test file maps to Tests, GuiTests or GpuTests through the object path in the
compile database; a file the database does not list selects all three. --tests selects all three
whatever the changed files select, since the regex cannot say which binary holds its suites. With
nothing selected the target is Tests.
"""

import argparse
import json
import os
import re
import subprocess
import sys

ALL_TARGETS = ["Tests", "GuiTests", "GpuTests"]
MACRO_RE = re.compile(r"\b(?:TEST|TEST_F|TEST_P|TYPED_TEST|TYPED_TEST_P)\s*\(\s*([A-Za-z_]\w*)")
TARGET_RE = re.compile(r"CMakeFiles/([^/]+)\.dir/")


def git(root, *args, check=True):
    proc = subprocess.run(
        ["git", "-C", root, *args], capture_output=True, text=True, check=False
    )
    if check and proc.returncode != 0:
        sys.exit("git %s failed: %s" % (" ".join(args), proc.stderr.strip()))
    return proc.stdout if proc.returncode == 0 else None


def detect_base(root):
    upstream = git(root, "rev-parse", "--abbrev-ref", "@{u}", check=False)
    if upstream and re.match(r"^[^/]+/feature/", upstream.strip()):
        return upstream.strip()
    if git(root, "rev-parse", "--verify", "-q", "origin/main", check=False):
        return "origin/main"
    return "main"


def changed_files(root, base, committed_only):
    files = set()
    merge_base = git(root, "merge-base", base, "HEAD", check=False)
    if not merge_base:
        sys.exit("related-tests.py: cannot find the merge base of %s and HEAD; pass --base" % base)
    if committed_only:
        files.update(git(root, "diff", "--name-only", merge_base.strip(), "HEAD").split())
    else:
        files.update(git(root, "diff", "--name-only", merge_base.strip()).split())
        files.update(git(root, "ls-files", "--others", "--exclude-standard").split())
    return sorted(f for f in files if f.startswith("Tests/") and f.endswith(".cpp"))


def suites_in(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return set(MACRO_RE.findall(handle.read()))


def default_compdb(root):
    common = git(root, "rev-parse", "--path-format=absolute", "--git-common-dir").strip()
    return os.path.join(os.path.dirname(common), "build", "fast", "compile_commands.json")


def load_targets(compdb):
    """Map every compiled file's path to the set of test targets it is built into."""
    by_suffix = {}
    try:
        with open(compdb, encoding="utf-8") as handle:
            entries = json.load(handle)
    except (OSError, ValueError):
        return by_suffix
    for entry in entries:
        match = TARGET_RE.search(entry.get("output", ""))
        if match and match.group(1) in ALL_TARGETS:
            by_suffix.setdefault(entry["file"], set()).add(match.group(1))
    return by_suffix


def targets_for(rel, compiled):
    # The database may come from another checkout, so match on the path below the checkout.
    suffix = "/" + rel
    found = set()
    for path, targets in compiled.items():
        if path.endswith(suffix):
            found |= targets
    return found or set(ALL_TARGETS)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--root", default=".", help="checkout to inspect (default: cwd)")
    parser.add_argument("--base", help="ref the branch is compared against (see above)")
    parser.add_argument("--tests", default="", help="extra ctest -R regex to select suites")
    parser.add_argument("--compdb", help="compile_commands.json (default: main checkout build/fast)")
    parser.add_argument(
        "--committed-only",
        action="store_true",
        help="ignore working-tree and untracked changes, for a run that builds the pushed HEAD",
    )
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    base = args.base or detect_base(root)
    files = changed_files(root, base, args.committed_only)
    compiled = load_targets(args.compdb or default_compdb(root))

    suites = set()
    targets = set()
    for rel in files:
        if args.committed_only:
            source = git(root, "show", "HEAD:" + rel, check=False)
            if source is None:
                continue
            found = set(MACRO_RE.findall(source))
        else:
            path = os.path.join(root, rel)
            if not os.path.isfile(path):
                continue
            found = suites_in(path)
        if found:
            suites |= found
            targets |= targets_for(rel, compiled)

    parts = []
    if suites:
        # A ctest entry is a suite as the binary lists it: "Suite", "Instance/Suite" for
        # parameterised suites and "Suite/0" for typed ones; "Suite.Case" entries also match.
        # Tests/Gpu/CMakeLists.txt registers GpuTests twice, under the "Gpu." and
        # "GpuNoPushDescriptor." prefixes.
        names = "|".join(sorted(suites))
        parts.append(r"^(Gpu(NoPushDescriptor)?\.)?([^/]+/)?(%s)([./].*)?$" % names)
    if args.tests:
        parts.append(args.tests)
        targets = set(ALL_TARGETS)
    regex = "|".join("(%s)" % p for p in parts)

    if not regex:
        targets = {"Tests"}
    result = {
        "regex": regex,
        "targets": [t for t in ALL_TARGETS if t in targets],
        "suites": sorted(suites),
    }
    print(json.dumps(result))


if __name__ == "__main__":
    main()
