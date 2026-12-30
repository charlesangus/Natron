# M1179 - Ctest Longest-First Order

PR CI's debug ctest leg runs `ctest -j 4` with no cost data, so ctest schedules in registration order. In PR CI job 163264014081 (2026-12-30) the suite took 95 min against an 84 min ideal (336 CPU-min / 4 jobs). NativeDenoiseProfiledReferenceTest (475 s) started 10 min before the end, and the 17 `RUN_SERIAL` suites (14 min) piled up at the tail. M962 - Fast Ctest Leg Within Its Step Cap already commits per-suite costs in `Tests/ctest-costs.tsv` (1836 suites) for gate sharding. This milestone writes ctest's own `CTestCostData.txt` from that table before every parallel run, so ctest starts the longest suites first on every runner. Nothing is cached between runs.

## Scope

**In:**
- A `costdata` subcommand of `tools/ci/local/ctest-costs.py` that writes `<build dir>/Testing/Temporary/CTestCostData.txt` from `Tests/ctest-costs.tsv`.
- `tools/ci/local/test.sh` calls it before every `ctest -j` run, in PR CI, gates, nightly and local runs alike.

**Out:**
- Caching `CTestCostData.txt` between CI runs: the committed table makes it unnecessary.
- Re-recording `Tests/ctest-costs.tsv` from debug logs. The table holds fast-preset times, and only the relative order matters for scheduling.
- Moving any test out of PR CI: M1180 - Heavy Ctest Tier.

**Edge cases:**
- A suite missing from the table gets the table's median, the same default `assign` uses.
- No table, or the subcommand fails: test.sh warns and runs ctest as today. Scheduling is an optimisation, never a reason to fail.
- `NATRON_CTEST_JOBS=1` (serial `ctest -V`): skip it, since order makes no difference there.

## Phase 1179.1: Seed ctest's cost data

- [x] M1179.P1.T1 — Add a `costdata` subcommand to ctest-costs.py
  - files: tools/ci/local/ctest-costs.py
  - approach: `costdata --build-dir <dir> [--table Tests/ctest-costs.tsv]` lists the build's tests with `ctest --show-only=json-v1`, the same call `assign` makes. It then writes `Testing/Temporary/CTestCostData.txt` in ctest's format: one `<name> 1 <seconds>` line per test, then a `---` line, with no failed-test list after it. Tests missing from the table get the table's median. It overwrites any existing file. Stdlib only, matching the rest of the script.
  - verify: In a configured build tree, after `costdata`, `ctest -N` still lists every test. The file holds one line per test from `ctest -N`, plus the `---` line. `ctest -j 4 -R '^(RawLargeTest|AbortableRenderInfoTest)$'` starts RawLargeTest first.
  - size: M
- [x] M1179.P1.T2 — Write the cost data before every parallel ctest run
  - files: tools/ci/local/test.sh (the ctest block around lines 322-361 on main, before the `ctest -j` invocation), its header comment
  - approach: when `NATRON_CTEST_JOBS` > 1 and `Tests/ctest-costs.tsv` exists, run `ctest-costs.py costdata --build-dir <build dir>` before ctest. On failure, print `::warning::` and carry on. Leave the shard `-I` path alone; `assign` already balances shards, and the cost file only orders tests inside each shard. Document it in the header next to `NATRON_CTEST_JOBS`.
  - verify: `tools/ci/local/test.sh ctest fast` with `NATRON_CTEST_JOBS=4` and `NATRON_CTEST_REGEX` matching about 20 suites, including RawLargeTest and two short ones: RawLargeTest starts in the first wave. With the table renamed away, the run still passes and prints the warning.
  - size: M

**Verification gate:** One PR CI run on the milestone's PR. In the debug Test job's log, NativeDenoiseProfiledReferenceTest, RawLargeTest and NativeLoopFeedbackTest each start within the first 10 minutes, and the `Run ctest suite (debug)` step's wall time is recorded in `## Decisions` against the 95 min baseline from job 163264014081. Lint is green. No remote gate is needed, since the change only reorders tests.

## Decisions

- Gate outcome (PR CI run 52802917028, job 163501792493, 2026-12-30): costdata wrote 1883 of 1883 tests, and ctest honored the order. The first eight suites to start were cost ranks 1, 2, 3, 6, 8, 9, 10 and 11. RawLargeTest (rank 11) started at +6 min. Two of the gate's three named suites could not meet "within the first 10 minutes", so that criterion was mis-specified and is replaced by "the first wave is the highest-cost non-serial suites":
  - NativeDenoiseProfiledReferenceTest (rank 5) is in `_natron_core_hogging_suites`, which is `RUN_SERIAL`, so ctest starts it only after the parallel queue drains (+2h14m). Ordering cannot move it.
  - NativeLoopFeedbackTest is rank 18, with about 3148 CPU-s of costlier suites ahead of it on 4 jobs, so +15 min is its correct slot.
- Wall time: the `Run ctest suite (debug)` step took 159 min against the 95 min baseline from job 163264014081. Main's last four successful runs of that step took 80, 115, 132 and 159 min, so the 95 min baseline is not representative and this run is at the top of runner variance. No speed-up is demonstrated by one run. The serial tail (17 `RUN_SERIAL` suites) is a fixed cost that ordering cannot shrink.
