# M1181 - Debug Test Time Budget

The suite grew from 1708 to 1877 tests between 2026-12-25 and 2026-12-30. The new tests added 49 CPU-min, so test count, not slowdown, is what grows the PR CI ctest leg. This milestone makes PR CI fail when a suite not labelled `heavy` runs over 60 s in the debug leg (decision 2026-12-30-ci-test-tiers). The fix is then made in review: speed the suite up, split it, or add it to the `heavy` list from M1180 - Heavy Ctest Tier.

## Scope

**In:**
- A `budget` subcommand of `tools/ci/local/ctest-costs.py`.
- A step in PR CI's ctest job that fails on violations.
- A job-summary section.

**Out:**
- Budgets in remote gates or nightly. They run heavy suites on purpose, on other presets.
- Automatic re-tiering.
- GUI script timing.

**Edge cases:**
- **A suite that failed or timed out:** it already fails the job, so the budget skips it.
- **A suite re-run serially by `--rerun-failed`:** judge it by its first, parallel time, the one in `ctest-stdout.log`.
- **Runner variance:** the heavy seed's 45 s cutoff leaves a 15 s margin. A suite that still flaps over 60 s belongs in `heavy` or needs speeding up. Never raise the budget to fit it.
- **A heavy suite now under 20 s:** print a non-failing "could leave heavy" note, so the list can shrink as suites get faster.

## Phase 1181.1: Budget check

- [x] M1181.P1.T1 — Add a `budget` subcommand to ctest-costs.py
  - files: tools/ci/local/ctest-costs.py
  - approach: `budget --build-dir <dir> --log <ctest-stdout.log> [--seconds 60] [--label heavy]`.
    - Parse `Test #N: <name> ... Passed <s> sec` lines with the existing `RESULT_RE`.
    - Read each test's labels from `ctest --show-only=json-v1`.
    - Print every Passed, non-heavy test over the budget, slowest first, and exit 1 if there are any.
    - Print heavy tests under 20 s as notes, which don't fail.
    - Print the 10 slowest tests overall.
    - The failure text names the two fixes: speed up or split the suite, or add it to `_natron_heavy_suites` in `Tests/SuiteProperties.cmake`.
  - verify: Against the 2026-12-30 debug log (`gh api repos/{owner}/{repo}/actions/jobs/163264014081/logs`) on a tree with M1180 - Heavy Ctest Tier's list, it exits 0. With one line edited to 61 s for a non-heavy test, it exits 1 and names that test.
  - size: M
- [x] M1181.P1.T2 — Enforce the budget in PR CI
  - files: .github/workflows/ci.yml (ctest job, a step after `Run ctest suite (debug)`), tools/ci/summary.sh (a "Test time budget" section)
  - approach: Add a step "Check the test time budget" that runs `ctest-costs.py budget --build-dir build/debug --log build/debug/Testing/Temporary/ctest-stdout.log` when the ctest step succeeded. Failing it fails the Test job and so the aggregate check. Put its output in the job summary through summary.sh, with over-budget tests and the 10 slowest, and emit one `::error::` per violation. PR CI only.
  - verify: actionlint passes. summary.sh run locally on the edited log from M1181.P1.T1 renders the section with the violation.
  - size: M

**Verification gate:** PR CI on the milestone's PR is green, and the budget step reports 0 violations and lists the 10 slowest. The local edited-log run fails with the named test. No remote gate is needed, since only PR CI changes.

## Decisions

- 2026-12-31: Review round 1 on PR #916 (Claude opus, because Codex review fails) found 0 major, 4 minor and 3 nits. All 7 are fixed in d25f21dfda.
  - Every suite is now judged by its first parallel result, whether Passed, Failed or Timeout. A non-heavy suite that timed out and then passed only on the re-run is therefore flagged; before the fix it slipped through.
  - The step runs on `pull_request` events only.
  - Tests missing from the ctest listing are named and judged as not heavy.
  - A check against a derived log flagged the timed-out-then-retried case and exited 1.
- 2026-12-31: The first real run of the budget step was PR CI 52937706925 on d25f21dfda. The debug ctest leg was green, and the budget step failed on six non-heavy suites over 60 s. Their times were stable across M1180's PR CI and this run, so these are real slow suites, not runner noise:
  - CardProject25DGpuLensTest: 186-199 s
  - NatronUtilityPointsRaster: 117-124 s
  - NatronUtilityGoldenTest: 116-123 s
  - NatronUtilityPointsGpu: 111-118 s
  - CardProject25DGpuTest: 96-105 s
  - NativeWarpGpuChainTest: 69-84 s
  - Per the tiering decision, 3be92cb53f moves them to heavy (the main list and its GPU append list). Re-run against that run's log, the budget exits 0.
  - The next slowest non-heavy suite is ColorEqualizerGpuRegionTest at 56 s, 4 s under the budget. If it flaps over, it belongs in heavy too.
- 2026-12-31: PR CI 52950704563 on 3be92cb53f passed all 1780 tests, but the budget step flagged USDRenderNodeTest (83 s, against 40-50 s before) and NatronUtilityRasterPart6 (61 s, against 32-35 s). Whole-run time was lower, so these two ran slow next to heavy neighbours. The user chose to follow the rule and move both to heavy (800706f374), rather than add an over-twice re-check or make the step warn-only.
- 2026-12-31: PR CI 52970674627 on 800706f374 ran on a slow runner. Its ctest leg took 3774 s against the usual 2168–2400 s, and the budget step flagged 33 suites. The user chose to scale the budget by runner speed (219946dd01): `slowdown = max(1, (measured / expected) / 1.3)`, over the tests that passed and also appear in `Tests/ctest-costs.tsv`. The 1.3 baseline is there because that table comes from NDEBUG gate shards, and a normal PR debug leg runs about 1.3x their per-test times. Without it a normal runner would get about 80 s, not the 60 s the user's choice promised. Against the saved logs: the two normal runs get 60–61 s and flag nothing. The slow run gets 107 s and flags NatronUtilityRasterPart5 (198 s, 4.4x its normal time) and PoolSharing (over by 0.03 s).
- 2026-12-31: The CI rerun on 219946dd01 (52994364477) ran on a normal runner: 1.32x the cost table, 1.01x after the baseline, so the budget was 61 s. Only NatronUtilityRasterPart5 went over, at 66.5 s; it has measured 43–198 s across runs. Under the user's rule for suites that flap, it moved to heavy (668e9d90b5).
- 2026-12-31: CI 53012542273 on 668e9d90b5 was 1.37x slow, giving an 82 s budget. All tests passed, but three GPU-type suites spiked 3–4x beyond the runner as a whole: NatronUtilityRasterPart1 145 s, USDRenderUtilityGpuTest 138 s and PoolSharing 86 s. The user chose to scale, then re-check alone (a8e283f63d). Each first-pass offender is re-run by itself through `test.sh rerun-tests`, and the step fails only when a suite is over the same scaled budget in its re-run. A suite missing from the re-run, or failed in it, counts as over. Nightly and release have no budget step, so there is nothing to mirror.
- 2026-12-31 (review round 2, PR #916, ba58ed60e1): 6 findings (0 high, 3 medium, 3 low). The re-check now keeps the main run's LastTest logs. The first pass fails when the budget exits 1 with no over-list. A ::warning:: fires when the slowdown after the baseline tops 2.0x, since scaling stays uncapped by the user's choice. Comments corrected. Declined: judging re-runs against the unscaled budget, which contradicts the user's choice.
- 2026-12-31: merged as 32e13af2fb (PR #916) after green Lint and Build and test on 9269d90ff8 (SC2317 directive on the re-check's trap).
