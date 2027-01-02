#!/usr/bin/env bash
#
# Configure (once) and incrementally build Natron with CMake + Ninja +
# ccache, inside the long-lived dev container from devshell.sh. The whole
# point is that a re-run after a small edit finishes in seconds instead of
# tens of minutes, because configure is skipped once the CMake cache exists
# and ccache serves most of the compiler invocations from the previous run.
#
# Usage:
#   tools/ci/local/build.sh [debug|release|fast] [--tests] [--reconfigure] [--no-ccache-stats]
#                            [--cmake-arg <arg>]... [--target <name>]...
#                            [--target-if-defined <name>]...
#
#   debug (default)      -> build/debug,   configured with -DCMAKE_BUILD_TYPE=Debug
#   release               -> build/release, configured with NO explicit build
#                            type, matching ci.yml's release job exactly.
#   fast                  -> build/fast, a release-flavoured build (no -DDEBUG,
#                            NDEBUG defined, so it packages and runs under
#                            llvmpipe just like release) compiled at -O1 with
#                            no debug info. Roughly half the compile time of
#                            release's RelWithDebInfo (-O2 -g) and a fraction
#                            of its object/link size; meant for quick UAT
#                            checkpoints where a full release build is
#                            overkill. Not a CI configuration.
#   --tests                -> fast only: also build the gtest suite (ctest).
#                            Without it fast configures NATRON_BUILD_TESTS=OFF,
#                            so a UI edit does not relink the large Tests
#                            binary; debug and release always build tests.
#                            The requested value is passed on every configure
#                            and a differing cached value forces a reconfigure.
#   --reconfigure         -> force re-running `cmake` even if the build
#                            directory already has a CMakeCache.txt (use this
#                            after e.g. editing CMakeLists.txt).
#   --no-ccache-stats      -> skip the `ccache -s` summary printed at the end.
#   --cmake-arg <arg>      -> append <arg> to the cmake configure command, e.g.
#                            --cmake-arg -DNATRON_GPU=OFF. Repeatable. The build
#                            then goes into its own tree,
#                            build/<preset>-<hash of the args>, so it never
#                            clobbers the preset's normal tree; the first run
#                            configures it, later runs with the same args reuse
#                            it. Under GitHub Actions the tree's path is also
#                            written to $GITHUB_OUTPUT as build_dir.
#   --target <name>        -> build only this ninja target (and what it depends
#                            on) instead of everything. Repeatable. Configure
#                            is unchanged, and the script has no post-build
#                            steps, so nothing else is skipped. The tree under
#                            build/ then holds only those targets' outputs.
#   --target-if-defined <name>
#                          -> like --target, but skipped with a note when the
#                            configured tree does not define it, as GpuTests
#                            under -DNATRON_GPU=OFF. Fails when every requested
#                            target is skipped, rather than building everything.
#
# Environment:
#   NATRON_BUILD_JOBS=<n>  -> ninja job count. Default: min(nproc - 1,
#                             memory / 2 GiB), at least 1, where memory is the
#                             smaller of MemAvailable and the cgroup memory
#                             limit of wherever the compiler runs.
#   NATRON_LINK_JOBS=<n>   -> concurrent link steps (ninja pool). Default:
#                             total memory / 6 GiB, at least 1 and
#                             at most the compile job count. Total is the
#                             smaller of MemTotal and the cgroup limit, so it
#                             stays stable between runs.
#   NATRON_HEAVY_COMPILE_JOBS=<n>
#                          -> concurrent compiles of the translation units
#                             peaking above 2 GB (ninja pool natron_heavy,
#                             CMake 4.2+). Default: total memory / 6 GiB,
#                             at least 1 and at most the compile job count.
#   NATRON_COMPILE_MEMORY_LOCK=1
#                          -> configure with NATRON_COMPILE_MEMORY_LOCK=ON:
#                             tools/ci/tu-memory-launcher.sh then runs each
#                             compile above 5 GB with no other pooled
#                             compile beside it. Default off.
#   NATRON_SKIP_SUBMODULE_UPDATE=1
#                          -> skip the host-side `git submodule update --init
#                             --recursive`, which resets every submodule to the
#                             commit the superproject records and so discards a
#                             pinned libs/OpenFX fork branch. Instead verify
#                             each required submodule is checked out and fail
#                             naming the first missing one.
#
# This script runs the actual configure/build INSIDE the dev container (that
# is where cmake/ninja/ccache/gcc/Qt6 live), but is meant to be invoked from
# the host, from the repo root, with no prior `devshell.sh` shell required --
# it re-execs itself through devshell.sh exactly once.
#
# "Already inside the container" detection: devshell.sh's container always
# exports NATRON_IN_CONTAINER=1 (see its `docker run -e NATRON_IN_CONTAINER=1
# ...`), and this script checks that first -- it is an explicit, unambiguous
# signal, not an inference. It also has to work when invoked from inside CI's
# own container (a separate, GitHub-Actions-managed container that runs this
# script directly, without going through devshell.sh at all -- see
# M8.P2.T2), where nothing sets NATRON_IN_CONTAINER. For that case we fall
# back to inferring "already in a container" from CI (checked
# case-insensitively: GitHub Actions sets `CI=true` lowercase, devshell.sh
# sets `CI=True`, and a strict one-spelling compare against just "True"
# would silently mis-detect Actions' lowercase value and try to start Docker
# inside a job that has no Docker daemon).
#
# /.dockerenv was considered as a further fallback (it's written by the
# Docker runtime itself, not by any script here, so in principle it's a more
# fundamental "am I in a container at all" signal than an env var). It was
# rejected: verified empirically that it is NOT reliable here, because the
# machine this repo is developed/CI'd from can itself already be inside an
# unrelated container (e.g. an agent sandbox) that is not natron-dev and
# has no cmake/ninja/ccache -- /.dockerenv being present there caused
# in_container() to falsely report "yes" and run cmake/ninja directly on
# that outer container instead of re-execing into natron-dev, breaking the
# host path. Two explicit-or-CI signals are enough; a third, broader
# "any container" signal is actively wrong for this repo. See
# in_container() below.
#
# Submodule initialization deliberately happens on the HOST side, before the
# re-exec into the container: this repo's submodules (Tests/google-mock,
# Tests/google-test, libs/OpenFX, libs/SequenceParsing) may be uninitialized,
# and running `git submodule` from inside the container -- where the
# invoking uid owns files freshly, but the container's git config/HOME differ
# from the host's -- risks ownership/config complications. Doing it on the
# host, where the checkout's git config already lives, avoids all of that.

set -euo pipefail

# --- argument parsing --------------------------------------------------------
BUILD_TYPE="debug"
RECONFIGURE=0
SHOW_CCACHE_STATS=1
WANT_TESTS_FLAG=0
EXTRA_CMAKE_ARGS=()
BUILD_TARGETS=()
OPTIONAL_TARGETS=()
# The loop below shifts its arguments away; the container re-exec needs them.
ORIG_ARGS=("$@")

while [[ $# -gt 0 ]]; do
    arg="$1"
    shift
    case "${arg}" in
        debug|release|fast)
            BUILD_TYPE="${arg}"
            ;;
        --tests)
            WANT_TESTS_FLAG=1
            ;;
        --reconfigure)
            RECONFIGURE=1
            ;;
        --no-ccache-stats)
            SHOW_CCACHE_STATS=0
            ;;
        --cmake-arg)
            if [[ $# -eq 0 ]]; then
                echo "build.sh: --cmake-arg needs an argument" >&2
                exit 1
            fi
            EXTRA_CMAKE_ARGS+=("$1")
            shift
            ;;
        --target)
            if [[ $# -eq 0 ]]; then
                echo "build.sh: --target needs an argument" >&2
                exit 1
            fi
            BUILD_TARGETS+=("$1")
            shift
            ;;
        --target-if-defined)
            if [[ $# -eq 0 ]]; then
                echo "build.sh: --target-if-defined needs an argument" >&2
                exit 1
            fi
            OPTIONAL_TARGETS+=("$1")
            shift
            ;;
        *)
            echo "build.sh: unknown argument '${arg}'" >&2
            echo "usage: build.sh [debug|release|fast] [--tests] [--reconfigure] [--no-ccache-stats] [--cmake-arg <arg>]... [--target <name>]... [--target-if-defined <name>]..." >&2
            exit 1
            ;;
    esac
done

# Resolve repo root from this script's own location, not $PWD, so this works
# the same from any worktree and regardless of caller cwd.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../../.." >/dev/null 2>&1 && pwd)"

case "${BUILD_TYPE}" in
    debug)
        BUILD_DIR="${REPO_ROOT}/build/debug"
        # Mirrors ci.yml's "Build Unix (debug)" step.
        CMAKE_BUILD_TYPE_ARGS=(-DCMAKE_BUILD_TYPE=Debug)
        ;;
    release)
        BUILD_DIR="${REPO_ROOT}/build/release"
        # Mirrors ci.yml's "Build Unix (release)" step, which passes no
        # explicit -DCMAKE_BUILD_TYPE at all -- match that exactly, don't
        # "fix" it to Release.
        CMAKE_BUILD_TYPE_ARGS=()
        ;;
    fast)
        BUILD_DIR="${REPO_ROOT}/build/fast"
        # CMake's own Release flags are "-O3 -DNDEBUG"; override the
        # per-config flags to keep NDEBUG (so this stays a release-semantics
        # binary) but compile at -O1 with no -g. The top-level CMakeLists
        # only special-cases the Debug build type, so "Release" here gets
        # exactly the same code paths as build/release.
        CMAKE_BUILD_TYPE_ARGS=(
            -DCMAKE_BUILD_TYPE=Release
            "-DCMAKE_C_FLAGS_RELEASE=-O1 -DNDEBUG"
            "-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DNDEBUG"
        )
        ;;
esac

if [[ ${#EXTRA_CMAKE_ARGS[@]} -gt 0 ]]; then
    EXTRA_ARGS_HASH="$(printf '%s\n' "${EXTRA_CMAKE_ARGS[@]}" | sha256sum | cut -c1-8)"
    BUILD_DIR="${BUILD_DIR}-${EXTRA_ARGS_HASH}"
fi

if [[ "${BUILD_TYPE}" == "fast" && "${WANT_TESTS_FLAG}" -eq 0 ]]; then
    BUILD_TESTS="OFF"
else
    BUILD_TESTS="ON"
fi

# Flags are derived from CMAKE_BUILD_TYPE_ARGS, the array handed to cmake
# below, so this cannot drift from what is actually configured. The per-config
# defaults are CMake's GNU ones; the top-level CMakeLists adds -DDEBUG for
# Debug only and defaults an unset build type to RelWithDebInfo.
print_build_banner() {
    local cmake_type="" flags="" arg
    for arg in "${CMAKE_BUILD_TYPE_ARGS[@]}"; do
        [[ "${arg}" == -DCMAKE_BUILD_TYPE=* ]] && cmake_type="${arg#-DCMAKE_BUILD_TYPE=}"
    done
    local effective="${cmake_type:-RelWithDebInfo}"
    case "${effective}" in
        Debug)          flags="-O0 -g -DDEBUG" ;;
        RelWithDebInfo) flags="-O2 -g -DNDEBUG" ;;
        Release)        flags="-O3 -DNDEBUG" ;;
        *)              flags="(unknown build type)" ;;
    esac
    for arg in "${CMAKE_BUILD_TYPE_ARGS[@]}"; do
        if [[ "${arg}" == -DCMAKE_CXX_FLAGS_${effective^^}=* ]]; then
            flags="${arg#*=}"
        fi
    done
    echo "== build.sh: preset=${BUILD_TYPE} CMAKE_BUILD_TYPE=${cmake_type:-<unset, CMakeLists defaults to RelWithDebInfo>} =="
    echo "   compile flags: ${flags}"
    echo "   tests: ${BUILD_TESTS}"
    if [[ ${#EXTRA_CMAKE_ARGS[@]} -gt 0 ]]; then
        echo "   extra cmake args: ${EXTRA_CMAKE_ARGS[*]}"
        echo "   build dir: ${BUILD_DIR}"
    fi
    case "${flags}" in
        *" -g"*|"-g"*) echo "   debug info: yes" ;;
        *)             echo "   debug info: no" ;;
    esac
    # Only whether one is set: the URL carries the cache password.
    if [[ -n "${CCACHE_REMOTE_STORAGE:-}" ]]; then
        echo "   remote cache: yes"
    else
        echo "   remote cache: no"
    fi
}

# Returns success if we're already running inside a dev/CI container (see
# the big comment block above for why each of these checks exists).
in_container() {
    if [[ "${NATRON_IN_CONTAINER:-}" == "1" ]]; then
        return 0
    fi
    local ci_lower
    ci_lower="$(printf '%s' "${CI:-}" | tr '[:upper:]' '[:lower:]')"
    if [[ "${ci_lower}" == "true" ]]; then
        return 0
    fi
    return 1
}

# --- host-side: submodules, then hop into the container ---------------------
if ! in_container; then
    if [[ "${NATRON_SKIP_SUBMODULE_UPDATE:-}" == "1" ]]; then
        echo "== build.sh: NATRON_SKIP_SUBMODULE_UPDATE=1, checking submodules are present =="
        # '+' (checked out at a different commit) is allowed: pinning a
        # libs/OpenFX fork branch is intended. '-' and 'U' cannot compile.
        bad_submodules="$(git -C "${REPO_ROOT}" submodule status --recursive | grep -E '^[-U]' || true)"
        if [[ -n "${bad_submodules}" ]]; then
            echo "build.sh: ERROR: submodules not ready (- = not initialised, U = conflict):" >&2
            printf '%s\n' "${bad_submodules}" | awk '{ print "  " substr($0, 1, 1) " " $2 }' >&2
            echo "Run 'git submodule update --init --recursive' (or tools/ci/local/worktree-init.sh)," >&2
            echo "or unset NATRON_SKIP_SUBMODULE_UPDATE." >&2
            exit 1
        fi
    else
        echo "== build.sh: ensuring submodules are initialized (host side) =="
        if ! git -C "${REPO_ROOT}" submodule update --init --recursive; then
            echo "build.sh: ERROR: 'git submodule update --init --recursive' failed." >&2
            echo "This is required for the build (Tests/google-mock, Tests/google-test," >&2
            echo "libs/OpenFX, libs/SequenceParsing must be checked out). Resolve the" >&2
            echo "submodule fetch error above (network access to github.com is required)" >&2
            echo "and re-run this script." >&2
            exit 1
        fi
    fi

    echo "== build.sh: entering dev container via devshell.sh =="
    # devshell.sh's `docker exec` does not inherit the host shell's
    # environment -- only what the container itself was started with (see
    # devshell.sh's `docker run -e ...` list) is visible inside. Forward
    # NATRON_BUILD_JOBS explicitly via `env` if the caller set it, so e.g.
    # `NATRON_BUILD_JOBS=2 tools/ci/local/build.sh` from the host still
    # reaches the `ninja -j` invocation below, which happens inside the
    # container. `env` with no VAR=val arguments just execs its remaining
    # arguments normally, so this is a no-op when NATRON_BUILD_JOBS is unset.
    ENV_FORWARD=()
    if [[ -n "${NATRON_BUILD_JOBS:-}" ]]; then
        ENV_FORWARD+=("NATRON_BUILD_JOBS=${NATRON_BUILD_JOBS}")
    fi
    if [[ -n "${NATRON_LINK_JOBS:-}" ]]; then
        ENV_FORWARD+=("NATRON_LINK_JOBS=${NATRON_LINK_JOBS}")
    fi
    if [[ -n "${NATRON_HEAVY_COMPILE_JOBS:-}" ]]; then
        ENV_FORWARD+=("NATRON_HEAVY_COMPILE_JOBS=${NATRON_HEAVY_COMPILE_JOBS}")
    fi
    if [[ -n "${NATRON_COMPILE_MEMORY_LOCK:-}" ]]; then
        ENV_FORWARD+=("NATRON_COMPILE_MEMORY_LOCK=${NATRON_COMPILE_MEMORY_LOCK}")
    fi
    exec "${SCRIPT_DIR}/devshell.sh" env "${ENV_FORWARD[@]}" "${REPO_ROOT}/tools/ci/local/build.sh" "${ORIG_ARGS[@]}"
fi

# --- from here on, we are inside the dev container ---------------------------

print_build_banner

# Object keys hash absolute paths, so a worktree would never hit entries built
# in the main tree. base_dir rewrites paths under the main root to ones
# relative to the compiler's cwd; a worktree under the main root whose build
# dir is <worktree>/build/<type> then yields the same relative paths as the
# main tree's build/<type>. The root comes from the git common dir, not
# REPO_ROOT, which is the worktree's own root. hash_dir is off because -g
# would otherwise hash the differing cwd.
CCACHE_BASEDIR=""
# safe.directory is overridden so an ownership mismatch cannot silently
# fall back to the worktree root.
if COMMON_DIR="$(git -c safe.directory='*' -C "${REPO_ROOT}" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)" \
        && [[ -n "${COMMON_DIR}" ]]; then
    CCACHE_BASEDIR="$(dirname "${COMMON_DIR}")"
fi
if [[ -z "${CCACHE_BASEDIR}" || ! -d "${CCACHE_BASEDIR}" ]]; then
    CCACHE_BASEDIR="${REPO_ROOT}"
fi
export CCACHE_BASEDIR
export CCACHE_NOHASHDIR=1

mkdir -p "${BUILD_DIR}"

# A runner killed for memory loses its log tail, so the sampler prints a line every 30 s
# that survives in whatever the server received, and records the peaks for the exit line.
# It runs only under CI and never fails the build: every step tolerates errors, and the
# EXIT trap stops it without pgrep.
MEM_SAMPLER_PID=""
MEM_PEAK_FILE="${BUILD_DIR}/.memory-peak"
sample_memory() {
    local avail total swap_total swap_free used swap_used top peak_used peak_swap
    avail="$(awk '/^MemAvailable:/ { print int($2 / 1024) }' /proc/meminfo 2>/dev/null)"
    total="$(awk '/^MemTotal:/ { print int($2 / 1024) }' /proc/meminfo 2>/dev/null)"
    swap_total="$(awk '/^SwapTotal:/ { print int($2 / 1024) }' /proc/meminfo 2>/dev/null)"
    swap_free="$(awk '/^SwapFree:/ { print int($2 / 1024) }' /proc/meminfo 2>/dev/null)"
    [[ "${avail}" =~ ^[0-9]+$ && "${total}" =~ ^[0-9]+$ ]] || return 0
    used=$(( total - avail ))
    swap_used=$(( ${swap_total:-0} - ${swap_free:-0} ))
    # cc1plus also gets "-dumpbase Foo.cpp.cpp -dumpbase-ext .cpp", so the source is the
    # first positional argument with a source suffix, not the last.
    top="$(ps -ww -C cc1plus -o rss=,args= 2>/dev/null | sort -rn | head -n 3 \
        | awk '{ src = "?"
                 for (i = 2; i <= NF; i++) {
                     if ($i ~ /^-/ || $(i - 1) ~ /^-dumpbase/ || $i !~ /\.(cpp|cc|cxx|c)$/) continue
                     src = $i; sub(/.*\//, "", src); break
                 }
                 printf "%s%d MiB %s", (NR > 1 ? ", " : ""), $1 / 1024, src }')"
    echo "== mem: avail ${avail} MiB swap-used ${swap_used} MiB top: ${top:-none}"
    read -r peak_used peak_swap < "${MEM_PEAK_FILE}" 2>/dev/null || true
    (( used > ${peak_used:-0} )) && peak_used=${used}
    (( swap_used > ${peak_swap:-0} )) && peak_swap=${swap_used}
    echo "${peak_used:-0} ${peak_swap:-0}" > "${MEM_PEAK_FILE}" 2>/dev/null || true
}

start_memory_sampler() {
    [[ -n "${CI:-}" ]] || return 0
    rm -f "${MEM_PEAK_FILE}"
    (
        set +e +u +o pipefail
        sleeper=""
        trap '[[ -n "${sleeper}" ]] && kill "${sleeper}" 2>/dev/null; exit 0' TERM
        while :; do
            sample_memory 2>/dev/null
            sleep 30 &
            sleeper=$!
            wait "${sleeper}"
        done
    ) &
    MEM_SAMPLER_PID=$!
    trap stop_memory_sampler EXIT
}

stop_memory_sampler() {
    local peak_used peak_swap
    if [[ -n "${MEM_SAMPLER_PID}" ]]; then
        kill "${MEM_SAMPLER_PID}" 2>/dev/null || true
        wait "${MEM_SAMPLER_PID}" 2>/dev/null || true
        MEM_SAMPLER_PID=""
        read -r peak_used peak_swap < "${MEM_PEAK_FILE}" 2>/dev/null || true
        echo "== build.sh: peak memory used ${peak_used:-0} MiB, peak swap ${peak_swap:-0} MiB =="
    fi
    return 0
}

# Parallelism: NATRON_BUILD_JOBS wins, e.g. NATRON_BUILD_JOBS=2
# tools/ci/local/build.sh. Otherwise min(nproc - 1, memory / 2 GiB), at least 1:
# one core stays free for the editor/agent, and the big Gui/Engine TUs run 1-2 GB
# each at -O2. Computed here, after the re-exec, because the container's cgroup
# limit (devshell.sh's memcap.sh cap, NATRON_DEV_MEMORY) is what the OOM killer
# enforces, not the host's /proc/meminfo; the same path serves the interactive
# dev shell and CI's own container.
# The link pool defaults to total memory / 6 GiB (MemTotal, capped by the cgroup
# limit), at least 1 and at most the compile jobs. MemAvailable would make the
# value drift between runs, and the pool depth is baked into the configure, so
# each drift would force a reconfigure. The test executables link at ~1 GB in debug but peak well above that, and
# three at once were OOM-killed on a 15 GB host. It is computed before configure
# because the pool depth is baked into the generated build.ninja.
cgroup_memory_limit_kb() {
    local f v
    for f in /sys/fs/cgroup/memory.max /sys/fs/cgroup/memory/memory.limit_in_bytes; do
        [[ -r "${f}" ]] || continue
        v="$(cat "${f}" 2>/dev/null || true)"
        # "max" (v2) and the near-2^63 sentinel (v1) both mean unlimited.
        [[ "${v}" =~ ^[0-9]+$ ]] || continue
        (( v >= (1 << 52) )) && continue
        echo $(( v / 1024 ))
        return
    done
}

# Prints "<compile jobs> <link jobs> <heavy compile jobs>". Cores and memory can be overridden for
# testing: default_build_jobs <cores> <available kB> [<total kB>]; the total
# defaults to the available figure.
# shellcheck disable=SC2120
default_build_jobs() {
    local cores="${1:-$(nproc)}" mem_kb="${2-}" total_kb="${3-}" cg_kb jobs link heavy
    if [[ $# -lt 2 ]]; then
        mem_kb="$(awk '/^MemAvailable:/ { print $2 }' /proc/meminfo 2>/dev/null || true)"
        total_kb="$(awk '/^MemTotal:/ { print $2 }' /proc/meminfo 2>/dev/null || true)"
        cg_kb="$(cgroup_memory_limit_kb)"
        if [[ "${cg_kb}" =~ ^[0-9]+$ ]]; then
            if [[ ! "${mem_kb}" =~ ^[0-9]+$ ]] || (( cg_kb < mem_kb )); then
                mem_kb="${cg_kb}"
            fi
            if [[ ! "${total_kb}" =~ ^[0-9]+$ ]] || (( cg_kb < total_kb )); then
                total_kb="${cg_kb}"
            fi
        fi
    fi
    [[ -n "${total_kb}" ]] || total_kb="${mem_kb}"
    jobs=$(( cores - 1 ))
    link=${jobs}
    heavy=${jobs}
    if [[ "${mem_kb}" =~ ^[0-9]+$ ]]; then
        local mem_jobs=$(( mem_kb / (2 * 1024 * 1024) ))
        (( mem_jobs < jobs )) && jobs=${mem_jobs}
    fi
    if [[ "${total_kb}" =~ ^[0-9]+$ ]]; then
        local mem_link=$(( total_kb / (6 * 1024 * 1024) ))
        (( mem_link < link )) && link=${mem_link}
        (( mem_link < heavy )) && heavy=${mem_link}
    fi
    (( jobs < 1 )) && jobs=1
    (( link < 1 )) && link=1
    (( link > jobs )) && link=${jobs}
    (( heavy < 1 )) && heavy=1
    (( heavy > jobs )) && heavy=${jobs}
    echo "${jobs} ${link} ${heavy}"
}

# shellcheck disable=SC2119
read -r DEFAULT_JOBS DEFAULT_LINK_JOBS DEFAULT_HEAVY_JOBS <<< "$(default_build_jobs)"
if [[ -n "${NATRON_BUILD_JOBS:-}" ]]; then
    JOBS="${NATRON_BUILD_JOBS}"
    JOBS_SOURCE="${NATRON_BUILD_JOBS_SOURCE:-NATRON_BUILD_JOBS}"
else
    JOBS="${DEFAULT_JOBS}"
    JOBS_SOURCE="min of nproc-1 and memory limit/2GiB"
fi
if [[ -n "${NATRON_LINK_JOBS:-}" ]]; then
    LINK_JOBS="${NATRON_LINK_JOBS}"
    LINK_JOBS_SOURCE="NATRON_LINK_JOBS"
else
    LINK_JOBS="${DEFAULT_LINK_JOBS}"
    (( LINK_JOBS > JOBS )) && LINK_JOBS=${JOBS}
    LINK_JOBS_SOURCE="total memory limit/6GiB, at most the compile jobs"
fi

if [[ -n "${NATRON_HEAVY_COMPILE_JOBS:-}" ]]; then
    HEAVY_JOBS="${NATRON_HEAVY_COMPILE_JOBS}"
    HEAVY_JOBS_SOURCE="NATRON_HEAVY_COMPILE_JOBS"
else
    HEAVY_JOBS="${DEFAULT_HEAVY_JOBS}"
    HEAVY_JOBS_SOURCE="total memory limit/6GiB, at most the compile jobs"
fi

MEMORY_LOCK=OFF
case "${NATRON_COMPILE_MEMORY_LOCK:-}" in
    ""|0|OFF|off|false|no) ;;
    *) MEMORY_LOCK=ON ;;
esac
if [[ "${MEMORY_LOCK}" == ON ]] && ! command -v flock >/dev/null 2>&1; then
    echo "== build.sh: WARNING: NATRON_COMPILE_MEMORY_LOCK is set but flock is missing; compiles will not be throttled ==" >&2
fi

CMAKE_CACHE="${BUILD_DIR}/CMakeCache.txt"

# Under CI every compile runs behind a launcher that records its peak RSS, so the
# table in the job summary names the translation units worth pooling. The same
# launcher holds the memory lock, so it is also needed whenever that is on.
TU_MEMORY_LAUNCHER=""
if [[ -x "${REPO_ROOT}/tools/ci/tu-memory-launcher.sh" ]]; then
    if [[ -n "${CI:-}" ]]; then
        TU_MEMORY_LAUNCHER="${REPO_ROOT}/tools/ci/tu-memory-launcher.sh"
        export NATRON_TU_MEMORY_TSV="${BUILD_DIR}/tu-memory.tsv"
        : > "${NATRON_TU_MEMORY_TSV}" 2>/dev/null || true
    elif [[ "${MEMORY_LOCK}" == ON ]]; then
        TU_MEMORY_LAUNCHER="${REPO_ROOT}/tools/ci/tu-memory-launcher.sh"
    fi
fi
CXX_LAUNCHER="ccache"
if [[ -n "${TU_MEMORY_LAUNCHER}" ]]; then
    CXX_LAUNCHER="${TU_MEMORY_LAUNCHER};ccache"
fi

CMAKE_ARGS=(
    -G Ninja  # Intentional local/CI difference: ci.yml uses `make`, we use
              # Ninja for build speed. This is the one deliberate divergence
              # in the build itself -- everything else here matches CI.
    "${CMAKE_BUILD_TYPE_ARGS[@]}"
    -DCMAKE_PREFIX_PATH=/usr/local
    -DCMAKE_C_COMPILER_LAUNCHER=ccache
    "-DCMAKE_CXX_COMPILER_LAUNCHER=${CXX_LAUNCHER}"
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
    -DNATRON_BUILD_TESTS="${BUILD_TESTS}"
    -DNATRON_LINK_JOBS="${LINK_JOBS}"
    -DNATRON_HEAVY_COMPILE_JOBS="${HEAVY_JOBS}"
    -DNATRON_COMPILE_MEMORY_LOCK="${MEMORY_LOCK}"
    "${EXTRA_CMAKE_ARGS[@]}"
    "${REPO_ROOT}"
)

# The cache outlives the invocation, so a changed --tests would otherwise be
# ignored. A cache without the entry predates the option, which defaulted ON.
if [[ -f "${CMAKE_CACHE}" ]]; then
    CACHED_TESTS="$(sed -n 's/^NATRON_BUILD_TESTS:[A-Z]*=//p' "${CMAKE_CACHE}")"
    if [[ "${CACHED_TESTS:-ON}" != "${BUILD_TESTS}" ]]; then
        echo "== build.sh: NATRON_BUILD_TESTS is ${CACHED_TESTS:-ON} in the cache, want ${BUILD_TESTS} -- reconfiguring =="
        RECONFIGURE=1
    fi
fi

# Same for the link-job limit: a tree configured under another value keeps its old ninja pool.
if [[ -f "${CMAKE_CACHE}" ]]; then
    CACHED_LINK_JOBS="$(sed -n 's/^NATRON_LINK_JOBS:[A-Z]*=//p' "${CMAKE_CACHE}")"
    if [[ "${CACHED_LINK_JOBS}" != "${LINK_JOBS}" ]]; then
        echo "== build.sh: NATRON_LINK_JOBS is '${CACHED_LINK_JOBS}' in the cache, want '${LINK_JOBS}' -- reconfiguring =="
        RECONFIGURE=1
    fi
fi

if [[ -f "${CMAKE_CACHE}" ]]; then
    CACHED_HEAVY_JOBS="$(sed -n 's/^NATRON_HEAVY_COMPILE_JOBS:[A-Z]*=//p' "${CMAKE_CACHE}")"
    if [[ "${CACHED_HEAVY_JOBS}" != "${HEAVY_JOBS}" ]]; then
        echo "== build.sh: NATRON_HEAVY_COMPILE_JOBS is '${CACHED_HEAVY_JOBS}' in the cache, want '${HEAVY_JOBS}' -- reconfiguring =="
        RECONFIGURE=1
    fi
    CACHED_MEMORY_LOCK="$(sed -n 's/^NATRON_COMPILE_MEMORY_LOCK:[A-Z]*=//p' "${CMAKE_CACHE}")"
    if [[ "${CACHED_MEMORY_LOCK:-OFF}" != "${MEMORY_LOCK}" ]]; then
        echo "== build.sh: NATRON_COMPILE_MEMORY_LOCK is '${CACHED_MEMORY_LOCK:-OFF}' in the cache, want '${MEMORY_LOCK}' -- reconfiguring =="
        RECONFIGURE=1
    fi
    CACHED_LAUNCHER="$(sed -n 's/^CMAKE_CXX_COMPILER_LAUNCHER:[A-Z]*=//p' "${CMAKE_CACHE}")"
    if [[ "${CACHED_LAUNCHER}" != "${CXX_LAUNCHER}" ]]; then
        echo "== build.sh: CMAKE_CXX_COMPILER_LAUNCHER is '${CACHED_LAUNCHER}' in the cache, want '${CXX_LAUNCHER}' -- reconfiguring =="
        RECONFIGURE=1
    fi
fi

if [[ -f "${CMAKE_CACHE}" && "${RECONFIGURE}" -eq 0 ]]; then
    echo "== build.sh: ${BUILD_DIR}/CMakeCache.txt already exists -- skipping configure =="
    echo "   (pass --reconfigure to force re-running cmake)"
else
    echo "== build.sh: configuring (${BUILD_TYPE}) =="
    echo "+ cd ${BUILD_DIR}"
    echo "+ cmake ${CMAKE_ARGS[*]}"
    ( cd "${BUILD_DIR}" && cmake "${CMAKE_ARGS[@]}" )
fi

if (( ${#OPTIONAL_TARGETS[@]} > 0 )); then
    for target in "${OPTIONAL_TARGETS[@]}"; do
        if ( cd "${BUILD_DIR}" && ninja -t query "${target}" >/dev/null 2>&1 ); then
            BUILD_TARGETS+=("${target}")
        else
            echo "== build.sh: the configured tree defines no target '${target}' -- skipping it =="
        fi
    done
    if (( ${#BUILD_TARGETS[@]} == 0 )); then
        echo "build.sh: none of the requested targets (${OPTIONAL_TARGETS[*]}) is defined in ${BUILD_DIR}" >&2
        exit 1
    fi
fi

echo "== build.sh: building (${BUILD_TYPE}) with ninja -j${JOBS} (${JOBS_SOURCE}), ${LINK_JOBS} link jobs (${LINK_JOBS_SOURCE}), ${HEAVY_JOBS} heavy compile jobs (${HEAVY_JOBS_SOURCE}), memory lock ${MEMORY_LOCK} =="
echo "+ cd ${BUILD_DIR}"
echo "+ ninja -j${JOBS}${BUILD_TARGETS[*]:+ ${BUILD_TARGETS[*]}}"
if [[ -n "${CI:-}" ]]; then free -m; fi
start_memory_sampler
( cd "${BUILD_DIR}" && ninja -j"${JOBS}" "${BUILD_TARGETS[@]}" )
if [[ -n "${CI:-}" ]]; then free -m; fi

echo "== build.sh: build complete: ${BUILD_DIR} =="

if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    echo "build_dir=${BUILD_DIR}" >> "${GITHUB_OUTPUT}"
fi

if [[ "${SHOW_CCACHE_STATS}" -eq 1 ]]; then
    echo "== build.sh: ccache summary =="
    ccache -s
fi
