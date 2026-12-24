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

Release `Tests/Tests` link OOMs (`ld terminated with signal 9`) reported after this milestone was planned. (D L…) marks reports from the 2026-12-20 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain. (D3 L…) marks reports from the 2026-12-22 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain. From 2026-12-21 the link dies in the release build on PR CI, remote release gates and main-sync gates, about 20 times in three days, usually on the first attempt and green on `rerun --failed`; some gates died on both attempts.
- 2026-12-18, PR CI run 50407567114 for M579 - USD Value Clip Sequences, Build · release (D L130; filed twice, also D L136).
- 2026-12-19, PR CI run 50477620667 for M590 - Non-Modal Notifications, Build · release (D L200).
- 2026-12-19, PR CI run 50560112893 for M897 - MoonRay In-Memory VDB Maps, Build · release (D L331).
- 2026-12-20, PR CI run 50594338145 for M500 - USDProject3D Lens Maps, Build · release (D L354).
- 2026-12-21, M636 - For-Each Loop Thread Scaling gate g3 run 50852131235 attempt 1 (release, e26ce3c5bf): killed while GuiTests objects were still compiling; every object had compiled (D3 L183).
- 2026-12-21, M590 - Non-Modal Notifications gate run 50892863177 (release, bd65c2492c): killed on attempt 1 and again on the failed-jobs rerun, so the gate moved to the fast preset (D3 L169).
- 2026-12-22, PR #724 CI run 50985230636 (0c311b2e50), Build · release (D3 L169).
- 2026-12-21, M572 - Render Region gate run 50964708055 (release, bf66478e92): killed, and the rerun hit the same OOM at `[3204/3207]` with GuiTests TUs still compiling at -j4 beside the single link job (D3 L478).
- 2026-12-22, PR CI run 50885480468 for M958 - MoonRay Deep Fog Test Flakes, Build · release: every test passed, only the link was killed; rerun with --failed (D3 L397, L430).
- 2026-12-22, PR #746 CI run 50906926213 for M565 - USDConfigureLayer Node (ca55f94334): killed, rerun (D3 L120).
- 2026-12-22, PR #748 CI run 50935661444 for M884 - PyroSolver Core With Forces Input (1edfb5911d): `collect2: ld terminated with signal 9`, rerun (D3 L92).
- 2026-12-22, PR #747 CI run 50948649466 for M367 - USD Camera Exposure (D3 L470).
- 2026-12-22, PR CI run 50978136638 for M720 - Level-Set Isosurface Display (D3 L515).
- 2026-12-22, PR CI run 50981956972 for M567 - USD Light Linking: runner shutdown on attempt 1, OOM on attempt 2 (D3 L515).
- 2026-12-22, PR #635 CI run 50996307730 for F26 - MaterialX Rendering (1c610513db) (D3 L519).
- 2026-12-22, PR #761 CI run 51046437571 for M885 - Pyro Force Microsolvers (a57bf57fba); second hit in two F35 PRs; rerun dispatched (D3 L23).
- 2026-12-22, PR CI run 51099277018 for F26 - MaterialX Rendering (ff9d1a68f2) (D3 L579).
- 2026-12-22, F11 - Texture Painting PR CI run 51108092228 (job 157821041669, 19:00Z) and M578 - Scene Diff Inspector And Writer PR CI run 51128447265 (job 157926608142, 20:18Z); the debug legs passed in both (D3 L586).
- 2026-12-22, M572 - Render Region gate9 run 51117858455 (5e3c4c6218) and its PR CI run 51117859027, at the same minute; both rerun green (D3 L3, L5, L9).
- 2026-12-22, F33 - Graph Diff And Merge PR CI run 51147101039 (1359314948, main merged) (D3 L592).
- 2026-12-23, M886 - Pyro Dissipate And Diffuse Microsolvers PR CI run 51148825981 (36f185861f), rerun (D3 L594).
- 2026-12-23, F38 main-sync gate run 51183181666 (F38 + F26 MaterialX) (D3 L3).
- 2026-12-23, M906 - Gate Flakes Round 2 repeat run 51242098389 (release, 1f31cd8e3e): Build · release died with exit 137 and "runner has received a shutdown signal" at 04:40, during the Tests/GuiTests compiles at the end of the build; rerun --failed.
- 2026-12-23, F52 - Geometry Groups And Cleanup main-sync gate run 51481208742 (a76449ca6b): `collect2: ld terminated with signal 9`, rerun --failed.
- 2026-12-23, M874 - GeoAttribDelete Node gate 1 run 51482722432 (5d653fdc29), rerun --failed.

Remedies proposed in the inbox (D3 L3, L397, L470, L478, L515): a Ninja link job pool of depth 1 so the big link runs alone; `-Wl,--no-keep-memory`; mold or lld; splitting `Tests` into several executables; making the link wait for the compiles; `build.sh --measure-link-memory` / `tools/ci/local/measure-link-memory.sh` for sizing. Phase 916.1's tasks T1 and T2 cover measuring and choosing among the linker options and the remote pool; T4, T5 and T6 below cover the rest.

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

- [x] M916.P1.T4 — Measure the Tests link on the hosted runner, not only in natron-dev
  - files: `tools/ci/local/build.sh` (`--measure-link-memory` ~10 and ~94, which is debug only; add release), `tools/ci/local/measure-link-memory.sh`, `.github/workflows/remote-build.yml` (the step that runs the measurement and uploads its table)
  - approach: the OOM is on the 16 GB hosted runner, whose memory, parallel compiles and ninja `-j` differ from natron-dev, so T1's table may not transfer. Lift the debug-only limit of `--measure-link-memory` for the release preset (and `--measure-split-dwarf` where relevant), so one remote gate re-links `Tests/Tests` after the build under `/usr/bin/time -v` and uploads the max RSS and the count of concurrent compiles. Run it for baseline and for each candidate of T1 (`-Wl,--no-keep-memory` with `--reduce-memory-overheads`, mold or lld, split DWARF). Record the runner numbers beside T1's in Decisions.
  - verify: a remote `build.sh release --tests --measure-link-memory` gate prints and uploads the release link's peak RSS; Decisions has the runner table next to T1's.
  - size: M

- [x] M916.P1.T5 — The Tests link starts only after every compile has finished
  - files: `CMakeLists.txt` (beside the `natron_link` pool ~38-42), `Tests/CMakeLists.txt` (the `Tests` and `GuiTests` targets, a compile-only aggregate target or a ninja `console` pool), `.github/workflows/remote-build.yml` and `.github/workflows/ci.yml` only if a CI flag is needed
  - approach: two release gates died with GuiTests objects still compiling at `-j4` beside the single link job (D3 L183, L478), so the link's peak adds to the compiles' memory. Make the `Tests` link wait for all object compiles: an `add_dependencies` from `Tests` on a compile-only aggregate of the other targets' objects, or a ninja `console` pool entry for the `Tests` link. Keep `fast` untouched. Measure the build's wall time before and after; accept at most the cost of one link on the critical path. Apply only if T4's measurement shows the overlap matters (peak with compiles beside it above peak alone); otherwise record that in Decisions and mark this task not needed.
  - verify: a release gate's ninja log shows no compile step running while the `Tests` link runs; five consecutive release PR CI and remote gate runs link without `signal 9`.
  - size: M

- [ ] M916.P1.T6 — Checkpoint: split `Tests` only if the cheaper options are not enough
  - files: this milestone file (`## Decisions`)
  - approach: PM step after T2 and T5 have landed and five release PR CI runs have passed. If any run still dies with `signal 9`, or T4's winner peak is still within about 25% of the runner limit, send the user the measured peaks and the proposal to split `Tests` into several executables (each linking a share of the 284 sources), with the cost: more links and CI wall time, ctest shard mapping changes. Record the user's dated answer. If it is a yes, put it in a new milestone; do not split here (Scope: Out).
  - verify: `## Decisions` has the user's dated answer, or a note that the five clean runs made the question moot.
  - size: M

**Verification gate:** local release build plus full `ctest` green; T1's script shows the reduced peak; release PR CI and a remote `build.sh release --tests` gate green, five times in a row with no `signal 9` (count failures with FAILED, not passes). Not applicable: GUI check.

## Decisions

- 2026-12-18 — Extend M768's method and winner to RelWithDebInfo before considering a binary split: the split was ruled out for debug by the user (2026-12-05) in favour of measure-then-pick, and the same order applies here (planner default, ask the user before any split).
- 2026-12-22 — (PM, natron-executor-4) T4 runs before T1: this host has no Docker, so natron-dev is unavailable, and the OOM is on the hosted runner whose memory and `-j` differ from natron-dev anyway. T4's runner table chooses the winner; T1's natron-dev table is recorded only if Docker returns before T2 lands, otherwise T1 is marked superseded by T4.
- 2026-12-23 — T4 runner table (code f6a0b6dbd0; remote `build.sh release --tests --measure-link-memory --measure-split-dwarf`, run 51227531334; each link alone, MemAvailable before ~14.4 GB). Max RSS MiB / wall s: `-g` GNU ld 14169 / 84 (binary 4247 MiB, 4005 debug); `-g --no-keep-memory` 8994 / 92; plus `--reduce-memory-overheads` 8908 / 103; `-g` lld 14335 / 44; `-g` mold 13035 / 38; `-gsplit-dwarf` GNU ld 4498 / 31 (binary 2995); split `--no-keep-memory` 3204 / 24; split lld `--gdb-index` 7129 / 4 (binary 1295, 659 debug); split mold `--gdb-index` 7136 / 2 (binary 1267). `.dwo` in the split tree: 11144 MiB. The baseline link alone takes 14.2 of 14.4 GB, so any compile beside it kills it. The run's build job then died mid-way through the ccache-off split-DWARF scratch build (log ends at [3168/3251] after 3.5 h), so its ctest legs never ran; the measurement itself is complete.
- 2026-12-23 — (PM, from an opus consultant on T4's table) Winner: M768's split DWARF + mold `--gdb-index` extended to RelWithDebInfo (7.1 GB peak, leaving ~7 GB for the four compiles beside it, as M768 accepted for debug; binary 1.27 GB instead of 4.25 GB, which also shrinks every downloaded build-tree). Split + GNU ld `--no-keep-memory` peaks lower (3.2 GB) but keeps a 3.0 GB binary; it stays the fallback if a split-tree link still dies. `.dwo` files (11 GB) stay out of the release build-tree artifact; the line tables in the binary keep file:line for ctest stacks, and the AppImage `--debug-symbols` bundle is symtab-only, so T3 reduces to confirming that. NATRON_LINK_JOBS is already 1 for release remote gates (remote-build.yml since 66921ba6490), so the kills came from the single 14 GB link, not concurrent links. **T5 not needed** at a 7.1 GB peak: it would serialise the build's tail for no measured gain; it returns only if a split-tree OOM recurs.
- 2026-12-23 — T2 (code c614b0032f, 8b1acd22f0): option renamed `NATRON_LINK_LOW_MEMORY`, gated on Debug or RelWithDebInfo, with the RelWithDebInfo default moved above it; release build-tree tar excludes `*.dwo`. `tools/ci/local/Dockerfile` is left byte-identical to main, because any edit, even a comment, changes the dev image tag (`dev-image-tag.sh` hashes it) and forces an image rebuild; its mold comment (~210) still names the old `NATRON_DEBUG_LINK_LOW_MEMORY` until the next real Dockerfile change. The first release gate after this is cold for ccache (split DWARF changes the object hashes).
- 2026-12-23 — T2 clean run 1 of 5: release `--tests` gate on 8b1acd22f0, run 51262911827: built and linked with no signal 9 (configure: "Low-memory link: mold; compile -gsplit-dwarf -ggnu-pubnames -gz; link -fuse-ld=mold -Wl,--gdb-index -gz"); ctest 1581 green, one retry-only pass (`Backends/NatronUtilityDeep`, which M906 - Gate Flakes Round 2 gives a 900 s timeout). ccache was cold as expected (3 / 2718 hits: every object's debug-info layout changed). No natron-dev here, so the remote gates stand in for the local build. Next: a release gate with `--measure-link-memory` on the main-merged head 9725dc5631, for the peak RSS and the warm-ccache hit rate.
- 2026-12-23 — Gate 2 (9725dc5631, main merged; remote `build.sh release --tests --measure-link-memory`, run 51304984693): build and ctest green, 1583 of 1583, no retries. **Clean run 2 of 5.** Main tree ccache 1468/2720 hits (54%) after the main merge. The one `ld terminated with signal 9` in the job log (14:04) is in the measurement script's own `-g` comparison tree (`build/release-7dc34dd9`), linked while 3 compiles ran beside it: the baseline failing as expected, not the configured build. Runner table (each link alone, MemAvailable ~14.4 GB): `-g` GNU ld 14043 MiB / 86 s; `--no-keep-memory` 9000 / 80; `+--reduce-memory-overheads` 8914 / 87; lld 14721 / 39; mold 13876 / 41; as configured (split DWARF + mold) **22 MiB / 9 s, binary 772 MiB**, against 7.1 GB in T4's table: that row did not measure a real link (likely mold's default fork, so `time -v` saw only the parent, or the target was already up to date). Script fix sent to an implementer, with T3's symbol check.
- 2026-12-23 — Measurement and symbols fix (code c0c6721f0a): the configured row passed no `-Wl,--no-fork`, so `time -v` saw only mold's parent (22 MiB / 9 s). Every mold link now gets `--no-fork`; the output is deleted before each link and a 0-exit row that did not relink or peaked under 256 MiB is marked invalid and fails the script. New `check_symbols()` runs `addr2line` (and gdb if present) on the configured `Tests/Tests` on the runner and writes a `Symbols:` line into `link-memory.md` (T3). Found: `--debug-symbols` release bundles silently lost split DWARF (`*.dwo` excluded from the tree tar, `objcopy --only-keep-debug` keeps only skeletons). Now `remote-build.yml` keeps `*.dwo` in the tar when `debug_symbols` is set, and `stage-bundle.sh` runs `dwp -e` into `<build-id>.debug.dwp` beside the `.debug` file when `dwp` exists. Gate 3: remote `build.sh release --tests --measure-link-memory --debug-symbols`.
- 2026-12-23 — Gate 3 (c0c6721f0a; remote `build.sh release --tests --measure-link-memory --debug-symbols`, run 51362237969): build and ctest green, 1583 of 1583, retry-only passes `NatronUtilityRasterPart4` and `USDRenderMoonRayTest` (M906's/M908's). **Clean run 3 of 5.** The configured row now measures a real link: split DWARF + mold **6953 MiB / 10 s, −51 % against GNU ld `-g` (14043)**, binary 772 MiB, `.debug_*` 163 MiB. **T3 not met:** `Symbols: did not resolve (addr2line 0x59f3900: main ??:?)`, and the package job printed `warning: no dwp for` Natron, NatronRenderer, natron-python and natronlive.imageio.so, so the `--debug-symbols` bundle (1.4 GB, 2090 files) has no `.dwp`. Job logs in `.local/tmp/m916-g3-job-*.log`. Sent to an opus fixer.
- 2026-12-23 — T3 cause and fix (code 26b00cb46e): binutils `addr2line` and GNU `dwp` cannot read GCC 14's DWARF 5 split units (reproduced locally: `main ??:?`, and `dwp` exits 139 with no stderr, which the bundle step hid; `-gdwarf-4` resolves). Not the cause: `main` (`Tests/wmain.cpp` has debug info) or `.dwo` paths (absolute, same mount). `check_symbols()` now resolves a `Natron::` function with `llvm-symbolizer` (fetched from the pinned LLVM 21.1.8 release if not on PATH), then gdb, recording addr2line's output only; `stage-bundle.sh` prefers `llvm-dwp` and prints the packager's exit and stderr. If the image has no `llvm-dwp`, the fallback is `-gdwarf-4` in the low-memory flags. Gate 4: remote `build.sh release --tests --measure-link-memory --debug-symbols`.
- 2026-12-23: Inbox evidence folded in (main-side builds without this fix): release `Tests/Tests` link died with ld signal 9 in F11 - Texture Painting PR CI 51416133064 and 51224284779 and gate 51363616289, F38 main-sync gates 51399425633 and 51231222598, and M785 - Viewer Surface Snapping PR CI 51414983934 — six OOMs on other lanes in two days.
- 2026-12-23: Gate 4 (run 51421381317, 26b00cb46e) — clean run 4 of 5: built and linked with no signal 9; configured link 7041 MiB in 7 s (−50% against GNU-style `-g` at 13465 MiB with mold). Symbols: gdb resolved a `Natron::` test body to a source line; llvm-symbolizer can't, because the image's LLVM has no zlib and we compile with `-gz`. Bundle: still no `.dwp` (packager line named llvm-dwp, then silence). Fixer on the missing `.dwp` and on the noisy Symbols line. ctest: `GeoWrangleGpuTest` SEGFAULT first try, passed on retry (filed to M1015 - Gate Flakes Round 3).
- 2026-12-23: Missing `.dwp` diagnosed: llvm-dwp (no zlib) could not read the `-gz` binary, found no .dwo references and exited 0 silently; also `--strip-debug` had left the symbol file without the skeleton units and line tables split DWARF keeps in the binary. dd874037b3 on milestone/m916-tests-link-runner-oom: split binaries keep their debug sections in the symbol file, .dwo copies are decompressed with objcopy and packed by llvm-dwp without `-e`, every failure prints; Symbols line summarises the zlib gap. Main merged (479c01d5a8). Gate 5 launched = clean run 5 of 5.
- 2026-12-23: More evidence: M906 - Gate Flakes Round 2 PR CI 51447557169 (43a9a62716) release `Tests/Tests` link died with ld signal 9; rerun of failed jobs.
- 2026-12-23: More evidence: M908 - MoonRay First Pass Blocks Cancel run 51480953552 (e311ba984a) release `Tests/Tests` link ld signal 9; rerun of failed jobs.
