#!/usr/bin/env bash
# Prints `ccache -s`, then one line that reads the remote numbers correctly and
# the config that decides whether two runs share remote keys.
#
# Only remote misses (errors count as misses) were actually compiled, and under
# remote-only storage the local counters stay 0. The line also reports how far the compiled
# commit is behind main and warns when the remote hit rate is low.
{ set +x; } 2>/dev/null
set -uo pipefail

ccache -s

stats="$(ccache --print-stats 2>/dev/null)" || stats=""
stat() {
  awk -v k="$1" '$1 == k { print $2; found = 1 } END { if (!found) print 0 }' <<<"${stats}"
}
local_hit="$(stat local_storage_hit)"
local_miss="$(stat local_storage_miss)"
remote_hit="$(stat remote_storage_hit)"
remote_miss="$(stat remote_storage_miss)"
remote_error="$(stat remote_storage_error)"
remote_timeout="$(stat remote_storage_timeout)"

base_line="base age: unknown (remote off)"
base_age() {
  local sha api_ok resp behind merge_sha merge_date merge_epoch days
  if [[ -z "${GITHUB_TOKEN:-}" || -z "${GITHUB_REPOSITORY:-}" ]]; then
    base_line="base age: unknown (no GITHUB_TOKEN or GITHUB_REPOSITORY)"
    return
  fi
  sha="$(git -c safe.directory='*' rev-parse HEAD 2>/dev/null)" || sha=""
  sha="${sha:-${GITHUB_SHA:-}}"
  if [[ -z "${sha}" ]]; then
    base_line="base age: unknown (no commit)"
    return
  fi
  api_ok=1
  resp="$(curl -fsS --max-time 20 \
    -H "Authorization: Bearer ${GITHUB_TOKEN}" \
    -H "Accept: application/vnd.github+json" \
    "${GITHUB_API_URL:-https://api.github.com}/repos/${GITHUB_REPOSITORY}/compare/main...${sha}?per_page=1" 2>/dev/null)" || api_ok=0
  if [[ "${api_ok}" -eq 0 ]]; then
    base_line="base age: unknown (GitHub API call failed)"
    return
  fi
  behind="$(jq -r '.behind_by // empty' <<<"${resp}" 2>/dev/null)" || behind=""
  if [[ ! "${behind}" =~ ^[0-9]+$ ]]; then
    base_line="base age: unknown (unexpected API answer)"
    return
  fi
  if [[ "${behind}" -eq 0 ]]; then
    base_line="base: up to date with main"
    return
  fi
  merge_sha="$(jq -r '.merge_base_commit.sha // empty' <<<"${resp}" 2>/dev/null)" || merge_sha=""
  merge_date="$(jq -r '.merge_base_commit.commit.committer.date // empty' <<<"${resp}" 2>/dev/null)" || merge_date=""
  merge_epoch=""
  if [[ -n "${merge_date}" ]]; then
    merge_epoch="$(date -d "${merge_date}" +%s 2>/dev/null)" || merge_epoch=""
  fi
  if [[ -n "${merge_epoch}" ]]; then
    days=$(( ($(date +%s) - merge_epoch) / 86400 ))
    base_line="base: ${behind} commits / ${days} days behind main (merge base ${merge_date%%T*})"
  else
    base_line="base: ${behind} commits behind main (merge base ${merge_sha:0:10})"
  fi
}

summary=""
warn=""
echo
if [[ -n "${CCACHE_REMOTE_STORAGE:-}" ]]; then
  # Under remote-only storage the local counters stay 0, so remote hits plus
  # remote misses is the lookup count.
  lookups=$((remote_hit + remote_miss))
  pct=0
  if [[ "${lookups}" -gt 0 ]]; then
    pct=$((100 * remote_hit / lookups))
  fi
  summary="ccache summary: local hits ${local_hit}; remote hits ${remote_hit}/${lookups} lookups (${pct}%); true compiles ${remote_miss} (remote misses); remote errors ${remote_error}, timeouts ${remote_timeout}"
  echo "${summary}"
  base_age
  if [[ "${lookups}" -gt 0 && "${pct}" -lt 50 ]]; then
    warn="${PRESET:-${GITHUB_JOB:-build}} remote hits ${pct}% (${remote_hit}/${lookups}); ${remote_miss} true compiles; remote errors ${remote_error}, timeouts ${remote_timeout}"
    echo "::warning title=Low ccache remote hit rate::${warn}; ${base_line}"
  fi
  echo "${base_line}"
  summary="${summary}"$'\n'"${base_line}"
else
  summary="ccache summary: local hits ${local_hit}; remote off; true compiles ${local_miss} (local misses)"
  echo "${summary}"
fi

if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  {
    echo "${summary}"
    echo
    if [[ -n "${warn}" ]]; then
      echo "**Low ccache remote hit rate:** ${warn}"
      echo
    fi
  } >>"${GITHUB_STEP_SUMMARY}" 2>/dev/null || true
fi

# The URL and most attributes can carry credentials, so only the scheme, the
# attribute names and the layout value are shown.
ccache -p 2>/dev/null | while IFS= read -r line; do
  case "${line}" in
    *" remote_storage = "*)
      value="${line#* remote_storage = }"
      if [[ -z "${value}" ]]; then
        echo "${line}"
      else
        attrs=""
        rest="${value#*|}"
        if [[ "${rest}" != "${value}" ]]; then
          attrs="$(tr '|' '\n' <<<"${rest}" | sed -E '/^@?layout=/!s/=.*//' | paste -sd '|')"
        fi
        echo "${line%% remote_storage = *} remote_storage = ${value%%://*}://<masked>${attrs:+|${attrs}}"
      fi
      ;;
    *" base_dir = "* | *" hash_dir = "* | *" compiler_check = "*)
      echo "${line}"
      ;;
  esac
done

exit 0
