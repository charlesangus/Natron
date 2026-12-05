# M768 - Debug Tests Link Memory

PR CI's debug leg sometimes has its `Tests/Tests` link killed by the OOM killer (`ld terminated with signal 9`), even with `NATRON_LINK_JOBS: 1` (`.github/workflows/ci.yml` ~89). Seen 2026-12-05 on PR #540 (M238 - EdgePush And Edge Fill Kit follow-up) and PR #539 (M468 - LensFlare Starburst). A rerun usually passes, so the link is at the 16 GB runner's limit. This milestone measures the link's peak memory under the candidate fixes, then applies the one with the lowest peak (user, 2026-12-05). Origin: inbox entry 2026-12-05 (natron-executor-6).

## Scope

**In:**
- Peak resident memory of the debug `Tests` link, measured in natron-dev for: baseline (GNU ld, `-g`); `-Wl,--no-keep-memory` (plus `--reduce-memory-overheads`); `-gsplit-dwarf` (with `-Wl,--gdb-index` if the linker supports it); lld and mold, both always measured (installed temporarily if the image lacks them, user 2026-12-05).
- Applying the winner to Debug builds through CMake, so CI, `tools/ci/local/build.sh` and remote gates all pick it up.
- If the winner is lld or mold and the dev image lacks it, adding it to `tools/ci/local/Dockerfile` (user, 2026-12-05).

**Out:**
- Splitting the `Tests` executable (user chose measure-then-pick, 2026-12-05).
- Release/RelWithDebInfo link settings, unless the measurement shows they're near the limit too. Record that as an open question rather than changing them.

**Edge cases:**
- `-gsplit-dwarf` puts debug info in `.dwo` files beside the objects. gdb, eu-stack and addr2line on the debug build must still resolve symbols. The `build-tree-debug` CI artifact (consumed by later jobs) must include the `.dwo` files, or those jobs lose symbols. ccache must still hit (ccache supports split DWARF; check the hit rate on a second build).
- A winner that only saves a little (under ~25% of peak) doesn't settle it. Combine the two best options if they stack.

**Assumptions:**
- The OOM is the link step itself, not compiles running beside it: `NATRON_LINK_JOBS=1` serialises links but compiles may still run. The measurement also records the step's concurrency (ninja `-j` at that point) so this is checked.

## Phase 768.1: Measure and apply

- [x] M768.P1.T1 — Measure the debug Tests link's peak memory per option
  - files: new `tools/ci/local/measure-link-memory.sh` (measurement only; no build-config changes)
  - approach: in natron-dev on an up-to-date debug build tree, re-run only the `Tests/Tests` link step (`ninja -t commands Tests/Tests | tail -1` gives the link line) under `/usr/bin/time -v` for each option in Scope "In". Linker flags change only the link; `-gsplit-dwarf` needs a full debug recompile in a scratch build dir (`build/m768-split/`), so run that one last and alone (the container is single-tenant). Record max RSS, wall time, and binary + debug-info size per option in a table in the commit message. Check `which ld.lld mold` (clang 21 sits in `/usr/local/bin` via Conan, so `ld.lld` may already be there). Install any missing one temporarily into `build/m768-tools/`, never into the image. The Dockerfile notes that dnf can't reach any repo here, but github.com is reachable: use mold's static release tarball (`github.com/rui314/mold/releases`) and, if needed, the LLVM 21 release tarball's `ld.lld` (`github.com/llvm/llvm-project/releases`). Select the linker with `-fuse-ld=<path>` or `--ld-path=`. Wait on builds by marker file, never pgrep.
  - verify: the script reproduces the table; the commit message names the winner and its peak vs baseline.
  - size: M
- [ ] M768.P1.T2 — Apply the lowest-peak option to Debug links
  - files: `tools/ci/local/Dockerfile` (only if the winner is a linker the image lacks), `CMakeLists.txt` (beside the `NATRON_LINK_JOBS` pool, ~38-42), `.github/workflows/ci.yml` (the debug job's artifact paths if `.dwo` files must ship; the `NATRON_LINK_JOBS` comments)
  - approach: add the P1.T1 winner for `CMAKE_BUILD_TYPE` Debug only, behind a cached option defaulting ON (e.g. `NATRON_DEBUG_LINK_LOW_MEMORY`), via `add_link_options`/`add_compile_options` with `$<CONFIG:Debug>` generator expressions. If the winner is lld or mold and the image lacks it, add it to `tools/ci/local/Dockerfile` the way the file adds other GitHub-hosted tools (pinned version, checksum), and record that the published ghcr image must be rebuilt. If it's `-gsplit-dwarf`, make the debug tree artifact keep the `.dwo` files, and check that a debug crash backtrace still resolves (`gdb -batch -ex 'info line main' build/debug/Tests/Tests`). Update the ci.yml comments to say what keeps the link inside the runner.
  - verify: local debug build + `ctest` green; second build's ccache hit rate unchanged (`ccache -s`); the debug Tests link's peak RSS from P1.T1's script matches the measured winner; three consecutive PR CI debug legs link without OOM.
  - size: M

**Verification gate:** local debug build + full `ctest` green; P1.T1 script shows the reduced peak; PR CI debug leg green on three consecutive runs with no `signal 9`.
- 2026-12-05 — **Winner: -gsplit-dwarf + mold --gdb-index (PM, from the runner measurement).** Debug Tests link max RSS 14284 MiB (GNU ld, -g) → 6626 MiB (−54%), link 74 s → 3 s; mold alone −13%, ld --no-keep-memory −17%. 246 compiles overlapped the last link. .dwo total 7.4 GiB, so debug sections are compressed (-gz) where supported and shipped in the debug build-tree artifact.
