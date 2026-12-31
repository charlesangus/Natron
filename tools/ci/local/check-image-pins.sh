#!/usr/bin/env bash
# Fails when a toolchain pinned for the dev image
# (tools/ci/local/deps/pins-image.json) differs from another copy of the pin,
# so the local image and CI never build against different toolchains:
#   - Slang: cmake/FetchSlang.cmake
#   - clang-format: .git-hooks/pre-commit, tools/install-git-hooks.sh, the
#     README and the pins entry's url and asset. The Format job in
#     .github/workflows/checks.yml must install through clang-format-check.sh,
#     which reads the pin.
# Reads files only; no network access.
#
# Usage: check-image-pins.sh [repo-root]

set -euo pipefail

root="${1:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)}"
pins_file="${root}/tools/ci/local/deps/pins-image.json"

cmake_value() {
    # Value may sit on the line after "set(NAME".
    tr '\n' ' ' <"${root}/cmake/$1" |
        sed -n "s/.*set( *$2 *\"\([^\"]*\)\".*/\1/p"
}

pin_value() {
    python3 -I -c '
import json, sys
with open(sys.argv[3]) as f:
    for entry in json.load(f):
        if entry["name"] == sys.argv[1] and entry.get(sys.argv[2]) is not None:
            print(entry[sys.argv[2]])
' "$1" "$2" "$pins_file"
}

status=0
# compare <source description> <wanted value> <pin> <field>
compare() {
    local source="$1" want="$2" pin="$3" field="$4" have
    have="$(pin_value "$pin" "$field")"
    if [ -z "$want" ] || [ -z "$have" ]; then
        echo "check-image-pins: could not read ${pin} ${field} (${source}='${want}', pins-image.json='${have}')" >&2
        status=1
    elif [ "$want" != "$have" ]; then
        echo "check-image-pins: ${pin} ${field} differs: ${source}='${want}' tools/ci/local/deps/pins-image.json='${have}'" >&2
        status=1
    fi
}

compare cmake/FetchSlang.cmake "$(cmake_value FetchSlang.cmake NATRON_SLANG_VERSION)" slang version
compare cmake/FetchSlang.cmake "$(cmake_value FetchSlang.cmake NATRON_SLANG_SHA256)" slang sha256

script_pin() {
    sed -n 's/^PIN_VERSION="\([^"]*\)".*/\1/p' "${root}/$1" | head -n1
}

wheel_version() {
    sed -n 's/.*clang_format-\([0-9][^-]*\)-.*\.whl.*/\1/p' | head -n1
}

compare .git-hooks/pre-commit "$(script_pin .git-hooks/pre-commit)" clang-format version
compare tools/install-git-hooks.sh "$(script_pin tools/install-git-hooks.sh)" clang-format version
compare tools/ci/local/README.md "$(sed -n 's/.*clang-format==\([0-9][0-9.]*\).*/\1/p' "${root}/tools/ci/local/README.md" | sort -u)" clang-format version
compare "pins-image.json url" "$(pin_value clang-format url | wheel_version)" clang-format version
compare "pins-image.json asset" "$(pin_value clang-format asset | wheel_version)" clang-format version

# The installed version is whatever clang-format-check.sh reads from the pins file,
# so a literal version or wheel in the workflow would be a second, unchecked pin.
if ! sed -n '/name: Install clang-format/,/^      - name:/p' "${root}/.github/workflows/checks.yml" |
    grep -q 'tools/ci/local/clang-format-check.sh install'; then
    echo "check-image-pins: .github/workflows/checks.yml Install clang-format step does not run tools/ci/local/clang-format-check.sh install" >&2
    status=1
fi

exit "$status"
