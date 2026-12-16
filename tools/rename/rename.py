#!/usr/bin/env python3
"""Rename Natron to Nucleon across a git tree, contents first and then paths.

The rules live in rules.toml and the exceptions in allowlist.txt, both next to
this script. Running it twice is a no-op.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tomllib
import zipfile
from collections import Counter
from io import BytesIO
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
LFS_POINTER_PREFIX = b"version https://git-lfs.github.com/spec/"
GITLINK_MODE = "160000"
# argparse already exits with 2 on a usage error.
EXIT_COLLISION = 3
BARE_WORD = "natron"


class RenameError(Exception):
    pass


class CollisionError(RenameError):
    pass


def glob_to_regex(glob: str) -> re.Pattern:
    out = []
    i = 0
    while i < len(glob):
        c = glob[i]
        if glob.startswith("**", i):
            out.append(".*")
            i += 2
            continue
        if c == "*":
            out.append("[^/]*")
        elif c == "?":
            out.append("[^/]")
        else:
            out.append(re.escape(c))
        i += 1
    return re.compile("".join(out) + r"\Z")


@dataclass
class Rule:
    name: str
    pattern: re.Pattern
    whole_text: re.Pattern
    replace: object
    files: list[re.Pattern] = field(default_factory=list)

    def applies_to(self, path: str) -> bool:
        return not self.files or any(g.match(path) for g in self.files)


def _compile_rule(entry: dict, section: str) -> Rule:
    name = entry.get("name")
    if not name:
        raise RenameError(f"rules: a [[{section}]] entry has no name")
    if ("literal" in entry) == ("regex" in entry):
        raise RenameError(f"rules: {name} needs exactly one of literal or regex")
    if "replace" not in entry:
        raise RenameError(f"rules: {name} has no replace")
    if "literal" in entry:
        source = re.escape(entry["literal"])
        text = entry["replace"]
        replace = lambda _m, text=text: text  # noqa: E731
    else:
        source = entry["regex"]
        replace = entry["replace"]
    try:
        pattern = re.compile(source)
        whole_text = re.compile(source, re.MULTILINE)
    except re.error as err:
        raise RenameError(f"rules: {name}: bad regex: {err}") from err
    files = [glob_to_regex(g) for g in entry.get("files", [])]
    return Rule(name, pattern, whole_text, replace, files)


def load_rules(path: Path) -> tuple[list[Rule], list[Rule]]:
    with open(path, "rb") as f:
        data = tomllib.load(f)
    unknown = set(data) - {"content", "paths"}
    if unknown:
        raise RenameError(f"rules: unknown sections {sorted(unknown)}")
    content = [_compile_rule(e, "content") for e in data.get("content", [])]
    paths = [_compile_rule(e, "paths") for e in data.get("paths", [])]
    names = [r.name for r in content + paths]
    dupes = sorted(n for n, c in Counter(names).items() if c > 1)
    if dupes:
        raise RenameError(f"rules: duplicate names {dupes}")
    return content, paths


@dataclass
class Allowlist:
    skip: list[re.Pattern] = field(default_factory=list)
    unskip: list[re.Pattern] = field(default_factory=list)
    line: list[re.Pattern] = field(default_factory=list)
    hold: list[re.Pattern] = field(default_factory=list)
    binary: list[re.Pattern] = field(default_factory=list)

    def skips(self, path: str) -> bool:
        return any(g.match(path) for g in self.skip) and not any(
            g.match(path) for g in self.unskip
        )

    def shields(self) -> list[re.Pattern]:
        return self.line + self.hold


def load_allowlist(path: Path) -> Allowlist:
    allow = Allowlist()
    with open(path, encoding="utf-8") as f:
        for number, raw in enumerate(f, 1):
            text = raw.strip()
            if not text or text.startswith("#"):
                continue
            keyword, _, value = text.partition(" ")
            value = value.strip()
            if not value:
                raise RenameError(f"{path}:{number}: missing value")
            if keyword in ("skip", "unskip", "binary"):
                getattr(allow, keyword).append(glob_to_regex(value))
            elif keyword in ("line", "hold"):
                try:
                    getattr(allow, keyword).append(re.compile(value))
                except re.error as err:
                    raise RenameError(f"{path}:{number}: bad regex: {err}") from err
            else:
                raise RenameError(f"{path}:{number}: unknown keyword {keyword!r}")
    return allow


def git(root: Path, *args: str, stdin: bytes | None = None) -> bytes:
    result = subprocess.run(
        ["git", "-C", str(root), *args],
        input=stdin,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if result.returncode != 0:
        raise RenameError(
            f"git {' '.join(args)} failed: {result.stderr.decode(errors='replace').strip()}"
        )
    return result.stdout


def tracked_files(root: Path) -> list[str]:
    files = []
    for record in git(root, "ls-files", "-z", "-s").split(b"\0"):
        if not record:
            continue
        meta, _, path = record.partition(b"\t")
        if meta.split(b" ")[0].decode() == GITLINK_MODE:
            continue
        files.append(os.fsdecode(path))
    return sorted(set(files))


def lfs_tracked(root: Path, paths: list[str]) -> set[str]:
    if not paths:
        return set()
    stdin = b"".join(os.fsencode(p) + b"\0" for p in paths)
    fields = git(root, "check-attr", "-z", "--stdin", "filter", stdin=stdin).split(b"\0")
    found = set()
    for i in range(0, len(fields) - 2, 3):
        if fields[i + 2] == b"lfs":
            found.add(os.fsdecode(fields[i]))
    return found


def changed_since(root: Path, ref: str) -> set[str]:
    base = git(root, "merge-base", ref, "HEAD").decode().strip()
    # Diffing against the work tree, not HEAD, takes in staged and unstaged edits
    # too, which is where the pre-commit guard finds its hits.
    out = git(root, "diff", "--name-only", "--relative", "-z", base)
    return {os.fsdecode(p) for p in out.split(b"\0") if p}


def _shielded_segments(line: str, shields: list[re.Pattern]) -> list[tuple[str, bool]]:
    spans = sorted(m.span() for s in shields for m in s.finditer(line) if m.end() > m.start())
    segments = []
    pos = 0
    for start, end in spans:
        if end <= pos:
            continue
        start = max(start, pos)
        if start > pos:
            segments.append((line[pos:start], False))
        segments.append((line[start:end], True))
        pos = end
    if pos < len(line) or not segments:
        segments.append((line[pos:], False))
    return segments


def rewrite_text(
    text: str, rules: list[Rule], shields: list[re.Pattern], counts: Counter
) -> str:
    active = [r for r in rules if r.whole_text.search(text)]
    if not active:
        return text
    shields = [s for s in shields if s.search(text)]
    out = []
    for raw in text.split("\n"):
        cr = raw.endswith("\r")
        line = raw[:-1] if cr else raw
        pieces = []
        for segment, protected in _shielded_segments(line, shields):
            if not protected:
                for rule in active:
                    segment, n = rule.pattern.subn(rule.replace, segment)
                    if n:
                        counts[rule.name] += n
            pieces.append(segment)
        line = "".join(pieces)
        if cr:
            line = line.replace("\n", "\r\n") + "\r"
        out.append(line)
    return "\n".join(out)


def rename_path(path: str, rules: list[Rule], counts: Counter | None = None) -> str:
    parts = []
    for part in path.split("/"):
        for rule in rules:
            if rule.applies_to(path):
                part, n = rule.pattern.subn(rule.replace, part)
                if n and counts is not None:
                    counts[rule.name] += n
        parts.append(part)
    return "/".join(parts)


def _content_kind(data: bytes) -> str:
    if data.startswith(LFS_POINTER_PREFIX):
        return "lfs"
    if b"\0" in data:
        return "binary"
    return "text"


@dataclass
class Plan:
    edits: dict[str, bytes] = field(default_factory=dict)
    moves: list[tuple[str, str]] = field(default_factory=list)
    content_counts: Counter = field(default_factory=Counter)
    path_counts: Counter = field(default_factory=Counter)


def _reference_finder(names: list[str]) -> re.Pattern | None:
    if not names:
        return None
    alternatives = "|".join(re.escape(n) for n in sorted(set(names), key=len, reverse=True))
    return re.compile(rf"(?<![\w.-])(?:{alternatives})(?![\w.-])")


def _included_renamed_files(
    root: Path, diffed: set[str], universe: list[str], path_rules: list[Rule]
) -> set[str]:
    """Files outside `diffed` that the scoped files name and that get renamed.

    A file is named by its path, or by its file name when that name itself
    changes. A renamed directory is named by any trailing part of its path, or by
    its own name unless that is only the bare word. Whatever is pulled in brings
    every file under its renamed directories, so a directory always moves whole,
    and pulled-in files are scanned in turn until nothing new turns up.
    """
    members: dict[str, set[str]] = {}
    renamed_dirs: dict[str, list[str]] = {}
    for path in universe:
        parts = path.split("/")
        dirs = []
        for depth in range(1, len(parts)):
            if rename_path(parts[depth - 1], path_rules) != parts[depth - 1]:
                directory = "/".join(parts[:depth])
                dirs.append(directory)
                members.setdefault(directory, set()).add(path)
        renamed_dirs[path] = dirs

    def with_siblings(path: str) -> set[str]:
        out = {path}
        for directory in renamed_dirs[path]:
            out |= members[directory]
        return out

    by_token: dict[str, set[str]] = {}
    for path in universe:
        name = path.rsplit("/", 1)[-1]
        if rename_path(name, path_rules) != name:
            by_token.setdefault(name, set()).update(with_siblings(path))
        if renamed_dirs[path] or rename_path(name, path_rules) != name:
            by_token.setdefault(path, set()).update(with_siblings(path))
    for directory, files in members.items():
        parts = directory.split("/")
        for start in range(len(parts)):
            token = "/".join(parts[start:])
            if start == len(parts) - 1 and parts[-1].lower() == BARE_WORD:
                continue
            by_token.setdefault(token, set()).update(files)
    finder = _reference_finder(list(by_token))
    found: set[str] = set()
    for path in diffed:
        if path in renamed_dirs:
            found |= with_siblings(path) - diffed
    if finder is None:
        return found
    pending = sorted(diffed | found)
    while pending:
        new: set[str] = set()
        for path in pending:
            full = root / path
            if full.is_symlink() or not full.is_file():
                continue
            data = full.read_bytes()
            if _content_kind(data) != "text":
                continue
            for match in finder.findall(data.decode("utf-8", "surrogateescape")):
                new.update(by_token[match] - found - diffed)
        found |= new
        pending = sorted(new)
    return found


def build_plan(
    root: Path,
    content_rules: list[Rule],
    path_rules: list[Rule],
    allow: Allowlist,
    since: str | None = None,
) -> Plan:
    universe = [p for p in tracked_files(root) if not allow.skips(p)]
    scope = universe
    if since is not None:
        present = set(universe)
        diffed = changed_since(root, since) & present
        scope = sorted(diffed | _included_renamed_files(root, diffed, universe, path_rules))
    lfs = lfs_tracked(root, scope)
    shields = allow.shields()
    plan = Plan()
    for path in scope:
        full = root / path
        if path in lfs:
            kind = "lfs"
        elif full.is_symlink():
            kind = "symlink"
        else:
            data = full.read_bytes()
            kind = _content_kind(data)
        if kind == "text":
            text = data.decode("utf-8", "surrogateescape")
            rules = [r for r in content_rules if r.applies_to(path)]
            new = rewrite_text(text, rules, shields, plan.content_counts)
            if new != text:
                plan.edits[path] = new.encode("utf-8", "surrogateescape")
        target = rename_path(path, path_rules, plan.path_counts)
        if target != path:
            plan.moves.append((path, target))
    _check_collisions(root, plan.moves)
    plan.moves.sort(key=lambda m: (-m[0].count("/"), m[0]))
    return plan


def _check_collisions(root: Path, moves: list[tuple[str, str]]) -> None:
    claimed: dict[str, str] = {}
    problems = []
    for old, new in moves:
        if new in claimed:
            problems.append(f"{claimed[new]} and {old} would both become {new}")
        elif os.path.lexists(root / new):
            problems.append(f"{old} would overwrite existing {new}")
        claimed.setdefault(new, old)
    if problems:
        raise CollisionError("path collision:\n  " + "\n  ".join(problems))


def apply_plan(root: Path, plan: Plan) -> None:
    for path, data in plan.edits.items():
        (root / path).write_bytes(data)
    for old, new in plan.moves:
        (root / new).parent.mkdir(parents=True, exist_ok=True)
        git(root, "mv", "--", old, new)
        parent = (root / old).parent
        while parent != root:
            try:
                parent.rmdir()
            except OSError:
                break
            parent = parent.parent


def report(plan: Plan, dry_run: bool, out=sys.stdout) -> None:
    verb = "would change" if dry_run else "changed"
    print("content rules:", file=out)
    for name, count in sorted(plan.content_counts.items()):
        print(f"  {count:7d}  {name}", file=out)
    print("path rules:", file=out)
    for name, count in sorted(plan.path_counts.items()):
        print(f"  {count:7d}  {name}", file=out)
    print(f"files whose content {verb} ({len(plan.edits)}):", file=out)
    for path in sorted(plan.edits):
        print(f"  {path}", file=out)
    print(f"path renames ({len(plan.moves)}):", file=out)
    for old, new in sorted(plan.moves):
        print(f"  {old} -> {new}", file=out)


GUARD = re.compile(r"(?i)natron|fr\.inria")
GUARD_BYTES = re.compile(rb"(?i)natron|fr\.inria")
CHECK_HINT = (
    "Run `python3 tools/rename/rename.py --changed-since origin/main` to rename them.\n"
    "Hits the rename leaves alone (allowlist `hold` spans) need a hand edit, binary\n"
    "files (`binary content`, `zip member`) need regenerating, and a mention that must\n"
    "stay needs a `line` or `skip` entry in tools/rename/allowlist.txt."
)


@dataclass
class Hit:
    path: str
    line: int
    text: str

    def __str__(self) -> str:
        if self.line == 0:
            return f"{self.path}: {self.text}"
        return f"{self.path}:{self.line}: {self.text.strip()}"


def _unshielded(line: str, shields: list[re.Pattern]) -> str:
    return "".join(s for s, protected in _shielded_segments(line, shields) if not protected)


def scan_name(path: str) -> list[Hit]:
    return [Hit(path, 0, "file name")] if GUARD.search(path) else []


def scan_binary(path: str, data: bytes) -> list[Hit]:
    """Report binary files that carry the name, since no rule can rewrite them.

    Zip members are read one by one, because a deflated member hides its text
    from a plain byte search.
    """
    if data.startswith(b"PK\x03\x04"):
        try:
            with zipfile.ZipFile(BytesIO(data)) as archive:
                members = [
                    info.filename
                    for info in archive.infolist()
                    if GUARD.search(info.filename) or GUARD_BYTES.search(archive.read(info))
                ]
            return [Hit(path, 0, f"zip member {name}") for name in members]
        except (zipfile.BadZipFile, NotImplementedError, OSError, EOFError):
            pass
    return [Hit(path, 0, "binary content")] if GUARD_BYTES.search(data) else []


def scan_text(path: str, data: bytes, allow: Allowlist) -> list[Hit]:
    hits = scan_name(path)
    kind = _content_kind(data)
    if kind == "binary":
        if any(g.match(path) for g in allow.binary):
            return hits
        return hits + scan_binary(path, data)
    if kind != "text":
        return hits
    text = data.decode("utf-8", "surrogateescape")
    if not GUARD.search(text):
        return hits
    shields = [s for s in allow.line if s.search(text)]
    for number, raw in enumerate(text.split("\n"), 1):
        line = raw.rstrip("\r")
        if GUARD.search(line) and GUARD.search(_unshielded(line, shields)):
            hits.append(Hit(path, number, line))
    return hits


def _read_index_blobs(root: Path, paths: list[str]) -> dict[str, bytes]:
    stdin = b"".join(b":" + os.fsencode(p) + b"\n" for p in paths)
    out = git(root, "cat-file", "--batch", stdin=stdin)
    blobs = {}
    pos = 0
    for path in paths:
        end = out.index(b"\n", pos)
        header = out[pos:end]
        pos = end + 1
        if header.endswith((b" missing", b" ambiguous")):
            continue
        size = int(header.split(b" ")[2])
        blobs[path] = out[pos : pos + size]
        pos += size + 1
    return blobs


def _expand_check_args(root: Path, args: list[str]) -> list[str]:
    tracked = tracked_files(root)
    cwd = Path.cwd().resolve()
    base = cwd if cwd == root or root in cwd.parents else root
    found = set()
    for arg in args:
        candidate = Path(arg)
        if not candidate.is_absolute():
            candidate = base / candidate
        rel = os.path.relpath(os.path.abspath(candidate), root).replace(os.sep, "/")
        if rel.startswith("../"):
            raise RenameError(f"{arg} is outside {root}")
        if candidate.is_dir() and not candidate.is_symlink():
            prefix = "" if rel == "." else rel + "/"
            found.update(p for p in tracked if p.startswith(prefix))
        elif os.path.lexists(candidate):
            found.add(rel)
    return sorted(found)


def check(root: Path, allow: Allowlist, paths: list[str] | None, staged: bool) -> list[Hit]:
    if staged:
        out = git(root, "diff", "--cached", "--name-only", "--relative", "-z", "--diff-filter=ACMR")
        staged_paths = {os.fsdecode(p) for p in out.split(b"\0") if p}
        files = sorted(staged_paths.intersection(tracked_files(root)))
    elif paths:
        files = _expand_check_args(root, paths)
    else:
        files = tracked_files(root)
    files = [p for p in files if not allow.skips(p)]
    lfs = lfs_tracked(root, files)
    blobs = _read_index_blobs(root, [p for p in files if p not in lfs]) if staged else {}
    hits = []
    for path in files:
        if path in lfs:
            hits.extend(scan_name(path))
            continue
        full = root / path
        if staged:
            data = blobs.get(path, b"")
        elif full.is_symlink():
            data = os.fsencode(os.readlink(full))
        elif full.is_file():
            data = full.read_bytes()
        else:
            continue
        hits.extend(scan_text(path, data, allow))
    return hits


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path.cwd(), help="tree to rename (default: cwd)")
    parser.add_argument("--dry-run", action="store_true", help="report what would change, write nothing")
    parser.add_argument(
        "--changed-since",
        metavar="REF",
        help="only touch files changed since the merge base of REF and HEAD, committed or "
        "not, plus the renamed files they name and whole renamed directories they touch",
    )
    parser.add_argument(
        "--check",
        nargs="*",
        metavar="PATH",
        help="rename nothing; report natron or fr.inria mentions outside the allowlist in "
        "PATHs (files or directories), or in every tracked file, and exit 1 if any",
    )
    parser.add_argument(
        "--staged",
        action="store_true",
        help="with --check (implied), scan the staged content of the staged files only",
    )
    parser.add_argument("--rules", type=Path, default=HERE / "rules.toml")
    parser.add_argument("--allowlist", type=Path, default=HERE / "allowlist.txt")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    if args.check is not None or args.staged:
        if args.staged and args.check:
            parser.error("--staged takes no paths")
        if args.dry_run or args.changed_since:
            parser.error("--check does not combine with --dry-run or --changed-since")
        try:
            allow = load_allowlist(args.allowlist)
            hits = check(root, allow, args.check, args.staged)
        except RenameError as err:
            print(f"rename.py: {err}", file=sys.stderr)
            return 1
        for hit in hits:
            print(hit)
        if hits:
            print(f"rename.py: {len(hits)} mention(s) of natron or fr.inria.\n{CHECK_HINT}", file=sys.stderr)
            return 1
        return 0

    try:
        content_rules, path_rules = load_rules(args.rules)
        allow = load_allowlist(args.allowlist)
        plan = build_plan(root, content_rules, path_rules, allow, args.changed_since)
        if not args.dry_run:
            apply_plan(root, plan)
    except CollisionError as err:
        print(f"rename.py: {err}", file=sys.stderr)
        return EXIT_COLLISION
    except RenameError as err:
        print(f"rename.py: {err}", file=sys.stderr)
        return 1
    report(plan, args.dry_run)
    return 0


if __name__ == "__main__":
    sys.exit(main())
