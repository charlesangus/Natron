#!/usr/bin/env bash
#
# Measure the peak memory and wall time of the debug or release Tests link under
# each candidate linker setting, by re-running only that link step of an existing
# build tree. Run it where the tree was built (inside natron-dev, or the
# remote-build job's container); the tree's own Tests/Tests is left untouched.
#
# Usage:
#   tools/ci/local/measure-link-memory.sh [--build-dir <dir>] [--build-type debug|release]
#                                         [--out <dir>] [--split-dwarf]
#
#   --build-type <t>  -> debug or release. Default: the type of --build-dir's
#                        CMAKE_BUILD_TYPE (an empty one is release, the preset passes
#                        none), or debug when --build-dir is not given too.
#   --build-dir <dir> -> a configured tree (default build/debug, or build/release
#                        for --build-type release). Any Tests
#                        input that is out of date is built first, without the
#                        Tests link itself, so a tree whose build died in that
#                        link can still be measured.
#   --out <dir>       -> where link-memory.md, the per-link logs in logs/ and the
#                        downloaded linkers in tools/ go (default build/link-memory).
#   --split-dwarf     -> also build a full tree of the same type with -gsplit-dwarf
#                        (low-memory option OFF; through build.sh, ccache off) and
#                        measure its Tests link the same way, with --gdb-index for
#                        lld and mold. This adds a full build and the disk its
#                        tree uses.
#
# The "-g" rows need objects with plain -g DWARF and a plain GNU ld link line, which
# a tree configured with NATRON_LINK_LOW_MEMORY=ON (the default) is not. When
# --build-dir was configured that way, the "-g" baseline is therefore built in its own
# scratch tree (build.sh with the option OFF, ccache off), and --build-dir itself
# is measured as a single "as configured" row, labelled with the linker CMake chose.
# A --build-dir configured with the option OFF is used as the baseline directly.
# The option applies to debug and release trees alike.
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

BUILD_DIR=""
BUILD_TYPE=""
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
        --build-type)
            [[ $# -ge 2 ]] || { usage >&2; exit 1; }
            case "$2" in
                debug|release) BUILD_TYPE="$2" ;;
                *)
                    echo "measure-link-memory.sh: --build-type must be debug or release" >&2
                    exit 1
                    ;;
            esac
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

if [[ -z "${BUILD_DIR}" ]]; then
    BUILD_DIR="${REPO_ROOT}/build/${BUILD_TYPE:-debug}"
fi
if [[ "${OUT_DIR}" =~ [[:space:]] ]]; then
    echo "measure-link-memory.sh: --out must not contain whitespace (it is spliced into the link command)" >&2
    exit 1
fi
if [[ ! -f "${BUILD_DIR}/build.ninja" ]]; then
    echo "measure-link-memory.sh: ${BUILD_DIR} has no build.ninja; build the preset first" >&2
    exit 1
fi
if [[ -z "${BUILD_TYPE}" ]]; then
    case "$(sed -n 's/^CMAKE_BUILD_TYPE:[A-Z]*=//p' "${BUILD_DIR}/CMakeCache.txt" 2>/dev/null | head -1 | tr 'A-Z' 'a-z')" in
        debug) BUILD_TYPE=debug ;;
        *)     BUILD_TYPE=release ;;
    esac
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
    python3 -I "${REPO_ROOT}/tools/ci/local/deps/fetch.py" mold "${TOOLS}/mold" --extract
    ln -sfn ../mold/bin/mold "${TOOLS}/bin/ld.mold"
}

fetch_lld() {
    python3 -I "${REPO_ROOT}/tools/ci/local/deps/fetch.py" llvm "${TOOLS}/llvm" --extract --only bin/lld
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
BAD_ROWS=0
SYMBOLS_LINE=""

# Resolve a code address of the freshly linked binary back to a source line. With
# -gsplit-dwarf the function and type DWARF live in the .dwo files, so this fails when they are
# missing or the linked binary cannot find them.
fetch_llvm_symbolizer() {
    python3 -I "${REPO_ROOT}/tools/ci/local/deps/fetch.py" llvm "${TOOLS}/llvm-symbolizer" --extract --only bin/llvm-symbolizer
    ln -sfn ../llvm-symbolizer/bin/llvm-symbolizer "${TOOLS}/bin/llvm-symbolizer"
}

# "<file>:<line>" with a real file and a line above zero, as each tool prints a resolved address.
resolves_to_line() {
    grep -Eq '(^|[ "])[^ ?"]+:[1-9][0-9]*( |:|$)|Line [1-9][0-9]* of "[^"?]+"' <<<"$1"
}

# GNU addr2line (bfd) does not read split DWARF 5, so its ??:? on a -gsplit-dwarf binary says
# nothing about the debug info; llvm-symbolizer and gdb do, and either one resolving is the check.
check_symbols() {
    local bin="$1" addr sym tool out resolved="" report=""
    read -r addr sym < <(nm -C "${bin}" 2>/dev/null | awk '
        $2 == "T" && $3 ~ /^Natron::[A-Za-z_][A-Za-z0-9_:]*\(/ { print $1, substr($0, index($0, $3)); found = 1; exit }
        $2 == "T" && $3 == "main" && main == "" { main = $1 }
        END { if (!found && main != "") print main, "main" }') || true
    if [[ -z "${addr}" ]]; then
        SYMBOLS_LINE="- Symbols: did not resolve (no Natron:: or main text symbol in the linked Tests/Tests)"
        return 1
    fi
    command -v llvm-symbolizer >/dev/null 2>&1 || fetch_llvm_symbolizer >&2 \
        || echo "measure-link-memory.sh: no llvm-symbolizer; the symbol check relies on gdb" >&2
    for tool in llvm-symbolizer gdb addr2line; do
        command -v "${tool}" >/dev/null 2>&1 || { report="${report}; ${tool}: not installed"; continue; }
        case "${tool}" in
            llvm-symbolizer)
                out="$(llvm-symbolizer --no-inlines -f -C --obj="${bin}" "0x${addr}" 2>&1 | head -6 | paste -sd' ' || true)"
                # Without zlib it prints one error per compressed debug section.
                if [[ "${out}" == *"not built with LLVM_ENABLE_ZLIB"* ]]; then
                    out="cannot read the zlib-compressed debug sections (built without zlib)"
                fi
                ;;
            gdb)             out="$(gdb -batch -ex "info line *0x${addr}" "${bin}" 2>&1 | head -3 | paste -sd' ' || true)" ;;
            addr2line)       out="$(addr2line -C -f -e "${bin}" "0x${addr}" 2>&1 | paste -sd' ' || true)" ;;
        esac
        report="${report}; $(command -v "${tool}"): ${out:-no output}"
        if [[ -z "${resolved}" && "${tool}" != addr2line ]] && resolves_to_line "${out}"; then
            resolved="${tool}"
        fi
    done
    report="0x${addr} ${sym}${report}"
    # gdb trusts --gdb-index for name lookups, so an incomplete index fails these even when the
    # address lookup above works.
    if command -v gdb >/dev/null 2>&1; then
        out="$(gdb -batch -ex 'info line main' "${bin}" 2>&1 | head -3 | paste -sd' ' || true)"
        report="${report}; gdb info line main: ${out:-no output}"
        resolves_to_line "${out}" || resolved=""
    fi
    if [[ -z "${resolved}" ]]; then
        SYMBOLS_LINE="- Symbols: did not resolve (${report})"
        return 1
    fi
    SYMBOLS_LINE="- Symbols: resolved by ${resolved} (${report})"
}

# measure <dir> <tree label> <option label> <linker: ld|lld|mold> <extra flags>
measure() {
    local dir="$1" tree="$2" label="$3" linker="$4" flags="$5"
    local cmd slug out log time_file avail_mib t0 t0_s t1 rc=0 bad="" rss_kb rss_mib delta wall size_mib debug_mib
    cmd="$(ninja -C "${dir}" -t commands Tests/Tests | tail -1)"
    if [[ "$(grep -o ' -o Tests/Tests ' <<<"${cmd}" | wc -l)" -ne 1 ]]; then
        echo "measure-link-memory.sh: cannot find '-o Tests/Tests' in the link command of ${dir}" >&2
        return 1
    fi
    slug="$(tr -c 'A-Za-z0-9' '-' <<<"${tree}-${label}" | tr -s '-' | sed 's/^-//; s/-$//')"
    out="${OUT_DIR}/bin/Tests-${slug}"
    log="${LOGS}/${slug}.log"
    time_file="${LOGS}/${slug}.time"
    # mold forks by default and the parent returns once the child is detached, so time -v would
    # report only the parent's few MiB.
    if [[ "${linker}" == "mold" && "${flags}" != *--no-fork* ]]; then
        flags="${flags} -Wl,--no-fork"
    fi
    cmd="${cmd/ -o Tests\/Tests / -o ${out} ${flags} -Wl,-v }"
    rm -f -- "${out:?}" "${time_file:?}"
    avail_mib="$(meminfo_mib MemAvailable)"
    echo "== measure-link-memory.sh: ${tree} / ${label} (MemAvailable ${avail_mib} MiB) =="
    t0="${EPOCHREALTIME}"
    t0_s="${EPOCHSECONDS}"
    (cd "${dir}" && run_timed "${time_file}" bash -c "${cmd}") >"${log}" 2>&1 || rc=$?
    t1="${EPOCHREALTIME}"
    wall="$(awk -v a="${t0}" -v b="${t1}" 'BEGIN { printf "%.0f", b - a }')"
    rss_kb="$(sed -n 's/.*Maximum resident set size (kbytes): *//p' "${time_file}" 2>/dev/null || true)"
    rss_mib="$(awk -v k="${rss_kb:-0}" 'BEGIN { printf "%d", k / 1024 }')"
    if [[ "${label}" == "GNU ld" && "${tree}" == "-g" && "${rc}" == 0 ]]; then
        BASELINE_KB="${rss_kb}"
    fi
    # A link that exited 0 must have produced a fresh binary and used real memory; anything else
    # is a measurement that did not run the link, and must not reach the table as a result.
    if [[ "${rc}" -eq 0 ]]; then
        if [[ ! -f "${out}" ]]; then
            bad="no output binary"
        elif [[ "$(stat -c %Y "${out}")" -lt "${t0_s}" ]]; then
            bad="output binary predates the link"
        elif [[ "${rss_mib}" -lt 256 ]]; then
            bad="peak RSS ${rss_mib} MiB is too small for a full link (child process not measured?)"
        fi
    fi
    if [[ -n "${bad}" ]]; then
        echo "measure-link-memory.sh: ${tree} / ${label}: ${bad}" >&2
        BAD_ROWS=$((BAD_ROWS + 1))
        rc="invalid: ${bad}"
    fi
    delta="n/a"
    if [[ -n "${BASELINE_KB}" && -n "${rss_kb}" ]]; then
        delta="$(awk -v k="${rss_kb}" -v b="${BASELINE_KB}" 'BEGIN { printf "%+.0f%%", (k - b) * 100 / b }')"
    fi
    size_mib="n/a"
    debug_mib="n/a"
    if [[ "${rc}" == 0 && -f "${out}" ]]; then
        size_mib="$(stat -c %s "${out}" | awk '{ printf "%d", $1 / 1048576 }')"
        debug_mib="$(size -A "${out}" | awk '/^\.debug/ { s += $2 } END { printf "%d", s / 1048576 }')"
    fi
    if [[ "${rc}" == 0 && "${SYMBOLS_CHECK:-0}" -eq 1 ]]; then
        check_symbols "${out}" || BAD_ROWS=$((BAD_ROWS + 1))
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

# Build a full tree of ${BUILD_TYPE} through build.sh with the given cmake args and print its directory.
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
    CCACHE_DISABLE=1 GITHUB_OUTPUT=/dev/null "${REPO_ROOT}/tools/ci/local/build.sh" "${BUILD_TYPE}" --no-ccache-stats "${bs_args[@]}" >&2 \
        || echo "measure-link-memory.sh: the build of the ${args[*]} tree failed; measuring its Tests link anyway" >&2
    echo "${REPO_ROOT}/build/${BUILD_TYPE}-${hash}"
}

OVERLAP="$(link_overlap "${BUILD_DIR}")"
POOL="$(link_pool_depth "${BUILD_DIR}")"
LOW_MEMORY="$(cache_value "${BUILD_DIR}" NATRON_LINK_LOW_MEMORY)"

BASELINE_DIR="${BUILD_DIR}"
if [[ "${LOW_MEMORY}" == "ON" ]]; then
    BASELINE_DIR="$(build_scratch_tree -DNATRON_LINK_LOW_MEMORY=OFF)"
fi
measure_tree "${BASELINE_DIR}" "-g" "" || true

if [[ "${LOW_MEMORY}" == "ON" ]]; then
    CONFIGURED_LINKER="$(cache_value "${BUILD_DIR}" NATRON_LINK_LOW_MEMORY_LINKER)"
    case "${CONFIGURED_LINKER}" in
        mold) CONFIGURED_KIND=mold ;;
        lld)  CONFIGURED_KIND=lld ;;
        *)    CONFIGURED_KIND=ld ;;
    esac
    prepare_inputs "${BUILD_DIR}" || echo "measure-link-memory.sh: some Tests inputs in ${BUILD_DIR} failed to build" >&2
    SYMBOLS_CHECK=1 measure "${BUILD_DIR}" "as configured (-gsplit-dwarf)" "${CONFIGURED_LINKER:-unknown linker} (NATRON_LINK_LOW_MEMORY=ON)" "${CONFIGURED_KIND}" "" || true
    [[ -n "${SYMBOLS_LINE}" ]] || SYMBOLS_LINE="- Symbols: did not resolve (the configured Tests link did not produce a binary to check)"
fi

DWO_LINE=""
if [[ "${SPLIT_DWARF}" -eq 1 ]]; then
    SPLIT_ARGS=(-DNATRON_LINK_LOW_MEMORY=OFF -DCMAKE_C_FLAGS=-gsplit-dwarf -DCMAKE_CXX_FLAGS=-gsplit-dwarf)
    SPLIT_DIR="$(build_scratch_tree "${SPLIT_ARGS[@]}")"
    measure_tree "${SPLIT_DIR}" "-gsplit-dwarf" "-Wl,--gdb-index" || true
    DWO_MIB="$(find "${SPLIT_DIR}" -name '*.dwo' -printf '%s\n' | awk '{ s += $1 } END { printf "%d", s / 1048576 }')"
    DWO_LINE="- .dwo files in the -gsplit-dwarf tree: ${DWO_MIB} MiB"
fi

CGROUP_MAX="$(cat /sys/fs/cgroup/memory.max 2>/dev/null || echo unknown)"
{
    echo "## ${BUILD_TYPE^} Tests link memory"
    echo
    echo "- Commit: $(git -C "${REPO_ROOT}" rev-parse --short HEAD 2>/dev/null || echo unknown); $(date -u '+%Y-%m-%d %H:%M UTC')"
    echo "- Host: $(nproc) CPUs, MemTotal $(meminfo_mib MemTotal) MiB, SwapTotal $(meminfo_mib SwapTotal) MiB, cgroup memory.max ${CGROUP_MAX}"
    echo "- Build concurrency: ninja -j${JOBS}, link pool depth ${POOL:-unlimited}; ${OVERLAP}"
    echo "- Tree: ${BUILD_DIR} (CMAKE_BUILD_TYPE '$(cache_value "${BUILD_DIR}" CMAKE_BUILD_TYPE)')"
    echo "- Each link below ran alone; the build's other edges were finished."
    [[ -n "${DWO_LINE}" ]] && echo "${DWO_LINE}"
    [[ -n "${SYMBOLS_LINE}" ]] && echo "${SYMBOLS_LINE}"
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

if [[ "${BAD_ROWS}" -gt 0 ]]; then
    echo "measure-link-memory.sh: ${BAD_ROWS} measurement(s) invalid or unresolved; see the table above" >&2
    exit 1
fi
