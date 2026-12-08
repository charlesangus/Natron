# M851 - Gate Ctest Sharding

Since M715 - Utility Raster Motion Blur landed, the remote gate's ctest step (`.github/workflows/remote-build.yml`, "Run ctest suite", 45 min for fast/release) cannot finish: F19 - Particles timed out twice with every finished test passing (runs 48110653790, 48129448824; about 160 suite-minutes over 4 parallel slots, NatronUtility render suites 30–150 s slower each). Every lane that merges main hits it. Decision (user, 2026-12-08): raise the limit to 60 minutes AND split ctest into more jobs.

Epic: E2 - Build, CI And Release. Targets main.

## Scope

**In:**
- remote-build.yml: run ctest in two parallel Test jobs (shards) off the same build tree, each with a 60-minute step limit for fast/release (debug keeps 75, shuffle runs keep 120). Shards split deterministically and balanced by recorded duration where possible (e.g. ctest's `--schedule-random` is not deterministic; prefer a split by test list: half the suites each by a stable hash or by a checked-in cost list, or ctest `-I` stride `-I 1,,2` / `-I 2,,2`); each shard uploads its own ctest log; downstream (Collect logs, build.sh's ctest-log download and its pass/fail summary, tools/ci/summary.sh) handle two logs. `ctest_regex`, `repeat_test` and `shuffle_seeds` inputs keep working (a regex run or repeat runs in one shard only).
- tools/ci/remote/build.sh: downloads and merges both shard logs into the local `ctest.log` it reports from (so `grep 'tests passed'` and FAILED lines still work), and its summary reports both shards.
- PR CI (`ci.yml` ctest job): if it has the same 45-minute bound or the same exposure, raise it to 60; sharding PR CI is out of scope unless trivial.

**Out:**
- Trimming M715's tests.
- Changing ctest parallelism (`NATRON_CTEST_JOBS`).

## Tasks

- [x] M851.P1.T1 — Shard the remote gate's ctest into two jobs with 60-minute limits; build.sh merges the logs
  - size: L
  - files: `.github/workflows/remote-build.yml`, `tools/ci/remote/build.sh`, `tools/ci/summary.sh`, `.github/workflows/ci.yml`
  - verify: a remote gate (`build.sh fast --tests`) on the branch: both shards run, build.sh reports one merged ctest result; a `--tests` gate of feature/f19-particles content finishes inside the limit.

## Decisions

- 2026-12-08 — (user) Raise the ctest step limit to 60 minutes and shard ctest into more jobs.
- 2026-12-08 — Gate 48148424770: shards 27 and 21 min on current main, 1326 pass; review round 1 (4 fixed); PR CI green; merged to main as 64e5cb41a2 (#634).
