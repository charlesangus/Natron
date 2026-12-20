# M916 - Tests Link Runner OOM

The release `Tests/Tests` link is killed by `ld terminated with signal 9` (the 16 GB hosted runner runs out of memory). It was occasional and is now frequent:
- 2026-12-15, release gate run 49587736884 (15135d91bf, M878), at step 3057 of 3120; the release half was relaunched.
- 2026-12-18, three times: twice in PR CI run 50259910760 for M515 - Storm Oversample And Motion Blur (green on the third attempt), once in gate 2 of M579 - USD Value Clip Sequences (run 50312460511).

M768 - Debug Tests Link Memory handled the Debug build: `-gsplit-dwarf` plus mold with `--gdb-index` cut the debug link's peak from 14284 MiB to 6626 MiB. Its Scope left Release and RelWithDebInfo alone "unless the measurement shows they're near the limit too". They are. The release preset passes no `CMAKE_BUILD_TYPE` (`tools/ci/local/build.sh` ~157), so `CMakeLists.txt` defaults it to RelWithDebInfo (-O2 -g): the Tests binary links all of `Tests/*_Test.cpp` (284 sources listed in `Tests/CMakeLists.txt`) with full debug info. Candidate fixes from the inbox: `-Wl,--no-keep-memory`, fewer parallel link jobs, or splitting the Tests binary. This milestone measures, then applies the lowest-peak combination, following the M768 method.

## Scope

**In:**
- Peak resident memory of the release (RelWithDebInfo) `Tests/Tests` link in natron-dev, for: baseline; M768's winner applied to RelWithDebInfo (`-gsplit-dwarf` plus mold `--gdb-index`, or whatever M768 landed in `CMakeLists.txt` beside the `NATRON_LINK_JOBS` pool ~38); `-Wl,--no-keep-memory` with `--reduce-memory-overheads`; and the two combined. Also record the concurrency at the link (how many compiles run beside it).
- Applying the winner to RelWithDebInfo (and Release, if it also links `Tests`) through the same cached CMake option M768 added (`NATRON_DEBUG_LINK_LOW_MEMORY` in M768's plan), widened or renamed so it names both configs.
- `NATRON_LINK_JOBS` for non-debug remote builds: `.github/workflows/remote-build.yml` ~152 sets it only for the debug preset (`inputs.preset == 'debug' && '1' || ''`), so a release gate links unlimited. `ci.yml` ~82 and ~275 already set 1 for both its jobs.
- Shipping `.dwo` files in the release build-tree artifact if `-gsplit-dwarf` wins, as M768 did for debug.

**Out:**
- Splitting the `Tests` executable: kept as a last resort only if the measured peak is still within about 25% of the runner limit after the above, and then as a separate milestone with a user decision (M768 left it out too, user 2026-12-05).
- Larger or self-hosted runners.
- The debug link (done by M768 - Debug Tests Link Memory).
- Application binaries other than `Tests` and `GuiTests`, unless measured near the limit; record that instead of changing them.

**Edge cases:**
- The OOM may be compiles beside the link rather than the link: the last ninja step overlaps leftover compiles (M768 saw 246 overlapping). The measurement records the ninja `-j` at that point, and one option is to make the `Tests` link wait for all compiles (a ninja `console` pool or an explicit `add_dependencies` on a compile-only aggregate target).
- A release gate that packages an AppImage needs symbols resolved from split debug info only if `--debug-symbols` is requested; check `tools/ci/local/package.sh` and the stripped-crash recipe do not need the `.dwo` files.
- ccache hit rate with `-gsplit-dwarf` on release objects (check on a second build).
- The `Tests/Tests` link also runs in `fast` (-O1, no -g, `build.sh` ~165); it never OOMs there and must stay untouched.

**Assumptions:**
- M768 landed its option in the top-level `CMakeLists.txt` and the measurement script `tools/ci/local/measure-link-memory.sh`; if not, this milestone's first task recreates the script.
- A release `Tests` link is dominated by debug info (-g), as the debug one was.

## Evidence

Release `Tests/Tests` link OOMs (`ld terminated with signal 9`) reported after this milestone was planned. (D L…) marks reports from the 2026-12-20 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain.
- 2026-12-18, PR CI run 50407567114 for M579 - USD Value Clip Sequences, Build · release (D L130; filed twice, also D L136).
- 2026-12-19, PR CI run 50477620667 for M590 - Non-Modal Notifications, Build · release (D L200).
- 2026-12-19, PR CI run 50560112893 for M897 - MoonRay In-Memory VDB Maps, Build · release (D L331).
- 2026-12-20, PR CI run 50594338145 for M500 - USDProject3D Lens Maps, Build · release (D L354).

## Phase 916.1: Measure and apply

- [ ] M916.P1.T1 — Measure the release Tests link's peak memory per option
  - files: `tools/ci/local/measure-link-memory.sh` (from M768.P1.T1; extend it with a `--build-type release` mode), no build-config changes
  - approach: in natron-dev, on an up-to-date `build/release` tree, re-run only the `Tests/Tests` link step (`ninja -t commands Tests/Tests | tail -1`) under `/usr/bin/time -v` for each option in Scope. `-gsplit-dwarf` needs a full recompile in a scratch dir (`build/m916-split/`): run it last and alone (the container is single-tenant). Reuse the mold and lld installs from M768 if present in `build/m768-tools/`. Record max RSS, wall time and binary plus debug-info size per option in a table in the commit message and in Decisions, and the number of concurrent compiles. Wait on builds by marker file, never pgrep.
  - verify: the script reproduces the table; the table names the winner and its peak against baseline.
  - size: M
- [ ] M916.P1.T2 — Apply the winner to release links
  - files: `CMakeLists.txt` (beside the `NATRON_LINK_JOBS` pool ~38-42, and M768's debug block), `.github/workflows/ci.yml` (release job ~247-290: artifact paths if `.dwo` ship; the comment at ~273), `.github/workflows/remote-build.yml` (~152 link-jobs expression; the release build-tree artifact), `tools/ci/local/Dockerfile` only if the winner needs a linker the image lacks
  - approach: widen M768's cached option to `$<CONFIG:Debug,RelWithDebInfo>` generator expressions via `add_link_options`/`add_compile_options` (default ON). Make `NATRON_LINK_JOBS` `1` for every non-fast preset in `remote-build.yml`. Update the ci.yml comments to say what keeps the link inside the runner. If the winner is a linker the image lacks, add it to the Dockerfile as M768 did (pinned, checksummed) and record that the published ghcr image must be rebuilt.
  - verify: local release build plus `ctest` green; the release `Tests` link's peak RSS from T1's script matches the measured winner; `ccache -s` hit rate on a second build unchanged; five consecutive release PR CI and remote gate runs link without `signal 9`.
  - size: M
- [ ] M916.P1.T3 — Keep the release symbols usable
  - files: `tools/ci/local/package.sh`, `.github/workflows/remote-build.yml` (the `--debug-symbols` path), `.github/workflows/ci.yml` (release artifact)
  - approach: if split DWARF is the winner, check that the AppImage's `--debug-symbols` bundle and the release build-tree artifact include the `.dwo` files, and that `gdb -batch -ex 'info line main'` against the release `Tests/Tests` resolves. Otherwise mark this task not needed in Decisions.
  - verify: `addr2line` on a release `Tests/Tests` address resolves a source line.
  - size: M

**Verification gate:** local release build plus full `ctest` green; T1's script shows the reduced peak; release PR CI and a remote `build.sh release --tests` gate green, five times in a row with no `signal 9` (count failures with FAILED, not passes). Not applicable: GUI check.

## Decisions

- 2026-12-18 — Extend M768's method and winner to RelWithDebInfo before considering a binary split: the split was ruled out for debug by the user (2026-12-05) in favour of measure-then-pick, and the same order applies here (planner default, ask the user before any split).
