#!/usr/bin/env bash
# Compiler launcher: runs the compile command it is given and appends
# "<peak RSS KB>\t<seconds>\t<source>" to $NATRON_TU_MEMORY_TSV.
#
# The measurement must never change the build's outcome, so the compiler's exit
# status is passed through and every failure of the bookkeeping is ignored.
if [[ -z "${NATRON_TU_MEMORY_TSV:-}" || ! -x /usr/bin/time ]]; then
    exec "$@"
fi

stat_file="$(mktemp 2>/dev/null)" || exec "$@"

/usr/bin/time -f '%M %e' -o "${stat_file}" "$@"
status=$?

source_file=""
prev=""
for arg in "$@"; do
    if [[ "${prev}" == "-c" ]]; then
        source_file="${arg}"
    fi
    prev="${arg}"
done

# On a non-zero exit GNU time writes a "Command exited" line first; the numbers are last.
read -r kb secs < <(tail -n 1 "${stat_file}" 2>/dev/null) || true
if [[ "${kb:-}" =~ ^[0-9]+$ && -n "${source_file}" ]]; then
    printf '%s\t%s\t%s\n' "${kb}" "${secs:-0}" "${source_file}" >>"${NATRON_TU_MEMORY_TSV}" 2>/dev/null || true
fi
rm -f "${stat_file}"

exit "${status}"
