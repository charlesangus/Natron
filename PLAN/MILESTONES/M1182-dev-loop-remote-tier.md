# M1182 - Dev Loop Remote Tier

Lanes use remote runners to compile and test while work is in progress. Today the only option is a full gate: a fast or release build, AppImage packaging, two ctest shards and GUI groups, holding 4–8 of the 20 runner slots. This milestone adds a cheap dev-loop tier, `tools/ci/remote/build.sh fast --quick [--tests <regex>]`:
1. Fail-fast checks run locally before dispatch: syntax-check on changed files and clang-format on changed lines.
2. One remote job runs, holding a single slot. It runs format and shellcheck again, builds only the test targets the selected suites live in, and runs only those suites.

Suites are the `--tests` regex plus every suite defined in a test source the branch changed. It is a development aid: the full gate is still required before the PR (decision 2026-12-30-ci-test-tiers).

## Scope

**In:**
- `tools/ci/local/related-tests.py`.
- `--quick` in the remote launcher, with local preflight and a cap of one quick run in flight per branch.
- A `--target` option for `tools/ci/local/build.sh`.
- A single-job quick path in `.github/workflows/remote-build.yml`.
- Docs.

**Out:**
- Mapping library sources to the suites that exercise them. The user chose explicit plus changed-test selection.
- Splitting the `Tests`/`GuiTests` binaries so smaller targets build. All suites link into those two binaries today (`Tests/CMakeLists.txt:719-720`), so `--target` saves the app, plugins, the other test binary and packaging, not test compilation.
- GUI scripts, AppImages, shards, repeat runs and golden recording in quick mode: full gates (`build.sh --gui`, `--repeat-test`, `--record-goldens`).
- Debug-assert coverage. Quick mode uses the fast preset (NDEBUG, -O1), whose ccache the nightly scheduled fast build keeps warm.

**Edge cases:**
- **No `--tests` and no changed test sources:** build the `Tests` target, run no ctest, and the summary says "no tests selected: build only".
- **A changed test file defining several suites, or parameterised suites** (`Backends/NatronUtilityReflect`): the regex matches `^([^/]+/)?<Suite>(/.*)?$`.
- **A selected suite that lives in `GuiTests`:** the target comes from the main checkout's `build/fast/compile_commands.json` (`CMakeFiles/<target>.dir` in the object path). Unknown files build both test targets.
- **A quick run already in flight for this branch:** the launcher refuses and names the run. It never cancels it; that is the cancel-stale-builds rule's job.
- **Local preflight unavailable** (no `build/fast` compile DB in the main checkout): warn, skip syntax-check, and still run clang-format. The remote job's format step still runs.
- **A worktree lane:** preflight runs against `--root <worktree>`, the way syntax-check.py takes it.

**Assumptions:**
- clang-format 21.1.8, the version checks.yml pins, is available in the natron-dev devshell, where the launcher runs.

## Phase 1182.1: Selection and preflight

- [x] M1182.P1.T1 — Add related-tests.py
  - files: tools/ci/local/related-tests.py (new)
  - approach: `related-tests.py [--root <checkout>] [--base <ref>] [--tests <regex>] [--compdb <path>]`.
    - Changed files: `git diff --name-only $(git merge-base <base> HEAD)`, plus working-tree and untracked files. Default base: `origin/main`, or the Feature branch for a `feature/*` base.
    - Keep `Tests/**/*.cpp` and extract the first argument of every `TEST`, `TEST_F`, `TEST_P`, `TYPED_TEST` and `TYPED_TEST_P`.
    - Build the regex `^([^/]+/)?(A|B|...)(/.*)?$` and OR the `--tests` regex into it.
    - Map each file to `Tests` or `GuiTests` through the compile DB's output paths; an unknown file gives both.
    - Print JSON `{"regex": ..., "targets": [...], "suites": [...]}`. The regex is empty when nothing is selected.
    - Stdlib only.
  - verify: On a scratch branch editing `Tests/Native/NativeBlur_Test.cpp`, it prints suite `NativeBlurTest`, target `Tests`, and a regex for which `ctest -N -R` lists exactly the NativeBlurTest entries. With no changes and no `--tests`, the regex is empty.
  - size: M
- [x] M1182.P1.T2 — Add `--quick` to the remote launcher
  - files: tools/ci/remote/build.sh (option parsing around lines 264-422, dispatch around 477-490, header)
  - approach: `--quick` (fast preset only; refuse with `--gui`, `--appimage`, `--repeat-test` or `--record-goldens`) adds a `--tests <regex>` option. Before dispatch it does three things:
    - **Preflight:** run `tools/ci/local/syntax-check.py --root <wt>` on changed files, skipped with a warning when the compile DB is missing. Then run `git clang-format --diff` against the merge base, on changed lines only, the way checks.yml's Format job does. Either failing aborts with no dispatch.
    - **Cap:** refuse if `gh run list --workflow remote-build.yml --branch <branch>` shows an in-progress run whose display title carries the quick label.
    - **Selection:** run related-tests.py, then dispatch with `-f quick=true -f ctest_regex=<regex> -f build_targets=<targets>` and a label containing `quick`.
  - verify: shellcheck passes. With a deliberate format violation on a scratch branch, `--quick` exits non-zero before any `gh workflow run`, checked with `bash -x` or a `GH` stub. With a clean tree, the stubbed dispatch shows the expected `-f` flags.
  - size: M

## Phase 1182.2: The quick remote job

- [x] M1182.P2.T1 — Add `--target` to the local build script
  - files: tools/ci/local/build.sh (option parsing around line 115, the ninja/cmake build call, header)
  - approach: Accept `--target <name>`, repeatable, and pass the names to the build step as `cmake --build <dir> --target a b`, or the ninja equivalent the script uses. Without it, nothing changes.
  - verify: `tools/ci/local/build.sh fast --tests --target Tests` in the devshell builds `build/fast/Tests/Tests` and leaves the app binary untouched (mtime unchanged). Without `--target`, the full build is unchanged.
  - size: M
- [x] M1182.P2.T2 — Add the quick path to remote-build.yml
  - files: .github/workflows/remote-build.yml (inputs near line 74; jobs `remote-build`, `package`, `ctest`, `results`, `gui-matrix`, `gui`)
  - approach: Add inputs `quick` (boolean) and `build_targets` (string). When `quick` is true, skip package, ctest, results, gui-matrix and gui (`if: ${{ !inputs.quick }}`), and add one `quick` job that needs `[dev-image, assets-lookup]`. Its steps:
    1. Format check on changed lines vs the merge base, plus shellcheck on changed shell scripts. Reuse checks.yml's commands, and fail fast.
    2. Restore assets and remote ccache as `remote-build` does.
    3. `tools/ci/local/build.sh fast --tests --target <each build_target>`.
    4. When `ctest_regex` is set, `tools/ci/local/test.sh ctest fast` with `NATRON_CTEST_REGEX`, `NATRON_CTEST_JOBS=4`, no shard and no smoke test. Otherwise write "no tests selected: build only" to the summary.
    5. `summary.sh` for the result.
  - verify: actionlint passes. A dispatch with `quick=false` runs the unchanged job graph (compare `gh run view --json jobs` names with a pre-change gate). A dispatch with `quick=true` shows only dev-image, assets-lookup and quick.
  - size: L
- [x] M1182.P2.T3 — Document the dev loop
  - files: tools/ci/remote/README.md, tools/ci/remote/build.sh header
  - approach: Add a "Dev loop" section covering:
    - When to use `--quick`, and that it never replaces the gate.
    - How suites are chosen.
    - The single-slot cost and the one-in-flight cap.
    - What quick mode skips.
    - The `--tests` examples.
  - verify: Every claim in the section matches build.sh and remote-build.yml.
  - size: M

**Verification gate:** All of these:
- **Three quick runs from the milestone branch:**
  - A changed test file: one job, building only `Tests`, running exactly the suites from related-tests.py. Its wall time is recorded in `## Decisions`.
  - `--tests '^RawLargeTest$'` with no test changes: that suite only.
  - No selection: build only, and the summary says so.
- **Local refusals:** a format violation is refused before dispatch, and a second `--quick` while one is in flight is refused.
- **One full fast gate** (`build.sh fast --tests`): green, with the unchanged job graph.

After the merge, file an `info` inbox entry asking `/cat-plan` to add `--quick` to the Context line on remote builds.

- [x] M1182.P2.T4 — Let partial-target ctest runs skip unbuilt suites
  - files: cmake/NatronGtestSuites.cmake, Tests/SuiteProperties.cmake
  - size: M
  - approach: The not-built branch of each registration include records its target in NATRON_GTEST_SUITES_NOT_BUILT; SuiteProperties.cmake routes every suite guard through one helper that fails on a missing suite only when that list is empty, and skips it otherwise.
  - verify: cmake -P harness (strict mode still fails on a missing suite; partial mode passes); a quick remote run on a changed test file runs its suite.

## Decisions
- 2026-12-30 — Selection is explicit plus changed tests (user): a `--tests` regex plus suites defined in changed test sources. No library-to-test map.
- 2026-12-30 — Build only the needed targets (user): build `Tests`/`GuiTests` as selected, not the whole preset. The full build stays with the gate.
- 2026-12-30 — One job, own cap (user): a quick run holds one slot and stays outside the ≤ 2 gates per PM budget, but at most one is in flight per branch.
- 2026-12-30 — No selection means build only (user): with no tests selected, build the Tests target and say so, without refusing or running a smoke set.
- 2026-12-30 — Fail fast locally, then remotely (user): local syntax-check plus clang-format before dispatch, so a typo costs no slot. The remote job repeats format and shellcheck first.
- 2026-12-30 — Suite regex tail is `([./].*)?$` (PM): also matches per-case ctest names (`Suite.Case`, `Inst/Suite/0`) as well as per-suite ones.
- 2026-12-30 — Quick dispatch flags (PM, from M1182.P1.T2): `-f quick=true -f build_targets="Tests GuiTests"` (space-separated), the existing `ctest_regex` input (omitted for build-only), and a `[quick] <title>` label that the one-in-flight cap matches in the run title.
- Gate evidence (2026-12-30): quick run 52822243383 on a changed Tests/Native/NativeBlur_Test.cpp selected target `Tests` and suite `NativeBlurTest`, ran only the lint, dev-image, assets-lookup and quick jobs, and passed 1/1 in 8.6 min wall (7m46s on GitHub) against the ~95 min PR CI baseline. Local refusals confirmed: a second quick run on a branch with one in flight, and a clang-format violation, both stop before dispatch. The first attempt (52808428667) exposed partial-target ctest dying on SuiteProperties guards; fixed in M1182.P2.T4.
- More gate evidence (2026-12-30): `--tests '^RawLargeTest$'` (run 52822270264) selected all three test targets and passed 1/1 in 89 min, because it built cold with a cold assets build. The no-selection run 52837303764 built target `Tests` only, ran no ctest, and passed in 26 min.
