# M1127 - Release Ccache Hit Rate

CI builds lean on two ccache layers: a per-branch `actions/cache` entry restored into the local cache, and the shared remote storage (M493 - Shared Ccache Remote Storage). The first no longer works and the second only helps code that was built recently. This milestone drops the `actions/cache` layer, runs ccache against the remote alone, and makes a low remote hit rate visible in the job summary together with the age of the base that was compiled. The remote server's LRU cap is about 100 GB and can be raised (user, 2026-12-27).

Diagnosis (2026-12-27, from job logs):

- **The `actions/cache` layer gives no hits.** Local hits per build job: 3 of 2874 (release, push to main, restoring main's own entry), 131 of 2743 (debug, push to main), 3 and 47 on a PR from F46 - UV Editor, 3 and 36 on PR #856. Every job ends with the local cache full at its 3 GB cap after 850 to 1540 cleanups, so one build writes more than the cap holds and evicts what it restored. The cap was set when a build was 1784 compiles and 1.7 to 2.1 GB; a build is now about 2900 compiles.
- **Its saves are refused.** `actions/cache/save` logs "Cache reservation failed: You have reached your configured budget, your cache is now read only". Main's release entry dates from the Nightly of 2026-12-20 and its debug entry from 2026-12-24; pushes to main and the Nightly have failed to replace them since. Usage is 9.6 GB of 10 GB: three ccache entries of 2.86 GB each (release main, debug main, and a per-PR debug entry that only that PR can read) plus the fast entry and the asset and LFS caches. The asset cache's saves fail the same way.
- **The remote storage supplies almost every hit.** Pushes to main on 2026-12-24: 99% remote hits, 9 to 17 real compiles. A PR from F46 - UV Editor on a current base: 75%, 710 real compiles, 62 min debug and 91 min release. No remote errors; 0 to 8 timeouts per job.
- **A stale base gets nothing from it.** PR #856 (M382 - Nucleon Logo And Artwork) changed no C++, but its base, F17 - OpenNucleon Flag Day, had not merged main since 2026-12-16 and its own commits touch only `tools/`. Remote hits were 9% on both presets, with 2273 and 2256 real compiles, 3 h 16 min release and 1 h 44 min debug. Either the server's LRU cap had evicted objects that old, or the dev image's dependency headers changed after that date; the job logs cannot tell these apart.
- **Unexplained:** the push to main of 2026-12-24 21:02 got 99.7% remote hits on debug but 56.8% on release (1241 real compiles, 2 h) in the same run.

## Scope

**In:**
- Remove the ccache `actions/cache` layer from `.github/workflows/ci.yml` (jobs `build` and `build-release`), `nightly.yml` (the GPU-off job), `remote-build.yml` (job `remote-build`) and `release.yml` (job `release`). That means the steps `Order ccache restore keys`, `Restore ccache`, `Save ccache` and `Reset ccache statistics`, the key-design comments, `tools/ci/ccache-restore-keys.sh`, and the doc text that describes the layer.
- How ccache stores locally once nothing persists between jobs: when the remote is usable, `remote_only` with no local result storage. Without a remote, a local-only cache sized for one whole build.
- The stats summary flags a low remote hit rate with the base's age, as a `::warning::` annotation and a line in `$GITHUB_STEP_SUMMARY`. It runs in all four workflows.
- Delete the existing `ccache-linux-*` Actions cache entries.

**Out:**
- Resizing or administering the remote server, including its LRU cap and timeouts (the user's infrastructure).
- Syncing Feature branches with main before a member PR (a process rule, not this milestone).
- Compile flags and debug-info settings.
- The asset and LFS caches, plus the `assets-lookup`/`assets`/`cache-prune` jobs (M1122 - Asset Cache Restore).

**Edge cases:**
- Fork PR with an empty secret: `ccache-remote-setup.sh` prints `remote ccache: off` and does not set remote-only. ccache runs local-only with `CCACHE_MAXSIZE: 8G`, so one build never evicts. The summary prints "remote off" and raises no warning.
- `remote-build.yml` dispatched with `remote_ccache=false`, or the secret rejected by the probe: handled the same as a fork PR.
- Remote unreachable or slow mid-build: ccache compiles locally and counts errors and timeouts. Under remote-only nothing is stored locally, which loses nothing because the local cache starts cold anyway. The warning names the error and timeout counts, so a server problem is not blamed on the base.
- Base age unknown (API failure or timeout, no token): print `base age: unknown (<reason>)` and still warn on a low rate. The step never fails.
- Push or schedule on main, and the Nightly: the compiled SHA is main, so the summary prints `base: up to date with main`.
- `release.yml` building an older tag whose checkout predates the new script: guard with `[[ -x tools/ci/ccache-stats-summary.sh ]]` and fall back to `ccache -s`.

**Assumptions:**
- The dev image's ccache is 4.13.x, so `remote_only` (added in 4.6) is available.
- The compare API is readable with `GITHUB_TOKEN` under `contents: read`, fork PRs included.
- The remote's LRU cap of about 100 GB holds every preset for main and the active branches. If it doesn't, the new warning shows it.

## Phase 1127.1: Drop the actions/cache ccache layer

- [x] M1127.P1.T1 — Remove the ccache restore/save layer from ci.yml's `build` and `build-release` jobs
  - files: .github/workflows/ci.yml
  - approach: Delete `Order ccache restore keys` (135-143 and 321-329), `Restore ccache` (145-151 and 331-337), `Reset ccache statistics` (153-154 and 339-340), `Save ccache` with its comment (244-260 and 378-385), the cache key design comment (96-134), and the release comment at 319-320. In both env blocks set `CCACHE_MAXSIZE: 8G`. Replace the comments at 79-85 and 304-305 with one line: local-only fallback, holds one whole build, unused when remote-only. Keep `CCACHE_DIR` (still needed for stats, tmp and the fallback) but trim the "cacheable path" wording at 64-73. Drop `actions: read` and its comment at 27-28; ci.yml has no other `actions: read` user (artifacts within one run don't need it). Keep `Normalise remote ccache layout`, `Show ccache stats` and every asset step and its comments as they are; leave the line-181 comment for the M1122 rebase (M1127.P3.T2). Do not touch any other step, so the rebase over M1122 - Asset Cache Restore stays clean.
  - verify: `python3 -c 'import yaml,sys; yaml.safe_load(open(".github/workflows/ci.yml"))'`, and `grep -nE 'restore_ccache|ccache_keys|actions/cache/(restore|save)|ccache -z' .github/workflows/ci.yml` shows only asset-cache lines. actionlint runs in PR CI (checks.yml).
  - size: M

- [x] M1127.P1.T2 — Make the same change in nightly.yml, release.yml and remote-build.yml, delete ccache-restore-keys.sh, and update the docs
  - files: .github/workflows/nightly.yml, .github/workflows/release.yml, .github/workflows/remote-build.yml, tools/ci/ccache-restore-keys.sh (delete), tools/ci/remote/README.md, tools/ci/remote/build.sh (comment only)
  - approach:
    - nightly.yml: delete `Restore ccache` with its gpuoff comment (172-183) and `Save ccache` (257-262). Set `CCACHE_MAXSIZE: 8G` at 132.
    - release.yml: delete `Restore ccache` (133-142) and `Reset ccache statistics` (144-145). Set 8G at 72 and replace comment 69-71.
    - remote-build.yml: delete `Order ccache restore keys`, `Restore ccache` and `Reset ccache statistics` (210-232) and `Save ccache` with its comment (437-444). Replace the preset expression at 171 with `8G`. Reword the schedule comment at 9-10 to "keeps main's fast objects warm in the remote ccache", and the `remote_ccache` input description at 90 to "...instead of a local-only cache". Keep `actions: read` (it serves `from_run`, 132-133).
    - Delete `tools/ci/ccache-restore-keys.sh`.
    - README.md: rewrite lines 138-140 and the first paragraph of "Shared remote ccache" (175-176, 201-202). Remote-only when the secret is usable, otherwise a local-only cache for that job.
    - build.sh: fix the `--no-remote-ccache` help at 105-107.
    - Keep the header rule at nightly.yml 12-14. These three workflows plus ci.yml must end with identical `CCACHE_*` env.
  - verify: run the yaml.safe_load one-liner on each of the three files. `grep -rnE 'ccache-restore-keys|restore_ccache|ccache -z|actions/cache ccache' .github tools docs` prints nothing. `grep -nE 'CCACHE_' .github/workflows/{ci,nightly,release,remote-build}.yml` shows the same keys and values in every build job. `bash -n tools/ci/remote/build.sh`.
  - size: M

- [x] M1127.P1.T3 — Switch ccache to remote-only when the remote is usable
  - files: tools/ci/ccache-remote-setup.sh
  - approach: After the probe succeeds (the line that writes `CCACHE_REMOTE_STORAGE=${normalised}` to `$GITHUB_ENV`), also write `CCACHE_REMOTE_ONLY=true`. On every off path (empty, unsupported, rejected), write `CCACHE_REMOTE_ONLY=false`, so the job's local-only fallback with 8G applies. Leave the probe as it is (it uses its own dir). Extend the log lines to `remote ccache: https, layout set, remote-only`. No timeout attributes.
  - verify: `bash -n`, then three scripted runs in a scratch dir with `GITHUB_ENV=$(mktemp)`. Empty secret gives `CCACHE_REMOTE_ONLY=false`. `ftp://x` gives `false` plus an empty storage value. For the success path, a PATH shim `ccache` that exits 0 gives `true` plus the normalised value. Only PR CI proves real remote-only hits: `ccache -p | grep remote_only` shows `(environment) remote_only = true`, and the stats show no local stores.
  - size: M

## Phase 1127.2: Flag a low remote hit rate with the base's age

- [x] M1127.P2.T1 — Add a hit-rate threshold and the base's age to ccache-stats-summary.sh
  - files: tools/ci/ccache-stats-summary.sh, .github/workflows/checks.yml (add `tools/ci/ccache-*.sh` to the shellcheck line at 150)
  - approach:
    - Denominator: compute lookups as `remote_hit + remote_miss`, not `local_miss`. Under remote-only, `local_storage_miss` stays 0, so the current line 27-29 would report 0%. Keep the existing `ccache summary:` line format.
    - Base age: compiled SHA = `git -c safe.directory='*' rev-parse HEAD`, falling back to `$GITHUB_SHA`. In PR runs that is the merge commit; in releases, the tag commit. Call `compare/main...<sha>?per_page=1` with the same `curl -fsS --max-time 20` and `jq` helper as `ccache-restore-keys.sh:32-36`; `gh` is not in the image. `behind_by` gives N commits behind. D = days from `merge_base_commit.commit.committer.date` to now, used only when N > 0.
    - Output: `base: up to date with main`, `base: N commits / D days behind main (merge base YYYY-MM-DD)`, or `base age: unknown (<reason>)`. Unknown covers a missing `GITHUB_TOKEN`, API failure, and remote off (skip the call).
    - Threshold: remote on and rate < 50% of lookups. Then print `::warning title=Low ccache remote hit rate::<PRESET or job> remote hits P% (H/L); C true compiles; <base line>; remote errors E, timeouts T`, and append `**Low ccache remote hit rate:** ...` with the same facts to `$GITHUB_STEP_SUMMARY`. Always append a one-line ccache result to the step summary.
    - The script always exits 0. Never print the remote URL; the masking block stays.
  - verify: `bash -n` and shellcheck where available. Scripted runs with PATH shims in a scratch dir: a `ccache` that answers `--print-stats` from fixtures, and a `curl` that prints fixture compare JSON or exits 22. Cover: (a) 248/2521 with behind_by 214 gives a warning plus a summary line naming 214 commits; (b) 2800/2874 gives no warning; (c) curl failure gives `base age: unknown`, warning still printed; (d) empty `CCACHE_REMOTE_STORAGE` gives "remote off", no warning, no curl call; (e) `local_storage_miss 0` (remote-only) gives the correct percentage. The real API answer and the annotation rendering show only in PR CI.
  - size: M

- [x] M1127.P2.T2 — Run the summary script in every ccache build job with a token
  - files: .github/workflows/ci.yml (262-264, 387-389), remote-build.yml (446-448), nightly.yml (264-266), release.yml (231-233)
  - approach: Give each `Show ccache stats` step `env: GITHUB_TOKEN: ${{ secrets.GITHUB_TOKEN }}` and `PRESET` where the job has none: `debug`/`release` in ci.yml, `release-gpuoff` in nightly, `release` in release.yml. In nightly and release, replace `run: ccache -s` with `tools/ci/ccache-stats-summary.sh`. release.yml gets `if [[ -x tools/ci/ccache-stats-summary.sh ]]; then ...; else ccache -s; fi`, because a tag checkout may predate the script. Keep `if: always()`.
  - verify: yaml.safe_load on all four. `grep -n -A4 'name: Show ccache stats' .github/workflows/*.yml` shows the script plus `GITHUB_TOKEN` in five jobs. Only PR CI proves the annotation appears; the Nightly and release paths show only on their next runs (post-merge checks).
  - size: M

## Phase 1127.3: Clean up

- [x] M1127.P3.T1 — Delete the existing ccache entries from the Actions cache after merge
  - files: none (repository Actions cache)
  - approach: After the PR merges, list with `gh cache list --key ccache-linux- --limit 100 --json id,key,sizeInBytes`, then `gh cache delete <id>` for each listed id. Never use `gh cache delete --all`: it would drop the asset and LFS entries M1122 - Asset Cache Restore relies on. Do it after merge: an older main-based run could otherwise re-save an entry.
  - verify: `gh cache list --key ccache-linux-` returns nothing, and `gh api repos/{owner}/{repo}/actions/cache/usage` shows usage down by about 8.6 GB.
  - size: S

- [x] M1127.P3.T2 — If `tools/ci/cache-prune.sh` exists after rebasing over M1122 - Asset Cache Restore, remove its ccache handling
  - files: tools/ci/cache-prune.sh, the `cache-prune` job in ci.yml, and ci.yml's asset-step comment (about line 181, "the ccache entries above")
  - approach: Drop the `ccache-linux-<preset>-main-*` pruning and anything only it uses, keeping the asset pruning. Reword the asset comment that cites the ccache entries' quota share. Skip the task if M1122 - Asset Cache Restore has not merged by then, and append a follow-up row for it instead.
  - verify: `grep -n ccache tools/ci/cache-prune.sh` prints nothing. `bash -n` passes, and the cache-prune job still parses.
  - size: M

**Verification gate:**
- The PR's own CI run (both build jobs) has no `Order ccache restore keys`/`Restore ccache`/`Save ccache`/`Reset ccache statistics` steps. `ccache -s` shows zero cleanups, `remote_only = true`, and the `ccache summary:` line has remote hits and errors/timeouts.
- That run's job summary shows the ccache result line with the base line (`up to date with main` or N commits / D days). If the rate was under 50%, a `Low ccache remote hit rate` annotation appears.
- checks.yml (actionlint, plus shellcheck now covering `tools/ci/ccache-*.sh`) is green.
- After merge, M1127.P3.T1 is done and `gh cache list --key ccache-linux-` is empty. The next Nightly's GPU-off and release jobs show the summary line with no cache-save failures; these are post-merge checks.
- Hit rates and job times before and after for a no-C++ PR on a current base are stated in the PR.

## Decisions

- 2026-12-27 — Scope and go-ahead (user): drop the `actions/cache` ccache layer and flag a low remote hit rate in the job summary; the remote's cap is about 100 GB and can be raised. `Deps` declared `-` at the claim because the user asked for the work to start at once.
- 2026-12-27 — Remote-only over a large local cap (consultant): nothing persists between jobs, so local storage would only add disk use on runners that have already hit "No space left on device". `CCACHE_MAXSIZE: 8G` exists only for the no-remote fallback (fork PRs, `remote_ccache=false`, a rejected secret). ccache in the dev image is 4.13.6.
- 2026-12-27 — No timeout tuning: the setup scripts set only the layout attribute, and any other attribute in the secret passes through, so a timeout can be tuned in the secret with no code change.
- 2026-12-27 — Overlap: no conflict with any `doing` row. M1122 - Asset Cache Restore (unmerged) adds a `cache-prune` job that deletes old `ccache-linux-*` entries; M1127.P3.T2 trims that once it lands.
- 2026-12-27 — Phase 1127.1 and M1127.P2.T1 ran as four implementers in parallel on disjoint files, committed separately on `milestone/m1127-release-ccache-hit-rate`: M1127.P1.T1 at 2957fc3d15, M1127.P1.T3 at 263966a147, M1127.P1.T2 at d24f588929, M1127.P2.T1 at 9bdecd425f. The deletion of `tools/ci/ccache-restore-keys.sh` rode in M1127.P1.T1's commit, and M1127.P1.T2's commit landed after the plan commit that first checked it off, which named the wrong SHA; this entry is the corrected record. `CCACHE_REMOTE_ONLY=true` was checked against the dev image's ccache 4.13.6 (`ccache -p` shows `(environment) remote_only = true`). The summary line's denominator now reads "lookups" (remote hits plus remote misses) where it read "local misses". For a PR the compiled commit is the merge commit, so a PR into main always reads "up to date with main" and the base's age shows for PRs into a Feature branch, which is the stale case.
- 2026-12-27 — Review round 1 on PR #861, by a Claude Opus reviewer (Codex's sandbox is unusable on this host). 6 findings, 0 high, 2 medium, 4 low; all fixed at f9146499cd on `milestone/m1127-release-ccache-hit-rate`. The base line now goes to the job summary on every remote-on run. The README states that a server that is down or slow during a build leaves remote-only on, so that job compiles everything and caches nothing, and the summary's remote error and timeout counts show it. A merge-base date that is missing no longer yields a day count.
- 2026-12-27 — Shipped: PR #861 squash-merged into main as 1773be22ec. Its CI run 52145202922 on f9146499cd met the gate: each build job ran only `Normalise remote ccache layout`, the build and `Show ccache stats`; the setup step logged `remote-only`; local storage stayed at 0.0 of 8 GB with no cleanups; debug 2888/2919 remote hits (98.9%, 31 compiles, 20 min) and release 2910/2919 (99.7%, 9 compiles, 19 min); both summaries read `base: up to date with main`; Lint, Format, Code rules and Test passed. Before, a PR on a current base took 62 and 91 min at 75%. The PR changed no C++ and sat on current main, so this is the best case.
- 2026-12-27 — M1127.P3.T1: the four `ccache-linux-*` entries (fast-main, release-main, debug-main and PR #856's debug entry) were deleted by id after the merge; none remain and the Actions cache went from 9.78 GB in 20 entries to 0.85 GB in 16.
- 2026-12-27 — M1127.P3.T2 skipped as its approach allows: M1122 - Asset Cache Restore had not merged, so `tools/ci/cache-prune.sh` does not exist on main. The work is the follow-up row M1131 - Cache Prune Without Ccache Entries.
- 2026-12-27 — Post-merge checks are listed on the board under `# Open questions`. `ci.yml` builds main once a day on a schedule, not on push, so the first main build on the new setup is the next scheduled one. Server-side items stay with the user: the remote's LRU cap (about 100 GB, can be raised) against its usage, and the unexplained 56.8% release hit rate of 2026-12-24.
- 2026-12-28 — Post-merge checks passed on main c9d968afdc (scheduled runs of 2026-12-28, all green); the board's post-merge line is removed. Every build job logged `remote-only`, a `ccache summary:` line and `base: up to date with main`, with 0 remote errors and timeouts and no cache-save failure. Nightly 52216248415: release 2930/2939 (99%, 9 compiles, 72 min with packaging); release GPU-off 1884/2865 (65%, 981 compiles, 119 min with tests; 159 and 256 min the two nights before). Main build 52219689571: release 99% in 11 min, debug 99% in 20 min. Remote build 52223194832: fast 1255/1653 (75%, 398 compiles, 35 min; 67 and 111 min the two nights before). GPU-off and fast are built only by the daily scheduled runs, so they compile what the day's merges touched (36 headers, 18 in `Engine/`, between the two nights); release and debug hit near 100% because PR CI had already built those objects. The Actions cache holds 1.14 GB with no ccache entries. The 56.8% release hit rate of 2026-12-24 did not recur.
