#!/usr/bin/env bash
#
# Run a Natron build on GitHub Actions through the dispatch-only
# remote-build.yml workflow, wait for it, and download the results into
# build/remote/<preset>/. The remote twin of tools/ci/local/build.sh.
#
# Usage:
#   tools/ci/remote/build.sh fast --quick [--tests <regex>]
#   tools/ci/remote/build.sh <fast|release|debug> [--tests] [--ctest-regex <re>] [--record-goldens]
#                            [--shuffle-seeds <n,n,...>] [--repeat-test <name>:<N> [--repeat-parallel <P>] [--repeat-timeout <S>] [--repeat-no-load] [--repeat-env <NAME=VALUE>]...] [--appimage] [--no-remote-ccache] [--debug-symbols] [--cmake-arg <arg>]... [--gui "<script> ..."]
#                            [--measure-link-memory [--measure-split-dwarf]] [--deps-mirror-only]
#   tools/ci/remote/build.sh <fast|release> --from-run <run-id> --gui "<script> ..."
#   tools/ci/remote/build.sh <fast|release|debug> --attach <run-id>
#   tools/ci/remote/build.sh --mode
#
#   fast | release | debug -> the build preset, same meaning as in local/build.sh.
#                        debug never produces an AppImage: one cannot be packaged
#                        in the container, because llvmpipe raises SIGFPE under
#                        the -DDEBUG traps, so it takes neither --appimage nor --gui.
#   --tests           -> also run the ctest suite and smoke tests remotely; the
#                        ctest logs are downloaded even when the run fails.
#                        The suite runs in two shards, split by the per-suite
#                        seconds in Tests/ctest-costs.tsv (stride `ctest -I
#                        <i>,,2` when the table is missing); their logs, ctest-shard<i>.log, are
#                        concatenated into ctest.log, and a result line per
#                        shard plus the combined counts are printed. Counts are
#                        each shard's main run; the last line of ctest.log is the
#                        combined result in ctest's format. To refresh the cost
#                        table from a gate's logs, see tools/ci/remote/README.md.
#   --quick           -> the cheap dev-loop tier, fast preset only: local preflight, then one
#                        remote job that builds only the test targets and runs only the
#                        suites tools/ci/local/related-tests.py selects from the branch's
#                        changed test files. Preflight runs syntax-check.py on the C/C++
#                        files committed since the merge base with origin/main (skipped
#                        with a warning when the compile DB is missing) and `git
#                        clang-format --diff` from that merge base to HEAD, the way the
#                        Format check does; either failing aborts before any dispatch. It
#                        needs git-clang-format and clang-format (set NATRON_CLANG_FORMAT to
#                        a binary; 21.1.8 is the pinned version). It refuses to dispatch
#                        while a quick run of this branch is queued or in progress, and
#                        never cancels it. Nothing selected builds the Tests target and runs
#                        no suite.
#                        Takes none of --gui, --appimage, --repeat-test, --record-goldens,
#                        --ctest-regex, --from-run, --attach, --debug-symbols,
#                        --shuffle-seeds, --measure-link-memory or --deps-mirror-only, and no
#                        release or debug preset. The run title
#                        carries "[quick]"; the run id is printed and watched as usual.
#   --tests <regex>   -> with --quick only: also select the suites matching <regex> (passed
#                        to related-tests.py --tests). Without --quick, --tests takes no
#                        argument. For a regex without --quick, use --ctest-regex.
#   --ctest-regex <re> -> implies --tests; the ctest job runs only the ctest
#                        entries matching <re> (`ctest -R`; one entry per gtest
#                        suite, e.g. '^NativeBlurTest$'), and a regex matching
#                        none fails the job. A regex run is not sharded: shard 1
#                        runs every match. The smoke test still runs. For
#                        intermediate fix builds only: a milestone's
#                        verification gate must run the full suite without it.
#   --record-goldens  -> implies --tests; also records the native, Cycles and MoonRay golden
#                        renders (NativeGoldenTest, NativeIDistortAmountTest,
#                        NativeIWarpTest, USDRenderCyclesTest,
#                        USDRenderCyclesLiveTextureTest, USDRenderMoonRayLiveTextureTest,
#                        USDRenderCyclesProjectionTest, USDRenderMoonRayProjectionTest,
#                        USDRenderUdimFilesCyclesTest, USDRenderUdimFilesMoonRayTest,
#                        USDRenderStormTest)
#                        remotely and downloads them, STAMP included, into
#                        Tests/fixtures/native-golden/ of this checkout, with NatronUtilityGoldenTest's. The
#                        references bind bit for bit only under the preset that
#                        recorded them (see STAMP). Also records the resampling
#                        parity references of NativeTransformTest (CubicMinifyingAndRotated,
#                        MaskedMixHalf, SkewYX) and NativeReformatTest (FitIntoAFixedBox,
#                        ToFormatWithAPixelAspectRatio, ToProjectFormatFromTheSourceRoD)
#                        into Tests/fixtures/native-parity/; no other parity reference changes.
#   --shuffle-seeds <n,n,...> -> implies --tests; the ctest job also runs once
#                        per seed with GTEST_SHUFFLE=1 GTEST_RANDOM_SEED=<seed>,
#                        after its unshuffled run, e.g. --shuffle-seeds 1,2,3.
#                        Every seed runs even if an earlier one failed, and each
#                        run's log is ctest-seed<seed>.log (both shards' halves,
#                        concatenated) next to the unshuffled ctest.log. The ctest step's
#                        timeout is a fixed 120 minutes, which fits about five
#                        seeds on the debug preset, so at most 5 seeds are
#                        accepted.
#   --repeat-test <name>:<N> -> implies --tests; after its normal ctest run, the ctest
#                        job runs the one ctest case matching the regex <name> N times
#                        under background ctest load (`tools/ci/local/test.sh repeat
#                        <name> <N>`), stopping at the first failure. The log is
#                        ctest-repeat.log next to the ctest log. <name>
#                        must not contain a colon or whitespace.
#                        Every iteration's log and any hung one's thread stacks are
#                        downloaded into repeat/ next to it.
#   --repeat-parallel <P> -> with --repeat-test: copies of the case run at once
#                        (test.sh repeat --parallel; default 4).
#   --repeat-timeout <S> -> with --repeat-test: seconds each copy may run before its
#                        stacks are dumped and it is killed (test.sh repeat --timeout;
#                        default 900). The repeat step itself stops after 90 minutes.
#   --repeat-no-load  -> with --repeat-test: skip the background ctest load, so
#                        timings are not skewed by it (test.sh repeat --no-load).
#   --repeat-env <NAME=VALUE> -> with --repeat-test: set NAME in the repeat step's
#                        environment, which every iteration inherits but the
#                        background load does not (a test's own ENVIRONMENT
#                        property still wins).
#                        Repeatable; NAME starts NATRON_ or GTEST_, VALUE may not
#                        contain whitespace. Two are read by the repeat step itself:
#                        NATRON_REPEAT_GTEST_EXCLUDE=<Suite.Case[:Suite.Case...]> drops
#                        those gtest cases from every iteration, and
#                        NATRON_REPEAT_KEEP_GOING=1 runs all N iterations and reports,
#                        per case, how many of them FAILED.
#   --appimage        -> also package the AppImage and download it into build/remote/<preset>/.
#                        Without it (or --gui or --debug-symbols, which imply it) the
#                        run builds no AppImage. Use it for UAT builds and for a run
#                        meant as a later --from-run source.
#   --no-appimage     -> the default: no AppImage. Rejected beside --appimage, --gui or
#                        --debug-symbols.
#   --debug-symbols   -> implies --appimage; also download the symbol tables the bundle's strip removes,
#                        as natron-symbols.tar.gz beside the AppImage and unpacked into
#                        build/remote/<preset>/symbols/: a .build-id tree for eu-stack
#                        --debuginfo-path and <exe>.bin.syms listings for
#                        heavy_scene_stack_window.py --symbols. The AppImage is the
#                        same one a run without it ships.
#   --measure-link-memory -> debug or release only; after the build (even a failed one),
#                        re-link Tests under GNU ld, --no-keep-memory,
#                        --reduce-memory-overheads, lld and mold. Both presets build a
#                        plain -g tree with the low-memory option off (a full ccache-off
#                        build, so the run takes much longer), plus one row for the tree
#                        as configured (tools/ci/local/measure-link-memory.sh). The peak-memory table
#                        and link logs are downloaded into
#                        build/remote/<preset>/link-memory/. The table is printed at the end.
#   --measure-split-dwarf -> implies --measure-link-memory; also builds a second,
#                        -gsplit-dwarf tree of the same preset remotely and measures its
#                        Tests link, adding a full build to the run time.
#   --no-remote-ccache -> build with a local-only ccache,
#                        without the shared remote ccache storage (the
#                        CCACHE_REMOTE_STORAGE repo secret).
#   --cmake-arg <arg> -> pass <arg> to the remote cmake configure, e.g.
#                        --cmake-arg -DNATRON_GPU=OFF. Repeatable. The args reach
#                        the workflow as one space-separated input, so an arg
#                        containing whitespace is rejected.
#   --deps-mirror-only -> forbid upstream fallback for pinned build downloads
#                        (NATRON_DEPS_MIRROR_ONLY=1 for the asset fetch steps and
#                        the dev image build). Not with --from-run or --attach.
#   --gui "<script> ..." -> after the build, run each Tests/gui/<name>.py script
#                        (space-separated) under Xvfb against the AppImage, in up
#                        to 4 parallel jobs that each run a group of the scripts
#                        one after another, and download each one's
#                        screenshots, results.txt and natron.log into
#                        build/remote/<preset>/gui/<name>/. Prints a PASS/FAIL
#                        line per script and fails if any script failed. Implies
#                        --appimage, so not with debug.
#   --from-run <run-id> -> skip the build and run the --gui scripts against the
#                        <preset> AppImage of an earlier remote-build run, using
#                        the scripts and fixtures of the commit that run built
#                        (so its branch need not carry this workflow). Takes no
#                        build or test options, and needs --gui. Fails before
#                        dispatching when that run has no unexpired <preset>
#                        AppImage (a run without --appimage or --gui has none). Only
#                        build/remote/<preset>/gui/ is replaced.
#   --gui-ref <ref>    -> with --from-run: check out this branch or sha for the
#                        scripts, fixtures and run-gui-test.sh instead of the
#                        from-run commit; the AppImage is still that run's.
#   --attach <run-id> -> skip the dispatch and the wait for the run to appear, and wait for
#                        and collect the existing run <run-id> exactly as if this
#                        invocation had dispatched it: same build/remote/<preset>/
#                        output, summary lines and exit status. Use it when a
#                        dispatch timed out (see FIND_TIMEOUT_SECS) or the script was
#                        interrupted; the run id is printed by the original
#                        invocation or found as the timeout message says. What the
#                        run was asked to do is read from the run: its name gives
#                        tests, AppImage, goldens and GUI; its artifacts give the
#                        repeat logs, symbols and the GUI scripts (a GUI script
#                        that uploaded nothing is not reported). <preset> must
#                        match the run's. Takes no build, test, --gui, --from-run or
#                        --gui-ref options. Needs no pushed HEAD. A --from-run
#                        GUI-only run is attached the same way.
#   --mode            -> print the build mode (local or remote) and exit. Takes
#                        no other arguments. The mode is the first non-blank,
#                        non-# line of .local/build-mode at the repo root; a
#                        missing file means remote.
#
# The workflow runs the commit that is pushed, not the working tree, so this
# refuses unless HEAD equals origin/<current branch> (not with --attach). It never pushes.
#
# Environment:
#   FIND_TIMEOUT_SECS  seconds to wait for the dispatched run to appear (default 900).
#                      On timeout the dispatch token and the --attach command are printed.

set -euo pipefail

# Bash reads a script as it runs, so a checkout or edit of this file during a
# long quick preflight shifts the read offset and runs the tail of an
# already-executed line. The group is parsed whole before anything runs.
{

WORKFLOW="remote-build.yml"
# The run can appear many minutes after the dispatch when the Actions queue is backed up.
FIND_TIMEOUT_SECS="${FIND_TIMEOUT_SECS:-900}"
FIND_INTERVAL_SECS="${NATRON_REMOTE_FIND_INTERVAL_SECS:-10}"
WATCH_INTERVAL_SECS="${NATRON_REMOTE_WATCH_INTERVAL_SECS:-60}"
if [[ ! "${FIND_TIMEOUT_SECS}" =~ ^[1-9][0-9]*$ ]]; then
    echo "build.sh: FIND_TIMEOUT_SECS must be a positive whole number of seconds, got '${FIND_TIMEOUT_SECS}'" >&2
    exit 1
fi
for interval_var in FIND_INTERVAL_SECS WATCH_INTERVAL_SECS; do
    if [[ ! "${!interval_var}" =~ ^[1-9][0-9]*$ ]]; then
        echo "build.sh: NATRON_REMOTE_${interval_var} must be a positive whole number of seconds, got '${!interval_var}'" >&2
        exit 1
    fi
done

usage() {
    echo "usage: build.sh fast --quick [--tests <regex>]" >&2
    echo "       build.sh <fast|release|debug> [--tests] [--ctest-regex <re>] [--record-goldens] [--shuffle-seeds <n,n,...>] [--repeat-test <name>:<N> [--repeat-parallel <P>] [--repeat-timeout <S>] [--repeat-no-load] [--repeat-env <NAME=VALUE>]...] [--appimage] [--no-remote-ccache] [--debug-symbols] [--cmake-arg <arg>]... [--gui \"<script> ...\"] [--measure-link-memory [--measure-split-dwarf]] [--deps-mirror-only]" >&2
    echo "       build.sh <fast|release|debug> --attach <run-id>" >&2
    echo "       build.sh <fast|release> --from-run <run-id> [--gui-ref <ref>] --gui \"<script> ...\"" >&2
    echo "       build.sh --mode" >&2
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
REPO_ROOT="$(git -C "${SCRIPT_DIR}" rev-parse --show-toplevel)"

print_mode() {
    local file="${REPO_ROOT}/.local/build-mode"
    local line value=""
    if [[ -f "${file}" ]]; then
        while IFS= read -r line || [[ -n "${line}" ]]; do
            line="${line#"${line%%[![:space:]]*}"}"
            line="${line%"${line##*[![:space:]]}"}"
            if [[ -z "${line}" || "${line}" == \#* ]]; then
                continue
            fi
            value="${line}"
            break
        done < "${file}"
    fi
    case "${value}" in
        ""|remote) echo "remote" ;;
        local) echo "local" ;;
        *)
            echo "build.sh: ${file}: invalid build mode '${value}' (expected 'local' or 'remote')" >&2
            exit 1
            ;;
    esac
}

PRESET=""
RUN_TESTS=false
RECORD_GOLDENS=false
WANT_APPIMAGE=false
NO_APPIMAGE=false
DEBUG_SYMBOLS=false
MEASURE_LINK_MEMORY=false
MEASURE_SPLIT_DWARF=false
REMOTE_CCACHE=true
SHUFFLE_SEEDS=""
REPEAT_TEST=""
REPEAT_PARALLEL=""
REPEAT_TIMEOUT=""
REPEAT_ENV=""
REPEAT_NO_LOAD=false
CTEST_REGEX=""
QUICK=false
QUICK_TESTS=""
QUICK_REGEX=""
BUILD_TARGETS=""
# The remote Test job's matrix; a ctest_regex run uses shard 1 alone.
CTEST_SHARDS=2
CMAKE_ARGS=""
GUI_SCRIPTS=""
FROM_RUN=""
GUI_REF=""
ATTACH=""
ATTACH_GUI=false
REPEAT_COLLECT=false
BUILD_OPTION=false
DEPS_MIRROR_ONLY=false

if [[ " $* " == *" --mode "* ]]; then
    if [[ $# -ne 1 ]]; then
        echo "build.sh: --mode takes no other arguments" >&2
        usage
        exit 1
    fi
    print_mode
    exit 0
fi

while [[ $# -gt 0 ]]; do
    arg="$1"
    shift
    case "${arg}" in
        fast|release|debug)
            if [[ -n "${PRESET}" ]]; then
                echo "build.sh: preset given twice ('${PRESET}' and '${arg}')" >&2
                usage
                exit 1
            fi
            PRESET="${arg}"
            ;;
        --quick)
            QUICK=true
            RUN_TESTS=true
            BUILD_OPTION=true
            ;;
        --tests)
            RUN_TESTS=true
            BUILD_OPTION=true
            if [[ ( "${QUICK}" == "true" || " $* " == *" --quick "* ) && $# -gt 0 && "$1" != -* && "$1" != fast && "$1" != release && "$1" != debug ]]; then
                QUICK_TESTS="$1"
                shift
            fi
            ;;
        --record-goldens)
            RECORD_GOLDENS=true
            RUN_TESTS=true
            BUILD_OPTION=true
            ;;
        --ctest-regex)
            if [[ $# -eq 0 || -z "$1" || "$1" == --* ]]; then
                echo "build.sh: --ctest-regex needs a ctest -R regex, got '${1:-}'" >&2
                usage
                exit 1
            fi
            CTEST_REGEX="$1"
            CTEST_SHARDS=1
            shift
            RUN_TESTS=true
            BUILD_OPTION=true
            ;;
        --shuffle-seeds)
            if [[ $# -eq 0 ]]; then
                echo "build.sh: --shuffle-seeds needs a comma-separated list of seeds" >&2
                usage
                exit 1
            fi
            SHUFFLE_SEEDS="$1"
            shift
            RUN_TESTS=true
            BUILD_OPTION=true
            ;;
        --repeat-test)
            if [[ $# -eq 0 || ! "$1" =~ ^[^:[:space:]]+:[1-9][0-9]*$ ]]; then
                echo "build.sh: --repeat-test needs <name>:<N> (no colon or whitespace in name, N a positive integer), got '${1:-}'" >&2
                usage
                exit 1
            fi
            REPEAT_TEST="$1"
            shift
            RUN_TESTS=true
            BUILD_OPTION=true
            ;;
        --repeat-parallel|--repeat-timeout)
            if [[ $# -eq 0 || ! "$1" =~ ^[1-9][0-9]*$ ]]; then
                echo "build.sh: ${arg} needs a positive integer, got '${1:-}'" >&2
                usage
                exit 1
            fi
            if [[ "${arg}" == --repeat-parallel ]]; then
                REPEAT_PARALLEL="$1"
            else
                REPEAT_TIMEOUT="$1"
            fi
            shift
            BUILD_OPTION=true
            ;;
        --repeat-no-load)
            REPEAT_NO_LOAD=true
            BUILD_OPTION=true
            ;;
        --repeat-env)
            if [[ $# -eq 0 || ! "$1" =~ ^(NATRON_|GTEST_)[A-Z0-9_]*=[^[:space:]]*$ ]]; then
                echo "build.sh: --repeat-env needs NAME=VALUE with NAME starting NATRON_ or GTEST_ (no whitespace), got '${1:-}'" >&2
                usage
                exit 1
            fi
            REPEAT_ENV="${REPEAT_ENV:+${REPEAT_ENV} }$1"
            shift
            BUILD_OPTION=true
            ;;
        --appimage)
            WANT_APPIMAGE=true
            BUILD_OPTION=true
            ;;
        --no-appimage)
            NO_APPIMAGE=true
            BUILD_OPTION=true
            ;;
        --debug-symbols)
            DEBUG_SYMBOLS=true
            WANT_APPIMAGE=true
            BUILD_OPTION=true
            ;;
        --no-remote-ccache)
            REMOTE_CCACHE=false
            BUILD_OPTION=true
            ;;
        --measure-link-memory)
            MEASURE_LINK_MEMORY=true
            BUILD_OPTION=true
            ;;
        --measure-split-dwarf)
            MEASURE_LINK_MEMORY=true
            MEASURE_SPLIT_DWARF=true
            BUILD_OPTION=true
            ;;
        --cmake-arg)
            if [[ $# -eq 0 ]]; then
                echo "build.sh: --cmake-arg needs an argument" >&2
                usage
                exit 1
            fi
            if [[ -z "$1" || "$1" =~ [[:space:]] ]]; then
                echo "build.sh: --cmake-arg must be non-empty and contain no whitespace, got '$1'" >&2
                usage
                exit 1
            fi
            CMAKE_ARGS="${CMAKE_ARGS:+${CMAKE_ARGS} }$1"
            shift
            BUILD_OPTION=true
            ;;
        --deps-mirror-only)
            DEPS_MIRROR_ONLY=true
            ;;
        --gui)
            if [[ $# -eq 0 ]]; then
                echo "build.sh: --gui needs a space-separated list of Tests/gui scripts" >&2
                usage
                exit 1
            fi
            for script in $1; do
                if ! [[ "${script}" =~ ^Tests/gui/[A-Za-z0-9_][A-Za-z0-9_.-]*\.py$ ]]; then
                    echo "build.sh: --gui takes Tests/gui/<name>.py paths relative to the repo root, got '${script}'" >&2
                    usage
                    exit 1
                fi
                GUI_SCRIPTS="${GUI_SCRIPTS:+${GUI_SCRIPTS} }${script}"
            done
            shift
            ;;
        --from-run)
            if [[ $# -eq 0 || ! "$1" =~ ^[0-9]+$ ]]; then
                echo "build.sh: --from-run needs a numeric run id" >&2
                usage
                exit 1
            fi
            FROM_RUN="$1"
            shift
            ;;
        --gui-ref)
            if [[ $# -eq 0 || -z "$1" || "$1" == -* ]]; then
                echo "build.sh: --gui-ref needs a branch name or sha" >&2
                usage
                exit 1
            fi
            GUI_REF="$1"
            shift
            ;;
        --attach)
            if [[ $# -eq 0 || ! "$1" =~ ^[0-9]+$ ]]; then
                echo "build.sh: --attach needs a numeric run id" >&2
                usage
                exit 1
            fi
            ATTACH="$1"
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "build.sh: unknown argument '${arg}'" >&2
            usage
            exit 1
            ;;
    esac
done

if [[ -z "${PRESET}" ]]; then
    echo "build.sh: a preset (fast|release|debug) is required" >&2
    usage
    exit 1
fi

if [[ "${QUICK}" == "true" ]]; then
    if [[ "${PRESET}" != "fast" ]]; then
        echo "build.sh: --quick runs the fast preset only, got '${PRESET}'" >&2
        usage
        exit 1
    fi
    CTEST_SHARDS=1
    if [[ -n "${GUI_SCRIPTS}" || "${WANT_APPIMAGE}" == "true" || -n "${REPEAT_TEST}" || "${RECORD_GOLDENS}" == "true" \
        || "${DEBUG_SYMBOLS}" == "true" || -n "${CTEST_REGEX}" || -n "${SHUFFLE_SEEDS}" || -n "${FROM_RUN}" || -n "${ATTACH}" \
        || "${MEASURE_LINK_MEMORY}" == "true" || "${DEPS_MIRROR_ONLY}" == "true" ]]; then
        echo "build.sh: --quick takes none of --gui, --appimage, --repeat-test, --record-goldens, --ctest-regex, --shuffle-seeds, --debug-symbols, --from-run, --attach, --measure-link-memory or --deps-mirror-only (--tests <regex> selects extra suites)" >&2
        usage
        exit 1
    fi
fi

if [[ ( -n "${REPEAT_PARALLEL}" || -n "${REPEAT_TIMEOUT}" || -n "${REPEAT_ENV}" || "${REPEAT_NO_LOAD}" == "true" ) && -z "${REPEAT_TEST}" ]]; then
    echo "build.sh: --repeat-parallel, --repeat-timeout, --repeat-no-load and --repeat-env need --repeat-test" >&2
    usage
    exit 1
fi

# The ctest step's 120-minute timeout covers about five seeds on the debug preset.
if [[ -n "${SHUFFLE_SEEDS}" ]] && (( $(tr -cd ',' <<<"${SHUFFLE_SEEDS}" | wc -c) + 1 > 5 )); then
    echo "build.sh: --shuffle-seeds accepts at most 5 seeds (the ctest step's 120-minute timeout covers about five), got '${SHUFFLE_SEEDS}'" >&2
    usage
    exit 1
fi

# gtest takes a seed from 0 to 99999; 0 would pick a time-based one, which a rerun cannot repeat.
if [[ -n "${SHUFFLE_SEEDS}" ]] && ! [[ "${SHUFFLE_SEEDS}" =~ ^[1-9][0-9]{0,4}(,[1-9][0-9]{0,4})*$ ]]; then
    echo "build.sh: --shuffle-seeds must be comma-separated integers from 1 to 99999, got '${SHUFFLE_SEEDS}'" >&2
    usage
    exit 1
fi

if [[ -n "${GUI_REF}" && -z "${FROM_RUN}" ]]; then
    echo "build.sh: --gui-ref is only valid with --from-run" >&2
    usage
    exit 1
fi

if [[ -n "${ATTACH}" ]]; then
    if [[ "${BUILD_OPTION}" == "true" || "${DEPS_MIRROR_ONLY}" == "true" || -n "${GUI_SCRIPTS}" || -n "${FROM_RUN}" || -n "${GUI_REF}" ]]; then
        echo "build.sh: --attach collects an existing run and reads what it was asked to do from the run; it takes no dispatch options (build, test, --deps-mirror-only, --gui, --from-run, --gui-ref)" >&2
        usage
        exit 1
    fi
elif [[ -n "${FROM_RUN}" ]]; then
    if [[ -z "${GUI_SCRIPTS}" ]]; then
        echo "build.sh: --from-run skips the build, so it needs --gui" >&2
        usage
        exit 1
    fi
    if [[ "${BUILD_OPTION}" == "true" || "${DEPS_MIRROR_ONLY}" == "true" ]]; then
        echo "build.sh: --from-run skips the build and tests; it takes no build or test options" >&2
        usage
        exit 1
    fi
    if [[ "${PRESET}" == "debug" ]]; then
        echo "build.sh: the debug preset has no AppImage to run GUI scripts against" >&2
        usage
        exit 1
    fi
elif [[ -n "${GUI_SCRIPTS}" ]]; then
    WANT_APPIMAGE=true
fi

if [[ "${NO_APPIMAGE}" == "true" && "${WANT_APPIMAGE}" == "true" ]]; then
    echo "build.sh: --no-appimage contradicts --appimage, --gui and --debug-symbols, which all package an AppImage" >&2
    usage
    exit 1
fi

if [[ -z "${ATTACH}" && -z "${FROM_RUN}" && "${PRESET}" == "debug" && "${WANT_APPIMAGE}" == "true" ]]; then
    echo "build.sh: the debug preset builds no AppImage (llvmpipe raises SIGFPE under -DDEBUG traps in the container), so it takes neither --appimage, --gui nor --debug-symbols" >&2
    usage
    exit 1
fi

if [[ "${MEASURE_LINK_MEMORY}" == "true" && "${PRESET}" == "fast" ]]; then
    echo "build.sh: --measure-link-memory and --measure-split-dwarf measure the debug or release Tests link, so they need the debug or release preset" >&2
    usage
    exit 1
fi

if [[ -n "${REPEAT_TEST}" ]]; then
    REPEAT_COLLECT=true
fi

QUICK_LABEL="[quick]"

quick_preflight() {
    local main_root compdb base_rev cf_bin cf_version cf_pinned
    local committed=() dirty=() file

    if ! base_rev="$(git merge-base origin/main HEAD 2>/dev/null)"; then
        echo "build.sh: no merge base with origin/main; fetch it first" >&2
        exit 1
    fi

    main_root="$(cd "$(git rev-parse --git-common-dir)/.." && pwd)"
    compdb="${main_root}/build/fast/compile_commands.json"
    if [[ -f "${compdb}" ]]; then
        # syntax-check.py otherwise adds working-tree and untracked files, which the run never builds.
        while IFS= read -r file; do
            [[ -f "${REPO_ROOT}/${file}" ]] && committed+=("${file}")
        done < <(git -C "${REPO_ROOT}" diff --name-only --diff-filter=d "${base_rev}" HEAD -- \
            '*.c' '*.cc' '*.cxx' '*.cpp' '*.h' '*.hh' '*.hpp')
        if (( ${#committed[@]} == 0 )); then
            echo "== build.sh: quick preflight: no committed C/C++ changes; skipping the syntax check =="
        else
            mapfile -t dirty < <(git -C "${REPO_ROOT}" diff --name-only HEAD -- "${committed[@]}")
            if (( ${#dirty[@]} > 0 )); then
                echo "build.sh: warning: syntax-check compiles the working-tree copies of these files, which differ from the pushed HEAD: ${dirty[*]}" >&2
            fi
            echo "== build.sh: quick preflight: syntax-check =="
            if ! python3 -I "${REPO_ROOT}/tools/ci/local/syntax-check.py" --root "${REPO_ROOT}" "${committed[@]}"; then
                echo "build.sh: syntax-check failed; nothing was dispatched" >&2
                exit 1
            fi
        fi
    else
        echo "build.sh: warning: no compile DB at ${compdb}; skipping the syntax check" >&2
    fi

    cf_bin="${NATRON_CLANG_FORMAT:-$(command -v clang-format || true)}"
    if [[ -z "${cf_bin}" ]] || ! command -v git-clang-format >/dev/null 2>&1; then
        echo "build.sh: --quick needs clang-format and git-clang-format on PATH (or NATRON_CLANG_FORMAT) to check the changed lines; nothing was dispatched" >&2
        exit 1
    fi
    cf_version="$("${cf_bin}" --version 2>&1 || true)"
    cf_pinned="$("${REPO_ROOT}/tools/ci/local/clang-format-check.sh" version)"
    if [[ "${cf_version}" != *"${cf_pinned}"* ]]; then
        echo "build.sh: warning: ${cf_bin} is '${cf_version}', not the pinned ${cf_pinned}; its verdict may differ from CI" >&2
    fi

    echo "== build.sh: quick preflight: clang-format from ${base_rev:0:10} to HEAD =="
    if ! "${REPO_ROOT}/tools/ci/local/clang-format-check.sh" diff "${base_rev}" "${cf_bin}" HEAD; then
        echo "build.sh: clang-format wants changes on the lines above; nothing was dispatched" >&2
        exit 1
    fi
}

# A second quick run would compete for the one runner slot the first holds.
quick_cap_check() {
    local active
    active="$(gh run list --workflow "${WORKFLOW}" --branch "${BRANCH}" \
        --json databaseId,displayTitle,status --limit 30 \
        --jq ".[] | select(.status != \"completed\") | select(.displayTitle | contains(\"${QUICK_LABEL}\")) | \"\\(.databaseId) \\(.displayTitle)\"" \
        | head -n1)" || {
        echo "build.sh: could not list the runs of ${WORKFLOW} on ${BRANCH}; nothing was dispatched" >&2
        exit 1
    }
    if [[ -n "${active}" ]]; then
        echo "build.sh: a quick run of ${BRANCH} is still active: run ${active}" >&2
        echo "Wait for it (build.sh fast --attach ${active%% *}); this script never cancels it. Nothing was dispatched." >&2
        exit 1
    fi
}

quick_select() {
    local args=() json
    if [[ -n "${QUICK_TESTS}" ]]; then
        args=(--tests "${QUICK_TESTS}")
    fi
    json="$(python3 -I "${REPO_ROOT}/tools/ci/local/related-tests.py" --root "${REPO_ROOT}" --committed-only ${args[@]+"${args[@]}"})" || {
        echo "build.sh: related-tests.py failed; nothing was dispatched" >&2
        exit 1
    }
    QUICK_REGEX="$(python3 -I -c 'import json,sys; print(json.load(sys.stdin)["regex"])' <<<"${json}")"
    BUILD_TARGETS="$(python3 -I -c 'import json,sys; print(" ".join(json.load(sys.stdin)["targets"]))' <<<"${json}")"
    if [[ -z "${QUICK_REGEX}" ]]; then
        RUN_TESTS=false
        echo "== build.sh: no tests selected: build only (targets '${BUILD_TARGETS}') =="
        return
    fi
    echo "== build.sh: quick selection: targets '${BUILD_TARGETS}', ctest -R '${QUICK_REGEX}' =="
}

if [[ -n "${NATRON_REMOTE_RUN_STATE_DIR:-}" && "${NATRON_REMOTE_RUN_STATE_DIR}" != /* ]]; then
    NATRON_REMOTE_RUN_STATE_DIR="${PWD}/${NATRON_REMOTE_RUN_STATE_DIR}"
fi

cd "${REPO_ROOT}"

# The workflow would fail on the same check, but only after the dev image job; asking here
# fails in seconds.
if [[ -n "${FROM_RUN}" && -z "${ATTACH}" ]]; then
    if ! FROM_SHA="$(gh api "repos/{owner}/{repo}/actions/runs/${FROM_RUN}" --jq .head_sha 2>/dev/null)" || [[ -z "${FROM_SHA}" ]]; then
        echo "build.sh: cannot look up run ${FROM_RUN}; is it a remote-build run id of this repository?" >&2
        exit 1
    fi
    FROM_ARTIFACT="natron-${PRESET}-${FROM_SHA}"
    if ! FROM_AVAILABLE="$(gh api --paginate "repos/{owner}/{repo}/actions/runs/${FROM_RUN}/artifacts" \
        --jq '.artifacts[] | select(.expired | not) | .name' 2>/dev/null)"; then
        echo "build.sh: cannot list the artifacts of run ${FROM_RUN}" >&2
        exit 1
    fi
    if ! grep -qxF "${FROM_ARTIFACT}" <<<"${FROM_AVAILABLE}"; then
        FROM_OTHERS="$(grep '^natron-' <<<"${FROM_AVAILABLE}" | grep -v '^natron-symbols-' | tr '\n' ' ' || true)"
        echo "build.sh: run ${FROM_RUN} has no unexpired ${PRESET} AppImage (artifact ${FROM_ARTIFACT})." >&2
        echo "Runs package only with --appimage or --gui; rebuild with --appimage to make a --from-run source. AppImages it does have: ${FROM_OTHERS:-none}" >&2
        exit 1
    fi
fi

if [[ -n "${ATTACH}" ]]; then
    ATTACH_JSON="$(gh api "repos/{owner}/{repo}/actions/runs/${ATTACH}" \
        --jq '[.path, .display_title, .head_sha] | @tsv' 2>/dev/null || true)"
    IFS=$'\t' read -r ATTACH_PATH ATTACH_TITLE RUN_SHA <<<"${ATTACH_JSON}"
    if [[ "${ATTACH_PATH}" != ".github/workflows/${WORKFLOW}" || -z "${RUN_SHA}" ]]; then
        echo "build.sh: cannot look up run ${ATTACH} as a ${WORKFLOW} run of this repository" >&2
        exit 1
    fi
    HEAD_SHA="${RUN_SHA}"
    # The run name is the only record of what the dispatch asked for besides the artifacts,
    # and it ends with " · <label> · <token>", so the flags are read from the part before that.
    if [[ ! "${ATTACH_TITLE}" =~ ^Remote\ build\ ·\ ([a-z]+)\ ·\ (.*)$ ]]; then
        echo "build.sh: run ${ATTACH} ('${ATTACH_TITLE}') was not dispatched by build.sh" >&2
        exit 1
    fi
    if [[ "${BASH_REMATCH[1]}" != "${PRESET}" ]]; then
        echo "build.sh: run ${ATTACH} is a ${BASH_REMATCH[1]} run, not ${PRESET}; attach with: build.sh ${BASH_REMATCH[1]} --attach ${ATTACH}" >&2
        exit 1
    fi
    ATTACH_WHAT="${BASH_REMATCH[2]%% · *}"
    if [[ "${ATTACH_WHAT}" == *", ctest -R "* ]]; then
        CTEST_SHARDS=1
    fi
    # The free-form ctest regex and cmake args come last in the name; cut them so their text
    # cannot match a flag.
    ATTACH_FLAGS="${ATTACH_WHAT%%, ctest -R *}"
    ATTACH_FLAGS="${ATTACH_FLAGS%%, cmake:*}"
    if [[ "${ATTACH_FLAGS}" =~ ^GUI\ only\ \(from\ run\ ([0-9]+)\)$ ]]; then
        FROM_RUN="${BASH_REMATCH[1]}"
        ATTACH_GUI=true
    elif [[ "${ATTACH_FLAGS}" =~ ^build(,|$) ]]; then
        [[ "${ATTACH_FLAGS}" == *", tests"* ]] && RUN_TESTS=true
        [[ "${ATTACH_FLAGS}" == *", AppImage"* ]] && WANT_APPIMAGE=true
        [[ "${ATTACH_FLAGS}" == *", goldens"* ]] && RECORD_GOLDENS=true
        [[ "${ATTACH_FLAGS}" == *", GUI"* ]] && ATTACH_GUI=true
    else
        echo "build.sh: run ${ATTACH} ('${ATTACH_TITLE}') was not dispatched by build.sh" >&2
        exit 1
    fi
    # Goldens are copied into Tests/fixtures, which must be the tree the run built.
    LOCAL_SHA="$(git rev-parse HEAD)"
    if [[ "${LOCAL_SHA}" != "${RUN_SHA}" ]]; then
        if [[ "${RECORD_GOLDENS}" == "true" && "${NATRON_ATTACH_ANY_HEAD:-}" != "1" ]]; then
            echo "build.sh: run ${ATTACH} recorded goldens at ${RUN_SHA:0:10} but HEAD is ${LOCAL_SHA:0:10}." >&2
            echo "Check out ${RUN_SHA:0:10} first, or set NATRON_ATTACH_ANY_HEAD=1 to copy them into this tree anyway." >&2
            exit 1
        fi
        echo "build.sh: warning: HEAD (${LOCAL_SHA:0:10}) is not the run's commit (${RUN_SHA:0:10})" >&2
    fi
    RUN_ID="${ATTACH}"
    echo "== build.sh: attaching to run ${RUN_ID} (${RUN_SHA:0:10}): ${ATTACH_WHAT} =="
else
    BRANCH="$(git symbolic-ref --quiet --short HEAD || true)"
    if [[ -z "${BRANCH}" ]]; then
        echo "build.sh: HEAD is detached; check out a branch that is pushed to origin" >&2
        exit 1
    fi

    if ! git fetch --quiet origin "${BRANCH}"; then
        echo "build.sh: could not fetch origin/${BRANCH}; has the branch been pushed?" >&2
        exit 1
    fi

    HEAD_SHA="$(git rev-parse HEAD)"
    REMOTE_SHA="$(git rev-parse --verify --quiet "refs/remotes/origin/${BRANCH}^{commit}" || true)"
    if [[ "${HEAD_SHA}" != "${REMOTE_SHA}" ]]; then
        echo "build.sh: HEAD (${HEAD_SHA:0:10}) is not origin/${BRANCH} (${REMOTE_SHA:0:10})." >&2
        echo "The remote build runs the pushed commit, so push first; this script never pushes." >&2
        exit 1
    fi

    if [[ "${QUICK}" == "true" ]]; then
        quick_preflight
        quick_cap_check
        quick_select
    fi

    if [[ -z "${FROM_RUN}" ]]; then
        for script in ${GUI_SCRIPTS}; do
            if ! git cat-file -e "HEAD:${script}" 2>/dev/null; then
                echo "build.sh: ${script} is not in the pushed commit" >&2
                exit 1
            fi
        done
    fi

    if [[ -n "$(git status --porcelain --untracked-files=normal)" ]]; then
        echo "build.sh: warning: uncommitted changes are not part of the remote build" >&2
    fi

    TOKEN="#$(od -An -N4 -tx1 /dev/urandom | tr -d ' \n')"

    LABEL="$(gh pr list --head "${BRANCH}" --state open --json title --jq '.[0].title // empty' 2>/dev/null || true)"
    LABEL="${LABEL:-${BRANCH}}"
    if [[ "${QUICK}" == "true" ]]; then
        LABEL="${QUICK_LABEL} ${LABEL}"
    fi

    # A ref whose workflow predates the repeat_test input rejects it, so send it only when used.
    REPEAT_ARGS=()
    if [[ -n "${REPEAT_TEST}" ]]; then
        REPEAT_ARGS=(-f "repeat_test=${REPEAT_TEST}")
    fi
    if [[ -n "${REPEAT_PARALLEL}" ]]; then
        REPEAT_ARGS+=(-f "repeat_parallel=${REPEAT_PARALLEL}")
    fi
    if [[ -n "${REPEAT_TIMEOUT}" ]]; then
        REPEAT_ARGS+=(-f "repeat_timeout=${REPEAT_TIMEOUT}")
    fi
    if [[ "${REPEAT_NO_LOAD}" == "true" ]]; then
        REPEAT_ARGS+=(-f "repeat_no_load=true")
    fi
    if [[ -n "${REPEAT_ENV}" ]]; then
        REPEAT_ARGS+=(-f "repeat_env=${REPEAT_ENV}")
    fi
    if [[ "${DEBUG_SYMBOLS}" == "true" ]]; then
        REPEAT_ARGS+=(-f "debug_symbols=true")
    fi
    if [[ -n "${CTEST_REGEX}" ]]; then
        REPEAT_ARGS+=(-f "ctest_regex=${CTEST_REGEX}")
    fi
    if [[ "${QUICK}" == "true" ]]; then
        REPEAT_ARGS+=(-f "quick=true" -f "build_targets=${BUILD_TARGETS}")
        if [[ -n "${QUICK_REGEX}" ]]; then
            REPEAT_ARGS+=(-f "ctest_regex=${QUICK_REGEX}")
        fi
    fi
    if [[ "${MEASURE_LINK_MEMORY}" == "true" ]]; then
        REPEAT_ARGS+=(-f "measure_link_memory=true")
    fi
    if [[ "${MEASURE_SPLIT_DWARF}" == "true" ]]; then
        REPEAT_ARGS+=(-f "measure_split_dwarf=true")
    fi

    # Sent only when switched off, so a ref whose workflow predates the input still dispatches.
    REMOTE_CCACHE_ARGS=()
    if [[ "${REMOTE_CCACHE}" == false ]]; then
        REMOTE_CCACHE_ARGS=(-f "remote_ccache=false")
    fi

    DEPS_MIRROR_ARGS=()
    if [[ "${DEPS_MIRROR_ONLY}" == true ]]; then
        DEPS_MIRROR_ARGS=(-f "deps_mirror_only=true")
    fi

    echo "== build.sh: dispatching ${WORKFLOW} on ${BRANCH} (${HEAD_SHA:0:10}) token=${TOKEN} =="
    gh workflow run "${WORKFLOW}" --ref "${BRANCH}" \
        -f "preset=${PRESET}" \
        -f "tests=${RUN_TESTS}" \
        -f "record_goldens=${RECORD_GOLDENS}" \
        -f "appimage=${WANT_APPIMAGE}" \
        -f "shuffle_seeds=${SHUFFLE_SEEDS}" \
        ${REPEAT_ARGS[@]+"${REPEAT_ARGS[@]}"} \
        ${REMOTE_CCACHE_ARGS[@]+"${REMOTE_CCACHE_ARGS[@]}"} \
        ${DEPS_MIRROR_ARGS[@]+"${DEPS_MIRROR_ARGS[@]}"} \
        -f "cmake_args=${CMAKE_ARGS}" \
        -f "label=${LABEL}" \
        -f "token=${TOKEN}" \
        -f "gui_scripts=${GUI_SCRIPTS}" \
        -f "from_run=${FROM_RUN}" \
        -f "gui_ref=${GUI_REF}"
fi

RUN_STATE_DIR="${NATRON_REMOTE_RUN_STATE_DIR:-}"
if [[ -n "${RUN_STATE_DIR}" ]]; then
    mkdir -p "${RUN_STATE_DIR}/clients"
    CLIENT_FILE="${RUN_STATE_DIR}/clients/$$"
    : >"${CLIENT_FILE}"
    trap 'rm -f "${CLIENT_FILE:?}"' EXIT
fi

# Every watcher but the one holding the lock exits at once, so a race between
# two build.sh instances starting one is harmless.
ensure_watcher() {
    if flock -n "${RUN_STATE_DIR}/watcher.lock" true 2>/dev/null; then
        setsid nohup "${SCRIPT_DIR}/watch-runs.sh" "${RUN_STATE_DIR}" \
            >>"${RUN_STATE_DIR}/watcher.log" 2>&1 </dev/null &
    fi
}

# True when the watcher polled within its last three intervals.
watcher_fresh() {
    local beat="" interval=""
    # The heartbeat has no trailing newline, so read fails even when it filled both fields.
    read -r beat interval 2>/dev/null <"${RUN_STATE_DIR}/heartbeat" || true
    [[ "${beat}" =~ ^[0-9]+$ && "${interval}" =~ ^[0-9]+$ ]] || return 1
    (( $(date +%s) - beat <= 3 * interval ))
}

if [[ -n "${RUN_STATE_DIR}" ]]; then
    ensure_watcher
fi

if [[ -z "${ATTACH}" ]]; then
    # gh 2.23 prints no run ID on dispatch, so the run is found by the token that
    # the workflow echoes into its run name.
    RUN_ID=""
    deadline=$((SECONDS + FIND_TIMEOUT_SECS))
    while [[ -z "${RUN_ID}" ]]; do
        if [[ -n "${RUN_STATE_DIR}" ]] && watcher_fresh; then
            RUN_ID="$(awk -F'\t' -v token="${TOKEN}" 'index($3, token) { print $1 "\t" $2; exit }' \
                "${RUN_STATE_DIR}/titles.tsv" 2>/dev/null || true)"
        else
            if [[ -n "${RUN_STATE_DIR}" ]]; then
                ensure_watcher
            fi
            RUN_ID="$(gh run list --workflow "${WORKFLOW}" --branch "${BRANCH}" \
                --json databaseId,displayTitle,headSha --limit 20 \
                --jq ".[] | select(.displayTitle | contains(\"${TOKEN}\")) | [.databaseId, .headSha] | @tsv" \
                | head -n1 || true)"
        fi
        if [[ -n "${RUN_ID}" ]]; then
            RUN_SHA="${RUN_ID#*$'\t'}"
            RUN_ID="${RUN_ID%%$'\t'*}"
            break
        fi
        if [[ -n "${RUN_STATE_DIR}" ]]; then
            ensure_watcher
        fi
        if (( SECONDS >= deadline )); then
            echo "build.sh: ERROR: no run with token ${TOKEN} appeared within ${FIND_TIMEOUT_SECS}s" >&2
            echo "The dispatch may still have been accepted and the run only be queued. Do not dispatch again." >&2
            echo "Find the run id with: gh api 'repos/{owner}/{repo}/actions/workflows/${WORKFLOW}/runs?branch=${BRANCH}&per_page=50' --jq '.workflow_runs[] | select(.display_title | contains(\"${TOKEN}\")) | .id'" >&2
            echo "Then collect it as if it had been dispatched here: build.sh ${PRESET} --attach <run-id>" >&2
            exit 1
        fi
        sleep "${FIND_INTERVAL_SECS}"
    done
fi

RUN_URL="$(gh run view "${RUN_ID}" --json url --jq .url)"
echo "== build.sh: run ${RUN_ID}: ${RUN_URL} =="
if [[ -z "${ATTACH}" && "${RUN_SHA}" != "${HEAD_SHA}" ]]; then
    echo "build.sh: ERROR: run ${RUN_ID} built ${RUN_SHA:0:10}, expected ${HEAD_SHA:0:10}: ${RUN_URL}" >&2
    exit 1
fi

# A transient API error (GitHub answers 502 at times) yields an empty state, which is retried
# at the next interval rather than taken as an outcome. `gh api` on the run is one call, where
# `gh run view` may also fetch the jobs.
RUN_CONCLUSION=""
LAST_RUN_STATUS=""
LAST_PROGRESS_SECS="${SECONDS}"
while true; do
    RUN_STATE=""
    POLL_SECS="${WATCH_INTERVAL_SECS}"
    # A run missing from titles.tsv has dropped out of the watcher's list, so its state file
    # would never change again.
    if [[ -n "${RUN_STATE_DIR}" ]] && watcher_fresh \
        && awk -F'\t' -v id="${RUN_ID}" '$1 == id { found = 1; exit } END { exit !found }' \
            "${RUN_STATE_DIR}/titles.tsv" 2>/dev/null; then
        RUN_STATE="$(cat "${RUN_STATE_DIR}/${RUN_ID}" 2>/dev/null || true)"
        POLL_SECS="${FIND_INTERVAL_SECS}"
    fi
    if [[ -z "${RUN_STATE}" ]]; then
        if [[ -n "${RUN_STATE_DIR}" ]]; then
            ensure_watcher
        fi
        RUN_STATE="$(gh api "repos/{owner}/{repo}/actions/runs/${RUN_ID}" \
            --jq '.status + " " + (.conclusion // "")' 2>/dev/null || true)"
    fi
    if [[ -n "${RUN_STATE}" && "${RUN_STATE%% *}" != "${LAST_RUN_STATUS}" ]]; then
        LAST_RUN_STATUS="${RUN_STATE%% *}"
        echo "build.sh: run ${RUN_ID} is ${LAST_RUN_STATUS}"
    fi
    if (( SECONDS - LAST_PROGRESS_SECS >= 600 )); then
        LAST_PROGRESS_SECS="${SECONDS}"
        echo "build.sh: run ${RUN_ID} still ${LAST_RUN_STATUS:-unknown}"
    fi
    if [[ "${RUN_STATE%% *}" == "completed" ]]; then
        RUN_CONCLUSION="${RUN_STATE#* }"
        break
    fi
    sleep "${POLL_SECS}"
done

# Artifact names carry the preset and sha, so they show what an attached run produced beyond
# what its name records: repeat logs, symbols, and which GUI scripts ran.
RUN_STATUS=0
if [[ -n "${ATTACH}" ]]; then
    ATTACH_ARTIFACTS=""
    ATTACH_EXPIRED=""
    ATTACH_LISTED=false
    for _ in 1 2 3 4; do
        if ATTACH_LIST="$(gh api --paginate "repos/{owner}/{repo}/actions/runs/${RUN_ID}/artifacts" \
            --jq '.artifacts[] | [.name, (.expired | tostring)] | @tsv' 2>/dev/null)"; then
            ATTACH_LISTED=true
            break
        fi
        sleep "${FIND_INTERVAL_SECS}"
    done
    if [[ "${ATTACH_LISTED}" == "true" ]]; then
        ATTACH_ARTIFACTS="$(awk -F'\t' '$2 == "false" {print $1}' <<<"${ATTACH_LIST}")"
        ATTACH_EXPIRED="$(awk -F'\t' '$2 == "true" {print $1}' <<<"${ATTACH_LIST}")"
    else
        echo "build.sh: could not list the artifacts of run ${RUN_ID}" >&2
        RUN_STATUS=1
    fi
    if grep -qxF "ctest-repeat-${PRESET}-${HEAD_SHA}" <<<"${ATTACH_ARTIFACTS}"; then
        REPEAT_COLLECT=true
    fi
    if grep -qxF "natron-symbols-${PRESET}-${HEAD_SHA}" <<<"${ATTACH_ARTIFACTS}"; then
        DEBUG_SYMBOLS=true
    fi
    while IFS= read -r artifact; do
        if [[ "${artifact}" =~ ^gui-(.+)-${PRESET}-[0-9a-f]+$ ]]; then
            GUI_SCRIPTS="${GUI_SCRIPTS:+${GUI_SCRIPTS} }Tests/gui/${BASH_REMATCH[1]}.py"
        fi
    done <<<"${ATTACH_ARTIFACTS}"
    if [[ "${ATTACH_LISTED}" == "true" && "${ATTACH_GUI}" == "true" && -z "${GUI_SCRIPTS}" ]]; then
        if grep -q '^gui-' <<<"${ATTACH_EXPIRED}"; then
            echo "build.sh: the GUI artifacts of run ${RUN_ID} have expired" >&2
        else
            echo "build.sh: run ${RUN_ID} was dispatched with GUI scripts but uploaded no GUI output" >&2
        fi
        RUN_STATUS=1
    fi
fi
if [[ "${RUN_CONCLUSION}" != "success" ]]; then
    echo "build.sh: run ${RUN_ID} concluded '${RUN_CONCLUSION}'" >&2
    RUN_STATUS=1
fi

OUT_DIR="${REPO_ROOT}/build/remote/${PRESET}"
GUI_DIR="${OUT_DIR}/gui"
# A --from-run run builds nothing, so it keeps the AppImage and logs of the last build.
if [[ -n "${FROM_RUN}" ]]; then
    rm -rf "${GUI_DIR}"
else
    rm -rf "${OUT_DIR}"
fi
mkdir -p "${OUT_DIR}"

# A missing artifact (step skipped, run cancelled early) must not replace the
# run's own status, so a failed download only reports. A few attempts ride out
# transient API errors.
download_artifact() {
    local name="$1"
    local dir="${2:-${OUT_DIR}}"
    local staging="${OUT_DIR:?}/.download-${name}"
    for _ in 1 2 3; do
        rm -rf "${staging:?}"
        if gh run download "${RUN_ID}" -n "${name}" -D "${staging}" >/dev/null 2>&1; then
            mkdir -p "${dir}"
            cp -R "${staging}/." "${dir}/"
            rm -rf "${staging:?}"
            return 0
        fi
        sleep "${FIND_INTERVAL_SECS}"
    done
    rm -rf "${staging:?}"
    echo "build.sh: artifact ${name} was not available for download" >&2
    return 1
}

APPIMAGE=""
CTEST_LOG_DIR=""
CTEST_RESULT_LINES=()

# Concatenates the shards' logs into ctest.log and each seed's into ctest-seed<seed>.log, so the
# directory reads as one unsharded run, and records each shard's ctest result line and the sums.
# The last line of ctest.log is the combined result in ctest's own format, because callers read
# the overall result with `grep -E 'tests passed|tests failed' ctest.log | tail -1`.
# An artifact from a run without shards already has ctest.log and is left as it is.
merge_ctest_shards() {
    local dir="$1" shard log line rerun failed total sum_failed=0 sum_total=0 seeds=() seed name
    local retried_names retried_count
    local missing=() re='tests passed, ([0-9]+) tests? failed out of ([0-9]+)' note combined
    [[ -n "$(find "${dir}" -maxdepth 1 -name 'ctest-shard*.log' -print -quit)" ]] || return 0
    : >"${dir}/ctest.log"
    for ((shard = 1; shard <= CTEST_SHARDS; shard++)); do
        log="${dir}/ctest-shard${shard}.log"
        if [[ ! -f "${log}" ]]; then
            CTEST_RESULT_LINES+=("shard ${shard} of ${CTEST_SHARDS}: no log")
            missing+=("${shard}")
            continue
        fi
        {
            echo "== ctest shard ${shard} of ${CTEST_SHARDS} =="
            cat "${log}"
        } >>"${dir}/ctest.log"
        # The first result line is the shard's main run; a second one is test.sh's serial
        # --rerun-failed pass over the failures, which counts only those cases.
        line="$(grep -E "${re}" "${log}" | sed -n 1p || true)"
        if [[ -z "${line}" ]]; then
            CTEST_RESULT_LINES+=("shard ${shard} of ${CTEST_SHARDS}: no result line (timed out or cancelled?)")
            missing+=("${shard}")
            continue
        fi
        [[ "${line}" =~ ${re} ]]
        failed="${BASH_REMATCH[1]}"
        total="${BASH_REMATCH[2]}"
        note=""
        # test.sh passes the step when the serial re-run passes every case that failed; those
        # cases are in the result line as failures but must not count against the shard.
        retried_names="$(sed -n 's/^test\.sh: passed only on retry: //p' "${log}" | tr -d '\r' || true)"
        retried_count=0
        [[ -z "${retried_names}" ]] || retried_count="$(grep -c . <<<"${retried_names}")"
        if ((retried_count > 0 && retried_count <= failed)); then
            failed=$((failed - retried_count))
            note=" (${retried_count} passed only on retry: $(tr '\n' ' ' <<<"${retried_names}" | sed 's/ $//'))"
        fi
        sum_failed=$((sum_failed + failed))
        sum_total=$((sum_total + total))
        if ((failed > 0)); then
            rerun="$(grep -E "${re}" "${log}" | sed -n 2p || true)"
            if [[ "${rerun}" =~ ${re} ]]; then
                if ((BASH_REMATCH[1] == 0)); then
                    note+=" (rerun of the failures passed: flaky)"
                else
                    note+=" (rerun of the failures: ${BASH_REMATCH[1]} still failed)"
                fi
            else
                note+=" (no rerun result)"
            fi
        fi
        CTEST_RESULT_LINES+=("shard ${shard} of ${CTEST_SHARDS}: ${line}${note}")
    done
    if ((${#missing[@]} == 0 && sum_total > 0)); then
        combined="$(printf '%d%% tests passed, %d tests failed out of %d' \
            $((100 * (sum_total - sum_failed) / sum_total)) "${sum_failed}" "${sum_total}")"
    else
        combined="ctest incomplete, no result from shard(s) ${missing[*]:-?}: ${sum_failed} tests failed out of ${sum_total} reported"
    fi
    echo "${combined}" >>"${dir}/ctest.log"
    CTEST_RESULT_LINES+=("all shards: ${combined}")
    while IFS= read -r name; do
        [[ "${name}" =~ ^ctest-shard[0-9]+-seed([0-9]+)\.log$ ]] && seeds+=("${BASH_REMATCH[1]}")
    done < <(find "${dir}" -maxdepth 1 -name 'ctest-shard*-seed*.log' -printf '%f\n' | sort -u)
    for seed in $(printf '%s\n' ${seeds[@]+"${seeds[@]}"} | sort -nu); do
        : >"${dir}/ctest-seed${seed}.log"
        for ((shard = 1; shard <= CTEST_SHARDS; shard++)); do
            log="${dir}/ctest-shard${shard}-seed${seed}.log"
            if [[ -f "${log}" ]]; then
                {
                    echo "== ctest shard ${shard} of ${CTEST_SHARDS}, seed ${seed} =="
                    cat "${log}"
                } >>"${dir}/ctest-seed${seed}.log"
            fi
        done
    done
}

if [[ "${WANT_APPIMAGE}" == "true" ]]; then
    if download_artifact "natron-${PRESET}-${HEAD_SHA}"; then
        APPIMAGE="$(find "${OUT_DIR}" -maxdepth 1 -name '*.AppImage' -print -quit)"
        if [[ -n "${APPIMAGE}" ]]; then
            chmod +x "${APPIMAGE}"
        fi
    fi
fi

SYMBOLS_DIR=""
if [[ "${DEBUG_SYMBOLS}" == "true" ]] && download_artifact "natron-symbols-${PRESET}-${HEAD_SHA}"; then
    rm -rf "${OUT_DIR:?}/symbols"
    mkdir -p "${OUT_DIR}/symbols"
    if tar -C "${OUT_DIR}/symbols" -xzf "${OUT_DIR}/natron-symbols.tar.gz"; then
        SYMBOLS_DIR="${OUT_DIR}/symbols"
    fi
fi

if [[ "${RUN_TESTS}" == "true" ]]; then
    if download_artifact "ctest-logs-${PRESET}-${HEAD_SHA}"; then
        CTEST_LOG_DIR="${OUT_DIR}"
        merge_ctest_shards "${CTEST_LOG_DIR}"
        while IFS= read -r stall_log; do
            echo "Watchdog log of a test process that did not finish cleanly: ${stall_log}"
        done < <(find "${CTEST_LOG_DIR}" -mindepth 2 -maxdepth 2 -path '*/stall-shard*/*.log' ! -name '*.late-exit.log' -print | sort)
    fi
fi

REPEAT_DIRS=()
if [[ "${REPEAT_COLLECT}" == "true" ]]; then
    if download_artifact "ctest-repeat-${PRESET}-${HEAD_SHA}" "${OUT_DIR}/repeat"; then
        REPEAT_DIRS+=("${OUT_DIR}/repeat")
    fi
fi

GOLDEN_DIR=""
if [[ "${RECORD_GOLDENS}" == "true" ]]; then
    GOLDEN_DIR="${REPO_ROOT}/Tests/fixtures/native-golden"
    GOLDEN_TMP="${OUT_DIR}/native-goldens"
    mkdir -p "${GOLDEN_TMP}"
    if download_artifact "native-goldens-${PRESET}-${HEAD_SHA}" "${GOLDEN_TMP}"; then
        mkdir -p "${GOLDEN_DIR}"
        cp -R "${GOLDEN_TMP}/." "${GOLDEN_DIR}/"
    else
        GOLDEN_DIR=""
        RUN_STATUS=1
    fi
fi

PARITY_DIR=""
if [[ "${RECORD_GOLDENS}" == "true" ]]; then
    PARITY_DIR="${REPO_ROOT}/Tests/fixtures/native-parity"
    PARITY_TMP="${OUT_DIR}/native-parity"
    mkdir -p "${PARITY_TMP}"
    if download_artifact "native-parity-${PRESET}-${HEAD_SHA}" "${PARITY_TMP}"; then
        mkdir -p "${PARITY_DIR}"
        cp -R "${PARITY_TMP}/." "${PARITY_DIR}/"
    else
        PARITY_DIR=""
        RUN_STATUS=1
    fi
fi

LINK_MEMORY_TABLE=""
if [[ "${MEASURE_LINK_MEMORY}" == "true" ]] \
    && download_artifact "link-memory-${PRESET}-${HEAD_SHA}" "${OUT_DIR}/link-memory"; then
    LINK_MEMORY_TABLE="${OUT_DIR}/link-memory/link-memory.md"
fi

# The artifacts carry the tested commit's sha, which for --from-run is the other run's, so
# they are looked up by prefix. A GUI job runs a group of scripts, so a script's result is the
# exit-status file in its artifact; a branch whose workflow still runs one job per script has
# none, and there the script passes only when its job succeeded.
GUI_FAILED=0
GUI_LINES=()
if [[ -n "${GUI_SCRIPTS}" ]]; then
    ARTIFACT_NAMES="$(gh api --paginate "repos/{owner}/{repo}/actions/runs/${RUN_ID}/artifacts" \
        --jq '.artifacts[].name' 2>/dev/null || true)"
    JOB_CONCLUSIONS="$(gh run view "${RUN_ID}" --json jobs \
        --jq '.jobs[] | [.name, .conclusion] | @tsv' 2>/dev/null || true)"
    for script in ${GUI_SCRIPTS}; do
        name="$(basename "${script}" .py)"
        dir="${GUI_DIR}/${name}"
        artifact="$(grep -m1 -E "^gui-${name//./\\.}-${PRESET}-[0-9a-f]+\$" <<<"${ARTIFACT_NAMES}" || true)"
        if [[ -n "${artifact}" ]]; then
            download_artifact "${artifact}" "${dir}" || true
        else
            echo "build.sh: run ${RUN_ID} uploaded no output for ${script}" >&2
        fi
        if [[ -f "${dir}/exit-status" ]]; then
            status="$(tr -d '[:space:]' <"${dir}/exit-status")"
            if [[ "${status}" == 0 ]]; then
                conclusion=success
            else
                conclusion="exit ${status:-unknown}"
            fi
        else
            conclusion="$(awk -F'\t' -v job="GUI · ${name}" '$1 == job { print $2; exit }' <<<"${JOB_CONCLUSIONS}")"
        fi
        detail=""
        if [[ -f "${dir}/results.txt" ]]; then
            detail="$(grep -c '^PASS' "${dir}/results.txt" || true) passed, $(grep -c '^FAIL' "${dir}/results.txt" || true) failed"
        else
            detail="no results.txt"
        fi
        if [[ "${conclusion}" == "success" ]]; then
            GUI_LINES+=("PASS ${script} (${detail}): ${dir}")
        else
            GUI_LINES+=("FAIL ${script} (${conclusion:-no result}, ${detail}): ${dir}")
            GUI_FAILED=1
        fi
    done
    if [[ "${GUI_FAILED}" -ne 0 ]]; then
        RUN_STATUS=1
    fi
fi

if [[ -n "${FROM_RUN}" ]]; then
    if [[ "${RUN_STATUS}" -eq 0 ]]; then
        echo "== build.sh: GUI checks against run ${FROM_RUN} succeeded: ${RUN_URL} =="
    else
        echo "== build.sh: GUI checks against run ${FROM_RUN} FAILED: ${RUN_URL} ==" >&2
    fi
elif [[ "${RUN_STATUS}" -eq 0 ]]; then
    echo "== build.sh: remote build succeeded: ${RUN_URL} =="
    if [[ -n "${APPIMAGE}" ]]; then
        echo "AppImage: ${APPIMAGE}"
        if [[ -n "${SYMBOLS_DIR}" ]]; then
            echo "symbols: ${OUT_DIR}/natron-symbols.tar.gz (unpacked in ${SYMBOLS_DIR})"
        elif [[ "${DEBUG_SYMBOLS}" == "true" ]]; then
            echo "build.sh: --debug-symbols given but no symbols were downloaded" >&2
        fi
    elif [[ "${WANT_APPIMAGE}" == "true" ]]; then
        echo "build.sh: run succeeded but no AppImage was downloaded" >&2
        RUN_STATUS=1
    fi
else
    echo "== build.sh: remote build FAILED (exit ${RUN_STATUS}): ${RUN_URL} ==" >&2
fi
if [[ -n "${GOLDEN_DIR}" ]]; then
    echo "native goldens: ${GOLDEN_DIR}"
fi
if [[ -n "${PARITY_DIR}" ]]; then
    echo "native parity references: ${PARITY_DIR}"
fi
if [[ -n "${CTEST_LOG_DIR}" ]]; then
    echo "ctest logs: ${CTEST_LOG_DIR}"
    for line in ${CTEST_RESULT_LINES[@]+"${CTEST_RESULT_LINES[@]}"}; do
        echo "ctest: ${line}"
    done
    for log in "${CTEST_LOG_DIR}"/ctest-seed*.log; do
        if [[ -f "${log}" ]]; then
            echo "shuffled ctest log: ${log}"
        fi
    done
fi
for dir in ${REPEAT_DIRS[@]+"${REPEAT_DIRS[@]}"}; do
    echo "repeat iteration logs: ${dir}"
done
for line in "${GUI_LINES[@]}"; do
    echo "gui: ${line}"
done
if [[ -f "${LINK_MEMORY_TABLE}" ]]; then
    echo "link memory table: ${LINK_MEMORY_TABLE}"
    cat "${LINK_MEMORY_TABLE}"
elif [[ "${MEASURE_LINK_MEMORY}" == "true" ]]; then
    echo "build.sh: --measure-link-memory given but no table was downloaded" >&2
fi

exit "${RUN_STATUS}"
}
