# M776 - Asset Cache Resilience

The Actions asset cache is keyed on `hashFiles('tools/ci/local/fetch-assets.sh')`, so any edit to the script, even a comment, forces a cold rebuild of every asset (OFX plugins, rawspeed, lensfun, ORT/ncnn), and a cold rebuild is exactly when an upstream outage bites. This milestone keys the cache on the pins rather than the script, adds a restore fallback so a changed pin rebuilds only that asset (the per-asset stamps already skip unchanged ones), and gives the LFS cache the same fallback. After M775 - Build Download Mirror, a cold miss is slower but no longer fragile; this makes it rare.

## Scope

**In:**
- Asset cache `key:` = hash of `tools/ci/local/deps/pins-assets.json` plus `fetch-assets.sh` build-logic version, with `restore-keys: assets-linux-` everywhere the asset cache appears (`ci.yml`, `nightly.yml`, `release.yml`, `remote-build.yml`), so a partial hit restores and `fetch-assets.sh` rebuilds only stale stamps.
- Stamps that also encode the build recipe where it matters (e.g. the CMake flags used for an asset), so a restored cache with an old recipe rebuilds that asset.
- `restore-keys: lfs-` on the LFS cache.
- Pruning assets no longer pinned from a restored cache, so stale directories don't accumulate.

**Out:**
- Mirroring and the fetch helper: M775 - Build Download Mirror.
- ccache caching: already uses restore keys (`tools/ci/ccache-restore-keys.sh`).

**Edge cases:**
- A restored cache from a key with a different asset set: `fetch-assets.sh` removes asset dirs whose stamp names no current pin and rebuilds missing ones.
- Comment-only edits to `fetch-assets.sh` must not change the key: key on `pins-assets.json` plus an explicit `ASSET_RECIPE_VERSION` line the script carries, bumped by hand when build logic changes.
- Concurrent jobs saving the same key: Actions keeps the first; harmless.

## Decisions

- 2026-12-05 — Keyed on pins plus a hand-bumped recipe version, not the script hash (planner): a script hash makes every edit a cold, upstream-dependent rebuild.
- 2026-12-14 — Freshness check at claim (natron-executor-4, main 72675b236c): M775 - Build Download Mirror moved the pins to `tools/ci/local/deps/pins-assets.json` (image pins are separate, in the dev-image tag) and keyed every asset cache on `fetch-assets.sh` + `deps/pins-assets.json` + `deps/fetch.py`; the key now drops the script and fetch.py for the recipe version. P1.T1's verify runs on the host with a scratch assets dir, since the dev host has no container; the rebuild behaviour is the gate's job.
- 2026-12-14 — Gate (PM): A (run 49306924049) restored main's entry through `restore-keys`, pruned the old-format stamps, rebuilt and saved `-r1`; ctest green. B (run 49316535667, a no-logic edit to fetch-assets.sh) hit `-r1` exactly in all three jobs and rebuilt nothing (`all assets present`); ctest green, `RenderIsolation` passed on retry. C (run 49323580741, lensfun pin moved to its parent) restored through `restore-keys`, pruned and rebuilt only lensfun; ctest had one failure, `USDRenderMoonRayDeepTest`, a known MoonRay flake filed from four other milestones, unrelated to the cache. Accepted as green; PR CI is the final ctest. The B and C probe commits were reverted (09f22ee890, tree identical to c56bb25472).
- 2026-12-14 — Review round 1 (Codex, PR #660): 3 major, 1 nit, all fixed in 7721deb93f. Stamps for Plugins, rawspeed and lensfun carry the dev-image tag (`NATRON_DEV_IMAGE`, set by devshell.sh, else `dev-image-tag.sh`); ONNX Runtime's does not, being a prebuilt download. Flag digests cover every in-repo build input. The cache key's suffix is now `--print-recipe-key`, a digest of every stamp's non-pin part, so nothing that changes a stamp leaves the key unchanged. `restore-keys: assets-linux-` stays unscoped: a restore from another image prunes and rebuilds only the compiled assets. Re-gate follows.
- 2026-12-14 — Re-gate (run 49335287459) after review fixes: new key `…-b5eedffaf145` restored through `restore-keys`, pruned and rebuilt, saved; test jobs hit it exactly; ctest only the cross-branch `USDRenderMoonRayDeepTest` flake (filed). PR CI 49345461488 green; merged as dd30622e55 (PR #660).

## Phase 776.1: Cache keys

- [x] M776.P1.T1 — Recipe version and stale-asset pruning in fetch-assets.sh
  - files: `tools/ci/local/fetch-assets.sh`
  - approach: add `ASSET_RECIPE_VERSION=1` near the top with a comment saying when to bump it; include it and each asset's build flags in that asset's stamp; at start, remove any `build/assets/<dir>` whose stamp is missing or names no pin in `pins-assets.json`. `--check-pins` also compares the recipe version.
  - verify: on this host (no container), with a scratch `ASSETS_DIR` under the worktree's `build/` holding stamp files written by the script's own stamp code for the current pins plus one stale dir: the pruning pass removes only the stale dir; changing one pin in a scratch copy of `pins-assets.json` (via `NATRON_DEPS_PINS`) marks only that asset's stamp stale; `--check-pins` exits 0 with current stamps and 1 with a changed recipe version. `bash -n` + shellcheck clean. The real rebuild behaviour is proven at the gate.
  - size: M

- [x] M776.P1.T2 — Key the asset and LFS caches on pins with restore fallback
  - files: `.github/workflows/ci.yml` (~193, 337, 421), `nightly.yml` (~153, 316), `release.yml` (~130), `remote-build.yml` (~217, 420, 560), LFS cache steps in the same files
  - approach: `key: assets-linux-${{ hashFiles('tools/ci/local/deps/pins-assets.json') }}-r<ASSET_RECIPE_VERSION read by a prior step>` and `restore-keys: assets-linux-` on every asset cache; same pattern for every occurrence. LFS: add `restore-keys: lfs-`. Check every workflow with `actionlint`.
  - verify: `actionlint` passes with no new findings; no asset-cache key hashes `tools/ci/local/fetch-assets.sh` or `deps/fetch.py` any more (M775 - Build Download Mirror keyed them on `fetch-assets.sh`, `deps/pins-assets.json` and `deps/fetch.py`).
  - size: M

**Verification gate:** two remote gates. In the first, a comment-only edit to `fetch-assets.sh` restores the cache by exact key and rebuilds nothing; the log shows no `[onnxruntime]`/plugin build steps. In the second, one bumped pin restores through `restore-keys` and rebuilds only that asset. ctest is green in both, and so is PR CI.
