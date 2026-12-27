#!/usr/bin/env bash
# Deletes main's superseded Actions cache entries: each ccache-linux-<preset>-main-*
# entry older than the newest one of its preset, and each assets-linux-* entry
# whose key is not the current assets key.
#
# Main's entries are restorable from every branch, so GitHub's LRU eviction
# keeps the stale ones alive as long as any branch still restores them, and
# they crowd the repository's cache quota until saves are refused. Entries of
# other refs are never touched. The assets entries are kept until the current
# key is present on main, so a failed save never leaves main without an entry
# to restore by prefix.
#
# Usage: cache-prune.sh <current-assets-key>
#
# Environment:
#   GH_TOKEN            token with actions: write
#   GITHUB_REPOSITORY   from Actions
set -euo pipefail

assets_key="${1:?usage: cache-prune.sh <current-assets-key>}"
repo="${GITHUB_REPOSITORY:?GITHUB_REPOSITORY is not set}"
ref=refs/heads/main

entries="$(gh api --paginate "repos/${repo}/actions/caches?ref=${ref}&per_page=100" \
    --jq ".actions_caches[] | select(.ref == \"${ref}\") | [.id, .key, .created_at] | @tsv")"

declare -A newest_created=()
assets_current=0
while IFS=$'\t' read -r id key created; do
    [[ -n "${id}" ]] || continue
    if [[ "${key}" =~ ^ccache-linux-(.+)-main-[0-9]+$ ]]; then
        preset="${BASH_REMATCH[1]}"
        if [[ "${created}" > "${newest_created[${preset}]:-}" ]]; then
            newest_created[${preset}]="${created}"
        fi
    elif [[ "${key}" == "${assets_key}" ]]; then
        assets_current=1
    fi
done <<< "${entries}"

if [[ "${assets_current}" -eq 0 ]]; then
    echo "cache-prune: ${assets_key} is not cached on main; keeping every assets entry"
fi

deleted=0
failed=0
while IFS=$'\t' read -r id key created; do
    [[ -n "${id}" ]] || continue
    stale=0
    if [[ "${key}" =~ ^ccache-linux-(.+)-main-[0-9]+$ ]]; then
        [[ "${created}" < "${newest_created[${BASH_REMATCH[1]}]}" ]] && stale=1
    elif [[ "${key}" == assets-linux-* && "${key}" != "${assets_key}" && "${assets_current}" -eq 1 ]]; then
        stale=1
    fi
    [[ "${stale}" -eq 1 ]] || continue
    # A concurrent run may have deleted the entry already; that is not a failure of this one.
    if gh api -X DELETE "repos/${repo}/actions/caches/${id}" --silent; then
        echo "cache-prune: deleted ${key} (${created})"
        deleted=$((deleted + 1))
    else
        echo "cache-prune: could not delete ${key} (id ${id})" >&2
        failed=$((failed + 1))
    fi
done <<< "${entries}"

echo "cache-prune: deleted ${deleted} entries on ${ref}, ${failed} failed"
