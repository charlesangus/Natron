# Pinned downloads

Every download a build needs is pinned here and fetched through `fetch.py`:
project mirror first (release assets on `charlesangus/natron-deps`), then
upstream, with the sha256 enforced on both. This directory sits under
`tools/ci/local` because that is the Docker build context.

- `pins-image.json`: inputs baked into the dev image.
- `pins-assets.json`: everything else (plugin sources, headers, runtimes, lint tools).

## Entry schema

| field | meaning |
| --- | --- |
| `name` | lookup key, unique across both files |
| `version` | release tag suffix; for git entries the first 12 characters of the commit |
| `kind` | `archive` (one file at `url`) or `git` (`repo` + full `commit`) |
| `url` | upstream URL (archive) |
| `repo`, `commit`, `submodules` | upstream repository, commit, and whether to fetch submodules (git) |
| `asset` | file name of the mirrored copy |
| `sha256` | of the file served; for git, of the mirrored snapshot tarball. `null` until measured |
| `extract` | optional hint for `--extract`: `{"strip": N}` tar components to drop, `{"format": "zip"}` |

The mirror URL is
`https://github.com/charlesangus/natron-deps/releases/download/<name>-<version>/<asset>`.

## Usage

    python3 -I fetch.py <name> <dest> [--extract]   # archive: file at dest, or directory with --extract; git: directory
    python3 -I fetch.py --list
    python3 -I fetch.py --url <name>                # print the mirror URL
    python3 -I fetch.py --self-test

`NATRON_DEPS_MIRROR_ONLY=1` forbids upstream (and a null sha256 is then an
error); `NATRON_DEPS_UPSTREAM_ONLY=1` skips the mirror;
`NATRON_DEPS_MIRROR_BASE` overrides the mirror base URL. An archive with a null
sha256 is accepted from upstream with a warning. A git entry falls back to
`git fetch --depth 1 <repo> <commit>` when the snapshot is missing or its
sha256 is null.
