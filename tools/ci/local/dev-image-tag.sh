#!/usr/bin/env bash
# Prints the published dev image reference, ghcr.io/charlesangus/natron-dev:<tag>.
# The tag is the first 16 hex characters of a SHA-256 over tools/ci/local/Dockerfile
# followed by tools/ci/local/install-git-lfs.sh, tools/ci/local/build-cycles.sh,
# tools/ci/local/build-moonray.sh, tools/ci/local/deps/fetch.py and
# tools/ci/local/deps/pins-image.json, the files that decide the image's contents.
# deps/pins-assets.json is left out: the image never reads it.
# This is the only place the tag is defined; devshell.sh and the workflows call
# it, so they can never disagree about which image is current.
#
# Usage: dev-image-tag.sh [repo-root]

set -euo pipefail

root="${1:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
here="${root}/tools/ci/local"

tag="$(cat "${here}/Dockerfile" "${here}/install-git-lfs.sh" "${here}/build-cycles.sh" \
    "${here}/build-moonray.sh" "${here}/deps/fetch.py" "${here}/deps/pins-image.json" |
    sha256sum | cut -c1-16)"

echo "ghcr.io/charlesangus/natron-dev:${tag}"
