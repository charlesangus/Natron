#!/usr/bin/env bash
# Fails when a toolchain pinned for the dev image
# (tools/ci/local/deps/pins-image.json) differs from another copy of the pin,
# so the local image and CI never build against different toolchains:
#   - Slang: cmake/FetchSlang.cmake
#   - clang-format: .git-hooks/pre-commit, tools/install-git-hooks.sh, the pip
#     versions in README.md and tools/ci/local/README.md, and the pins entry's
#     url and asset. CI reads the pin through clang-format-check.sh, so the
#     workflows carry no copy.
# The openmoonray pin must also carry the mcrt_computation Watcher fix, which
# is checked through the GitHub API. It is skipped with a notice when GitHub
# is unreachable or, outside CI, when gh or its token is missing; in CI a
# missing gh or GH_TOKEN fails. Everything else reads files only.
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

readme_pin() {
    sed -n 's/.*clang-format==\([0-9][0-9.]*\).*/\1/p' "${root}/$1" | sort -u
}

compare .git-hooks/pre-commit "$(script_pin .git-hooks/pre-commit)" clang-format version
compare tools/install-git-hooks.sh "$(script_pin tools/install-git-hooks.sh)" clang-format version
compare README.md "$(readme_pin README.md)" clang-format version
compare tools/ci/local/README.md "$(readme_pin tools/ci/local/README.md)" clang-format version
compare "pins-image.json url" "$(pin_value clang-format url | wheel_version)" clang-format version
compare "pins-image.json asset" "$(pin_value clang-format asset | wheel_version)" clang-format version

# The pinned openmoonray super-repo carries mcrt_computation as a submodule.
# Its Watcher fix changes state and notifies under the mutex; without it a
# MoonRay session can sleep forever in Watcher::boot after a lost wakeup. A
# re-pin that moves the submodule to a commit without the fix brings the hang
# back, so the submodule commit must descend from the fix.
# CHECK_IMAGE_PINS_MCRT_SHA replaces the pinned commit, for testing the check.
readonly watcher_fix_sha=2a06ad43
readonly mcrt_computation_repo=charlesangus/mcrt_computation

skip_watcher_fix() {
    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        echo "::warning::check-image-pins: $1"
    else
        echo "check-image-pins: notice: $1" >&2
    fi
}

check_watcher_fix() {
    local sha="${CHECK_IMAGE_PINS_MCRT_SHA:-}" compare_status
    if [ -z "$sha" ]; then
        sha="$(python3 -I -c '
import json, sys
with open(sys.argv[1]) as f:
    for entry in json.load(f):
        if entry["name"] == "openmoonray":
            print(entry.get("submodule_commits", {}).get("moonray/moonray_arras/mcrt_computation", ""))
' "$pins_file")"
    fi
    if [ -z "$sha" ]; then
        echo "check-image-pins: pins-image.json has no openmoonray mcrt_computation submodule commit" >&2
        status=1
        return
    fi
    local skipped="skipping the mcrt_computation Watcher fix check"
    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        if ! command -v gh >/dev/null 2>&1 || [ -z "${GH_TOKEN:-${GITHUB_TOKEN:-}}" ]; then
            echo "check-image-pins: gh or GH_TOKEN is missing in CI, so the mcrt_computation Watcher fix cannot be checked; give the step GH_TOKEN: \${{ github.token }}" >&2
            status=1
            return
        fi
    elif ! command -v gh >/dev/null 2>&1; then
        echo "check-image-pins: notice: ${skipped} (gh is not installed)" >&2
        return
    fi
    local reply
    if ! gh api rate_limit >/dev/null 2>&1; then
        skip_watcher_fix "${skipped} (GitHub's API is unreachable, or gh has no token)"
        return
    fi
    if ! reply="$(gh api "repos/${mcrt_computation_repo}/compare/${watcher_fix_sha}...${sha}" --jq .status 2>&1)"; then
        case "$reply" in
        *"HTTP 404"* | *"HTTP 422"*)
            echo "check-image-pins: GitHub knows no mcrt_computation commit ${sha} to compare with the Watcher fix ${watcher_fix_sha}; is it pushed to ${mcrt_computation_repo}? (${reply})" >&2
            status=1
            ;;
        *)
            skip_watcher_fix "${skipped} (the compare call failed: ${reply})"
            ;;
        esac
        return
    fi
    compare_status="${reply##*$'\n'}"
    case "$compare_status" in
    ahead | identical) ;;
    *)
        echo "check-image-pins: openmoonray's mcrt_computation ${sha} lacks the Watcher fix ${watcher_fix_sha} (change state and notify under the mutex; compare status '${compare_status}'). Re-pin to a commit that contains it." >&2
        status=1
        ;;
    esac
}

check_watcher_fix

exit "$status"
