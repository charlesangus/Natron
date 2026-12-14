#!/usr/bin/env bash
# Fails when the Slang or glslang release pinned for the dev image
# (tools/ci/local/deps/pins-image.json) differs from the one its
# cmake/Fetch*.cmake pins, or the mold release differs from the one
# tools/ci/local/measure-link-memory.sh downloads, so the local image and CI
# never build against different toolchains. Reads files only; no network access.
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

# Prints field $2 of pin $1, or nothing when either is missing or null.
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
compare cmake/FetchGlslang.cmake "$(cmake_value FetchGlslang.cmake NATRON_GLSLANG_VERSION)" glslang version
compare cmake/FetchGlslang.cmake "$(cmake_value FetchGlslang.cmake NATRON_GLSLANG_SHA256)" glslang sha256

measure_script="${root}/tools/ci/local/measure-link-memory.sh"
measure_value() {
    sed -n "s/^$1=\(.*\)$/\1/p" "$measure_script" | head -n 1
}
compare tools/ci/local/measure-link-memory.sh "$(measure_value MOLD_VERSION)" mold version
compare tools/ci/local/measure-link-memory.sh "$(measure_value MOLD_SHA256)" mold sha256
exit "$status"
