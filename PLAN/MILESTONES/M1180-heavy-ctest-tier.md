# M1180 - Heavy Ctest Tier

The test suite splits into three tiers (decision 2026-12-30-ci-test-tiers):
- **PR CI** (debug, before merge) runs everything except suites labelled `heavy`.
- **Remote gates** (fast or release, before the PR) run the full suite.
- **Nightly** on main runs the full release suite with GPU off, plus a new heavy-only leg with GPU on. A nightly failure opens or updates one GitHub issue.

The `heavy` list is explicit and measured. It is seeded with every suite over 45 s in the debug PR CI run of job 163264014081 (2026-12-30): 115 suites, 193 of 336 CPU-min, 26 of them GPU suites. That leaves about 36 min ideal for PR CI's ctest leg, against 84 min today. Fetch the log with `gh api repos/{owner}/{repo}/actions/jobs/163264014081/logs` and parse the `Test #N: <name> ... Passed <s> sec` lines, as `ctest-costs.py record` does.

## Scope

**In:**
- The `heavy` ctest label on an explicit list in `Tests/SuiteProperties.cmake`.
- Label filters in `tools/ci/local/test.sh`.
- PR CI excludes `heavy`.
- A nightly heavy-only leg with GPU on.
- A GitHub issue for nightly failures.

**Out:**
- The per-test budget check that keeps the list honest: M1181 - Debug Test Time Budget.
- Longest-first scheduling: M1179 - Ctest Longest-First Order.
- The dev-loop subset: M1182 - Dev Loop Remote Tier.
- Running heavy suites on Feature PRs into main. Their members were gated and their branch gates run the full suite.
- Re-tiering by measured cost at run time. Membership changes only by editing the list.

**Edge cases:**
- **GPU suites already labelled `gpu`** (`Tests/Gpu/CMakeLists.txt:113,118,125`): add `heavy` with `set_property(TEST ... APPEND PROPERTY LABELS heavy)`. `set_tests_properties(... LABELS ...)` would wipe their `gpu` label.
- **GPU-only suites in a build without GPU:** filter them out with the same `NATRON_GPU_BUILT` / `NATRON_GTEST_SUITE_TESTS` guard the serial and long lists use. The membership check keeps a renamed suite from silently losing its label.
- **A `--ctest-regex` gate:** the regex still selects heavy suites. Gates never exclude labels.
- **Combining filters in test.sh:** `-L`/`-LE`, `-R` and the shard `-I` combine. `ctest-costs.py assign` lists tests through `ctest`, so it must see the same label filter, or its numbering would cover tests the run then skips.
- **Nightly heavy failure:** the issue names the failing suites and the commit range since the last green nightly. PMs treat it as main's CI failing (PLAN-FORMAT §9a "Merging"), so they make no merges on a stale base until it is green or the issue is closed as a flake.

**Assumptions:**
- Hosted runners run the GPU suites on lavapipe, as the PR CI debug leg does today (`NATRON_TEST_REQUIRE_GPU: 1`).

## Phase 1180.1: Label and exclude

- [x] M1180.P1.T1 — Register the heavy list in SuiteProperties.cmake
  - files: Tests/SuiteProperties.cmake
  - approach: Add a `_natron_heavy_suites` list holding every suite over 45 s in the debug log of job 163264014081. Put GPU-only suites under `if(NATRON_GPU)`, the way `_natron_core_hogging_suites` does. Run it through the same `NOT NATRON_GPU_BUILT` pruning and the same `FATAL_ERROR` membership check. Then `set_property(TEST ${_natron_heavy_suites} APPEND PROPERTY LABELS heavy)`. Add a comment block stating the rule: a suite is heavy when its debug PR CI time exceeds 45 s or it is a numerical reference or parity sweep, and it changes tier only by editing this list.
  - verify: On a GPU-on fast tree, `ctest -N -L heavy` lists 115 tests. `ctest -N -LE heavy` lists the total minus 115. `ctest -N -L gpu` lists the same tests as before the change. Configuring with `-DNATRON_GPU=OFF` succeeds.
  - size: M
- [x] M1180.P1.T2 — Add label filters to test.sh
  - files: tools/ci/local/test.sh (env forwarding around line 260, filter block around 331-361, header), tools/ci/local/ctest-costs.py (`assign`'s ctest listing call)
  - approach: Add `NATRON_CTEST_LABEL` (becomes `-L`) and `NATRON_CTEST_LABEL_EXCLUDE` (becomes `-LE`). Forward both into the container next to `NATRON_CTEST_REGEX`. Apply them to the run and to the `--rerun-failed` pass. Pass the same filters to `ctest-costs.py assign`, through new `--label`/`--label-exclude` arguments, so shard numbering lists only tests the run will execute. Document both in the header.
  - verify: In a configured tree, `NATRON_CTEST_LABEL_EXCLUDE=heavy` with `NATRON_CTEST_SHARD=1/2` and `2/2` together cover exactly the `ctest -N -LE heavy` set, each test once. `NATRON_CTEST_LABEL=heavy` runs only heavy suites. Unset, behaviour is unchanged.
  - size: M
- [x] M1180.P1.T3 — Exclude heavy suites from PR CI
  - files: .github/workflows/ci.yml (ctest job's `Run ctest suite (debug)` step, around lines 431-440), tools/ci/summary.sh
  - approach: Set `NATRON_CTEST_LABEL_EXCLUDE: heavy` on the PR CI ctest step only. When the variable is set, summary.sh adds one line: "N heavy suites skipped; remote gates and nightly run them". Leave remote-build.yml, nightly.yml and release.yml unfiltered.
  - verify: actionlint passes. A grep shows `NATRON_CTEST_LABEL_EXCLUDE` only in ci.yml and test.sh. Running summary.sh locally against a ctest-stdout.log prints the skipped line.
  - size: M

## Phase 1180.2: Nightly backstop

- [x] M1180.P2.T1 — Add a heavy-only GPU leg to nightly
  - files: .github/workflows/nightly.yml
  - approach: Add a job that runs in the same conditions as the existing "Build and test · release, GPU off" job (main has moved, or `force`). It builds `tools/ci/local/build.sh fast --tests` with GPU on and runs `tools/ci/local/test.sh ctest fast` with `NATRON_CTEST_LABEL=heavy`, `NATRON_CTEST_JOBS=4` and `NATRON_TEST_REQUIRE_GPU=1`. Reuse the existing job's remote ccache and asset-restore steps; the fast ccache is warmed by remote-build.yml's scheduled run. It gates the release call the same way the existing test job does.
  - verify: actionlint passes. `gh workflow run nightly.yml --ref <milestone branch> -f force=true` runs the new job green, and its log shows only heavy suites, 115 in a GPU build.
  - size: M
- [x] M1180.P2.T2 — Open an issue when nightly fails
  - files: tools/ci/nightly-issue.sh (new), .github/workflows/nightly.yml (a final job with `if: always()`, `issues: write`)
  - approach: When any nightly test job fails, the script finds the open issue labelled `nightly-failure`, or creates it. It posts a comment with the failing suites (from each job's `LastTestsFailed.log`, uploaded as an artifact), the run URL and the commit range since the last green nightly (`gh run list --workflow nightly.yml --status success`). When the run is green and an issue is open, it comments "green at <sha>" and closes it. A `--dry-run` flag prints the comment and makes no API calls. shellcheck-clean.
  - verify: shellcheck and actionlint pass. `--dry-run` against a saved failing `LastTestsFailed.log` prints the expected body. On the branch run from M1180.P2.T1, the green path finds no open issue and makes no API call.
  - size: M
- [x] M1180.P2.T3 — Document the tiers
  - files: tools/ci/remote/README.md, Tests/SuiteProperties.cmake header comment (already written in M1180.P1.T1; cross-reference only)
  - approach: Add a "Test tiers" section covering:
    - Which workflow runs what: PR CI `-LE heavy` debug; gates full fast or release; nightly full release with GPU off, plus heavy with GPU on.
    - How a suite joins or leaves `heavy`.
    - The nightly issue and the merge hold.
  - verify: Every claim in the section matches the workflow files.
  - size: M

**Verification gate:** All of these:
- **PR CI on the milestone's PR:** green. The debug `Run ctest suite (debug)` step runs total-minus-115 tests, its wall time is recorded in `## Decisions`, and the summary shows the skipped line.
- **One fast remote gate** (`tools/ci/remote/build.sh fast --tests`): green, and its two shards together run every suite in `ctest -N`.
- **The forced nightly run from M1180.P2.T1:** green.

After the merge, file an `info` inbox entry asking `/cat-plan` to add a Context line: "nightly-failure issue open = main CI failing for §9a merges".

- [x] M1180.P2.T4 — Read the clang-format pin from its new home
  - files: tools/ci/local/clang-format-check.sh (and any other reader of the clang-format pin)
  - size: M
  - approach: M1184 - Pinned Clang-Format In Dev Image moved the clang-format entry from tools/ci/local/deps/pins-assets.json to pins-image.json. M1182 - Dev Loop Remote Tier's clang-format-check.sh still reads pins-assets.json and raises StopIteration, which breaks the Format job in checks.yml and remote-build.yml, plus `build.sh --quick`, for every branch based on current main. Point the lookup at the pin's new location, and keep `install` working where the image already ships the binary.
  - verify: `clang-format-check.sh version` prints 21.1.8; `install` and `diff <base> '' HEAD` run on the host with the wheel; the Lint run on the PR is green; a Tests-only quick run gets past its preflight.

- [x] M1180.P2.T5 — Let check-image-pins read the clang-format version the Format job now uses
  - files: tools/ci/local/check-image-pins.sh
  - size: M
  - approach: M1184's check-image-pins.sh greps the clang-format version out of .github/workflows/checks.yml, but M1182 made checks.yml install through clang-format-check.sh, so the grep finds nothing and Lint fails on every branch with both. Compare pins-image.json against what the Format job really installs (clang-format-check.sh version, or drop the checks.yml leg if the job no longer carries its own version), keeping the drift check between the image and the pre-commit hook.
  - verify: tools/ci/local/check-image-pins.sh passes on this tree and still fails when the hook's PIN_VERSION is changed by hand; Lint on PR #902 green.

## Decisions
- 2026-12-30 — Seed cutoff >45 s in debug (user): a 15 s margin under the 60 s budget from M1181 - Debug Test Time Budget, so runner variance doesn't flap suites that sit near the line.
- 2026-12-30 — Nightly heavy GPU leg (user): 26 heavy suites are GPU-only. Nightly release runs GPU off, so a heavy-only GPU-on leg closes the gap left by merges that skip a gate. It costs one runner slot per night.
- 2026-12-30 — Nightly failure opens an issue and holds merges (user): one `nightly-failure` issue with the suites and commit range. PMs treat it as main's CI failing per PLAN-FORMAT §9a.
- 2026-12-30 — Shard numbering follows the filtered list (PM, from M1180.P1.T2): `ctest -I` indexes positions after `-R`/`-L`/`-LE`, so `assign` now lists with the same filters. This also fixes regex-plus-shard runs, which indexed the full list before.
- Gate evidence (2026-12-30):
  - Fast remote gate on gate/m1180-on-m1179 (51c2584b95): 1881/1881 across both shards, with the `heavy` label visible in ctest output.
  - Forced nightly 52824353740 on the same branch succeeded. The heavy-suites job ran 115 of 115, with one retry-only CacheStressTest flake. The release GPU-off leg passed. The `Nightly failure issue` job ran with `--dry-run` and reported "nightly green and no open nightly-failure issue".
  - `nightly-ctest-gpu-off` uploads only when `LastTestsFailed.log` exists, so a green night publishes no such artifact. This is accepted, since the issue script needs the list only on failure.
  - After M1179 - Ctest Longest-First Order merged, the branch was rebased to e04f4b4c56. Its own diff is byte-identical to the gated one, and M1179 was the only main commit touching shared files.
- Merge order: M1182 - Dev Loop Remote Tier merges first. M1180 then rebases and routes `_natron_heavy_suites` through M1182's `_natron_registered_suites` helper, so partial-target quick runs skip unbuilt heavy suites. The final PR CI runs after that.
