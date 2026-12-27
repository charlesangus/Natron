# M1131 - Cache Prune Without Ccache Entries

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

M1127 - Release Ccache Hit Rate removed the ccache `actions/cache` layer from `ci.yml`, `nightly.yml`, `release.yml` and `remote-build.yml` (merged 1773be22ec, #861) and deleted every `ccache-linux-*` entry from the repository's Actions cache; CI's ccache now runs against the shared remote storage only. M1122 - Asset Cache Restore, unmerged at that time, adds `tools/ci/cache-prune.sh` and a `cache-prune` job that prune old `ccache-linux-<preset>-main-*` entries, and an asset-step comment in `ci.yml` that cites the ccache entries' share of the 10 GB quota. Once it lands, that ccache handling prunes entries that no longer exist. Remove it and keep the asset pruning.

Blocked on: M1122 - Asset Cache Restore merging. If its owner drops the ccache pruning while rebasing over main, this row has nothing left to do and can be cancelled.

Acceptance sketch:
- `grep -n ccache tools/ci/cache-prune.sh` prints nothing, `bash -n` passes, and the `cache-prune` job still parses.
- No comment in `ci.yml` refers to ccache entries in the Actions cache.
- The asset and LFS pruning behaves as M1122 - Asset Cache Restore left it.

## Decisions
- 2026-12-27 — cancelled (user): M1122 - Asset Cache Restore drops its ccache pruning while merging main, so nothing is left to do here.
