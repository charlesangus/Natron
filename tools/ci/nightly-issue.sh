#!/usr/bin/env bash
# Opens or updates the single `nightly-failure` issue from the nightly's results,
# and closes it again when the nightly goes green.
#
# Usage: nightly-issue.sh [--moved <true|false>] --results <job>=<result>[,<job>=<result>...]
#          --run-url <url> --sha <sha> --artifacts-dir <dir> --repo <owner/name>
#          [--branch main] [--last-green <sha|none>] [--open-issue <n|none>] [--dry-run]
#
# An empty or missing --moved means the check job did not finish, which is reported like any
# other failed job in --results.
#
# --dry-run prints the actions and makes no mutating calls. With --last-green and
# --open-issue both given it makes no gh calls at all.
set -euo pipefail

LABEL="nightly-failure"
moved=""
results=""
run_url=""
sha=""
artifacts_dir=""
repo=""
branch="main"
last_green=""
open_issue=""
dry_run=0

die() {
  echo "nightly-issue.sh: $*" >&2
  exit 2
}

while (($#)); do
  case "$1" in
    --moved) moved="${2-}"; shift $(($# < 2 ? 1 : 2)) ;;
    --results) results="${2:?}"; shift 2 ;;
    --run-url) run_url="${2:?}"; shift 2 ;;
    --sha) sha="${2:?}"; shift 2 ;;
    --artifacts-dir) artifacts_dir="${2:?}"; shift 2 ;;
    --repo) repo="${2:?}"; shift 2 ;;
    --branch) branch="${2:?}"; shift 2 ;;
    --last-green) last_green="${2:?}"; shift 2 ;;
    --open-issue) open_issue="${2:?}"; shift 2 ;;
    --dry-run) dry_run=1; shift ;;
    *) die "unknown argument: $1" ;;
  esac
done

if [[ "$moved" == "false" ]]; then
  echo "main did not move; nothing to report"
  exit 0
fi
[[ -n "$results" && -n "$run_url" && -n "$sha" && -n "$repo" ]] ||
  die "--results, --run-url, --sha and --repo are required"

gh_cmd() {
  gh "$@" --repo "$repo"
}

failed_jobs=()
IFS=',' read -r -a pairs <<<"$results"
for pair in "${pairs[@]}"; do
  [[ "$pair" == *=* ]] || die "bad --results entry: $pair"
  if [[ "${pair#*=}" != "success" && "${pair#*=}" != "skipped" ]]; then
    failed_jobs+=("${pair%%=*} (${pair#*=})")
  fi
done

if [[ -z "$open_issue" ]]; then
  open_issue="$(gh_cmd issue list --label "$LABEL" --state open --json number --jq '.[0].number // empty')"
  open_issue="${open_issue:-none}"
fi

run() {
  if ((dry_run)); then
    printf 'DRY-RUN:'
    printf ' %q' "$@"
    printf '\n'
  else
    "$@"
  fi
}

if ((${#failed_jobs[@]} == 0)); then
  if [[ "$open_issue" == "none" ]]; then
    echo "nightly green and no open $LABEL issue"
    exit 0
  fi
  body="Nightly is green at ${sha} (${run_url})."
  echo "--- comment on #${open_issue} ---"
  echo "$body"
  run gh issue comment "$open_issue" --repo "$repo" --body "$body"
  run gh issue close "$open_issue" --repo "$repo"
  exit 0
fi

# upload-artifact keeps the least common ancestor of its paths, so the log sits at
# the artifact root; search rather than assume the layout.
failing_tests=""
if [[ -d "$artifacts_dir" ]]; then
  while IFS= read -r log; do
    suite="$(basename "$(dirname "$log")")"
    names="$(sed -n 's/^[0-9][0-9]*://p' "$log")"
    [[ -n "$names" ]] || continue
    failing_tests+="Failing tests (${suite}):"$'\n'
    while IFS= read -r name; do
      failing_tests+="- \`${name}\`"$'\n'
    done <<<"$names"
  done < <(find "$artifacts_dir" -name LastTestsFailed.log -type f | sort)
fi
if [[ -z "$failing_tests" ]]; then
  failing_tests="No failed-test list was uploaded; see the run for details."$'\n'
fi

# A successful run whose test legs were skipped, because main had not moved, tested nothing, and
# its commit may be one whose tests failed the night before. Only a run whose "Build and test"
# jobs all ran and passed marks a commit green.
tested_green() {
  local id
  while read -r id; do
    if [[ "$(gh_cmd run view "$id" --json jobs --jq '[.jobs[] | select(.name | startswith("Build and test"))] | length > 0 and all(.conclusion == "success")')" == "true" ]]; then
      gh_cmd run view "$id" --json headSha --jq .headSha
      return
    fi
  done < <(gh_cmd run list --workflow nightly.yml --status success --branch "$branch" -L 30 --json databaseId --jq '.[].databaseId')
}
if [[ -z "$last_green" ]]; then
  last_green="$(tested_green)"
  last_green="${last_green:-none}"
fi
if [[ "$last_green" == "none" ]]; then
  range="No earlier green nightly was found."
else
  range="Commits since the last green nightly: https://github.com/${repo}/compare/${last_green}...${sha}"
fi

jobs_line="$(printf '%s, ' "${failed_jobs[@]}")"
jobs_line="${jobs_line%, }"
body="Nightly failed at ${sha}: ${run_url}"$'\n\n'"Failed jobs: ${jobs_line}"$'\n\n'"${failing_tests}"$'\n'"${range}"

if [[ "$open_issue" == "none" ]]; then
  echo "--- new issue ---"
  echo "$body"
  run gh label create "$LABEL" --repo "$repo" --color B60205 \
    --description "The nightly build or tests failed on main" --force
  run gh issue create --repo "$repo" --label "$LABEL" \
    --title "Nightly failing on main" --body "$body"
else
  echo "--- comment on #${open_issue} ---"
  echo "$body"
  run gh issue comment "$open_issue" --repo "$repo" --body "$body"
fi
