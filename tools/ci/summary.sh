#!/usr/bin/env bash
# Usage: summary.sh <subcommand> ...
#
#   build <preset> <artifact[,artifact]> [cmake-arg...]
#                                              preset, commit, CMake args, uploaded artifacts
#   ctest <build-dir> <log-artifact>
#                                              pass/fail/total counts, failed test names and
#                                              the cases that passed only on retry
#   budget <report>                            over-budget tests and the slowest ones, from the
#                                              report ctest-costs.py budget wrote
#   gui <script> <result> <artifact>           script, result, output artifact
#   legs <title> <name>=<result>...            one line per job or matrix leg
#   note <title> <line>...                     a heading and free-form lines
#
# Appends Markdown to $GITHUB_STEP_SUMMARY (stdout when unset). It runs as an
# `if: always()` step, often after a failure that left the inputs half-written,
# so every missing file is reported as "unknown" and the exit status is always 0.
#
# JOB_STATUS (the job's `job.status`), when set, is shown as the result.
# NATRON_CTEST_LABEL_EXCLUDE, when set, adds a line counting the suites that label skipped.
# SUMMARY_TITLE, when set, replaces the ctest subcommand's heading, e.g. to name a shard.
set -u

FAILED_CAP=50
BT=$'\x60'
TAB=$'\t'

out() {
    if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
        cat >>"${GITHUB_STEP_SUMMARY}" 2>/dev/null || cat
    else
        cat
    fi
}

or_none() {
    if [[ -n "${1:-}" ]]; then
        printf '%s' "$1"
    else
        printf 'none'
    fi
}

# A comma-separated list of artifact names, each in code formatting.
artifact_list() {
    if [[ -z "${1:-}" ]]; then
        printf 'none'
        return
    fi
    printf "${BT}%s${BT}" "${1//,/${BT}, ${BT}}"
}

status_line() {
    if [[ -n "${JOB_STATUS:-}" ]]; then
        printf -- '- Result: **%s**\n' "${JOB_STATUS}"
    fi
}

cmd_build() {
    local preset="${1:-unknown}" artifact="${2:-}"
    shift $(($# > 2 ? 2 : $#))
    local sha="${GITHUB_SHA:-}"
    {
        printf '### Build · %s\n\n' "${preset}"
        status_line
        printf -- "- Preset: ${BT}%s${BT}\n" "${preset}"
        printf -- "- Commit: ${BT}%s${BT}\n" "$(or_none "${sha::8}")"
        if [[ $# -gt 0 ]]; then
            printf -- "- CMake args: ${BT}%s${BT}\n" "$*"
        else
            printf -- '- CMake args: none\n'
        fi
        printf -- '- Artifact: %s\n' "$(artifact_list "${artifact}")"
        tu_memory_table "build/${preset}/tu-memory.tsv"
    } | out
}

# The 25 compiles with the largest peak RSS, from the TSV tu-memory-launcher.sh appends to.
tu_memory_table() {
    local tsv="$1"
    [[ -s "${tsv}" ]] || return 0
    printf '\n<details><summary>Top 25 translation units by peak memory</summary>\n\n'
    printf '| Peak MiB | Seconds | Source |\n|---:|---:|---|\n'
    sort -t "${TAB}" -k1,1 -rn "${tsv}" 2>/dev/null | head -n 25 \
        | awk -F '\t' '{ printf "| %d | %s | %s |\n", $1 / 1024, $2, $3 }'
    printf '\n</details>\n'
}

# "93% tests passed, 3 tests failed out of 40" -> "37 3 40"
counts_from_stdout() {
    local file="$1" line failed total
    [[ -r "${file}" ]] || return 1
    line="$(grep -E 'tests passed, [0-9]+ tests? failed out of [0-9]+' "${file}" 2>/dev/null | tail -n 1)"
    [[ -n "${line}" ]] || return 1
    failed="$(sed -E 's/.*tests passed, ([0-9]+) tests? failed out of ([0-9]+).*/\1/' <<<"${line}")"
    total="$(sed -E 's/.*tests passed, ([0-9]+) tests? failed out of ([0-9]+).*/\2/' <<<"${line}")"
    printf '%s %s %s' "$((total - failed))" "${failed}" "${total}"
}

# Used when no stdout capture exists (serial `ctest -V` runs).
counts_from_last_test() {
    local file="$1" passed failed
    [[ -r "${file}" ]] || return 1
    passed="$(grep -c '^Test Passed\.' "${file}" 2>/dev/null)"
    failed="$(grep -c '^Test Failed\.' "${file}" 2>/dev/null)"
    [[ "$((passed + failed))" -gt 0 ]] || return 1
    printf '%s %s %s' "${passed}" "${failed}" "$((passed + failed))"
}

# LastTestsFailed.log holds "<index>:<name>" lines; the stdout capture's
# "The following tests FAILED:" list is the fallback, since a serial re-run
# of the failures rewrites the former.
failed_names() {
    local temp="$1/Testing/Temporary" names=""
    if [[ -s "${temp}/LastTestsFailed.log" ]]; then
        names="$(sed -E 's/^[0-9]+://; s/\r$//' "${temp}/LastTestsFailed.log" 2>/dev/null)"
    fi
    if [[ -z "${names}" && -r "${temp}/ctest-stdout.log" ]]; then
        names="$(awk '
            /^The following tests FAILED:/ { in_list = 1; next }
            in_list && /^[ \t]+[0-9]+ - / {
                sub(/^[ \t]+[0-9]+ - /, ""); sub(/ \([^(]*\)$/, ""); print; next
            }
            in_list { in_list = 0 }
        ' "${temp}/ctest-stdout.log" 2>/dev/null)"
    fi
    printf '%s' "${names}"
}

cmd_ctest() {
    local dir="${1:-}" log_artifact="${2:-}"
    local temp="${dir}/Testing/Temporary" skipped counts="" passed failed total names shown retried="" retried_count=0 kept
    counts="$(counts_from_stdout "${temp}/ctest-stdout.log")" ||
        counts="$(counts_from_last_test "${temp}/LastTest.log")" || counts=""
    names="$(failed_names "${dir}")"
    # test.sh lists here the cases that failed the parallel run and passed the serial re-run;
    # the stdout capture still counts them as failed.
    if [[ -s "${temp}/ctest-retried.log" ]]; then
        retried="$(sed -E 's/\r$//' "${temp}/ctest-retried.log" 2>/dev/null | grep . || true)"
        if [[ -n "${retried}" ]]; then
            retried_count="$(grep -c . <<<"${retried}")"
            kept="$(grep -Fxv -f "${temp}/ctest-retried.log" <<<"${names}" || true)"
            names="${kept}"
        fi
    fi
    {
        printf '### %s\n\n' "${SUMMARY_TITLE:-Test · task-graph scheduler}"
        status_line
        if [[ -n "${counts}" ]]; then
            read -r passed failed total <<<"${counts}"
            if ((retried_count > 0 && retried_count <= failed)); then
                passed=$((passed + retried_count))
                failed=$((failed - retried_count))
                printf -- '- Passed: %s (%s only on retry), failed: %s, total: %s\n' "${passed}" "${retried_count}" "${failed}" "${total}"
            else
                printf -- '- Passed: %s, failed: %s, total: %s\n' "${passed}" "${failed}" "${total}"
            fi
        else
            printf -- "- Passed / failed / total: unknown (no ctest output found in ${BT}%s${BT})\n" "${dir}"
        fi
        if [[ -n "${NATRON_CTEST_LABEL_EXCLUDE:-}" ]]; then
            skipped="$(grep -E '^[0-9]+$' "${temp}/ctest-excluded.count" 2>/dev/null | head -n 1)"
            printf -- '- %s %s suites skipped; remote gates and nightly run them\n' "${skipped:-unknown number of}" "${NATRON_CTEST_LABEL_EXCLUDE}"
        fi
        if [[ -n "${log_artifact}" ]]; then
            printf -- "- Log artifact: ${BT}%s${BT}\n" "${log_artifact}"
        fi
        if [[ -n "${retried}" ]]; then
            printf '\nPassed only on retry (failed the parallel run, passed the serial re-run):\n\n'
            while IFS= read -r name; do
                printf -- "- ${BT}%s${BT}\n" "${name}"
            done <<<"${retried}"
        fi
        if [[ -n "${names}" ]]; then
            total="$(grep -c . <<<"${names}")"
            printf '\nFailed tests:\n\n'
            shown="$(head -n "${FAILED_CAP}" <<<"${names}")"
            while IFS= read -r name; do
                printf -- "- ${BT}%s${BT}\n" "${name}"
            done <<<"${shown}"
            if ((total > FAILED_CAP)); then
                printf -- '- ... and %d more' "$((total - FAILED_CAP))"
                if [[ -n "${log_artifact}" ]]; then
                    printf " (see ${BT}%s${BT})" "${log_artifact}"
                fi
                printf '\n'
            fi
        fi
    } | out
}

cmd_budget() {
    local report="${1:-}" heading over leave slowest recheck problem seconds name rest
    [[ -e "${report}" ]] || return 0
    if [[ ! -s "${report}" ]]; then
        printf '### Test time budget\n\n- Test time budget: unknown (the budget check wrote no report)\n' | out
        return 0
    fi
    heading="$(head -n 1 "${report}")"
    leave="$(awk '/^Could leave/ { in_list = 1; next } in_list && NF == 0 { exit } in_list' "${report}" 2>/dev/null)"
    over="$(awk '/test\(s\) over the budget/ { in_list = 1; next } in_list && NF == 0 { exit } in_list' "${report}" 2>/dev/null)"
    recheck="$(awk '/^Re-check of the/ { in_list = 1; next } in_list && NF == 0 { exit } in_list' "${report}" 2>/dev/null)"
    problem="$(grep -m1 '^The re-check counts' "${report}" 2>/dev/null || true)"
    slowest="$(awk '/slowest tests:/ { in_list = 1; next } in_list && NF == 0 { exit } in_list' "${report}" 2>/dev/null)"
    {
        printf '### Test time budget\n\n'
        printf -- '- %s\n' "${heading}"
        if [[ -n "${over}" ]]; then
            printf '\nOver the budget:\n\n'
            while read -r seconds _ name; do
                printf -- "- ${BT}%s${BT}: %s s\n" "${name}" "${seconds}"
            done <<<"${over}"
        elif [[ -n "${recheck}" ]]; then
            printf -- '- No test is over the budget after the re-check\n'
        else
            printf -- '- No test is over the budget\n'
        fi
        if [[ -n "${recheck}" ]]; then
            printf '\nRe-checked alone (main run, then re-check):\n\n'
            while read -r seconds _ name rest; do
                printf -- "- ${BT}%s${BT}: %s s, %s\n" "${name}" "${seconds}" "${rest}"
            done <<<"${recheck}"
            if [[ -n "${problem}" ]]; then
                printf '\n%s\n' "${problem}"
            fi
        fi
        if [[ -n "${leave}" ]]; then
            printf '\nCould leave the heavy label (not a failure):\n\n'
            while read -r seconds _ name; do
                printf -- "- ${BT}%s${BT}: %s s\n" "${name}" "${seconds}"
            done <<<"${leave}"
        fi
        if [[ -n "${slowest}" ]]; then
            printf '\n10 slowest tests:\n\n'
            while read -r seconds _ name; do
                printf -- "- ${BT}%s${BT}: %s s\n" "${name}" "${seconds}"
            done <<<"${slowest}"
        fi
    } | out
}

cmd_gui() {
    local script="${1:-unknown}" result="${2:-}" artifact="${3:-}"
    {
        printf '### GUI · %s\n\n' "${script}"
        printf -- "- Script: ${BT}%s${BT}\n" "${script}"
        printf -- '- Result: **%s**\n' "$(or_none "${result}")"
        printf -- '- Screenshots and output: %s\n' "$(artifact_list "${artifact}")"
    } | out
}

cmd_legs() {
    local title="${1:-Results}" leg
    shift $(($# > 0 ? 1 : 0))
    {
        printf '### %s\n\n' "${title}"
        for leg in "$@"; do
            printf -- '- %s: **%s**\n' "${leg%%=*}" "$(or_none "${leg#*=}")"
        done
    } | out
}

cmd_note() {
    local title="${1:-Summary}" line
    shift $(($# > 0 ? 1 : 0))
    {
        printf '### %s\n\n' "${title}"
        for line in "$@"; do
            printf -- '- %s\n' "${line}"
        done
    } | out
}

main() {
    local sub="${1:-}"
    shift $(($# > 0 ? 1 : 0))
    case "${sub}" in
    build) cmd_build "$@" ;;
    ctest) cmd_ctest "$@" ;;
    budget) cmd_budget "$@" ;;
    gui) cmd_gui "$@" ;;
    legs) cmd_legs "$@" ;;
    note) cmd_note "$@" ;;
    *) echo "summary.sh: unknown subcommand '${sub}'" >&2 ;;
    esac
}

main "$@"
exit 0
