# Pinned downloads

Every download a build needs is pinned here and fetched through `fetch.py`:
project mirror first (release assets on `charlesangus/natron-deps`), then
upstream, with the sha256 enforced on both. This directory sits under
`tools/ci/local` because that is the Docker build context.

- `pins-image.json`: inputs baked into the dev image.
- `pins-assets.json`: everything else (plugin sources, headers, runtimes, lint and packaging tools).

## Entry schema

| field | meaning |
| --- | --- |
| `name` | lookup key, unique across both files |
| `version` | release tag suffix; for git entries the first 12 characters of the commit, plus `-N` when a corrected snapshot of the same commit replaces an earlier asset |
| `kind` | `archive` (one file at `url`) or `git` (`repo` + full `commit`) |
| `url` | upstream URL (archive) |
| `repo`, `commit`, `submodules` | upstream repository, commit, and which submodules to fetch (git): `true` for all, recursively, or a list of paths, initialised non-recursively |
| `asset` | file name of the mirrored copy |
| `sha256` | of the file served; for git, of the mirrored snapshot tarball. `null` until measured |
| `allowed_origins` | optional (git, with a list of `submodules`): URL prefixes the repository and every listed submodule URL must start with, checked before git contacts them |
| `extract` | optional hint for `--extract`: `{"strip": N}` tar components to drop, `{"format": "zip"}` |

The mirror URL is
`https://github.com/charlesangus/natron-deps/releases/download/<name>-<version>/<asset>`.

## Usage

    python3 -I fetch.py <name> <dest> [--extract]   # archive: file at dest, or directory with --extract; git: directory
    python3 -I fetch.py <name> <dest> --extract --only <path> [--only <path>...]   # just those members, paths after the strip
    python3 -I fetch.py --list
    python3 -I fetch.py --url <name>                # print the mirror URL
    python3 -I fetch.py --self-test

`NATRON_DEPS_MIRROR_ONLY=1` forbids upstream; `NATRON_DEPS_UPSTREAM_ONLY=1`
skips the mirror; `NATRON_DEPS_MIRROR_BASE` overrides the mirror base URL. An
archive with a null sha256 is refused; `mirror.py upload` measures it. A git
entry falls back to `git fetch --depth 1 <repo> <commit>` when the snapshot is
missing or its sha256 is null, except under `NATRON_DEPS_MIRROR_ONLY=1`.

## Populating the mirror

`mirror.py` uploads the pinned bytes as release assets (one release per
`<name>-<version>`) and needs `gh` authenticated with write access:

    python3 -I mirror.py upload --dry-run           # what is missing, no writes
    python3 -I mirror.py upload [names...] [--workdir DIR] [--from-dir DIR]
    python3 -I mirror.py verify [names...] [--hash]
    python3 -I mirror.py --self-test
    python3 -I mirror.py --snapshot-only <name> <out>   # build a git pin's snapshot into an empty dir; no upload

`upload` creates the public `charlesangus/natron-deps` repository if it is
missing. An archive is downloaded upstream and its pinned sha256 enforced; a
null sha256 is measured, warned about, and recorded in the pins file. A git
pin is fetched (with its submodules, per the pin) and packed as a `tar.gz` with no
`.git` entries, symlinks (including symlinks to directories) kept as links, sorted members, zeroed ownership and times, and a zero gzip
mtime; its sha256 is recorded in the pins file after the upload succeeds.
Reproducing the same bytes later also needs the same zlib, so the pinned
sha256, not a rebuild, is the authority. An existing asset is never replaced
(a pinned file must not change), and anything over 2 GB is refused. Each
pin's scratch directory is removed after its upload.

A host that cannot reach an upstream (the sandbox and nuget.org, for one) stages
through a runner. Dispatch Dev image with `stage_pins` set to the pin names; the
`stage-pins` job downloads each from upstream, checks it against the pin's sha256
and publishes the `staged-pins` artifact (kept 3 days). Download that artifact
and run `mirror.py upload --from-dir DIR <names...>`: each named archive pin
takes `DIR/<asset>` instead of a download, and a missing file, a null pin sha256
or a hash mismatch is refused before anything is uploaded. Git pins are refused.

`verify` exits non-zero for a missing release or asset, an empty asset, a
sha256 mismatch, or a pin whose sha256 is still null. Assets under 200 MB are
hash-checked by default; `--hash` checks all of them.
