#!/usr/bin/env bash
# Compiler launcher, chained before ccache. Two independent jobs:
#
# - With $NATRON_TU_MEMORY_TSV set, it appends "<peak RSS KB>\t<seconds>\t<source>" to that
#   file for every compile.
# - When the build directory holds natron-compile-weights.tsv (CMake writes it under
#   NATRON_COMPILE_MEMORY_LOCK), a source listed there with weight 2 ("huge") takes both tokens
#   of a two-token semaphore before it compiles and a weight-1 ("heavy") source takes one, so a
#   huge compile never runs beside another listed one.
#
# Neither may change the build's outcome: the compiler's exit status is passed through and
# every failure of the bookkeeping or the locking falls back to compiling unthrottled.

source_file=""
prev=""
for arg in "$@"; do
    if [[ "${prev}" == "-c" ]]; then
        source_file="${arg}"
    fi
    prev="${arg}"
done

tok0_fd=""
tok1_fd=""

# Huge compiles take token 0 then token 1, always in that order and blocking, so two of them
# cannot each hold one token. A heavy compile holds nothing while it waits, so it closes no
# cycle either. Polling rather than blocking on one token lets it take whichever frees first.
take_tokens() {
    local weight="$1"
    exec {tok0_fd}>>"${PWD}/.natron-compile-token.0" || return 1
    exec {tok1_fd}>>"${PWD}/.natron-compile-token.1" || return 1
    if (( weight >= 2 )); then
        flock "${tok0_fd}" && flock "${tok1_fd}"
        return
    fi
    local status
    while :; do
        flock -n -E 75 "${tok0_fd}" && return 0
        flock -n -E 75 "${tok1_fd}" && return 0
        status=$?
        (( status == 75 )) || return 1
        sleep 2
    done
}

weights_file="${PWD}/natron-compile-weights.tsv"
if [[ -n "${source_file}" && -s "${weights_file}" ]] && command -v flock >/dev/null 2>&1; then
    source_path="${source_file}"
    [[ "${source_path}" == /* ]] || source_path="${PWD}/${source_path}"
    weight="$(awk -F '\t' -v src="${source_path}" '$2 == src && $1 > w { w = $1 } END { print w + 0 }' \
        "${weights_file}" 2>/dev/null)"
    if [[ "${weight}" =~ ^[12]$ ]]; then
        take_tokens "${weight}" 2>/dev/null
    fi
fi

# The locks belong to this shell's open file descriptions. The compiler must not inherit them:
# anything it leaves running (a ccache storage helper, say) would keep the tokens held after
# the compile ends. Closing them in the child leaves the parent's locks untouched, and they
# drop when this shell exits, however the compile ends.
run_compiler() {
    (
        [[ -n "${tok0_fd}" ]] && exec {tok0_fd}>&-
        [[ -n "${tok1_fd}" ]] && exec {tok1_fd}>&-
        exec "$@"
    )
}

if [[ -z "${NATRON_TU_MEMORY_TSV:-}" || ! -x /usr/bin/time ]]; then
    [[ -z "${tok0_fd}" ]] && exec "$@"
    run_compiler "$@"
    exit $?
fi

stat_file="$(mktemp 2>/dev/null)"
if [[ -z "${stat_file}" ]]; then
    run_compiler "$@"
    exit $?
fi

run_compiler /usr/bin/time -f '%M %e' -o "${stat_file}" "$@"
status=$?

# On a non-zero exit GNU time writes a "Command exited" line first; the numbers are last.
read -r kb secs < <(tail -n 1 "${stat_file}" 2>/dev/null) || true
if [[ "${kb:-}" =~ ^[0-9]+$ && -n "${source_file}" ]]; then
    printf '%s\t%s\t%s\n' "${kb}" "${secs:-0}" "${source_file}" >>"${NATRON_TU_MEMORY_TSV}" 2>/dev/null || true
fi
rm -f "${stat_file}"

exit "${status}"
