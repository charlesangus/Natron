# CI test tiers

Decided by the user on 2026-12-30, from the CI health review. Measured that day: the suite grew from 1708 to 1877 tests in 5 days, the debug PR CI ctest leg took 95 min against an 84 min ideal at -j4, and the top 115 suites (>45 s) were 193 of its 336 CPU-min.

Tests run in four tiers:
1. **Dev loop** (`tools/ci/remote/build.sh fast --quick`): local fail-fast checks, then one remote job that builds only the needed test targets and runs the named and changed suites. A development aid, never a substitute for the gate. M1182 - Dev Loop Remote Tier.
2. **PR CI** (debug, before merge): every suite except those labelled `heavy`. A non-heavy suite over 60 s fails PR CI, and the fix is to speed it up or add it to the list. M1180 - Heavy Ctest Tier and M1181 - Debug Test Time Budget.
3. **Remote gates** (fast or release, before the PR): the full suite, heavy included.
4. **Nightly on main**: the full release suite with GPU off, plus a heavy-only leg with GPU on. A failure opens or updates one `nightly-failure` issue and counts as main's CI failing for merges.

`heavy` is an explicit, measured list in `Tests/SuiteProperties.cmake`, never name patterns or run-time cost. ctest's cost data is written from the committed `Tests/ctest-costs.tsv` before each parallel run, so the longest suites start first (M1179 - Ctest Longest-First Order).
