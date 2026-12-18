#!/usr/bin/env bash
# Installs a pinned git-lfs release into /usr/local/bin. aswf/ci-vfxall ships
# git without git-lfs and has no reachable distro package repository, so the
# dev image bakes it in with this script, and the jobs that run on the bare
# ASWF image call it before pulling the LFS-tracked test fixtures.
#
# The release is the git-lfs pin, fetched with deps/fetch.py. NATRON_DEPS_FETCH overrides the path of
# fetch.py (default: deps/fetch.py next to this script); NATRON_DEPS_PINS and NATRON_DEPS_MIRROR_ONLY
# are passed through to it.
#
# Usage: install-git-lfs.sh

set -euo pipefail

fetch="${NATRON_DEPS_FETCH:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/deps/fetch.py}"
version="$(python3 -I "$fetch" --list | awk -F'\t' '$1 == "git-lfs" { print $2 }')"
if [ -z "$version" ]; then
    echo "install-git-lfs.sh: no git-lfs pin" >&2
    exit 1
fi

work="$(mktemp -d)"
trap 'rm -rf "${work:?}"' EXIT

python3 -I "$fetch" git-lfs "${work}/git-lfs" --extract
install -m 0755 "${work}/git-lfs/git-lfs-${version}/git-lfs" /usr/local/bin/git-lfs
git lfs version
