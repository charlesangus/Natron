#!/usr/bin/env python3
"""Select the gtest suites and test targets a branch's test changes touch.

Suites are every suite defined in a Tests/**/*.cpp the branch changed (committed since the merge
base with the base ref, modified in the working tree, or untracked), plus whatever --tests
matches. Prints JSON {"regex", "targets", "suites"}: regex is for `ctest -R`, targets are the
test binaries to build.

Base ref: --base if given; else the current branch's upstream when that is a feature/* branch;
else origin/main (main when there is no origin/main).

Targets: each changed test file maps to Tests or GuiTests through the object path in the compile
database; a file the database does not list selects both. With no changed test file the target is
Tests when nothing is selected, and both when only --tests selects suites, since the regex cannot
say which binary holds them.
"""

import argparse
import json
import os
import re
import subprocess
import sys

ALL_TARGETS = ["Tests", "GuiTests"]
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


def changed_files(root, base):
    files = set()
    merge_base = git(root, "merge-base", base, "HEAD", check=False)
    diff_base = merge_base.strip() if merge_base else "HEAD"
    files.update(git(root, "diff", "--name-only", diff_base).split())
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
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    base = args.base or detect_base(root)
    files = changed_files(root, base)
    compiled = load_targets(args.compdb or default_compdb(root))

    suites = set()
    targets = set()
    for rel in files:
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
        names = "|".join(sorted(suites))
        parts.append("^([^/]+/)?(%s)([./].*)?$" % names)
    if args.tests:
        parts.append(args.tests)
    regex = "|".join("(%s)" % p for p in parts)

    if not regex:
        targets = {"Tests"}
    elif not targets:
        targets = set(ALL_TARGETS)
    result = {
        "regex": regex,
        "targets": [t for t in ALL_TARGETS if t in targets],
        "suites": sorted(suites),
    }
    print(json.dumps(result))


if __name__ == "__main__":
    main()
