#!/usr/bin/env bash
#
# Measure the peak memory and wall time of the debug Tests link under each
# candidate linker setting, by re-running only that link step of an existing
# debug build tree. Run it where the tree was built (inside natron-dev, or the
# remote-build job's container); the tree's own Tests/Tests is left untouched.
#
# Usage:
#   tools/ci/local/measure-link-memory.sh [--build-dir <dir>] [--out <dir>] [--split-dwarf]
#
#   --build-dir <dir> -> a configured debug tree (default build/debug). Any Tests
#                        input that is out of date is built first, without the
#                        Tests link itself, so a tree whose build died in that
#                        link can still be measured.
#   --out <dir>       -> where link-memory.md, the per-link logs in logs/ and the
#                        downloaded linkers in tools/ go (default build/link-memory).
#   --split-dwarf     -> also build a full debug tree with -gsplit-dwarf and the
#                        low-memory option OFF (through build.sh, ccache off) and
#                        measure its Tests link the same way, with --gdb-index for
#                        lld and mold. This adds a full build and the disk its
#                        tree uses.
#
# The "-g" rows need objects with plain -g DWARF and a plain GNU ld link line, which
# a tree configured with NATRON_DEBUG_LINK_LOW_MEMORY=ON (the default) is not. When
# --build-dir was configured that way, the "-g" baseline is therefore built in its own
# scratch tree (build.sh debug with the option OFF, ccache off), and --build-dir itself
# is measured as a single "as configured" row, labelled with the linker CMake chose.
# A --build-dir configured with the option OFF is used as the baseline directly.
#
# Options measured on the baseline tree: GNU ld; -Wl,--no-keep-memory; that plus
# -Wl,--reduce-memory-overheads; -fuse-ld=lld; -fuse-ld=mold. lld and mold come
# from PATH when present, otherwise pinned release binaries are downloaded into
# <out>/tools (dnf cannot reach a repository from natron-dev, github.com can).
#
# Environment:
#   NATRON_BUILD_JOBS  ninja -j for bringing the Tests inputs up to date, and the
#                      build concurrency reported in the table (default nproc).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../../.." >/dev/null 2>&1 && pwd)"

MOLD_VERSION=3.0.0
MOLD_URL="https://github.com/rui314/mold/releases/download/v${MOLD_VERSION}/mold-${MOLD_VERSION}-x86_64-linux.tar.gz"
MOLD_SHA256=6c90d4a474c7c0409dfb575be03a5345878ac14fdba18de8b40fa58c60121189
LLVM_VERSION=21.1.8
LLVM_URL="https://github.com/llvm/llvm-project/releases/download/llvmorg-${LLVM_VERSION}/LLVM-${LLVM_VERSION}-Linux-X64.tar.xz"
LLVM_SHA256=b3b7f2801d15d50736acea3c73982994d025b01c2f035b91ae3b49d1b575732b

BUILD_DIR="${REPO_ROOT}/build/debug"
OUT_DIR="${REPO_ROOT}/build/link-memory"
SPLIT_DWARF=0

usage() {
    sed -n '2,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)
            [[ $# -ge 2 ]] || { usage >&2; exit 1; }
            BUILD_DIR="$(cd "$2" && pwd)"
            shift 2
            ;;
        --out)
            [[ $# -ge 2 ]] || { usage >&2; exit 1; }
            mkdir -p "$2"
            OUT_DIR="$(cd "$2" && pwd)"
            shift 2
            ;;
        --split-dwarf)
            SPLIT_DWARF=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "measure-link-memory.sh: unknown argument '$1'" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if [[ "${OUT_DIR}" =~ [[:space:]] ]]; then
    echo "measure-link-memory.sh: --out must not contain whitespace (it is spliced into the link command)" >&2
    exit 1
fi
if [[ ! -f "${BUILD_DIR}/build.ninja" ]]; then
    echo "measure-link-memory.sh: ${BUILD_DIR} has no build.ninja; build the debug preset first" >&2
    exit 1
fi

JOBS="${NATRON_BUILD_JOBS:-$(nproc)}"
TOOLS="${OUT_DIR}/tools"
LOGS="${OUT_DIR}/logs"
TABLE="${OUT_DIR}/link-memory.md"
mkdir -p "${TOOLS}/bin" "${LOGS}" "${OUT_DIR}/bin"
export PATH="${TOOLS}/bin:${PATH}"

meminfo_mib() {
    awk -v key="$1:" '$1 == key { printf "%d", $2 / 1024 }' /proc/meminfo
}

fetch_mold() {
    local tarball="${TOOLS}/mold.tar.gz"
    curl -fsSL --retry 3 -o "${tarball}" "${MOLD_URL}"
    echo "${MOLD_SHA256}  ${tarball}" | sha256sum -c - >/dev/null
    mkdir -p "${TOOLS}/mold"
    tar -xzf "${tarball}" -C "${TOOLS}/mold" --strip-components=1
    ln -sfn ../mold/bin/mold "${TOOLS}/bin/ld.mold"
}

# The LLVM tarball is about 2 GB, so it is streamed: only lld is unpacked and the
# checksum is taken on the same stream, then the unpacked lld is discarded on a mismatch.
fetch_lld() {
    local fifo="${TOOLS}/llvm.fifo" sum_file="${TOOLS}/llvm.sha256" sum_pid
    mkdir -p "${TOOLS}/llvm"
    rm -f "${fifo}"
    mkfifo "${fifo}"
    sha256sum <"${fifo}" >"${sum_file}" &
    sum_pid=$!
    curl -fsSL --retry 3 "${LLVM_URL}" | tee "${fifo}" \
        | tar -xJ -C "${TOOLS}/llvm" --strip-components=1 --wildcards '*/bin/lld' || true
    wait "${sum_pid}"
    rm -f "${fifo}"
    if [[ "$(cut -d' ' -f1 "${sum_file}")" != "${LLVM_SHA256}" || ! -x "${TOOLS}/llvm/bin/lld" ]]; then
        rm -rf "${TOOLS:?}/llvm"
        echo "measure-link-memory.sh: LLVM ${LLVM_VERSION} download failed or did not match its checksum" >&2
        return 1
    fi
    ln -sfn ../llvm/bin/lld "${TOOLS}/bin/ld.lld"
}

# A linker that cannot be fetched only fails its own rows.
command -v ld.mold >/dev/null 2>&1 || fetch_mold || echo "measure-link-memory.sh: no mold; its rows will fail" >&2
command -v ld.lld >/dev/null 2>&1 || fetch_lld || echo "measure-link-memory.sh: no lld; its rows will fail" >&2

# Build one tree's Tests inputs (everything the link reads) without running the link.
prepare_inputs() {
    local dir="$1"
    local -a inputs
    mapfile -t inputs < <(ninja -C "${dir}" -t query Tests/Tests | awk '
        /^  input:/ { take = 1; next }
        /^  [^ ]/ { take = 0 }
        take { for (i = 1; i <= NF; i++) if ($i != "|" && $i != "||" && $i != "|@") print $i }')
    if [[ ${#inputs[@]} -eq 0 ]]; then
        echo "measure-link-memory.sh: ninja lists no inputs for Tests/Tests in ${dir}" >&2
        return 1
    fi
    ninja -C "${dir}" -j "${JOBS}" "${inputs[@]}"
}

# ninja appends .ninja_log lines as edges finish, so end times rise within one
# build and drop where the next build starts; overlap is only counted in the
# build that last linked Tests/Tests.
link_overlap() {
    local log="$1/.ninja_log"
    [[ -f "${log}" ]] || { echo "no .ninja_log"; return; }
    awk -F'\t' '
        /^#/ { next }
        {
            if (n > 0 && $2 + 0 < end[n] + 0) session++
            n++; start[n] = $1; end[n] = $2; path[n] = $4; sess[n] = session
            if ($4 == "Tests/Tests") last = n
        }
        END {
            if (!last) { print "no completed Tests/Tests link in .ninja_log"; exit }
            others = 0; objects = 0
            for (i = 1; i <= n; i++) {
                if (i == last || sess[i] != sess[last]) continue
                if (start[i] < end[last] && end[i] > start[last]) {
                    others++
                    if (path[i] ~ /\.o$/) objects++
                }
            }
            printf "%d other edges (%d compiles) ran during the last completed Tests/Tests link", others, objects
        }' "${log}"
}

cache_value() {
    sed -n "s/^$2:[A-Z]*=//p" "$1/CMakeCache.txt" 2>/dev/null | head -1 || true
}

link_pool_depth() {
    cache_value "$1" NATRON_LINK_JOBS
}

linker_version() {
    case "$1" in
        lld)  ld.lld --version | head -1 ;;
        mold) ld.mold --version | head -1 ;;
        *)    ld --version | head -1 ;;
    esac
}

if [[ -x /usr/bin/time ]]; then
    run_timed() {
        local time_file="$1"
        shift
        /usr/bin/time -v -o "${time_file}" "$@"
    }
else
    # Same field name as GNU time; RUSAGE_CHILDREN covers the linker that the driver spawns.
    run_timed() {
        python3 -c '
import resource, subprocess, sys
rc = subprocess.call(sys.argv[2:])
with open(sys.argv[1], "w") as f:
    print("Maximum resident set size (kbytes): %d" % resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss, file=f)
sys.exit(rc)' "$@"
    }
fi

ROWS=()
BASELINE_KB=""

# measure <dir> <tree label> <option label> <linker: ld|lld|mold> <extra flags>
measure() {
    local dir="$1" tree="$2" label="$3" linker="$4" flags="$5"
    local cmd slug out log time_file avail_mib t0 t1 rc=0 rss_kb rss_mib delta wall size_mib debug_mib
    cmd="$(ninja -C "${dir}" -t commands Tests/Tests | tail -1)"
    if [[ "$(grep -o ' -o Tests/Tests ' <<<"${cmd}" | wc -l)" -ne 1 ]]; then
        echo "measure-link-memory.sh: cannot find '-o Tests/Tests' in the link command of ${dir}" >&2
        return 1
    fi
    slug="$(tr -c 'A-Za-z0-9' '-' <<<"${tree}-${label}" | tr -s '-' | sed 's/^-//; s/-$//')"
    out="${OUT_DIR}/bin/Tests-${slug}"
    log="${LOGS}/${slug}.log"
    time_file="${LOGS}/${slug}.time"
    cmd="${cmd/ -o Tests\/Tests / -o ${out} ${flags} -Wl,-v }"
    avail_mib="$(meminfo_mib MemAvailable)"
    echo "== measure-link-memory.sh: ${tree} / ${label} (MemAvailable ${avail_mib} MiB) =="
    t0="${EPOCHREALTIME}"
    (cd "${dir}" && run_timed "${time_file}" bash -c "${cmd}") >"${log}" 2>&1 || rc=$?
    t1="${EPOCHREALTIME}"
    wall="$(awk -v a="${t0}" -v b="${t1}" 'BEGIN { printf "%.0f", b - a }')"
    rss_kb="$(sed -n 's/.*Maximum resident set size (kbytes): *//p' "${time_file}" 2>/dev/null || true)"
    rss_mib="$(awk -v k="${rss_kb:-0}" 'BEGIN { printf "%d", k / 1024 }')"
    if [[ "${label}" == "GNU ld" && "${tree}" == "-g" && "${rc}" -eq 0 ]]; then
        BASELINE_KB="${rss_kb}"
    fi
    delta="n/a"
    if [[ -n "${BASELINE_KB}" && -n "${rss_kb}" ]]; then
        delta="$(awk -v k="${rss_kb}" -v b="${BASELINE_KB}" 'BEGIN { printf "%+.0f%%", (k - b) * 100 / b }')"
    fi
    size_mib="n/a"
    debug_mib="n/a"
    if [[ "${rc}" -eq 0 && -f "${out}" ]]; then
        size_mib="$(stat -c %s "${out}" | awk '{ printf "%d", $1 / 1048576 }')"
        debug_mib="$(size -A "${out}" | awk '/^\.debug/ { s += $2 } END { printf "%d", s / 1048576 }')"
    fi
    rm -f -- "${out:?}"
    ROWS+=("| ${tree} | ${label} | $(linker_version "${linker}") | ${rc} | ${rss_mib} | ${delta} | ${wall} | ${size_mib} | ${debug_mib} | ${avail_mib} |")
}

measure_tree() {
    local dir="$1" tree="$2" gdb_index="$3"
    prepare_inputs "${dir}" || echo "measure-link-memory.sh: some Tests inputs in ${dir} failed to build" >&2
    measure "${dir}" "${tree}" "GNU ld" ld ""
    measure "${dir}" "${tree}" "--no-keep-memory" ld "-Wl,--no-keep-memory"
    measure "${dir}" "${tree}" "--no-keep-memory --reduce-memory-overheads" ld "-Wl,--no-keep-memory -Wl,--reduce-memory-overheads"
    measure "${dir}" "${tree}" "lld${gdb_index:+ --gdb-index}" lld "-fuse-ld=lld ${gdb_index}"
    # mold forks by default and the forked child does the link unwaited, so its RSS would go unrecorded.
    measure "${dir}" "${tree}" "mold${gdb_index:+ --gdb-index}" mold "-fuse-ld=mold -Wl,--no-fork ${gdb_index}"
}

# Build a full debug tree through build.sh with the given cmake args and print its directory.
# ccache off: these objects would evict the normal debug entries from a size-capped cache.
# A failed build here is usually its own Tests link running out of memory, which is
# what gets measured next, so it does not stop the script.
build_scratch_tree() {
    local -a bs_args=() args=("$@")
    local arg hash
    for arg in "${args[@]}"; do
        bs_args+=(--cmake-arg "${arg}")
    done
    # build.sh names an extra-argument tree after this hash of its arguments.
    hash="$(printf '%s\n' "${args[@]}" | sha256sum | cut -c1-8)"
    CCACHE_DISABLE=1 GITHUB_OUTPUT=/dev/null "${REPO_ROOT}/tools/ci/local/build.sh" debug --no-ccache-stats "${bs_args[@]}" >&2 \
        || echo "measure-link-memory.sh: the build of the ${args[*]} tree failed; measuring its Tests link anyway" >&2
    echo "${REPO_ROOT}/build/debug-${hash}"
}

OVERLAP="$(link_overlap "${BUILD_DIR}")"
POOL="$(link_pool_depth "${BUILD_DIR}")"
LOW_MEMORY="$(cache_value "${BUILD_DIR}" NATRON_DEBUG_LINK_LOW_MEMORY)"

BASELINE_DIR="${BUILD_DIR}"
if [[ "${LOW_MEMORY}" == "ON" ]]; then
    BASELINE_DIR="$(build_scratch_tree -DNATRON_DEBUG_LINK_LOW_MEMORY=OFF)"
fi
measure_tree "${BASELINE_DIR}" "-g" "" || true

if [[ "${LOW_MEMORY}" == "ON" ]]; then
    CONFIGURED_LINKER="$(cache_value "${BUILD_DIR}" NATRON_DEBUG_LINKER)"
    case "${CONFIGURED_LINKER}" in
        mold) CONFIGURED_KIND=mold ;;
        lld)  CONFIGURED_KIND=lld ;;
        *)    CONFIGURED_KIND=ld ;;
    esac
    prepare_inputs "${BUILD_DIR}" || echo "measure-link-memory.sh: some Tests inputs in ${BUILD_DIR} failed to build" >&2
    measure "${BUILD_DIR}" "as configured (-gsplit-dwarf)" "${CONFIGURED_LINKER:-unknown linker} (NATRON_DEBUG_LINK_LOW_MEMORY=ON)" "${CONFIGURED_KIND}" "" || true
fi

DWO_LINE=""
if [[ "${SPLIT_DWARF}" -eq 1 ]]; then
    SPLIT_DIR="$(build_scratch_tree -DNATRON_DEBUG_LINK_LOW_MEMORY=OFF -DCMAKE_C_FLAGS=-gsplit-dwarf -DCMAKE_CXX_FLAGS=-gsplit-dwarf)"
    measure_tree "${SPLIT_DIR}" "-gsplit-dwarf" "-Wl,--gdb-index" || true
    DWO_MIB="$(find "${SPLIT_DIR}" -name '*.dwo' -printf '%s\n' | awk '{ s += $1 } END { printf "%d", s / 1048576 }')"
    DWO_LINE="- .dwo files in the -gsplit-dwarf tree: ${DWO_MIB} MiB"
fi

CGROUP_MAX="$(cat /sys/fs/cgroup/memory.max 2>/dev/null || echo unknown)"
{
    echo "## Debug Tests link memory"
    echo
    echo "- Commit: $(git -C "${REPO_ROOT}" rev-parse --short HEAD 2>/dev/null || echo unknown); $(date -u '+%Y-%m-%d %H:%M UTC')"
    echo "- Host: $(nproc) CPUs, MemTotal $(meminfo_mib MemTotal) MiB, SwapTotal $(meminfo_mib SwapTotal) MiB, cgroup memory.max ${CGROUP_MAX}"
    echo "- Build concurrency: ninja -j${JOBS}, link pool depth ${POOL:-unlimited}; ${OVERLAP}"
    echo "- Each link below ran alone; the build's other edges were finished."
    [[ -n "${DWO_LINE}" ]] && echo "${DWO_LINE}"
    echo
    echo "| Tree | Option | Linker | Exit | Max RSS (MiB) | vs GNU ld -g | Wall (s) | Binary (MiB) | .debug_* (MiB) | MemAvailable before (MiB) |"
    echo "|---|---|---|---|---|---|---|---|---|---|"
    printf '%s\n' "${ROWS[@]}"
} >"${TABLE}"

echo "===== BEGIN LINK MEMORY TABLE ====="
cat "${TABLE}"
echo "===== END LINK MEMORY TABLE ====="
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
    cat "${TABLE}" >>"${GITHUB_STEP_SUMMARY}"
fi
