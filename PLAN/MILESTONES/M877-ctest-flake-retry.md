# M877 - Ctest Flake Retry

When a parallel ctest run fails, `tools/ci/local/test.sh` already re-runs the failed cases serially, but the re-run is diagnostic only and the step still fails. Both failed CI attempts of F26's PR #635 (run 48392043841) ended with every re-run case passing, and each cost another 2-hour run of the whole suite. Decision (user, 2026-12-10): retry only the failed tests in the same job and report each retried test.

Epic: E2 - Build, CI And Release. Targets main.

## Scope

**In:**
- `test.sh ctest` with `NATRON_CTEST_JOBS` above 1: the run passes when every failed case passes the serial re-run.
- Every case that passed only on retry is reported: in the log, as a GitHub Actions warning, and in the job summary.

**Out:**
- The serial `ctest -V` run and `test.sh repeat`.
- `GTEST_SHUFFLE` / `GTEST_REPEAT` runs, which look for flakes: they stay strict.
- Fixing the flaky tests (M835 - Gate Flakes And Weak Checks).

**Edge cases:**
- ctest failing before it runs any case (no failed-cases list, or a regex matching nothing) still fails.
- A re-run that runs no case, or fewer cases than failed, still fails.
- A case that fails the re-run still fails the job and is listed as failed, apart from those that passed on retry.

## Tasks

- [x] M877.P1.T1 — A passing serial re-run passes the ctest step, and retried cases are reported
  - size: M
  - files: `tools/ci/local/test.sh`, `tools/ci/summary.sh`, `.github/workflows/remote-build.yml`, `tools/ci/remote/build.sh` (the last two only if their log parsing needs it)
  - verify: run `test.sh`'s ctest path against a stub ctest for: all pass; fail then pass; fail twice; mixed; failure with no cases run; `GTEST_SHUFFLE=1` fail then pass. Check the exit status, log and summary of each. Then a remote `--tests` gate.

## Decisions

- 2026-12-10 — (user) Retry failed tests in the same CI job, listing every retried test in the job summary.
- 2026-12-10 — PR CI 48456722640 green on a8a3c5f848; it exercised the retry for real (USDRenderMoonRayDeepTest failed, then passed on retry). Merged to main as df90f1b6b8 (#652). No separate remote gate was run: PR CI runs the same `test.sh`, and `build.sh`'s shard merge was checked only against sample logs.
