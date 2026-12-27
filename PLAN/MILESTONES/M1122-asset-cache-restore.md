# M1122 - Asset Cache Restore

**Goal:** every remote gate and PR CI job restores the built test assets from the Actions cache instead of rebuilding them, so "Fetch test assets" takes minutes again.

Found 2026-12-27 while elaborating M962 - Fast Ctest Leg Within Its Step Cap. Since cd500e4239 (F45 - Stills Library, 12-25 23:47) changed the asset recipe key, "Fetch test assets" takes 49-85 min in every Build, Package and Test job of remote gates and PR CI (about 200+ extra runner-min per gate; on 12-26 16:24 it took 5 min). Logs show `Cache not found for input keys: assets-linux-b52dda…`, and on save `Failed to save: Unable to reserve cache with key assets-linux-b52dda…, another job may be creating this cache` (job 161095980352, a main run). The repo's Actions cache holds 11.5 GB against the 10 GB limit; the two assets-linux- entries left are 0.02 GB (12-24/12-26). Prior art: M776 - Asset Cache Resilience (done).

Original brief: find why no job saves the full assets (concurrent reservation by parallel jobs of the same run, eviction under the size cap, the save path or size changed by F45/F49 additions such as exiv2/ncnn/OpenVINO), make one job per key build-and-save while the others wait or restore, and keep the cache under the limit (evict stale keys; see what fills the 11.5 GB).

## Phase 1122.1: Restore, single build, prune

- [x] M1122.P1.T1 Give the asset cache a path list that never changes
  - files: .github/workflows/ci.yml (~200-211, ~359-370), .github/workflows/remote-build.yml (~250-261), tools/ci/local/fetch-assets.sh (comment only)
  - approach: actions/cache's version is a hash of the `path:` list, so F49 (glslang/ncnn/openvino) and F45 (exiv2) broke even prefix restores. Cache `build/assets` with negations for the scratch dirs fetch-assets.sh creates (`!build/assets/plugin-src` and any other build/source dirs under ASSETS_DIR); comment why.
  - verify: after a recipe-key bump a gate logs "Cache restored from key: assets-linux-…" via the prefix and fetch-assets.sh rebuilds only the stale stamp.
  - size: M
- [x] M1122.P1.T2 Build the assets once per run in a dedicated job
  - files: .github/workflows/ci.yml, .github/workflows/remote-build.yml
  - approach: an `assets` job (needs dev-image): lookup-only restore; on a miss restore by prefix, run fetch-assets.sh, save with actions/cache/save. Build/test jobs `needs: assets`, restore the exact key with actions/cache/restore, run fetch-assets.sh as a stamp check. Only one job reserves the key.
  - verify: on a cold key exactly one job runs the long fetch and saves; the others log the exact-key restore and `all assets present`.
  - size: M
- [x] M1122.P1.T3 Prune superseded main entries after each main save
  - files: .github/workflows/ci.yml, .github/workflows/remote-build.yml, tools/ci/cache-prune.sh (new)
  - approach: on main only, with `permissions: actions: write`, after saving delete older `ccache-linux-<preset>-main-*` entries and `assets-linux-*` entries other than the current key. Never touch other refs' entries.
  - verify: after a main run, one entry per family; usage under 10 GB.
  - size: M
- [x] M1122.P1.T4 Settle the repo cache limit
  - files: repo settings
  - approach: user chose 10 GB (2026-12-27) so GitHub evicts LRU again; set via `PUT repos/charlesangus/Natron/actions/cache/storage-limit`.
  - verify: storage-limit reads 10.
  - size: M

**Verification gate:** two consecutive remote gates on the M1122 branch with the same assets key: the first, only the assets job runs the full fetch and logs "Cache saved"; the second, every job restores the exact key and "Fetch test assets" takes under 5 min. Then PR CI shows the same; cache usage stays under 10 GB.

## Decisions
- Root cause (consultant, 2026-12-27): (1) no cache save has succeeded since 12-24 16:17: the repo limit was 60 GB with usage 11.5 GB, and writes above the 10 GB included quota were refused ("Unable to reserve", even for run-unique ccache keys); (2) the assets cache's path list changed with F49 and F45, so even prefix restores missed.
- The repo cache limit was set to 10 GB on 2026-12-27 (user). Asked whether the remote ccache fills the gap, the answer was: it covers Natron's own compile, so dropping a superseded ccache entry costs little, but fetch-assets.sh builds the assets (OpenVINO, ncnn and the rest) without ccache, so only the assets cache saves that time.
- P1.T1-T3 in 102cea423c's amend (branch milestone/m1122-asset-cache-restore): asset path list is build/assets/* minus plugin-src and *.partial; assets-lookup (bare runner) + assets (container, miss only) jobs; cache-prune job on main. nightly.yml and release.yml get the same path list so they keep restoring the shared entry (nightly/release mirror PR CI). fetch-assets.sh left untouched so the recipe key (6c886c290a3e) is unchanged. Gate 1: run 52110436151 (fast --appimage).
- Gate 1 (52110436151, fast --appimage) green: the assets job missed, rebuilt in 62 min and logged "Cache saved with key: assets-linux-b52dda…-6c886c290a3e"; the package job restored that key and fetch-assets.sh reported all assets present in 22 s. Gate 2: 52130772645 (fast --tests).
- Main moved: M1127 - Release Ccache Hit Rate (1773be22ec) removed the actions/cache ccache layer and deleted every ccache-linux-* entry. Gate 2 (52130772645) was cancelled on the pre-merge head; main is merged in and cache-prune keeps only the assets pruning, which covers M1131 - Cache Prune Without Ccache Entries (inbox entry asks to cancel it). M962 - Fast Ctest Leg Within Its Step Cap's near-cap warning lands after this, on the merged workflows.
