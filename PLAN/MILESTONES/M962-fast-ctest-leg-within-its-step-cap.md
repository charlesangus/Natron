# M962 - Fast Ctest Leg Within Its Step Cap



Raised by natron-executor-4, 2026-12-18 and 2026-12-19 (refs M477 - Lens Cross-Section Panel). The fast remote gate's "Run ctest suite" step has a 45-minute cap, and the suite has grown to fill it:
- Gate run 50426875492 (d92050f004) hit the cap at 1348/1352 with no failing test. The last tests running were NativeDenoiseProfiledReferenceTest and NativeDenoiseProfiledGpuTest (86 s).
- Gate run 50441692965 (a1a3b9db93) hit it again at 1348/1352, the third run in a row, all passing. Never reached: NativeDenoiseProfiledReferenceTest (174 s on the last full run), NativeLoopFoldGpuTest, NativeVectorGeneratorGpuTest, StagedImageEffectTiming.
- The full suite took 40.6 min on 2026-12-18, so this is no longer a one-off.

Options to weigh: a higher step cap, a third shard (M851 - Gate Ctest Sharding added the shards), or rebalancing the longest suites across shards.

Acceptance sketch:
- Fast gates finish their ctest legs with clear headroom under the step cap, on slow runners too.
- The longest suites are known, with their times recorded.

## Phase 962.1: Cost-weighted shards

- [x] M962.P1.T1 Record per-suite ctest costs
  - files: tools/ci/local/ctest-costs.py (new), Tests/ctest-costs.tsv (new)
  - approach: parse `Test #N: <name> ... Passed <s> sec` lines from ctest-shard*.log files; write name<TAB>median seconds, sorted. Seed from the ctest-logs artifacts of gates 52048115633 and 52050766479. Stdlib only.
  - verify: covers every name in `ctest -N` of the fast tree; top 10 match the logs.
  - size: M
- [x] M962.P1.T2 Assign shards by cost in test.sh
  - files: tools/ci/local/test.sh (shard block ~328-334, header), tools/ci/local/ctest-costs.py (assign subcommand)
  - approach: with Tests/ctest-costs.tsv present, map names to numbers via `ctest -N`, greedy longest-first into n bins; cost divided by NATRON_CTEST_JOBS except RUN_SERIAL suites (full); unknown suites get the median; pass `-I 0,0,0,<nums>`. No table: keep the stride. Print each shard's predicted seconds.
  - verify: locally under `ctest -N`, shards 1/2 and 2/2 together hold every test exactly once; predicted totals within 10%.
  - size: M
- [x] M962.P1.T3 Warn when a shard nears its cap
  - files: .github/workflows/remote-build.yml (Run ctest suite step, job summary), tools/ci/summary.sh if it renders the summary
  - approach: past 75% of STEP_TIMEOUT_MINUTES emit `::warning::Test shard $SHARD used X of Y min`; summary shows elapsed vs predicted and the 5 slowest suites. Keep caps 60/75/120; fix the stale comment near line 603.
  - verify: actionlint passes; the gate's summaries show elapsed vs predicted.
  - size: M
- [x] M962.P1.T4 Document refreshing the cost table
  - files: tools/ci/remote/README.md, tools/ci/remote/build.sh header (21-30)
  - approach: describe the cost-weighted split and regenerating the TSV from a gate's ctest-logs artifact.
  - verify: doc matches the code.
  - size: M

**Verification gate:** one full fast remote gate (`build.sh fast --tests`, no regex): both shards' ctest steps pass, each under 45 min and within 15% of each other; summaries show predicted vs actual; combined test count equals the unsharded total.

## Decisions
- Claimed 2026-12-27 by natron-executor-4. Measured on 11 remote gates since 12-26: fast shards' ctest takes 22-37 min against a 60 min cap (45 when this was written); release worst 45.2 min; shards split by count (`ctest -I i,,n`) and lopsided up to 1.7x. Scope narrowed to a cost-weighted split plus a near-cap warning. PR CI's debug leg (82-136 min unsharded) is a follow-up once the asset cache is fixed. The asset fetch (50-85 min per job) is split into M1122 - Asset Cache Restore.
- M962.P1.T1 and M962.P1.T2 in cdac2e2b67: Tests/ctest-costs.tsv seeded from gates 52048115633 and 52050766479 (1836 tests); test.sh assigns shards greedily by cost and falls back to the stride. M962.P1.T3 edits remote-build.yml, so it waits for M1122 - Asset Cache Restore's workflow changes.
- M962.P1.T3 and M962.P1.T4 in 11f61bb920 (main merged at 322633d1bd): the ctest step warns past 75% of its cap and writes a per-shard timing section (elapsed vs cap, actual vs predicted, 5 slowest); a shard killed by its timeout never reaches it. README and build.sh header document refreshing Tests/ctest-costs.tsv with `ctest-costs.py record`.
- Gate 1 (52681349519) green: 1861/1861; shard ctest 24.1 / 22.7 min, predicted 1972 s each. PR #884; Claude review round 1 (Codex exited 1): 3 minor, all fixed in 3df57f5d60 (assign refuses a partition missing a test; crashed suites recorded; record reads only shard logs). Merges on green PR CI without a re-gate: a failed assign falls back to the stride split.
